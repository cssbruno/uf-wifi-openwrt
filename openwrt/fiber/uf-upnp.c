// SPDX-License-Identifier: GPL-2.0-only
/*
 * UPnP for games and calls: a device at home asks for a port of its own.
 *
 * It speaks the part of "InternetGatewayDevice:1" that consoles and programs
 * use, only on the LAN, and it is stricter than the standard:
 *
 *  - A device gets ports for itself only, never for another address.
 *  - Ports below 1024 and those of remote desktops, databases and the like
 *    stay closed.
 *  - 16 ports for a device and 32 in total. Each one ends after a week at the
 *    latest, with the program, or when another device has the address.
 *  - A web page cannot ask: the header that UPnP needs is not allowed to it,
 *    and a request with a name instead of the router's address is refused.
 *
 * The program runs without rights. It writes "upnp" in the given directory,
 * and uf-lists checks each line before it opens anything.
 *
 * uf-upnp INTERFACE ADDRESS DIRECTORY
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define PORT 49152
#define CLIENTS 8
#define PORTS 32
#define PER_DEVICE 16
#define WEEK 604800
#define COUNT(a) (sizeof(a) / sizeof(*(a)))

#define GATEWAY "urn:schemas-upnp-org:device:InternetGatewayDevice:1"
#define WAN_DEVICE "urn:schemas-upnp-org:device:WANDevice:1"
#define WAN_LINK "urn:schemas-upnp-org:device:WANConnectionDevice:1"
#define WAN_IP "urn:schemas-upnp-org:service:WANIPConnection:1"
#define WAN_COMMON "urn:schemas-upnp-org:service:WANCommonInterfaceConfig:1"

struct opening {
	int tcp;		/* Or UDP */
	unsigned int outside, inside, host;
	long until;		/* 0 for a free place */
	char mac[18], about[41];
};

struct client {
	int fd;
	long until;
	unsigned int host, got;
	char text[4097];
};

static struct opening openings[PORTS];
static struct client clients[CLIENTS];
static const char *link_name, *own, *folder;
static struct in_addr own_address;
static char uuid[37];
static int list, web, news;
static int unwritten;		/* The list did not fit in /tmp, so try again */
static volatile sig_atomic_t ended;

static void end(int signal)
{
	(void)signal;
	ended = 1;
}

static long now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_BOOTTIME, &t);
	return t.tv_sec + 1;
}

/* Text for the answer. What does not fit is an error, never half an answer. */
struct text {
	char s[10240];
	size_t n;
	int full;
};

__attribute__((format(printf, 2, 3)))
static void say(struct text *t, const char *format, ...)
{
	va_list args;
	int n;

	va_start(args, format);
	n = vsnprintf(t->s + t->n, sizeof(t->s) - t->n, format, args);
	va_end(args);
	if (n < 0 || (size_t)n >= sizeof(t->s) - t->n)
		t->full = 1;
	else
		t->n += n;
}

/* The devices' addresses are the last number of the own network. */
static unsigned int host_of(struct in_addr a)
{
	unsigned int x = ntohl(a.s_addr), mine = ntohl(own_address.s_addr);

	return (x ^ mine) >> 8 || x == mine || (x & 255) < 2 || (x & 255) > 254 ? 0 : x & 255;
}

static void mac_of(unsigned int host, char *mac)
{
	char line[200], address[64], found[64], want[20];
	FILE *f = fopen("/proc/net/arp", "re");
	struct in_addr a = { htonl((ntohl(own_address.s_addr) & ~255U) | host) };

	*mac = 0;
	snprintf(want, sizeof(want), "%s", inet_ntoa(a));
	while (f && fgets(line, sizeof(line), f))
		if (sscanf(line, "%63s %*s %*s %63s", address, found) == 2 && !strcmp(address, want) &&
		    strlen(found) == 17 && strcmp(found, "00:00:00:00:00:00"))
			strcpy(mac, found);
	if (f)
		fclose(f);
}

/* In place, because the directory belongs to root. The first and the last line
 * are the same number, so nobody takes half a list for a whole one. */
static void publish(void)
{
	static unsigned int turn;
	struct text t = { .n = 0 };
	unsigned int tag = (unsigned int)now() * 64 + turn++ % 64;

	say(&t, "%u\n", tag);
	for (unsigned int i = 0; i < PORTS; i++)
		if (openings[i].until)
			say(&t, "%s %u %u %u\n", openings[i].tcp ? "tcp" : "udp", openings[i].outside, openings[i].host, openings[i].inside);
	say(&t, "end %u\n", tag);
	if (!ftruncate(list, 0) && pwrite(list, t.s, t.n, 0) == (ssize_t)t.n) {
		unwritten = 0;
		return;
	}
	if (!unwritten)
		fprintf(stderr, "uf-upnp: the list was not written: %s\n", strerror(errno));
	unwritten = 1;
}

static void tidy(void)
{
	long at = now();
	int changed = 0;
	char mac[18];

	for (struct opening *o = openings; o < openings + PORTS; o++) {
		if (!o->until)
			continue;
		mac_of(o->host, mac);
		if (at >= o->until || (*mac && *o->mac && strcmp(mac, o->mac))) {
			o->until = 0;
			changed = 1;
		} else if (!*o->mac) {
			strcpy(o->mac, mac);
		}
	}
	if (changed || unwritten)
		publish();
}

/* A whole number without anything around it, or -1. */
static long number(const char *s, long most)
{
	/* A long has only 32 bits on the router. */
	unsigned long long n = 0;

	if (!*s || strlen(s) > 10)
		return -1;
	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			return -1;
		n = n * 10 + *s - '0';
	}
	if (n > 0xffffffff)
		return -1;
	return n > (unsigned long)most ? most + 1 : (long)n;
}

/* What stands between <name...> and the next "<". */
static int value(const char *body, const char *name, char *out, size_t size)
{
	size_t n = strlen(name);

	*out = 0;
	for (const char *p = body; (p = strchr(p, '<')); p++) {
		const char *from, *to;

		if (strncmp(p + 1, name, n) || !strchr("> \t\r\n/", p[1 + n]) || !p[1 + n])
			continue;
		from = strchr(p, '>');
		if (!from)
			return 0;
		if (from[-1] == '/')
			return 1;
		to = strchr(++from, '<');
		while (to && from < to && strchr(" \t\r\n", *from))
			from++;
		while (to && to > from && strchr(" \t\r\n", to[-1]))
			to--;
		if (!to || (size_t)(to - from) >= size)
			return 0;
		memcpy(out, from, to - from);
		out[to - from] = 0;
		return 1;
	}
	return 0;
}

/* Services that nobody should offer to the internet by accident. */
static int private_port(unsigned int port)
{
	static const unsigned short closed[] = {
		1433, 1900, 2049, 2323, 2375, 3306, 3389, 5432, 5555, 5900, 5901, 5985, 5986, 6379, 9100, 9200, 11211, 27017,
	};

	for (unsigned int i = 0; i < COUNT(closed); i++)
		if (closed[i] == port)
			return 1;
	return port < 1024;
}

/* The owner's own rules come first, and so does the router's own VPN. */
static int owners(int tcp, unsigned int port)
{
	char path[128], line[128], kind[8];
	unsigned int a, b;
	int found = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/lan", folder);
	f = fopen(path, "re");
	while (f && fgets(line, sizeof(line), f)) {
		int n = sscanf(line, "%7s %u %u", kind, &a, &b);

		if ((n == 3 && !strcmp(kind, tcp ? "tcp" : "udp") && port >= a && port <= b) ||
		    (n == 2 && !tcp && !strcmp(kind, "door") && port == a))
			found = 1;
	}
	if (f)
		fclose(f);
	return found;
}

static struct opening *find(int tcp, unsigned int outside)
{
	for (struct opening *o = openings; o < openings + PORTS; o++)
		if (o->until && o->tcp == tcp && o->outside == outside)
			return o;
	return NULL;
}

/* 0, or the number of the error in the standard. */
static int add(const char *body, unsigned int host)
{
	char remote[64], outside[16], protocol[8], inside[16], client[24], enabled[8], about[200], lease[16];
	struct opening *o, *place = NULL;
	struct in_addr a;
	unsigned int count = 0;
	long out, in, time;
	int tcp, changed;

	value(body, "NewRemoteHost", remote, sizeof(remote));
	value(body, "NewPortMappingDescription", about, sizeof(about));
	if (!value(body, "NewExternalPort", outside, sizeof(outside)) || !value(body, "NewProtocol", protocol, sizeof(protocol)) ||
	    !value(body, "NewInternalPort", inside, sizeof(inside)) || !value(body, "NewInternalClient", client, sizeof(client)))
		return 402;
	if (!value(body, "NewEnabled", enabled, sizeof(enabled)))
		strcpy(enabled, "1");
	if (!value(body, "NewLeaseDuration", lease, sizeof(lease)))
		strcpy(lease, "0");
	out = number(outside, 65535);
	in = number(inside, 65535);
	time = number(lease, WEEK);
	tcp = !strcmp(protocol, "TCP");
	if (out < 0 || out > 65535 || in < 1 || in > 65535 || time < 0 || (!tcp && strcmp(protocol, "UDP")) || inet_pton(AF_INET, client, &a) != 1)
		return 402;
	if (*remote && strcmp(remote, "*"))
		return 726;
	if (!out)
		return 716;
	if (host_of(a) != host || (strcmp(enabled, "1") && strcasecmp(enabled, "true")) || private_port(out) || private_port(in))
		return 606;
	o = find(tcp, out);
	if ((o && o->host != host) || owners(tcp, out))
		return 718;
	for (struct opening *x = openings; x < openings + PORTS; x++) {
		count += x->until && x->host == host;
		if (!x->until && !place)
			place = x;
	}
	if (!o && (count >= PER_DEVICE || !place))
		return 501;
	changed = !o || o->inside != (unsigned int)in;
	if (!o)
		o = place;
	*o = (struct opening){ .tcp = tcp, .outside = out, .inside = in, .host = host, .until = now() + (!time || time > WEEK ? WEEK : time) };
	mac_of(host, o->mac);
	/* Only letters that mean nothing anywhere. */
	for (unsigned int i = 0, n = 0; about[i] && n < sizeof(o->about) - 1; i++)
		if ((about[i] | 32) >= 'a' ? (about[i] | 32) <= 'z' : strchr(" -_.()0123456789", about[i]) != NULL)
			o->about[n++] = about[i];
	if (changed)
		publish();
	return 0;
}

/* A device can only take back what is its own. */
static int take(const char *body, unsigned int host)
{
	char outside[16], protocol[8];
	struct opening *o;
	long out;

	if (!value(body, "NewExternalPort", outside, sizeof(outside)) || !value(body, "NewProtocol", protocol, sizeof(protocol)) ||
	    (out = number(outside, 65535)) < 0 || out > 65535 || (strcmp(protocol, "TCP") && strcmp(protocol, "UDP")))
		return 402;
	o = find(!strcmp(protocol, "TCP"), out);
	if (!o)
		return 714;
	if (o->host != host)
		return 606;
	o->until = 0;
	publish();
	return 0;
}

static void entry(struct text *t, const struct opening *o, int whole)
{
	struct in_addr a = { htonl((ntohl(own_address.s_addr) & ~255U) | o->host) };

	if (whole)
		say(t, "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>%s</NewProtocol>",
		    o->outside, o->tcp ? "TCP" : "UDP");
	say(t, "<NewInternalPort>%u</NewInternalPort><NewInternalClient>%s</NewInternalClient><NewEnabled>1</NewEnabled>"
	    "<NewPortMappingDescription>%s</NewPortMappingDescription><NewLeaseDuration>%ld</NewLeaseDuration>",
	    o->inside, inet_ntoa(a), o->about, o->until - now() > 0 ? o->until - now() : 1);
}

static int specific(const char *body, struct text *t)
{
	char outside[16], protocol[8];
	const struct opening *o;
	long out;

	if (!value(body, "NewExternalPort", outside, sizeof(outside)) || !value(body, "NewProtocol", protocol, sizeof(protocol)) ||
	    (out = number(outside, 65535)) < 0)
		return 402;
	o = find(!strcmp(protocol, "TCP"), out);
	if (!o)
		return 714;
	entry(t, o, 0);
	return 0;
}

static int generic(const char *body, struct text *t)
{
	char index[16];
	long i;

	if (!value(body, "NewPortMappingIndex", index, sizeof(index)) || (i = number(index, 65535)) < 0)
		return 402;
	for (struct opening *o = openings; o < openings + PORTS; o++)
		if (o->until && !i--) {
			entry(t, o, 1);
			return 0;
		}
	return 713;
}

/* The address that the provider gave, or none. */
static struct in_addr outside_address(void)
{
	struct ifaddrs *all, *i;
	struct in_addr a = { 0 };

	if (getifaddrs(&all))
		return a;
	for (i = all; i; i = i->ifa_next)
		if (i->ifa_addr && i->ifa_addr->sa_family == AF_INET &&
		    (!strcmp(i->ifa_name, "ppp-wan") || !strncmp(i->ifa_name, "pon0", 4)))
			a = ((struct sockaddr_in *)i->ifa_addr)->sin_addr;
	freeifaddrs(all);
	return a;
}

static void head(struct text *t, const char *status, const char *type, const char *more, size_t length)
{
	say(t, "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\nServer: Linux UPnP/1.0 uf-upnp\r\n%s\r\n",
	    status, type, length, more);
}

static void answer(struct text *t, const char *status, const char *more, const struct text *body)
{
	head(t, status, "text/xml; charset=\"utf-8\"", more, body->n);
	say(t, "%s", body->s);
	t->full |= body->full;
}

static const char *const none = "<?xml version=\"1.0\"?>\r\n";

static void description(struct text *t)
{
	static const char device[] = "<deviceType>%s</deviceType><friendlyName>Router</friendlyName><manufacturer>OpenWrt</manufacturer>"
		"<modelName>Router</modelName><UDN>uuid:%s%c</UDN>";

	say(t, "%s<root xmlns=\"urn:schemas-upnp-org:device-1-0\"><specVersion><major>1</major><minor>0</minor></specVersion><device>", none);
	say(t, device, GATEWAY, uuid, '0');
	say(t, "<serviceList><service><serviceType>" WAN_COMMON "</serviceType><serviceId>urn:upnp-org:serviceId:WANCommonIFC1</serviceId>"
	    "<SCPDURL>/common.xml</SCPDURL><controlURL>/common</controlURL><eventSubURL>/event</eventSubURL></service></serviceList>"
	    "<deviceList><device>");
	say(t, device, WAN_DEVICE, uuid, '1');
	say(t, "<serviceList><service><serviceType>" WAN_COMMON "</serviceType><serviceId>urn:upnp-org:serviceId:WANCommonIFC1</serviceId>"
	    "<SCPDURL>/common.xml</SCPDURL><controlURL>/common</controlURL><eventSubURL>/event</eventSubURL></service></serviceList>"
	    "<deviceList><device>");
	say(t, device, WAN_LINK, uuid, '2');
	say(t, "<serviceList><service><serviceType>" WAN_IP "</serviceType><serviceId>urn:upnp-org:serviceId:WANIPConn1</serviceId>"
	    "<SCPDURL>/ip.xml</SCPDURL><controlURL>/ip</controlURL><eventSubURL>/event</eventSubURL></service></serviceList>"
	    "</device></deviceList></device></deviceList></device></root>\r\n");
}

/* The arguments of each action. "<" goes in and ">" comes out. The state
 * variable has the name of the argument without "New". */
static const struct { const char *name, *arguments; } actions[] = {
	{ "GetConnectionTypeInfo", ">ConnectionType >PossibleConnectionTypes" },
	{ "GetStatusInfo", ">ConnectionStatus >LastConnectionError >Uptime" },
	{ "GetNATRSIPStatus", ">RSIPAvailable >NATEnabled" },
	{ "GetExternalIPAddress", ">ExternalIPAddress" },
	{ "AddPortMapping", "<RemoteHost <ExternalPort <Protocol <InternalPort <InternalClient <Enabled <PortMappingDescription <LeaseDuration" },
	{ "DeletePortMapping", "<RemoteHost <ExternalPort <Protocol" },
	{ "GetSpecificPortMappingEntry", "<RemoteHost <ExternalPort <Protocol >InternalPort >InternalClient >Enabled >PortMappingDescription >LeaseDuration" },
	{ "GetGenericPortMappingEntry", "<PortMappingIndex >RemoteHost >ExternalPort >Protocol >InternalPort >InternalClient >Enabled "
	  ">PortMappingDescription >LeaseDuration" },
}, common[] = {
	{ "GetCommonLinkProperties", ">WANAccessType >Layer1UpstreamMaxBitRate >Layer1DownstreamMaxBitRate >PhysicalLinkStatus" },
};

static const char *type_of(const char *name)
{
	if (strstr(name, "Port") && !strstr(name, "Description"))
		return "ui2";
	if (!strcmp(name, "Enabled") || !strcmp(name, "NATEnabled") || !strcmp(name, "RSIPAvailable"))
		return "boolean";
	return !strcmp(name, "LeaseDuration") || !strcmp(name, "Uptime") || strstr(name, "BitRate") ? "ui4" : "string";
}

static void service(struct text *t, int ip)
{
	static const char *const names[] = {
		"ConnectionType", "PossibleConnectionTypes", "ConnectionStatus", "LastConnectionError", "Uptime", "RSIPAvailable", "NATEnabled",
		"ExternalIPAddress", "RemoteHost", "ExternalPort", "Protocol", "InternalPort", "InternalClient", "Enabled",
		"PortMappingDescription", "LeaseDuration", "PortMappingIndex",
	}, *const others[] = { "WANAccessType", "Layer1UpstreamMaxBitRate", "Layer1DownstreamMaxBitRate", "PhysicalLinkStatus" };
	unsigned int n = ip ? COUNT(actions) : COUNT(common), k = ip ? COUNT(names) : COUNT(others);

	say(t, "%s<scpd xmlns=\"urn:schemas-upnp-org:service-1-0\"><specVersion><major>1</major><minor>0</minor></specVersion><actionList>", none);
	for (unsigned int i = 0; i < n; i++) {
		const char *p = ip ? actions[i].arguments : common[i].arguments;

		say(t, "<action><name>%s</name><argumentList>", ip ? actions[i].name : common[i].name);
		while (*p) {
			int length = strcspn(p, " ") - 1;

			say(t, "<argument><name>New%.*s</name><direction>%s</direction><relatedStateVariable>%.*s</relatedStateVariable></argument>",
			    length, p + 1, *p == '<' ? "in" : "out", length, p + 1);
			p += length + 1;
			p += *p == ' ';
		}
		say(t, "</argumentList></action>");
	}
	say(t, "</actionList><serviceStateTable>");
	for (unsigned int i = 0; i < k; i++) {
		const char *name = ip ? names[i] : others[i];

		say(t, "<stateVariable sendEvents=\"no\"><name>%s</name><dataType>%s</dataType></stateVariable>", name, type_of(name));
	}
	say(t, "</serviceStateTable></scpd>\r\n");
}

static const char *reason(int code)
{
	switch (code) {
	case 401: return "Invalid Action";
	case 402: return "Invalid Args";
	case 606: return "Action not authorized";
	case 713: return "SpecifiedArrayIndexInvalid";
	case 714: return "NoSuchEntryInArray";
	case 716: return "WildCardNotPermittedInExtPort";
	case 718: return "ConflictInMappingEntry";
	case 726: return "RemoteHostOnlySupportsWildcard";
	default: return "Action Failed";
	}
}

/* "action" is what stood in the header, already without its quotes. */
static void act(struct text *t, int ip, const char *action, const char *body, unsigned int host)
{
	const char *service = ip ? WAN_IP : WAN_COMMON;
	size_t n = strlen(service);
	struct text inner = { .n = 0 }, out = { .n = 0 };
	struct in_addr a;
	int code = 0;

	if (strncmp(action, service, n) || action[n] != '#') {
		code = 401;
	} else if (action += n + 1, !ip) {
		if (strcmp(action, "GetCommonLinkProperties"))
			code = 401;
		else
			say(&inner, "<NewWANAccessType>Ethernet</NewWANAccessType><NewLayer1UpstreamMaxBitRate>1000000000</NewLayer1UpstreamMaxBitRate>"
			    "<NewLayer1DownstreamMaxBitRate>1000000000</NewLayer1DownstreamMaxBitRate><NewPhysicalLinkStatus>%s</NewPhysicalLinkStatus>",
			    outside_address().s_addr ? "Up" : "Down");
	} else if (!strcmp(action, "AddPortMapping")) {
		code = add(body, host);
	} else if (!strcmp(action, "DeletePortMapping")) {
		code = take(body, host);
	} else if (!strcmp(action, "GetExternalIPAddress")) {
		a = outside_address();
		say(&inner, "<NewExternalIPAddress>%s</NewExternalIPAddress>", a.s_addr ? inet_ntoa(a) : "");
	} else if (!strcmp(action, "GetSpecificPortMappingEntry")) {
		code = specific(body, &inner);
	} else if (!strcmp(action, "GetGenericPortMappingEntry")) {
		code = generic(body, &inner);
	} else if (!strcmp(action, "GetStatusInfo")) {
		say(&inner, "<NewConnectionStatus>%s</NewConnectionStatus><NewLastConnectionError>ERROR_NONE</NewLastConnectionError>"
		    "<NewUptime>%ld</NewUptime>", outside_address().s_addr ? "Connected" : "Disconnected", now());
	} else if (!strcmp(action, "GetConnectionTypeInfo")) {
		say(&inner, "<NewConnectionType>IP_Routed</NewConnectionType><NewPossibleConnectionTypes>IP_Routed</NewPossibleConnectionTypes>");
	} else if (!strcmp(action, "GetNATRSIPStatus")) {
		say(&inner, "<NewRSIPAvailable>0</NewRSIPAvailable><NewNATEnabled>1</NewNATEnabled>");
	} else {
		code = 401;
	}
	say(&out, "%s<s:Envelope xmlns:s=\"http://schemas.xmlsoap.org/soap/envelope/\" "
	    "s:encodingStyle=\"http://schemas.xmlsoap.org/soap/encoding/\"><s:Body>", none);
	if (code)
		say(&out, "<s:Fault><faultcode>s:Client</faultcode><faultstring>UPnPError</faultstring><detail>"
		    "<UPnPError xmlns=\"urn:schemas-upnp-org:control-1-0\"><errorCode>%d</errorCode><errorDescription>%s</errorDescription>"
		    "</UPnPError></detail></s:Fault>", code, reason(code));
	else
		say(&out, "<u:%sResponse xmlns:u=\"%s\">%s</u:%sResponse>", action, service, inner.s, action);
	say(&out, "</s:Body></s:Envelope>\r\n");
	answer(t, code ? "500 Internal Server Error" : "200 OK", "EXT:\r\n", &out);
}

/* A header of the request, without the spaces and quotes around it. */
static int header(const char *text, const char *name, char *out, size_t size)
{
	size_t n = strlen(name);

	*out = 0;
	for (const char *p = strstr(text, "\r\n"); p && p[2] != '\r' && p[2]; p = strstr(p + 2, "\r\n")) {
		const char *from = p + 2, *to = strstr(from, "\r\n");

		if (strncasecmp(from, name, n) || from[n] != ':' || !to)
			continue;
		for (from += n + 1; from < to && strchr(" \t\"", *from); from++)
			;
		for (; to > from && strchr(" \t\"", to[-1]); to--)
			;
		if ((size_t)(to - from) >= size)
			return 0;
		memcpy(out, from, to - from);
		out[to - from] = 0;
		return 1;
	}
	return 0;
}

/* 1 if the request is whole, 0 if there is more to come, -1 if it never fits. */
static int whole(const struct client *c)
{
	const char *body = strstr(c->text, "\r\n\r\n");
	char length[16];
	long n = 0;

	if (strlen(c->text) != c->got)
		return -1;
	if (body && header(c->text, "Content-Length", length, sizeof(length)))
		n = number(length, sizeof(c->text));
	if (body && (n < 0 || (size_t)n > sizeof(c->text) - 1 - (body + 4 - c->text)))
		return -1;
	if (body && c->got >= (size_t)(body + 4 - c->text) + n)
		return 1;
	return c->got == sizeof(c->text) - 1 ? -1 : 0;
}

static void serve(struct client *c)
{
	static const char *const pages[] = { "/root.xml", "/ip.xml", "/common.xml" };
	struct text t = { .n = 0 }, page = { .n = 0 };
	char method[8], path[32], host[64], action[128], address[32];
	const char *status = "404 Not Found";

	snprintf(address, sizeof(address), "%s:%d", own, PORT);
	if (sscanf(c->text, "%7s %31s", method, path) != 2) {
		status = "400 Bad Request";
	} else if (!header(c->text, "Host", host, sizeof(host)) || strcmp(host, address)) {
		/* A name that leads here belongs to a web page with bad intentions. */
		status = "403 Forbidden";
	} else if (!strcmp(method, "GET")) {
		for (unsigned int i = 0; i < COUNT(pages); i++)
			if (!strcmp(path, pages[i])) {
				i ? service(&page, i == 1) : description(&page);
				answer(&t, "200 OK", "", &page);
				status = NULL;
				break;
			}
	} else if (!strcmp(method, "POST") && (!strcmp(path, "/ip") || !strcmp(path, "/common"))) {
		if (header(c->text, "SOAPAction", action, sizeof(action))) {
			act(&t, path[1] == 'i', action, strstr(c->text, "\r\n\r\n") + 4, c->host);
			status = NULL;
		} else {
			status = "403 Forbidden";
		}
	} else if (strcmp(method, "POST")) {
		status = "501 Not Implemented";
	}
	if (status || t.full) {
		t = (struct text){ .n = 0 };
		head(&t, status ? status : "500 Internal Server Error", "text/plain", "", 0);
	}
	/* It fits the empty buffer of a new connection. A client that reads
	 * nothing loses the rest. */
	if (send(c->fd, t.s, t.n, MSG_NOSIGNAL | MSG_DONTWAIT) < 0)
		return;
	shutdown(c->fd, SHUT_WR);
}

static void leave(struct client *c)
{
	close(c->fd);
	c->fd = -1;
}

static void welcome(void)
{
	struct sockaddr_in who;
	socklen_t size = sizeof(who);
	int fd = accept4(web, (void *)&who, &size, SOCK_NONBLOCK | SOCK_CLOEXEC);
	unsigned int host, same = 0;
	struct client *place = NULL;

	if (fd < 0)
		return;
	host = host_of(who.sin_addr);
	for (struct client *c = clients; c < clients + CLIENTS; c++) {
		if (c->fd < 0)
			place = c;
		else
			same += c->host == host;
	}
	/* Nobody can keep the others out. */
	if (!host || !place || same >= CLIENTS / 2) {
		close(fd);
		return;
	}
	*place = (struct client){ .fd = fd, .until = now() + 5, .host = host };
}

static void hear(struct client *c)
{
	ssize_t n = recv(c->fd, c->text + c->got, sizeof(c->text) - 1 - c->got, 0);
	int state;

	if (n < 0 && (errno == EAGAIN || errno == EINTR))
		return;
	if (n > 0) {
		c->got += n;
		c->text[c->got] = 0;
		state = whole(c);
		if (!state)
			return;
		if (state > 0)
			serve(c);
	}
	leave(c);
}

/* What the search can ask for, with the own number of the device. */
static const struct { const char *type; int device; } kinds[] = {
	{ "upnp:rootdevice", '0' }, { GATEWAY, '0' }, { WAN_DEVICE, '1' }, { WAN_LINK, '2' }, { WAN_COMMON, '1' }, { WAN_IP, '2' },
};

static void tell(const struct sockaddr_in *to, unsigned int kind, const char *event)
{
	struct text t = { .n = 0 };

	if (event)
		say(&t, "NOTIFY * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nNTS: ssdp:%s\r\nNT", event);
	else
		say(&t, "HTTP/1.1 200 OK\r\nEXT:\r\nST");
	say(&t, ": %s\r\nUSN: uuid:%s%c::%s\r\nCACHE-CONTROL: max-age=1800\r\nLOCATION: http://%s:%d/root.xml\r\n"
	    "SERVER: Linux UPnP/1.0 uf-upnp\r\nContent-Length: 0\r\n\r\n", kinds[kind].type, uuid, kinds[kind].device, kinds[kind].type, own, PORT);
	sendto(news, t.s, t.n, MSG_DONTWAIT, (const void *)to, sizeof(*to));
}

static void announce(const char *event)
{
	struct sockaddr_in all = { .sin_family = AF_INET, .sin_port = htons(1900), .sin_addr.s_addr = inet_addr("239.255.255.250") };

	for (unsigned int i = 0; i < COUNT(kinds); i++)
		tell(&all, i, event);
}

static void search(void)
{
	static long second;
	static int left;
	struct sockaddr_in who;
	socklen_t size = sizeof(who);
	char text[1025], want[128], man[32];
	ssize_t n = recvfrom(news, text, sizeof(text) - 1, MSG_DONTWAIT, (void *)&who, &size);

	if (n <= 0 || !host_of(who.sin_addr))
		return;
	text[n] = 0;
	if (strncmp(text, "M-SEARCH * ", 11) || !header(text, "MAN", man, sizeof(man)) || strcmp(man, "ssdp:discover") ||
	    !header(text, "ST", want, sizeof(want)))
		return;
	for (unsigned int i = 0; i < COUNT(kinds); i++) {
		if (strcmp(want, "ssdp:all") && strcmp(want, kinds[i].type))
			continue;
		/* A storm of questions does not become a storm of answers. */
		if (second != now()) {
			second = now();
			left = 60;
		}
		if (left-- > 0)
			tell(&who, i, NULL);
	}
}

static int prepare(void)
{
	struct sockaddr_in at = { .sin_family = AF_INET, .sin_port = htons(PORT), .sin_addr = own_address };
	struct ip_mreqn group = { .imr_ifindex = if_nametoindex(link_name) };
	unsigned char random[16];
	char path[128];
	int one = 1, fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);

	if (fd < 0 || read(fd, random, sizeof(random)) != sizeof(random))
		return -1;
	close(fd);
	/* The last digit says which of the three devices it is. */
	snprintf(uuid, sizeof(uuid), "%02x%02x%02x%02x-%02x%02x-4%01x%02x-8%01x%02x-%02x%02x%02x%02x%02x%01x", random[0], random[1], random[2],
		 random[3], random[4], random[5], random[6] & 15, random[7], random[8] & 15, random[9], random[10], random[11], random[12],
		 random[13], random[14], random[15] & 15);
	snprintf(path, sizeof(path), "%s/upnp", folder);
	list = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
	web = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	news = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
	if (list < 0 || web < 0 || news < 0 || !group.imr_ifindex)
		return -1;
	setsockopt(web, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	setsockopt(news, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
	if (setsockopt(web, SOL_SOCKET, SO_BINDTODEVICE, link_name, strlen(link_name)) ||
	    setsockopt(news, SOL_SOCKET, SO_BINDTODEVICE, link_name, strlen(link_name)) ||
	    bind(web, (void *)&at, sizeof(at)) || listen(web, 16))
		return -1;
	inet_pton(AF_INET, "239.255.255.250", &group.imr_multiaddr);
	at.sin_port = htons(1900);
	at.sin_addr.s_addr = 0;
	if (bind(news, (void *)&at, sizeof(at)) || setsockopt(news, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group)) ||
	    setsockopt(news, IPPROTO_IP, IP_MULTICAST_IF, &group, sizeof(group)))
		return -1;
	one = 0;
	setsockopt(news, IPPROTO_IP, IP_MULTICAST_LOOP, &one, sizeof(one));
	return 0;
}

int main(int argc, char **argv)
{
	struct sigaction stop = { .sa_handler = end };
	long looked = 0, told = 0;
	int early = 2;

	if (argc != 4 || inet_pton(AF_INET, argv[2], &own_address) != 1) {
		fputs("Usage: uf-upnp INTERFACE ADDRESS DIRECTORY\n", stderr);
		return 2;
	}
	link_name = argv[1], own = argv[2], folder = argv[3];
	sigaction(SIGTERM, &stop, NULL);
	sigaction(SIGINT, &stop, NULL);
	for (unsigned int i = 0; i < CLIENTS; i++)
		clients[i].fd = -1;
	if (prepare()) {
		fprintf(stderr, "uf-upnp: cannot start: %s\n", strerror(errno));
		return 1;
	}
	publish();
	while (!ended) {
		struct pollfd wait[CLIENTS + 2] = { { news, POLLIN, 0 }, { web, POLLIN, 0 } };
		long at = now();

		if (at - told >= (early ? 3 : 600)) {
			announce("alive");
			told = at;
			early -= !!early;
		}
		if (at - looked >= 20) {
			tidy();
			looked = at;
		}
		for (unsigned int i = 0; i < CLIENTS; i++) {
			if (clients[i].fd >= 0 && at >= clients[i].until)
				leave(&clients[i]);
			wait[i + 2] = (struct pollfd){ clients[i].fd, POLLIN, 0 };
		}
		if (poll(wait, COUNT(wait), 1000) <= 0)
			continue;
		if (wait[0].revents)
			search();
		for (unsigned int i = 0; i < CLIENTS; i++)
			if (wait[i + 2].revents)
				hear(&clients[i]);
		if (wait[1].revents)
			welcome();
	}
	announce("byebye");
	for (unsigned int i = 0; i < PORTS; i++)
		openings[i].until = 0;
	publish();
	return 0;
}
