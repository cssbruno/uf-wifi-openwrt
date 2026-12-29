// SPDX-License-Identifier: GPL-2.0-only
/* Hundreds of LAN stations' connections and their servers for the diskless guest.
 * Test only. It writes and checks raw frames on both sides of the router, one
 * command per line on standard input. All addresses are fictitious. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <linux/if_packet.h>
#include <net/ethernet.h>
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

#define ADDR(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))
#define PUBLIC ADDR(198, 51, 100, 20)
#define SERVER ADDR(203, 0, 113, 7)
#define STATION ADDR(192, 168, 58, 20)
#define STATIONS 200
#define SERVICE 7000
#define FLOWS 1536
#define BATCH 32
#define SYN 2
#define RST 4
#define PSH 8
#define ACK 16

typedef unsigned char u8;

/* Flow n is TCP if n is even. Four stations share the same source ports. */
struct flow {
	uint32_t up, down;	/* next TCP sequence numbers */
	unsigned int public;
};

struct frame {
	u8 raw[1600], *data;
	uint32_t from, to, seq, ack;
	unsigned int proto, sport, dport, flags, len, ttl;
};

struct side {
	int fd;
	u8 mac[6], router[6];
};

static struct side lan, wan;
static struct flow flows[FLOWS];
static u8 taken[2][2][8192];
static unsigned int turn, step = 1;	/* step 2 covers TCP alone */
static char why[128];

static void put16(u8 *p, unsigned int v) { p[0] = v >> 8; p[1] = v; }
static void put32(u8 *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xffff); }
static unsigned int get16(const u8 *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const u8 *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

static int bad(const char *what, unsigned int n)
{
	if (!why[0])
		snprintf(why, sizeof(why), "%s, connection %u, turn %u", what, n, turn);
	return 0;
}

static void die(const char *what)
{
	fprintf(stderr, "flows: %s (%s)\n", what, strerror(errno));
	exit(1);
}

static uint32_t station(unsigned int n) { return STATION + n / 2 % STATIONS; }
static uint32_t server(unsigned int n) { return SERVER + n / 8 % 2; }
static unsigned int port(unsigned int n) { return 20000 + n / 8; }

static uint32_t sum(const u8 *p, unsigned int n, uint32_t s)
{
	for (; n > 1; p += 2, n -= 2)
		s += get16(p);
	return n ? s + (*p << 8) : s;
}

static unsigned int fold(uint32_t s)
{
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return ~s & 0xffff;
}

static void mac_of(const char *name, u8 *mac)
{
	struct ifreq req = { 0 };
	int fd = socket(AF_INET, SOCK_DGRAM, 0);

	strncpy(req.ifr_name, name, IFNAMSIZ - 1);
	if (fd < 0 || ioctl(fd, SIOCGIFHWADDR, &req))
		die(name);
	memcpy(mac, req.ifr_hwaddr.sa_data, 6);
	close(fd);
}

static void attach(struct side *side, const char *name, const char *router)
{
	struct sockaddr_ll at = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL),
				  .sll_ifindex = if_nametoindex(name) };
	int on = 1;

	mac_of(name, side->mac);
	mac_of(router, side->router);
	side->fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));
	if (side->fd < 0 || setsockopt(side->fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &on, sizeof(on)) ||
	    bind(side->fd, (void *)&at, sizeof(at)))
		die("bind");
}

/* Repeatable contents and lengths, up to a full Ethernet frame. */
static unsigned int fill(u8 *p, unsigned int n, unsigned int down)
{
	uint32_t x = (n + 1) * 2654435761u ^ turn * 40503u ^ down;
	unsigned int len;

	x ^= x >> 15;
	len = turn % 4 == 3 ? 1460 : 8 + x % 160;
	put32(p, n);
	put16(p + 4, turn);
	put16(p + 6, down);
	for (unsigned int i = 8; i < len; i++) {
		x ^= x << 13, x ^= x >> 17, x ^= x << 5;
		p[i] = x;
	}
	return len;
}

static void post(struct side *side, const u8 *source, const struct frame *f)
{
	unsigned int head = f->proto == IPPROTO_TCP ? 20 : 8, size = 20 + head + f->len;
	u8 raw[1600] = { 0 }, *ip = raw + 14, *l4 = ip + 20;

	memcpy(raw, side->router, 6);
	memcpy(raw + 6, source, 6);
	put16(raw + 12, ETH_P_IP);
	ip[0] = 0x45;
	put16(ip + 2, size);
	put16(ip + 6, 0x4000);
	ip[8] = 64;
	ip[9] = f->proto;
	put32(ip + 12, f->from);
	put32(ip + 16, f->to);
	put16(ip + 10, fold(sum(ip, 20, 0)));
	put16(l4, f->sport);
	put16(l4 + 2, f->dport);
	if (f->proto == IPPROTO_TCP) {
		put32(l4 + 4, f->seq);
		put32(l4 + 8, f->ack);
		l4[12] = 0x50;
		l4[13] = f->flags;
		put16(l4 + 14, 0xf000);
	} else {
		put16(l4 + 4, head + f->len);
	}
	memcpy(l4 + head, f->data, f->len);
	put16(l4 + (f->proto == IPPROTO_TCP ? 16 : 6),
	      fold(sum(l4, head + f->len, sum(ip + 12, 8, f->proto + head + f->len))));
	/* Zero would say that a datagram has no checksum. */
	if (f->proto == IPPROTO_UDP && !get16(l4 + 6))
		put16(l4 + 6, 0xffff);
	size += 14;
	if (size < 60)
		size = 60;
	if (write(side->fd, raw, size) != (ssize_t)size)
		die("write");
}

/* Own every address on this side except the router's. */
static void arp(struct side *side, const u8 *in)
{
	uint32_t want = get32(in + 38);
	u8 out[60] = { 0 };

	if (get16(in + 20) != 1 || want == ADDR(192, 168, 58, 1) || want == PUBLIC || want == get32(in + 28))
		return;
	memcpy(out, in + 6, 6);
	memcpy(out + 6, side->mac, 6);
	if (side == &lan)
		put32(out + 8, want);
	memcpy(out + 12, in + 12, 8);
	put16(out + 20, 2);
	memcpy(out + 22, out + 6, 6);
	put32(out + 28, want);
	memcpy(out + 32, in + 22, 10);
	if (write(side->fd, out, sizeof(out)) != sizeof(out))
		die("ARP");
}

/* The next intact TCP or UDP frame, or 0 after the time given. */
static int fetch(struct side *side, struct frame *f, int ms)
{
	struct pollfd both[2] = { { .fd = lan.fd, .events = POLLIN }, { .fd = wan.fd, .events = POLLIN } };
	struct timespec a, b;

	clock_gettime(CLOCK_MONOTONIC, &a);
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &b);
		int left = ms - (b.tv_sec - a.tv_sec) * 1000 - (b.tv_nsec - a.tv_nsec) / 1000000;

		if (left < 0 || poll(both, 2, left) <= 0)
			return 0;
		for (int i = 0; i < 2; i++) {
			struct side *at = i ? &wan : &lan;
			const u8 *ip = f->raw + 14, *l4 = ip + 20;
			unsigned int head, total;
			ssize_t n;

			/* Leave the other side's frames in place. */
			if (at != side && !(both[i].revents & POLLIN && recv(at->fd, f->raw, 14, MSG_PEEK | MSG_DONTWAIT) == 14 &&
					    get16(f->raw + 12) == ETH_P_ARP))
				continue;
			n = recv(at->fd, f->raw, sizeof(f->raw), MSG_DONTWAIT);
			if (n < 34)
				continue;
			if (get16(f->raw + 12) == ETH_P_ARP) {
				arp(at, f->raw);
				continue;
			}
			f->proto = ip[9];
			if (at != side || get16(f->raw + 12) != ETH_P_IP || ip[0] != 0x45 ||
			    (f->proto != IPPROTO_TCP && f->proto != IPPROTO_UDP))
				continue;
			total = get16(ip + 2);
			head = f->proto == IPPROTO_TCP ? 20 : 8;
			f->from = get32(ip + 12);
			f->to = get32(ip + 16);
			f->ttl = ip[8];
			f->sport = get16(l4);
			f->dport = get16(l4 + 2);
			if (f->sport != SERVICE && f->dport != SERVICE)
				continue;	/* DHCP */
			if (f->proto == IPPROTO_TCP) {
				head = l4[12] >> 4 << 2;
				f->seq = get32(l4 + 4);
				f->ack = get32(l4 + 8);
				f->flags = l4[13];
			}
			if (total < 20 + head || n < (ssize_t)(14 + total) || fold(sum(ip, 20, 0)) ||
			    fold(sum(l4, total - 20, sum(ip + 12, 8, f->proto + total - 20))))
				return bad("Damaged frame", f->sport);
			f->data = f->raw + 34 + head;
			f->len = total - 20 - head;
			return 1;
		}
	}
}

static unsigned int proto(unsigned int n) { return n % 2 ? IPPROTO_UDP : IPPROTO_TCP; }

static void send_up(unsigned int n, unsigned int flags, int data)
{
	const u8 mac[6] = { 2, 0, station(n) >> 24, station(n) >> 16, station(n) >> 8, station(n) };
	u8 body[1500];
	struct frame f = { .proto = proto(n), .from = station(n), .to = server(n), .sport = port(n), .dport = SERVICE,
			   .seq = flows[n].up, .ack = flags & ACK ? flows[n].down : 0, .flags = flags, .data = body };

	if (data)
		f.len = fill(body, n, 0);
	post(&lan, mac, &f);
}

static void send_down(unsigned int n, unsigned int flags, int data)
{
	u8 body[1500];
	struct frame f = { .proto = proto(n), .from = server(n), .to = PUBLIC, .sport = SERVICE, .dport = flows[n].public,
			   .seq = flows[n].down, .ack = flows[n].up, .flags = flags, .data = body };

	if (data)
		f.len = fill(body, n, 1);
	post(&wan, wan.mac, &f);
}

/* Which connection a frame belongs to: from its data, or from the first
 * sequence number, which holds the number of the connection. */
static unsigned int owner(const struct frame *f)
{
	return f->len >= 8 ? get32(f->data) : f->proto == IPPROTO_TCP ? f->seq >> 16 : FLOWS;
}

static int same(const struct frame *f, unsigned int n, unsigned int down)
{
	u8 body[1500];
	unsigned int len = fill(body, n, down);

	return f->len == len && !memcmp(f->data, body, len);
}

/* Receive one frame of each connection of the batch and check all of it. */
static int expect(unsigned int down, unsigned int first, unsigned int count, unsigned int flags, int data)
{
	uint32_t seen = 0;

	for (unsigned int i = 0; i < count; i += step) {
		struct frame f;
		unsigned int n, nat;

		if (!fetch(down ? &lan : &wan, &f, 5000)) {
			for (n = 0; seen >> n & 1; n += step)
				;
			return bad(down ? "No answer" : "Nothing at the server", first + n);
		}
		n = owner(&f);
		if (n < first || n >= first + count || n % step || seen >> (n - first) & 1)
			return bad("Unexpected frame", n);
		seen |= 1u << (n - first);
		nat = down ? port(n) : f.sport;
		if (f.proto != proto(n) || f.ttl != 63 || (data ? !same(&f, n, down) : f.len))
			return bad("Changed frame", n);
		if (f.proto == IPPROTO_TCP &&
		    (f.flags != flags || f.seq != (down ? flows[n].down : flows[n].up) ||
		     (flags & ACK && f.ack != (down ? flows[n].up : flows[n].down))))
			return bad("Changed TCP header", n);
		if (down ? f.from != server(n) || f.sport != SERVICE || f.to != station(n) || f.dport != nat
			 : f.from != PUBLIC || f.to != server(n) || f.dport != SERVICE)
			return bad("Wrong address", n);
		if (!down && !flows[n].public) {
			u8 *used = &taken[n % 2][n / 8 % 2][nat / 8];

			if (*used & 1 << nat % 8)
				return bad("Public port used twice", n);
			*used |= 1 << nat % 8;
			flows[n].public = nat;
		} else if (!down && flows[n].public != nat) {
			return bad("Changed public port", n);
		}
	}
	return 1;
}

static int talk(unsigned int first, unsigned int count)
{
	unsigned int n;

	for (n = first; n < first + count; n += step)
		send_up(n, PSH | ACK, 1);
	if (!expect(0, first, count, PSH | ACK, 1))
		return 0;
	for (n = first; n < first + count; n += step) {
		u8 body[1500];

		flows[n].up += fill(body, n, 0);
		send_down(n, PSH | ACK, 1);
	}
	if (!expect(1, first, count, PSH | ACK, 1))
		return 0;
	for (n = first; n < first + count; n += step) {
		u8 body[1500];

		flows[n].down += fill(body, n, 1);
	}
	return 1;
}

/* Connections come in pairs: an even one for TCP, an odd one for UDP. */
static int shake(unsigned int first, unsigned int count)
{
	for (unsigned int n = first; n < first + count; n += 2) {
		flows[n] = (struct flow){ .up = n << 16, .down = n << 16 };
		flows[n + 1] = (struct flow){ 0 };
		send_up(n, SYN, 0);
		if (!expect(0, n, 1, SYN, 0))
			return 0;
		flows[n].up++;
		send_down(n, SYN | ACK, 0);
		if (!expect(1, n, 1, SYN | ACK, 0))
			return 0;
		flows[n].down++;
		send_up(n, ACK, 0);
		if (!expect(0, n, 1, ACK, 0))
			return 0;
	}
	return talk(first, count);
}

/* First frames that nobody answers. */
static int storm(unsigned int first, unsigned int count)
{
	struct frame f;

	for (unsigned int n = first; n < first + count; n++) {
		flows[n] = (struct flow){ .up = n << 16 };
		send_up(n, SYN, n % 2);
	}
	while (fetch(&wan, &f, 20))
		;
	return !why[0];
}

/* A datagram flow may come back with a different public port. */
static void forget(unsigned int first, unsigned int count)
{
	for (unsigned int n = first + 1; n < first + count; n += 2) {
		taken[1][n / 8 % 2][flows[n].public / 8] &= ~(1 << flows[n].public % 8);
		flows[n].public = 0;
	}
}

/* Both sides keep sending. No data may arrive. */
static int blocked(unsigned int first, unsigned int count)
{
	struct frame f;

	for (unsigned int n = first; n < first + count; n++) {
		send_up(n, PSH | ACK, 1);
		send_down(n, PSH | ACK, 1);
	}
	for (int i = 0; i < 2; i++)
		while (fetch(i ? &wan : &lan, &f, 500))
			/* A closed router may refuse on its own, without data. */
			if (f.len || !(f.flags & RST))
				return bad(i ? "Data reached the server" : "Data reached a station", owner(&f));
	return !why[0];
}

int main(int argc, char **argv)
{
	char line[64], what[16];
	unsigned int first, count;

	if (argc != 5)
		return 2;
	attach(&lan, argv[1], argv[3]);
	attach(&wan, argv[2], argv[4]);
	while (fgets(line, sizeof(line), stdin)) {
		int ok = 1;

		if (sscanf(line, "%15s %u %u", what, &first, &count) != 3 || first % 8 || count % BATCH ||
		    !count || first + count > FLOWS)
			return 2;
		turn++;
		why[0] = 0;
		step = strcmp(what, "tcp") ? 1 : 2;
		if (!strcmp(what, "again"))
			forget(first, count);
		/* Every earlier connection has ended, and its port is free. */
		if (!strcmp(what, "fresh"))
			memset(taken, 0, sizeof(taken));
		if (!strcmp(what, "blocked")) {
			ok = blocked(first, count);
			count = 0;
		}
		for (unsigned int n = first; ok && n < first + count; n += BATCH) {
			if (!strcmp(what, "open") || !strcmp(what, "fresh"))
				ok = shake(n, BATCH);
			else if (!strcmp(what, "talk") || !strcmp(what, "tcp") || !strcmp(what, "again"))
				ok = talk(n, BATCH);
			else if (!strcmp(what, "storm"))
				ok = storm(n, BATCH);
			else
				return 2;
		}
		puts(ok ? "ok" : why);
		fflush(stdout);
	}
	return 0;
}
