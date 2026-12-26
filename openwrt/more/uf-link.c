// SPDX-License-Identifier: GPL-2.0-only
/* What the kernel only takes over netlink, and no small program of this image
 * can say: WireGuard tunnels, the smart queue (CAKE), and the packet that wakes
 * a computer.
 *
 * uf-link add NAME KIND        a new link, "wireguard" or "ifb"
 * uf-link key                  a new private key and its public one
 * uf-link set NAME             reads the tunnel's settings, see configure()
 * uf-link show NAME            one line per peer: key, last contact, bytes in and out
 * uf-link shape NAME KBIT WAY  the smart queue at this speed, "up" or "down"
 * uf-link plain NAME           the usual queue again
 * uf-link wake NAME MAC        the packet for Wake-on-LAN, on this network
 *
 * Keys never are arguments. They come and go through pipes.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/genetlink.h>
#include <linux/if_link.h>
#include <linux/netlink.h>
#include <linux/pkt_sched.h>
#include <linux/rtnetlink.h>
#include <linux/time_types.h>
#include <linux/wireguard.h>
#include <net/if.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define KEY 32
#define ROOM 32768

static union {
	struct nlmsghdr head;
	char room[ROOM];
} out, in;

static int fail(const char *what)
{
	fprintf(stderr, "uf-link: %s\n", what);
	return 1;
}

static void *start(int type, int flags, unsigned int head)
{
	memset(&out, 0, sizeof(out.head) + NLMSG_ALIGN(head));
	out.head.nlmsg_len = NLMSG_LENGTH(NLMSG_ALIGN(head));
	out.head.nlmsg_type = type;
	out.head.nlmsg_flags = NLM_F_REQUEST | flags;
	return NLMSG_DATA(&out.head);
}

static struct nlattr *put(int type, const void *data, unsigned int size)
{
	struct nlattr *a = (void *)(out.room + NLMSG_ALIGN(out.head.nlmsg_len));
	unsigned int all = NLA_HDRLEN + NLA_ALIGN(size);

	if (NLMSG_ALIGN(out.head.nlmsg_len) + all > ROOM)
		exit(fail("Too much for one message."));
	memset(a, 0, all);
	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + size;
	if (size)
		memcpy((char *)a + NLA_HDRLEN, data, size);
	out.head.nlmsg_len = NLMSG_ALIGN(out.head.nlmsg_len) + all;
	return a;
}

static struct nlattr *nest(int type)
{
	return put(type | NLA_F_NESTED, NULL, 0);
}

static void end(struct nlattr *a)
{
	a->nla_len = out.room + out.head.nlmsg_len - (char *)a;
}

static void put8(int type, uint8_t v) { put(type, &v, sizeof(v)); }
static void put16(int type, uint16_t v) { put(type, &v, sizeof(v)); }
static void put32(int type, uint32_t v) { put(type, &v, sizeof(v)); }
static void put64(int type, uint64_t v) { put(type, &v, sizeof(v)); }

/* Send the message and pass each answer on. Returns 0 or a negative error. */
static int ask(int family, void (*answer)(struct nlmsghdr *, void *), void *ctx)
{
	struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	struct timeval patience = { .tv_sec = 5 };
	static uint32_t number;
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, family), err = 0;

	if (fd < 0)
		return -errno;
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof(patience));
	out.head.nlmsg_seq = ++number;
	out.head.nlmsg_flags |= NLM_F_ACK;
	if (sendto(fd, &out, out.head.nlmsg_len, 0, (void *)&kernel, sizeof(kernel)) < 0)
		err = -errno;
	for (int more = 1; !err && more;) {
		ssize_t got = recv(fd, &in, sizeof(in), 0);
		int left = got;

		if (got <= 0) {
			err = got ? -errno : -EIO;
			break;
		}
		for (struct nlmsghdr *h = &in.head; NLMSG_OK(h, left); h = NLMSG_NEXT(h, left)) {
			if (h->nlmsg_seq != number)
				continue;
			if (h->nlmsg_type == NLMSG_ERROR) {
				err = ((struct nlmsgerr *)NLMSG_DATA(h))->error;
				more = 0;
			} else if (h->nlmsg_type == NLMSG_DONE) {
				more = 0;
			} else if (answer) {
				answer(h, ctx);
			}
		}
	}
	close(fd);
	return err;
}

/* The attributes in a piece of an answer, by their type. */
static void sort(void *data, int size, struct nlattr **by, int most)
{
	struct nlattr *a = data;

	memset(by, 0, (most + 1) * sizeof(*by));
	while (size >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= size) {
		int type = a->nla_type & NLA_TYPE_MASK, step = NLA_ALIGN(a->nla_len);

		if (type <= most)
			by[type] = a;
		size -= step;
		a = (void *)((char *)a + step);
	}
}

static void *body(struct nlattr *a) { return (char *)a + NLA_HDRLEN; }
static int room(struct nlattr *a) { return a->nla_len - NLA_HDRLEN; }

static int add(const char *name, const char *kind)
{
	struct nlattr *info;

	start(RTM_NEWLINK, NLM_F_CREATE | NLM_F_EXCL, sizeof(struct ifinfomsg));
	put(IFLA_IFNAME, name, strlen(name) + 1);
	info = nest(IFLA_LINKINFO);
	put(IFLA_INFO_KIND, kind, strlen(kind) + 1);
	end(info);
	return ask(NETLINK_ROUTE, NULL, NULL);
}

static int drop(const char *name)
{
	struct ifinfomsg *link = start(RTM_DELLINK, 0, sizeof(*link));

	link->ifi_index = if_nametoindex(name);
	return link->ifi_index ? ask(NETLINK_ROUTE, NULL, NULL) : -ENODEV;
}

static void family_id(struct nlmsghdr *h, void *ctx)
{
	struct nlattr *by[CTRL_ATTR_MAX + 1];

	sort((char *)NLMSG_DATA(h) + GENL_HDRLEN, h->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN), by, CTRL_ATTR_MAX);
	if (by[CTRL_ATTR_FAMILY_ID])
		memcpy(ctx, body(by[CTRL_ATTR_FAMILY_ID]), 2);
}

/* Begin a message to WireGuard about this link. */
static int wireguard(int command, int flags, const char *name)
{
	static uint16_t id;
	struct genlmsghdr *g;

	if (!id) {
		g = start(GENL_ID_CTRL, 0, GENL_HDRLEN);
		g->cmd = CTRL_CMD_GETFAMILY;
		g->version = 1;
		put(CTRL_ATTR_FAMILY_NAME, WG_GENL_NAME, sizeof(WG_GENL_NAME));
		if (ask(NETLINK_GENERIC, family_id, &id) || !id)
			return -ENOENT;
	}
	g = start(id, flags, GENL_HDRLEN);
	g->cmd = command;
	g->version = WG_GENL_VERSION;
	put(WGDEVICE_A_IFNAME, name, strlen(name) + 1);
	return 0;
}

static const char letters[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static void print_key(const unsigned char *k)
{
	char text[45];

	for (int i = 0; i < 11; i++) {
		uint32_t v = k[3 * i] << 16 | k[3 * i + 1] << 8 | (i < 10 ? k[3 * i + 2] : 0);

		for (int j = 0; j < 4; j++)
			text[4 * i + j] = letters[v >> (18 - 6 * j) & 63];
	}
	text[43] = '=';
	text[44] = 0;
	fputs(text, stdout);
}

static int read_key(const char *text, unsigned char *k)
{
	uint32_t v = 0;

	if (strlen(text) != 44 || text[43] != '=')
		return -1;
	for (int i = 0; i < 43; i++) {
		const char *at = strchr(letters, text[i]);

		if (!at)
			return -1;
		v = v << 6 | (at - letters);
		if (i % 4 == 3) {
			k[i / 4 * 3] = v >> 16, k[i / 4 * 3 + 1] = v >> 8, k[i / 4 * 3 + 2] = v;
			v = 0;
		}
	}
	k[30] = v >> 10, k[31] = v >> 2;
	return v & 3 ? -1 : 0;
}

struct seen {
	unsigned char public[KEY];
	int known, print;
};

static void device(struct nlmsghdr *h, void *ctx)
{
	struct nlattr *by[WGDEVICE_A_MAX + 1], *peer[WGPEER_A_MAX + 1];
	struct seen *s = ctx;

	sort((char *)NLMSG_DATA(h) + GENL_HDRLEN, h->nlmsg_len - NLMSG_LENGTH(GENL_HDRLEN), by, WGDEVICE_A_MAX);
	if (by[WGDEVICE_A_PUBLIC_KEY] && room(by[WGDEVICE_A_PUBLIC_KEY]) == KEY) {
		memcpy(s->public, body(by[WGDEVICE_A_PUBLIC_KEY]), KEY);
		s->known = 1;
	}
	if (!s->print || !by[WGDEVICE_A_PEERS])
		return;
	struct nlattr *a = body(by[WGDEVICE_A_PEERS]);

	for (int left = room(by[WGDEVICE_A_PEERS]); left >= NLA_HDRLEN && a->nla_len >= NLA_HDRLEN && a->nla_len <= left;) {
		struct __kernel_timespec last = { 0 };
		uint64_t rx = 0, tx = 0;

		sort(body(a), room(a), peer, WGPEER_A_MAX);
		if (peer[WGPEER_A_PUBLIC_KEY] && room(peer[WGPEER_A_PUBLIC_KEY]) == KEY) {
			if (peer[WGPEER_A_LAST_HANDSHAKE_TIME])
				memcpy(&last, body(peer[WGPEER_A_LAST_HANDSHAKE_TIME]), sizeof(last));
			if (peer[WGPEER_A_RX_BYTES])
				memcpy(&rx, body(peer[WGPEER_A_RX_BYTES]), 8);
			if (peer[WGPEER_A_TX_BYTES])
				memcpy(&tx, body(peer[WGPEER_A_TX_BYTES]), 8);
			print_key(body(peer[WGPEER_A_PUBLIC_KEY]));
			/* The clock of the board may jump, so say how long ago. */
			printf(" %lld %llu %llu\n", last.tv_sec ? (long long)(time(NULL) - last.tv_sec) : -1LL,
			       (unsigned long long)rx, (unsigned long long)tx);
		}
		left -= NLA_ALIGN(a->nla_len);
		a = (void *)((char *)a + NLA_ALIGN(a->nla_len));
	}
}

static int show(const char *name, struct seen *s)
{
	int err = wireguard(WG_CMD_GET_DEVICE, NLM_F_DUMP, name);

	return err ? err : ask(NETLINK_GENERIC, device, s);
}

/* The kernel works out the public key, on a link that nobody else sees. With
 * "text", for that private key and without showing it again. */
static int new_key(const char *text)
{
	unsigned char k[KEY];
	struct seen s = { 0 };
	char name[IFNAMSIZ];
	int fd, err;

	if (text) {
		if (read_key(text, k))
			return fail("Unreadable key.");
	} else {
		fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
		if (fd < 0 || read(fd, k, KEY) != KEY)
			return fail("No random numbers.");
		close(fd);
	}
	k[0] &= 248, k[31] = (k[31] & 127) | 64;
	snprintf(name, sizeof(name), "wk%d", (int)getpid());
	err = add(name, "wireguard");
	if (!err) {
		err = wireguard(WG_CMD_SET_DEVICE, 0, name);
		if (!err) {
			put(WGDEVICE_A_PRIVATE_KEY, k, KEY);
			err = ask(NETLINK_GENERIC, NULL, NULL);
		}
		if (!err)
			err = show(name, &s);
		drop(name);
	}
	if (err || !s.known)
		return fail("The kernel made no key.");
	if (!text) {
		print_key(k);
		putchar(' ');
	}
	print_key(s.public);
	putchar('\n');
	return fflush(stdout) ? 1 : 0;
}

static int number(const char *text, unsigned long max, unsigned long *v)
{
	char *stop;

	if (*text < '0' || *text > '9')
		return -1;
	errno = 0;
	*v = strtoul(text, &stop, 10);
	return *stop || errno || *v > max ? -1 : 0;
}

/* The whole tunnel in one message, so that it never works halfway. Lines of
 * "word value": key, port, mark, then for each peer: peer, secret, endpoint
 * (address and port), keepalive, allow (address and length). What an earlier
 * setting had and this one does not is gone.
 */
static int configure(const char *name)
{
	char line[128], word[16], a[64], b[16];
	unsigned char k[KEY];
	unsigned long v;
	struct nlattr *peers = NULL, *peer = NULL, *ips = NULL;
	int err = wireguard(WG_CMD_SET_DEVICE, 0, name), ready = 0;

	if (err)
		return fail("This kernel has no WireGuard.");
	put32(WGDEVICE_A_FLAGS, WGDEVICE_F_REPLACE_PEERS);
	while (fgets(line, sizeof(line), stdin)) {
		int n = sscanf(line, "%15s %63s %15s", word, a, b);

		if (n < 2)
			return fail("Unreadable settings.");
		if (ips && strcmp(word, "allow")) {
			end(ips);
			ips = NULL;
		}
		if (!strcmp(word, "key") && !peers && !read_key(a, k)) {
			put(WGDEVICE_A_PRIVATE_KEY, k, KEY);
			ready = 1;
		} else if (!strcmp(word, "port") && !peers && !number(a, 65535, &v)) {
			put16(WGDEVICE_A_LISTEN_PORT, v);
		} else if (!strcmp(word, "mark") && !peers && !number(a, 65535, &v)) {
			put32(WGDEVICE_A_FWMARK, v);
		} else if (!strcmp(word, "peer") && !read_key(a, k)) {
			if (peer)
				end(peer);
			if (!peers)
				peers = nest(WGDEVICE_A_PEERS);
			peer = nest(0);
			put(WGPEER_A_PUBLIC_KEY, k, KEY);
			put32(WGPEER_A_FLAGS, WGPEER_F_REPLACE_ALLOWEDIPS);
		} else if (!strcmp(word, "secret") && peer && !read_key(a, k)) {
			put(WGPEER_A_PRESHARED_KEY, k, KEY);
		} else if (!strcmp(word, "keepalive") && peer && !number(a, 65535, &v)) {
			put16(WGPEER_A_PERSISTENT_KEEPALIVE_INTERVAL, v);
		} else if (!strcmp(word, "endpoint") && peer && n == 3 && !number(b, 65535, &v) && v) {
			struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(v) };

			if (inet_pton(AF_INET, a, &to.sin_addr) != 1)
				return fail("Unreadable settings.");
			put(WGPEER_A_ENDPOINT, &to, sizeof(to));
		} else if (!strcmp(word, "allow") && peer && n == 3 && !number(b, 32, &v)) {
			struct in_addr ip;
			struct nlattr *one;

			if (inet_pton(AF_INET, a, &ip) != 1)
				return fail("Unreadable settings.");
			if (!ips)
				ips = nest(WGPEER_A_ALLOWEDIPS);
			one = nest(0);
			put16(WGALLOWEDIP_A_FAMILY, AF_INET);
			put(WGALLOWEDIP_A_IPADDR, &ip, sizeof(ip));
			put8(WGALLOWEDIP_A_CIDR_MASK, v);
			end(one);
		} else {
			return fail("Unreadable settings.");
		}
	}
	if (!ready)
		return fail("Unreadable settings.");
	if (ips)
		end(ips);
	if (peer)
		end(peer);
	if (peers)
		end(peers);
	return ask(NETLINK_GENERIC, NULL, NULL) ? fail("The kernel refused the tunnel.") : 0;
}

static int queue(const char *name, unsigned long kbit, int down)
{
	struct tcmsg *t = start(kbit ? RTM_NEWQDISC : RTM_DELQDISC, kbit ? NLM_F_CREATE | NLM_F_REPLACE : 0, sizeof(*t));
	struct nlattr *options;

	t->tcm_family = AF_UNSPEC;
	t->tcm_ifindex = if_nametoindex(name);
	t->tcm_parent = TC_H_ROOT;
	if (!t->tcm_ifindex)
		return -ENODEV;
	if (kbit) {
		t->tcm_handle = 0xca0000;
		put(TCA_KIND, "cake", 5);
		options = nest(TCA_OPTIONS);
		put64(TCA_CAKE_BASE_RATE64, kbit * 125ULL);
		put32(TCA_CAKE_DIFFSERV_MODE, CAKE_DIFFSERV_BESTEFFORT);
		/* First between the devices, then between their connections. */
		put32(TCA_CAKE_FLOW_MODE, down ? CAKE_FLOW_DUAL_DST : CAKE_FLOW_DUAL_SRC);
		put32(TCA_CAKE_NAT, 1);
		put32(TCA_CAKE_INGRESS, down);
		/* Ethernet, a VLAN and PPPoE around each packet. */
		put32(TCA_CAKE_OVERHEAD, 26);
		put32(TCA_CAKE_MPU, 64);
		end(options);
	}
	return ask(NETLINK_ROUTE, NULL, NULL);
}

static int wake(const char *name, const char *text)
{
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_port = htons(9), .sin_addr.s_addr = INADDR_BROADCAST };
	unsigned int m[6];
	unsigned char packet[102];
	int fd, on = 1;
	char rest;

	if (sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x%c", m, m + 1, m + 2, m + 3, m + 4, m + 5, &rest) != 6)
		return fail("Unreadable address.");
	memset(packet, 0xff, 6);
	for (int i = 6; i < 102; i++)
		packet[i] = m[i % 6];
	fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0 || setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &on, sizeof(on)) ||
	    setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, name, strlen(name)))
		return fail("The network did not take it.");
	/* Three times, because nobody confirms it. */
	for (int i = 0; i < 3; i++)
		if (sendto(fd, packet, sizeof(packet), 0, (void *)&to, sizeof(to)) != sizeof(packet))
			return fail("The network did not take it.");
	return 0;
}

int main(int argc, char **argv)
{
	const char *action = argc > 1 ? argv[1] : "", *name = argc > 2 ? argv[2] : "";
	struct seen all = { .print = 1 };
	unsigned long kbit;
	char line[64];

	if (strlen(name) >= IFNAMSIZ)
		return fail("The name is too long.");
	if (argc == 4 && !strcmp(action, "add"))
		return add(name, argv[3]) ? fail("The kernel refused the link.") : 0;
	if (argc == 2 && !strcmp(action, "key"))
		return new_key(NULL);
	if (argc == 2 && !strcmp(action, "public") && fgets(line, sizeof(line), stdin)) {
		line[strcspn(line, "\n")] = 0;
		return new_key(line);
	}
	if (argc == 3 && !strcmp(action, "set"))
		return configure(name);
	if (argc == 3 && !strcmp(action, "show"))
		return show(name, &all) || fflush(stdout) ? fail("There is no such tunnel.") : 0;
	if (argc == 5 && !strcmp(action, "shape") && !number(argv[3], 10000000, &kbit) && kbit)
		return queue(name, kbit, !strcmp(argv[4], "down")) ? fail("The kernel refused the queue.") : 0;
	if (argc == 3 && !strcmp(action, "plain"))
		return queue(name, 0, 0) ? 1 : 0;
	if (argc == 4 && !strcmp(action, "wake"))
		return wake(name, argv[3]);
	fputs("Usage: uf-link add NAME KIND | key | public | set NAME | show NAME | shape NAME KBIT up|down | plain NAME | wake NAME MAC\n", stderr);
	return 2;
}
