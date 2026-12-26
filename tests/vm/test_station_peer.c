// SPDX-License-Identifier: GPL-2.0-only
/*
 * One Wi-Fi station of the virtual board. It shares the kernel with the router,
 * so it reads and writes whole frames and has no address in that kernel.
 *
 * station INTERFACE dhcp                     offer=ADDRESS router=ADDRESS dns=N, or none
 * station INTERFACE arp OWN TARGET           the MAC address that answers, or none
 * station INTERFACE echo OWN TARGET MAC      a datagram to port 7, "ok" or "none"
 * station INTERFACE try OWN TARGET MAC PORT  a ping and a SYN, "none" or what came back
 * station INTERFACE pose OWN TARGET          tells TARGET, falsely, that OWN is this station
 * station INTERFACE storm OWN TARGET MAC N   N new connections at once
 * station INTERFACE spread OWN TARGET MAC PORT N  a SYN to this port at N addresses from TARGET on
 * station INTERFACE look OWN TARGET N        asks for the MAC addresses of N neighbors from TARGET on
 * station INTERFACE hear MILLISECONDS        frames for this station and for everyone
 * station INTERFACE upnp OWN ROUTER MAC PORT  asks for this port, "open" or what came back
 *
 * With the interface of the provider it plays both ends, and says "open" or "closed".
 * It joins the PPPoE session that is there:
 * station INTERFACE call FAR OWN SOURCE PUBLIC MAC PORT   a SYN from outside. MAC is the router's there
 * station INTERFACE scan FAR OWN SOURCE PUBLIC MAC PORT   the same after a look at thirty ports above it
 * station INTERFACE crowd FAR OWN SOURCE PUBLIC MAC PORT  2000 SYNs from invented addresses
 * station INTERFACE tftp|ftp|pptp FAR OWN SERVER MAC PORT  the protocol of that name, from a port that was not in use
 */
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_ether.h>
#include <linux/if_packet.h>
#include <net/if.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef uint8_t u8;

static int fd;
static u8 mac[6], everyone[6] = { 255, 255, 255, 255, 255, 255 };
static uint32_t own;
static unsigned int session;	/* Of PPPoE, only at the provider's end */

static void put16(u8 *p, unsigned int v) { p[0] = v >> 8; p[1] = v; }
static void put32(u8 *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xffff); }
static unsigned int get16(const u8 *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const u8 *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

static uint64_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000ULL + t.tv_nsec / 1000000;
}

static uint32_t address(const char *text)
{
	struct in_addr a;

	if (inet_pton(AF_INET, text, &a) != 1)
		exit(2);
	return ntohl(a.s_addr);
}

static uint32_t sum(const u8 *p, unsigned int n, uint32_t s)
{
	for (; n > 1; n -= 2, p += 2)
		s += get16(p);
	return n ? s + (p[0] << 8) : s;
}

static unsigned int fold(uint32_t s)
{
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return ~s & 0xffff;
}

static void ether(const u8 *to, unsigned int type, const u8 *body, unsigned int n)
{
	u8 f[600] = { 0 };

	memcpy(f, to, 6);
	memcpy(f + 6, mac, 6);
	put16(f + 12, type);
	if (session) {
		put16(f + 12, 0x8864);
		put16(f + 14, 0x1100);
		put16(f + 16, session);
		put16(f + 18, n + 2);
		put16(f + 20, 0x0021);
	}
	memcpy(f + (session ? 22 : 14), body, n);
	if (write(fd, f, n + (session ? 22 : 14)) < 0) {
		printf("cannot send: %s\n", strerror(errno));
		exit(1);
	}
}

/* An IPv4 packet around the "n" bytes at p + 20. */
static void ipv4(const u8 *to, u8 *p, unsigned int proto, uint32_t src, uint32_t dst, unsigned int n)
{
	memset(p, 0, 20);
	p[0] = 0x45;
	put16(p + 2, n + 20);
	p[8] = 64;
	p[9] = proto;
	put32(p + 12, src);
	put32(p + 16, dst);
	put16(p + 10, fold(sum(p, 20, 0)));
	if (proto != 1)
		put16(p + 20 + (proto == 6 ? 16 : 6), fold(sum(p + 20, n, sum(p + 12, 8, proto + n))));
	ether(to, 0x0800, p, n + 20);
}

static void tcp(const u8 *to, uint32_t src, uint32_t dst, unsigned int from, unsigned int port, unsigned int flags, uint32_t seq,
		uint32_t ack, const void *data, unsigned int n)
{
	u8 p[600] = { 0 };

	put16(p + 20, from);
	put16(p + 22, port);
	put32(p + 24, seq);
	put32(p + 28, ack);
	p[32] = 5 << 4;
	p[33] = flags;
	put16(p + 34, 8192);
	memcpy(p + 40, data, n);
	ipv4(to, p, 6, src, dst, n + 20);
}

static void udp(const u8 *to, uint32_t src, uint32_t dst, unsigned int from, unsigned int port, const u8 *data, unsigned int n)
{
	u8 p[600] = { 0 };

	put16(p + 20, from);
	put16(p + 22, port);
	put16(p + 24, n + 8);
	memcpy(p + 28, data, n);
	ipv4(to, p, 17, src, dst, n + 8);
}

static void arp(unsigned int code, const u8 *to, const u8 *whose, uint32_t target)
{
	u8 p[28] = { 0, 1, 8, 0, 6, 4, 0, code };

	memcpy(p + 8, mac, 6);
	put32(p + 14, own);
	memcpy(p + 18, whose, 6);
	put32(p + 24, target);
	ether(to, 0x0806, p, 28);
}

/* The next frame from someone else. Questions for the own address are answered. */
static int next(u8 *f, unsigned int size, uint64_t end)
{
	for (;;) {
		struct pollfd wait = { fd, POLLIN, 0 };
		struct sockaddr_ll from;
		socklen_t length = sizeof(from);
		uint64_t at = now();
		ssize_t n;

		if (at >= end)
			return 0;
		n = poll(&wait, 1, end - at);
		if (n < 0 && errno == EINTR)
			continue;
		if (!n)
			return 0;
		if (n < 0 || !(wait.revents & POLLIN)) {
			fprintf(stderr, "station poll failed (events %d)\n", wait.revents);
			exit(1);
		}
		memset(f, 0, size);
		n = recvfrom(fd, f, size, 0, (void *)&from, &length);
		if (n < 14 || from.sll_pkttype == PACKET_OUTGOING || !memcmp(f + 6, mac, 6))
			continue;
		/* The packet inside, as if there were no session around it. */
		if (session && get16(f + 12) == 0x8864 && get16(f + 16) == session && get16(f + 20) == 0x0021 && n > 22) {
			memmove(f + 14, f + 22, n -= 22);
			put16(f + 12, 0x0800);
			return n + 14;
		}
		if (own && get16(f + 12) == 0x0806 && get16(f + 20) == 1 && get32(f + 38) == own)
			arp(2, f + 6, f + 22, get32(f + 28));
		return n;
	}
}

/* The two ends of the router. The functions above work on the chosen one. */
static struct { int fd; u8 mac[6]; uint32_t own; unsigned int session; } ends[2];
static int here;
static u8 f[1600];

static void at(int end)
{
	ends[here].own = own;
	here = end;
	fd = ends[end].fd;
	memcpy(mac, ends[end].mac, 6);
	own = ends[end].own;
	session = ends[end].session;
}

/* Open one end. The provider's side answers no questions for addresses. */
static int join(int end, const char *name)
{
	struct sockaddr_ll to = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL), .sll_ifindex = if_nametoindex(name) };
	struct ifreq req = { 0 };

	strncpy(req.ifr_name, name, IFNAMSIZ - 1);
	ends[end].fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	if (ends[end].fd < 0 || ioctl(ends[end].fd, SIOCGIFHWADDR, &req) || bind(ends[end].fd, (void *)&to, sizeof(to)))
		return -1;
	memcpy(ends[end].mac, req.ifr_hwaddr.sa_data, 6);
	return 0;
}

/* Wait at one end for a packet of this protocol, to this port if it is not 0. TCP also needs these flags. */
static int comes(int end, unsigned int proto, unsigned int port, unsigned int flags, unsigned int ms)
{
	at(end);
	for (uint64_t limit = now() + ms; next(f, sizeof(f), limit);)
		if (get16(f + 12) == 0x0800 && f[23] == proto && (!port || get16(f + 36) == port) &&
		    (proto != 6 || (f[47] & 0x3f) == flags) && (end || get32(f + 30) == own))
			return 1;
	return 0;
}

#define SRC get32(f + 26)
#define PORT_FROM get16(f + 34)
#define SEQ get32(f + 38)

/* A connection from the station, up to the handshake at both ends. */
struct talk { u8 router[6], wan[6]; uint32_t server, public; unsigned int from, seen, port; uint32_t a, b; };

static int dial(struct talk *t)
{
	at(0);
	t->a = 1000, t->b = 9000;
	for (int i = 0; ; i++) {
		tcp(t->router, own, t->server, t->from, t->port, 2, t->a, 0, "", 0);
		if (comes(1, 6, t->port, 2, 700))
			break;
		if (i == 3)
			return -1;
		at(0);
	}
	memcpy(t->wan, f + 6, 6);
	t->public = SRC;
	t->seen = PORT_FROM;
	tcp(t->wan, t->server, t->public, t->port, t->seen, 0x12, t->b, SEQ + 1, "", 0);
	if (!comes(0, 6, t->from, 0x12, 2000))
		return -1;
	t->a++, t->b++;
	tcp(t->router, own, t->server, t->from, t->port, 0x10, t->a, t->b, "", 0);
	return comes(1, 6, t->port, 0x10, 2000) ? 0 : -1;
}

/* Bytes from one end to the other. They are in "f" from 54 on afterwards. */
static int tell(struct talk *t, int from, const void *data, unsigned int n)
{
	at(from);
	if (from)
		tcp(t->wan, t->server, t->public, t->port, t->seen, 0x18, t->b, t->a, data, n);
	else
		tcp(t->router, own, t->server, t->from, t->port, 0x18, t->a, t->b, data, n);
	*(from ? &t->b : &t->a) += n;
	return comes(!from, 6, from ? t->from : t->port, 0x18, 2000) ? 0 : -1;
}

static void verdict(int open) { puts(open ? "open" : "closed"); }

static int ftp(struct talk *t, unsigned int port)
{
	unsigned int a, b, c, d, high, low;
	char text[64];

	t->port = 21, t->from = 20000 + port % 1000;
	if (dial(t))
		return puts("no connection"), 1;
	at(0);
	snprintf(text, sizeof(text), "PORT %u,%u,%u,%u,%u,%u\r\n", own >> 24, own >> 16 & 255, own >> 8 & 255, own & 255, port >> 8, port & 255);
	/* The kernel only reads what follows a whole line. */
	if (tell(t, 0, "USER x\r\n", 8) || tell(t, 0, text, strlen(text)))
		return puts("no order"), 1;
	if (sscanf((char *)f + 54, "PORT %u,%u,%u,%u,%u,%u", &a, &b, &c, &d, &high, &low) != 6)
		return puts("damaged order"), 1;
	tcp(t->wan, t->server ^ 1, t->public, 20, high << 8 | low, 2, 5, 0, "", 0);
	if (comes(0, 6, port, 2, 700))
		return puts("open for a stranger"), 1;
	at(1);
	tcp(t->wan, t->server, t->public, 20, high << 8 | low, 2, 5, 0, "", 0);
	if (!comes(0, 6, port, 2, 1500))
		return verdict(0), 0;
	/* And the way back. */
	tcp(t->router, own, t->server, port, 20, 0x12, 77, 6, "", 0);
	verdict(comes(1, 6, 20, 0x12, 1500) && SRC == t->public);
	return 0;
}

static int tftp(struct talk *t, unsigned int from)
{
	udp(t->router, own, t->server, from, 69, (const u8 *)"\0\1file\0octet", 13);
	if (!comes(1, 17, 69, 0, 2000))
		return puts("no question"), 1;
	memcpy(t->wan, f + 6, 6);
	t->public = SRC;
	t->seen = PORT_FROM;
	udp(t->wan, t->server ^ 1, t->public, 3333, t->seen, (const u8 *)"\0\3\0\1x", 5);
	if (comes(0, 17, from, 0, 700))
		return puts("open for a stranger"), 1;
	at(1);
	udp(t->wan, t->server, t->public, 3333, t->seen, (const u8 *)"\0\3\0\1x", 5);
	if (!comes(0, 17, from, 0, 1500))
		return verdict(0), 0;
	udp(t->router, own, t->server, from, 3333, (const u8 *)"\0\4\0\1", 4);
	verdict(comes(1, 17, 3333, 0, 1500) && SRC == t->public && PORT_FROM == t->seen);
	return 0;
}

static void gre(const u8 *to, uint32_t src, uint32_t dst, unsigned int call)
{
	u8 p[64] = { 0 };

	memcpy(p + 20, "\x30\x01\x88\x0b\0\4", 6);
	put16(p + 26, call);
	/* ipv4() writes a checksum here that this protocol does not have. */
	put16(p + 2, 36);
	p[0] = 0x45;
	p[8] = 64;
	p[9] = 47;
	put32(p + 12, src);
	put32(p + 16, dst);
	put16(p + 10, fold(sum(p, 20, 0)));
	ether(to, 0x0800, p, 36);
}

/* Two devices with the same number for their call at the same server. */
static int pptp(struct talk *t, unsigned int from)
{
	struct talk both[2] = { *t, *t };
	unsigned int numbers[2] = { 0 };
	uint32_t first = own;

	for (unsigned int i = 0; i < 2; i++) {
		u8 m[168] = { 0 };

		t = &both[i];
		at(0);
		own = first + i;
		t->port = 1723, t->from = from;
		if (dial(t))
			return puts("no connection"), 1;
		put16(m + 2, 1);
		put32(m + 4, 0x1a2b3c4d);
		put16(m, 156), put16(m + 8, 1), put16(m + 12, 0x100);
		if (tell(t, 0, m, 156))
			return puts("no session"), 1;
		put16(m + 8, 2), m[14] = 1;
		if (tell(t, 1, m, 156))
			return puts("no session"), 1;
		memset(m + 12, 0, sizeof(m) - 12);
		put16(m, 168), put16(m + 8, 7), put16(m + 12, from);
		if (tell(t, 0, m, 168))
			return puts("no call"), 1;
		numbers[i] = get16(f + 54 + 12);
		put16(m, 32), put16(m + 8, 8), put16(m + 12, from + 0x1000 + i), put16(m + 14, numbers[i]), m[16] = 1;
		if (tell(t, 1, m, 32))
			return puts("no call"), 1;
		if (get16(f + 54 + 14) != from)
			return puts("wrong call"), 1;
	}
	for (unsigned int i = 0; i < 2; i++) {
		t = &both[i];
		at(0);
		own = first + i;
		gre(t->router, own, t->server, from + 0x1000 + i);
		if (!comes(1, 47, 0, 0, 1500) || get16(f + 40) != from + 0x1000 + i || SRC != t->public)
			return verdict(0), 0;
	}
	for (int i = 1; i >= 0; i--) {
		t = &both[i];
		at(1);
		gre(t->wan, t->server, t->public, numbers[i]);
		at(0);
		own = first + i;
		if (!comes(0, 47, 0, 0, 1500) || get16(f + 40) != from)
			return verdict(0), 0;
	}
	puts("open");
	return 0;
}

/* From outside to a port of the router's address. */
static int outside(const char *order, uint32_t src, uint32_t public, const u8 *to, unsigned int port)
{
	unsigned int random = 12345;

	at(1);
	for (int i = 1; i <= 30 && !strcmp(order, "scan"); i++) {
		tcp(to, src, public, 4000, port + i, 2, 5, 0, "", 0);
		usleep(2000);
	}
	if (!strcmp(order, "crowd")) {
		for (int i = 0; i < 2000; i++) {
			random = random * 1103515245 + 12345;
			tcp(to, 0xc6120000 | (random >> 8 & 0x1ffff), public, 1024 + i, port, 2, 5, 0, "", 0);
			if (i % 16 == 0)
				usleep(1000);
		}
		return 0;
	}
	for (int i = 0; i < 3; i++) {
		at(1);
		tcp(to, src, public, 4001 + i, port, 2, 5, 0, "", 0);
		if (comes(0, 6, port, 2, 800) && SRC == src)
			return puts("open"), 0;
	}
	return verdict(0), 0;
}

/* Find the router as a console does, and ask for a port. */
static int upnp(struct talk *t, unsigned int port)
{
	static const char find[] = "M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: \"ssdp:discover\"\r\nMX: 1\r\n"
		"ST: urn:schemas-upnp-org:service:WANIPConnection:1\r\n\r\n";
	char part[2][540];
	int n;

	for (int i = 0; ; i++) {
		udp((const u8 *)"\x01\0\x5e\x7f\xff\xfa", own, address("239.255.255.250"), 5005, 1900, (const u8 *)find, sizeof(find) - 1);
		if (comes(0, 17, 5005, 0, 700))
			break;
		if (i == 3)
			return puts("silent"), 0;
	}
	if (!strstr((char *)f + 42, "/root.xml\r\n") || SRC != t->server)
		return puts("strange answer"), 0;
	n = snprintf(part[1], sizeof(part[1]), "<NewRemoteHost></NewRemoteHost><NewExternalPort>%u</NewExternalPort><NewProtocol>TCP</NewProtocol>"
		     "<NewInternalPort>%u</NewInternalPort><NewInternalClient>192.168.58.%u</NewInternalClient><NewEnabled>1</NewEnabled>"
		     "<NewLeaseDuration>0</NewLeaseDuration>", port, port, own & 255);
	snprintf(part[0], sizeof(part[0]), "POST /ip HTTP/1.1\r\nHost: 192.168.58.1:49152\r\nContent-Length: %d\r\n"
		 "SOAPAction: \"urn:schemas-upnp-org:service:WANIPConnection:1#AddPortMapping\"\r\n\r\n", n);
	tcp(t->router, own, t->server, 5006, 49152, 2, 1000, 0, "", 0);
	if (!comes(0, 6, 5006, 0x12, 2000))
		return puts("no connection"), 0;
	t->a = 1001, t->b = SEQ + 1;
	tcp(t->router, own, t->server, 5006, 49152, 0x10, t->a, t->b, "", 0);
	for (int i = 0; i < 2; i++) {
		tcp(t->router, own, t->server, 5006, 49152, 0x18, t->a, t->b, part[i], strlen(part[i]));
		t->a += strlen(part[i]);
	}
	for (uint64_t limit = now() + 3000; next(f, sizeof(f), limit);) {
		char *code;

		if (get16(f + 12) != 0x0800 || f[23] != 6 || get16(f + 36) != 5006 || get16(f + 16) < 60)
			continue;
		code = strstr((char *)f + 54, "<errorCode>");
		if (!strncmp((char *)f + 54, "HTTP/1.1 200", 12))
			puts("open");
		else
			printf("error %.3s\n", code ? code + 11 : "?");
		tcp(t->router, own, t->server, 5006, 49152, 4, t->a, 0, "", 0);
		return 0;
	}
	return puts("no answer"), 0;
}

static int numbers(const char *text, u8 *to)
{
	return sscanf(text, "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", to, to + 1, to + 2, to + 3, to + 4, to + 5) == 6;
}

static int both_ends(int argc, char **argv)
{
	const char *order = argv[2];
	struct talk t = { .from = 5003 };
	FILE *sessions = fopen("/proc/net/pppoe", "r");
	char line[80];
	u8 to[6];

	if (join(0, argv[1]) || join(1, argv[3]))
		return 1;
	/* The number and the server's address, under a title. */
	while (sessions && fgets(line, sizeof(line), sessions))
		if (sscanf(line, "%8X %17s", &ends[1].session, (char *)f) == 2 && !numbers((char *)f, ends[1].mac))
			ends[1].session = 0;
	if (!ends[1].session)
		return puts("no session"), 1;
	ends[0].own = own = address(argv[4]);
	memcpy(mac, ends[0].mac, 6);
	fd = ends[0].fd;
	if (argc == 9 && numbers(argv[7], to))
		return outside(order, address(argv[5]), address(argv[6]), to, atoi(argv[8]));
	t.server = address(argv[5]);
	if (argc != 8 || !numbers(argv[6], t.router))
		return 2;
	return !strcmp(order, "pptp") ? pptp(&t, atoi(argv[7])) : (*order == 'f' ? ftp : tftp)(&t, atoi(argv[7]));
}

static void dhcp(void)
{
	u8 q[300] = { 1, 1, 6, 0, 0x5a, 1, 2, 3 };

	q[10] = 0x80;		/* Answer to everyone */
	memcpy(q + 28, mac, 6);
	memcpy(q + 236, "\x63\x82\x53\x63\x35\x01\x01\x37\x02\x03\x06\xff", 12);
	for (int i = 0; i < 4; i++) {
		uint64_t end = now() + 2000;

		udp(everyone, 0, 0xffffffff, 68, 67, q, sizeof(q));
		while (next(f, sizeof(f), end)) {
			unsigned int router = 0, names = 0;

			if (get16(f + 12) != 0x0800 || f[23] != 17 || get16(f + 36) != 68 || memcmp(f + 46, q + 4, 4))
				continue;
			for (unsigned int o = 282; o < 560 && f[o] != 255; o += f[o] ? f[o + 1] + 2 : 1) {
				if (f[o] == 3)
					router = get32(f + o + 2);
				if (f[o] == 6)
					names = f[o + 1] / 4;
			}
			printf("offer=%u.%u.%u.%u router=%u.%u.%u.%u dns=%u\n", f[58], f[59], f[60], f[61],
			       router >> 24, router >> 16 & 255, router >> 8 & 255, router & 255, names);
			return;
		}
	}
	puts("none");
}

int main(int argc, char **argv)
{
	struct sockaddr_ll link = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL) };
	struct ifreq req = { 0 };
	const char *order = argc > 2 ? argv[2] : "";
	uint32_t target;
	u8 to[6];

	if (argc < 3)
		return 2;
	if (argc > 6 && strstr("call scan crowd tftp ftp pptp", order) && strncmp(argv[3], "192.", 4))
		return both_ends(argc, argv);
	fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	strncpy(req.ifr_name, argv[1], IFNAMSIZ - 1);
	if (fd < 0 || ioctl(fd, SIOCGIFHWADDR, &req))
		return 1;
	memcpy(mac, req.ifr_hwaddr.sa_data, 6);
	link.sll_ifindex = if_nametoindex(argv[1]);
	if (bind(fd, (void *)&link, sizeof(link)))
		return 1;
	if (!strcmp(order, "dhcp")) {
		dhcp();
		return 0;
	}
	if (!strcmp(order, "hear") && argc == 4) {
		unsigned int mine = 0, all = 0;

		for (uint64_t end = now() + atoi(argv[3]); next(f, sizeof(f), end);)
			if (!memcmp(f, mac, 6))
				mine++;
			else
				all++;
		printf("own=%u all=%u\n", mine, all);
		return 0;
	}
	if (argc < 5)
		return 2;
	own = address(argv[3]);
	target = address(argv[4]);
	if (!strcmp(order, "arp")) {
		for (int i = 0; i < 3; i++) {
			uint64_t end = now() + 700;

			arp(1, everyone, (const u8 *)"\0\0\0\0\0", target);
			while (next(f, sizeof(f), end))
				if (get16(f + 12) == 0x0806 && get16(f + 20) == 2 && get32(f + 28) == target) {
					printf("%02x:%02x:%02x:%02x:%02x:%02x\n", f[22], f[23], f[24], f[25], f[26], f[27]);
					return 0;
				}
		}
		puts("none");
		return 0;
	}
	if (!strcmp(order, "pose")) {
		for (int i = 0; i < 5; i++)
			arp(2, everyone, everyone, target);
		return 0;
	}
	if (!strcmp(order, "look")) {
		for (int i = 0; i < (argc > 5 ? atoi(argv[5]) : 1); i++)
			arp(1, everyone, (const u8 *)"\0\0\0\0\0", target + i);
		return 0;
	}
	if (argc < 6 || !numbers(argv[5], to))
		return 2;
	if (!strcmp(order, "upnp") && argc == 7) {
		struct talk t = { .server = target };

		memcpy(t.router, to, 6);
		ends[0].fd = fd, ends[0].own = own;
		memcpy(ends[0].mac, mac, 6);
		return upnp(&t, atoi(argv[6]));
	}
	if (!strcmp(order, "storm")) {
		for (int i = argc > 6 ? atoi(argv[6]) : 1; i > 0; i--) {
			udp(to, own, target, 10000 + i % 50000, 9, (const u8 *)"storm", 5);
			if (i % 16 == 0)
				usleep(1000);
		}
		return 0;
	}
	if (!strcmp(order, "spread") && argc == 8) {
		for (int i = 0; i < atoi(argv[7]); i++) {
			u8 p[64] = { 0 };

			put16(p + 20, 40000 + i);
			put16(p + 22, atoi(argv[6]));
			p[32] = 5 << 4;
			p[33] = 2;
			put16(p + 34, 8192);
			ipv4(to, p, 6, own, target + i, 20);
			if (i % 16 == 0)
				usleep(1000);
		}
		return 0;
	}
	for (int i = 0; i < 3; i++) {
		uint64_t end = now() + 1000;
		u8 p[64] = { 0 };

		if (!strcmp(order, "echo")) {
			udp(to, own, target, 5001, 7, (const u8 *)"0123456789abcdef", 16);
		} else {
			p[20] = 8;
			put16(p + 22, fold(sum(p + 20, 8, 0)));
			ipv4(to, p, 1, own, target, 8);
			memset(p, 0, sizeof(p));
			put16(p + 20, 40000 + i);
			put16(p + 22, argc > 6 ? atoi(argv[6]) : 443);
			p[32] = 5 << 4;
			p[33] = 2;
			put16(p + 34, 8192);
			ipv4(to, p, 6, own, target, 20);
		}
		while (next(f, sizeof(f), end)) {
			if (get16(f + 12) != 0x0800 || get32(f + 30) != own)
				continue;
			if (strcmp(order, "echo"))
				printf("protocol %u from %u.%u.%u.%u\n", f[23], f[26], f[27], f[28], f[29]);
			else if (f[23] == 17 && get16(f + 34) == 7 && get32(f + 26) == target)
				puts("ok");
			else
				continue;
			return 0;
		}
	}
	puts("none");
	return 0;
}
