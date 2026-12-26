// SPDX-License-Identifier: GPL-2.0-only
/* Minimal PPPoE access concentrator and LAN station for the diskless guest.
 * Test only. It speaks PPPoE, LCP, PAP, CHAP-MD5 and IPCP on one raw interface and
 * plays a LAN client on another. Addresses and login are fictitious.
 *
 * With a fifth argument, "olt0:600", it also watches the whole fiber link below
 * the service. Nothing but PPPoE with that VLAN may ever leave the ONU there. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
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

#define ADDR(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))
#define BRAS ADDR(100, 64, 0, 1)
#define SERVER ADDR(203, 0, 113, 7)
#define STATION ADDR(192, 168, 58, 100)
#define GATEWAY ADDR(192, 168, 58, 1)

typedef unsigned char u8;

/* What IPCP assigns: address and both resolvers. */
static const uint32_t offers[][3] = {
	{ ADDR(100, 64, 7, 20), ADDR(203, 0, 113, 53), ADDR(203, 0, 113, 54) },
	{ ADDR(100, 64, 9, 33), ADDR(203, 0, 113, 61), ADDR(203, 0, 113, 62) },
	{ ADDR(192, 168, 58, 77), ADDR(203, 0, 113, 53), ADDR(203, 0, 113, 54) },
};

/* The address of the current or last session. */
static uint32_t assigned = ADDR(100, 64, 7, 20);
#define PUBLIC assigned

static int wan, lan, wire = -1;
static u8 server_mac[2][6], lan_mac[6], router_mac[6], onu_mac[6];
static const u8 station_mac[6] = { 2, 0, 0, 0, 0, 0x64 };
static int session, agreed, opened, deny, chap, stage, replies, six_open;
static unsigned int port, arrived, seen, small;
/* The server that has the session, and the number of the current one. */
static unsigned int active, sid = 0x1233;
/* Orders. "rival" 1: a second server answers last. 2: it answers first. */
static unsigned int offer, mru = 1492, rival, cookie, lose_offer, lose_session, refuse, mute, stuck, early;
static u8 cookies[2][24];
static uint64_t since, tick, probing;
static int stream, vid;
static unsigned int calls, echoes, forged, refused, pieces;
static unsigned int visited, reached, answered, echoed;	/* See visit() */
static unsigned int outside, foreign, oversize, late, inside, sent;

static void die(const char *what)
{
	printf("peer: failed %s (%s)\n", what, strerror(errno));
	exit(1);
}

static uint64_t now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec * 1000ULL + t.tv_nsec / 1000000;
}

static void put16(u8 *p, unsigned int v) { p[0] = v >> 8; p[1] = v; }
static void put32(u8 *p, uint32_t v) { put16(p, v >> 16); put16(p + 2, v & 0xffff); }
static unsigned int get16(const u8 *p) { return p[0] << 8 | p[1]; }
static uint32_t get32(const u8 *p) { return (uint32_t)get16(p) << 16 | get16(p + 2); }

static int raw(const char *name, u8 *mac)
{
	struct sockaddr_ll at = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL) };
	struct ifreq req = { 0 };
	int fd = socket(AF_PACKET, SOCK_RAW | SOCK_CLOEXEC, htons(ETH_P_ALL));

	strncpy(req.ifr_name, name, IFNAMSIZ - 1);
	if (fd < 0 || ioctl(fd, SIOCGIFHWADDR, &req))
		die(name);
	memcpy(mac, req.ifr_hwaddr.sa_data, 6);
	at.sll_ifindex = if_nametoindex(name);
	if (bind(fd, (void *)&at, sizeof(at)))
		die("bind");
	return fd;
}

static void ether(int fd, const u8 *to, const u8 *from, unsigned int type, const u8 *body, unsigned int n)
{
	u8 f[1600] = { 0 };

	memcpy(f, to, 6);
	memcpy(f + 6, from, 6);
	put16(f + 12, type);
	memcpy(f + 14, body, n);
	n += 14;
	if (n < 60)
		n = 60;
	if (write(fd, f, n) != (ssize_t)n)
		die("write");
}

static void pppoe_from(unsigned int server, unsigned int code, unsigned int id, const u8 *body, unsigned int n)
{
	u8 f[1520] = { 0x11, code };

	put16(f + 2, id);
	put16(f + 4, n);
	memcpy(f + 6, body, n);
	if (!mute)
		ether(wan, onu_mac, server_mac[server], code ? 0x8863 : 0x8864, f, n + 6);
}

static void pppoe(unsigned int code, unsigned int id, const u8 *body, unsigned int n)
{
	pppoe_from(active, code, id, body, n);
}

static void ppp(unsigned int proto, const u8 *body, unsigned int n)
{
	u8 f[1500];

	put16(f, proto);
	memcpy(f + 2, body, n);
	pppoe(0, sid, f, n + 2);
}

static void control(unsigned int proto, unsigned int code, unsigned int id, const u8 *body, unsigned int n)
{
	u8 f[1500] = { code, id };

	put16(f + 2, n + 4);
	memcpy(f + 4, body, n);
	ppp(proto, f, n + 4);
}

static void hangup(void)
{
	if (session)
		pppoe(0xa7, sid, (const u8 *)"", 0);
	session = opened = 0;
	since = now();
}

/* LCP: the MRU, PAP or CHAP-MD5, and a magic number. */
static void request(void)
{
	u8 body[15] = "\x01\x04\x05\xd4\x03\x04\xc0\x23\x05\x06\x12\x34\x56\x78";

	if (chap)
		memcpy(body + 4, "\x03\x05\xc2\x23\x05\x05\x06\x12\x34\x56\x78", 11);
	put16(body + 2, mru);
	control(0xc021, 1, 1, body, 14 + chap);
}

/* MD5 of one short message, up to 55 bytes. */
static void md5(const u8 *in, unsigned int n, u8 *out)
{
	static const u8 shift[] = { 7, 12, 17, 22, 5, 9, 14, 20, 4, 11, 16, 23, 6, 10, 15, 21 };
	uint32_t s[4] = { 0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476 }, w[16] = { 0 };
	uint32_t a = s[0], b = s[1], c = s[2], d = s[3];

	for (unsigned int i = 0; i <= n; i++)
		w[i / 4] |= (uint32_t)(i < n ? in[i] : 0x80) << i % 4 * 8;
	w[14] = n * 8;
	for (unsigned int i = 0; i < 64; i++) {
		unsigned int round = i / 16, turn = shift[round * 4 + i % 4];
		unsigned int g = (unsigned int[]){ i, 5 * i + 1, 3 * i + 5, 7 * i }[round] % 16;
		uint32_t f = (uint32_t[]){ (b & c) | (~b & d), (d & b) | (~d & c), b ^ c ^ d, c ^ (b | ~d) }[round];
		double sine = __builtin_sin(i + 1);

		f += a + w[g] + (uint32_t)((sine < 0 ? -sine : sine) * 4294967296.0);
		a = d;
		d = c;
		c = b;
		b += f << turn | f >> (32 - turn);
	}
	s[0] += a, s[1] += b, s[2] += c, s[3] += d;
	for (unsigned int i = 0; i < 16; i++)
		out[i] = s[i / 4] >> i % 4 * 8;
}

/* One offer. Each has its own cookie and relay identifier, zero bytes included. */
static void answer(unsigned int server, u8 *tags, unsigned int used)
{
	put16(tags, 0x0102);
	put16(tags + 2, 4);
	memcpy(tags + 4, server ? "uf-r" : "uf-t", 4);
	if (cookie) {
		memset(cookies[server], 0, 24);
		put32(cookies[server], ADDR(0x01, 0x04, 0, 20));
		put32(cookies[server] + 8, 0xff00a500 | calls);
		cookies[server][23] = server + 1;
		memcpy(tags + used, cookies[server], 24);
		put32(tags + used + 24, ADDR(0x01, 0x10, 0, 4));
		put32(tags + used + 28, 0xbeef0000 | server);
		used += 32;
	}
	pppoe_from(server, 0x07, 0, tags, used);
}

/* Echo the client's Service-Name and Host-Uniq tags, as a server must. */
static void discovery(const u8 *f, unsigned int n)
{
	unsigned int code = f[15], len = get16(f + 18), off = 0, used, returned = 0;
	unsigned int server = !memcmp(f, server_mac[1], 6);
	u8 tags[600];

	if (len + 20 > n || len > 400)
		return;
	if (code == 0xa7 && !memcmp(f + 6, onu_mac, 6)) {
		if (session && server == active && get16(f + 16) == sid) {
			puts("peer: client closed the session");
			session = opened = 0;
		}
		return;
	}
	if (code != 0x09 && (code != 0x19 || memcmp(f, server_mac[server], 6)))
		return;
	memcpy(onu_mac, f + 6, 6);
	used = 8;
	while (off + 4 <= len) {
		unsigned int tag = get16(f + 20 + off), size = get16(f + 22 + off) + 4;

		if (off + size > len)
			return;
		if (tag == 0x0101 || tag == 0x0103) {
			memcpy(tags + used, f + 20 + off, size);
			used += size;
		} else if (tag == 0x0104) {
			returned += size == 24 && !memcmp(f + 20 + off, cookies[server], 24);
		} else if (tag == 0x0110) {
			returned += size == 8 && get32(f + 24 + off) == (0xbeef0000 | server);
		}
		off += size;
	}
	if (code == 0x09) {
		if (vid >= 0)
			printf("peer: call %u after %u s\n", ++calls, (unsigned int)(now() - since) / 1000);
		since = now();
		if (lose_offer) {
			lose_offer--;
			return;
		}
		if (rival == 2)
			answer(1, tags, used);
		answer(0, tags, used);
		if (rival == 1)
			answer(1, tags, used);
		return;
	}
	if (cookie && returned != 2) {
		printf("peer: server %u got a wrong cookie\n", server);
		return;
	}
	if (vid >= 0)
		printf("peer: server %u chosen%s\n", server, cookie ? " with its cookie" : "");
	put16(tags, 0x0102);
	put16(tags + 2, 4);
	memcpy(tags + 4, server ? "uf-r" : "uf-t", 4);
	if (refuse) {
		refuse--;
		put32(tags + used, ADDR(0x02, 0x01, 0, 4));
		memcpy(tags + used + 4, "none", 4);
		pppoe_from(server, 0x65, 0, tags, used + 8);
		return;
	}
	if (lose_session) {
		lose_session--;
		return;
	}
	/* The server that was not chosen answers too. Its session is not ours. */
	if (rival)
		pppoe_from(!server, 0x65, 0x7777, tags, used);
	active = server;
	sid++;
	pppoe(0x65, sid, tags, used);
	session = 1;
	opened = 0;
	six_open = 0;
	agreed = 0;
	if (!stuck)
		request();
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

static unsigned int ipv4(u8 *p, unsigned int proto, uint32_t src, uint32_t dst, unsigned int n)
{
	memset(p, 0, 20);
	p[0] = 0x45;
	put16(p + 2, n + 20);
	put16(p + 4, 7);
	p[8] = 60;
	p[9] = proto;
	put32(p + 12, src);
	put32(p + 16, dst);
	put16(p + 10, fold(sum(p, 20, 0)));
	return n + 20;
}

static unsigned int tcp_sum(const u8 *p, unsigned int n)
{
	return fold(sum(p + 20, n - 20, sum(p + 12, 8, 6 + n - 20)));
}

/* A SYN or SYN-ACK that offers a full Ethernet segment, 1460 bytes. */
static unsigned int segment(u8 *p, uint32_t src, uint32_t dst, unsigned int from, unsigned int to, unsigned int flags)
{
	u8 *t = p + 20;

	memset(t, 0, 24);
	put16(t, from);
	put16(t + 2, to);
	put32(t + 4, 1000);
	put32(t + 8, flags & 0x10 ? 1001 : 0);
	t[12] = 6 << 4;
	t[13] = flags;
	put16(t + 14, 8192);
	put32(t + 20, 0x020405b4);
	ipv4(p, 6, src, dst, 24);
	put16(t + 16, tcp_sum(p, 44));
	return 44;
}

static int clamped(const u8 *p, unsigned int n, unsigned int flags)
{
	return n >= 44 && p[9] == 6 && p[33] == flags && p[32] >> 4 == 6 &&
	       get16(p + 40) == 0x0204 && !tcp_sum(p, 44);
}

/* A UDP packet with "size" bytes of data, all of them "fill". */
static unsigned int udp(u8 *p, uint32_t src, uint32_t dst, unsigned int from, unsigned int to,
			unsigned int size, u8 fill)
{
	u8 *u = p + 20;

	memset(u, fill, size + 8);
	put16(u, from);
	put16(u + 2, to);
	put16(u + 4, size + 8);
	put16(u + 6, 0);
	ipv4(p, 17, src, dst, size + 8);
	put16(u + 6, fold(sum(p + 20, size + 8, sum(p + 12, 8, 17 + size + 8))));
	return size + 28;
}

/* One full UDP packet of the load test, 1492 bytes of IPv4. */
#define LOAD 1464
static unsigned int datagram(u8 *p, uint32_t src, uint32_t dst, unsigned int from, unsigned int to)
{
	return udp(p, src, dst, from, to, LOAD, 0x5a);
}

static int loaded(const u8 *p, unsigned int n, uint32_t src, uint32_t dst)
{
	return n >= LOAD + 28 && p[9] == 17 && get16(p + 2) == LOAD + 28 && get32(p + 12) == src &&
	       get32(p + 16) == dst && !fold(sum(p, 20, 0)) &&
	       !fold(sum(p + 20, LOAD + 8, sum(p + 12, 8, 17 + LOAD + 8)));
}

/* The steady exchange between the station and an echo server. */
#define STREAM 16
#define STREAM_PORT 5001
#define ECHO 7
static int streamed(const u8 *p, unsigned int n)
{
	return n >= STREAM + 28 && get16(p + 2) == STREAM + 28 && p[9] == 17 && !fold(sum(p, 20, 0)) &&
	       !fold(sum(p + 20, STREAM + 8, sum(p + 12, 8, 17 + STREAM + 8)));
}

/* The client caps the MRU of the server at 1492. */
static unsigned int segment_limit(void) { return (mru < 1492 ? mru : 1492) - 40; }

static void from_onu(const u8 *p, unsigned int n)
{
	u8 reply[64];

	if (n < 20 || p[0] != 0x45 || get16(p + 2) > n)
		return;
	inside++;
	if (get32(p + 12) != PUBLIC && foreign++ < 5)
		printf("peer: foreign source %08x\n", get32(p + 12));
	if (get32(p + 16) == SERVER && streamed(p, n) && get16(p + 22) == ECHO) {
		port = get16(p + 20);
		ppp(0x0021, reply, udp(reply, SERVER, get32(p + 12), ECHO, port, STREAM, 0x33));
		return;
	}
	/* The router's own clock asks for its servers. No probe uses port 53. */
	if (n >= 28 && p[9] == 17 && get16(p + 22) == 53)
		return;
	/* Its own question about the quality of the line, see uf-extra. */
	if (n >= 28 && p[9] == 1 && p[20] == 8 && get32(p + 16) == 0x01010101)
		return;
	if (!replies++)
		printf("peer: packet of protocol %u to %08x\n", p[9], get32(p + 16));
	if (stage == 8 && get32(p + 12) == PUBLIC && get16(p + 20) == visited) {
		answered |= clamped(p, n, 0x12) && get16(p + 42) == segment_limit();
		echoed += streamed(p, n);
	}
	if (stage == 7 && get16(p + 2) == 29)
		small = n;
	if (stage == 6 && get32(p + 16) == SERVER && p[9] == 17) {
		arrived += get16(p + 2) - 20;
		pieces++;
	}
	if (stage == 4 && loaded(p, n, PUBLIC, SERVER)) {
		port = get16(p + 20);
		arrived++;
	}
	if (stage != 1 || get32(p + 16) != SERVER || !clamped(p, n, 2))
		return;
	if (get32(p + 12) != PUBLIC || get16(p + 42) != segment_limit()) {
		printf("peer: SYN left with MSS %u\n", get16(p + 42));
		return;
	}
	port = get16(p + 20);
	stage = 2;
	ppp(0x0021, reply, segment(reply, SERVER, PUBLIC, 80, port, 0x12));
}

static void pump(int command, unsigned int ms);
#include "peer_six.h"

static const char user[] = "customer@test", secret[] = "a\"b\\c#1'$x";
static const u8 challenge[] = "\x10one fixed nonce";

/* A CHAP response holds the digest of the identifier, secret and nonce. */
static int digest(const u8 *p, unsigned int size)
{
	unsigned int a = sizeof(user) - 1, b = sizeof(secret) - 1;
	u8 text[40], sum[16];

	text[0] = p[1];
	memcpy(text + 1, secret, b);
	memcpy(text + 1 + b, challenge + 1, 16);
	md5(text, 17 + b, sum);
	return size == 21 + a && p[4] == 16 && !memcmp(p + 5, sum, 16) && !memcmp(p + 21, user, a);
}

static void login(unsigned int proto, unsigned int id, int match)
{
	u8 body[6] = { 3, 6 };

	match = match && !deny;
	/* PAP: ack 2, nak 3. CHAP: success 3, failure 4. */
	control(proto, (match ? 2 : 3) + chap, id, (const u8 *)"", !chap);
	printf("peer: %s login %s\n", chap ? "CHAP" : "PAP", match ? "accepted" : "refused");
	since = now();
	if (match) {
		put32(body + 2, BRAS);
		control(0x8021, 1, 1, body, 6);
	}
}

static void session_frame(const u8 *f, unsigned int n)
{
	u8 plan[18] = { 3, 6, [6] = 129, 6, [12] = 131, 6 };
	unsigned int proto, size, len = get16(f + 18);
	const u8 *p = f + 22;
	u8 body[1500];

	if (len + 20 > n || len < 2 || memcmp(f + 6, onu_mac, 6))
		return;
	proto = get16(f + 20);
	if (len - 2 > segment_limit() + 40 && proto == 0x0021 && oversize++ < 5)
		printf("peer: oversize packet of %u bytes\n", len - 2);
	if (!session || get16(f + 16) != sid || memcmp(f, server_mac[active], 6)) {
		late += proto == 0x0021;
		return;
	}
	if (stuck)
		return;
	len -= 2;
	if (proto == 0x0021) {
		if (opened)
			from_onu(p, len);
		return;
	}
	if (six && proto == 0x0057) {
		from_onu6(p, len);
		return;
	}
	if (len < 4)
		return;
	size = get16(p + 2);
	if (size < 4 || size > len || size > 1400)
		return;
	if (proto == 0xc021) {
		if (p[0] == 1) {
			if (vid >= 0 && size >= 8 && p[4] == 1 && p[5] == 4)
				printf("peer: client MRU %u\n", get16(p + 6));
			control(proto, 2, p[1], p + 4, size - 4);
			/* The first request can arrive before the client is ready. */
			if (!agreed)
				request();
		} else if (p[0] == 2) {
			agreed = 1;
			if (chap)
				control(0xc223, 1, 7, challenge, 17);
		} else if (p[0] == 5) {
			control(proto, 6, p[1], p + 4, 0);
			opened = 0;
		} else if (p[0] == 6) {
			puts("peer: client accepted the termination");
			opened = 0;
		} else if (p[0] == 9) {
			memcpy(body, "\x12\x34\x56\x78", 4);
			control(proto, 10, p[1], body, 4);
		}
	} else if (proto == 0xc023 && p[0] == 1 && !chap) {
		unsigned int a = sizeof(user) - 1, b = sizeof(secret) - 1;

		login(proto, p[1], size == 6 + a + b && p[4] == a && !memcmp(p + 5, user, a) &&
				   p[5 + a] == b && !memcmp(p + 6 + a, secret, b));
	} else if (proto == 0xc223 && p[0] == 2 && chap) {
		login(proto, p[1], digest(p, size));
	} else if (proto == 0x8021 && p[0] == 1) {
		int same;

		for (int i = 0; i < 3; i++)
			put32(plan + 2 + 6 * i, offers[offer][i]);
		same = size == 4 + sizeof(plan) && !memcmp(p + 4, plan, sizeof(plan));
		control(proto, same ? 2 : 3, p[1], plan, sizeof(plan));
		if (same)
			assigned = offers[offer][0];
		if (same && !opened && early) {
			replies = 0;
			probing = now() + 3000;
		}
		opened |= same;
	} else if (six && proto == 0x8057) {
		if (p[0] == 1) {
			control(proto, 2, p[1], p + 4, size - 4);
			if (!six_open)
				control(proto, 1, 1, (const u8 *)"\x01\x0a\0\0\0\0\0\0\0\1", 10);
			six_open = 1;
		}
	} else if (proto != 0x8021 && proto != 0xc023 && proto != 0xc223) {
		put16(body, proto);
		memcpy(body + 2, p, size);
		control(0xc021, 8, 1, body, size + 2);
	}
}

static void station_frame(const u8 *f, unsigned int n)
{
	if (n >= 42 && get16(f + 12) == 0x0806 && get16(f + 20) == 1 && get32(f + 38) == STATION) {
		u8 arp[28];

		memcpy(arp, f + 14, 28);
		put16(arp + 6, 2);
		memcpy(arp + 8, station_mac, 6);
		put32(arp + 14, STATION);
		memcpy(arp + 18, f + 22, 10);
		ether(lan, f + 6, station_mac, 0x0806, arp, 28);
	} else if (n >= 14 + STREAM + 28 && get16(f + 12) == 0x0800 && !memcmp(f, station_mac, 6) &&
		   get32(f + 26) == SERVER && get32(f + 30) == STATION && streamed(f + 14, n - 14) &&
		   get16(f + 34) == ECHO && get16(f + 36) == STREAM_PORT) {
		if (f[42] == 0x33)
			echoes++;
		else
			forged++;
	} else if (stage == 8 && n >= 58 && get16(f + 12) == 0x0800 && !memcmp(f, station_mac, 6) &&
		   get32(f + 26) == SERVER && get32(f + 30) == STATION) {
		/* The station serves whatever arrives. */
		u8 p[64];
		unsigned int from = get16(f + 34), to = get16(f + 36);

		if (clamped(f + 14, n - 14, 2)) {
			reached = to;
			ether(lan, router_mac, station_mac, 0x0800, p, segment(p, STATION, SERVER, to, from, 0x12));
		} else if (streamed(f + 14, n - 14)) {
			ether(lan, router_mac, station_mac, 0x0800, p, udp(p, STATION, SERVER, to, from, STREAM, 0x33));
		}
	} else if (stage == 6 && n >= 70 && get16(f + 12) == 0x0800 && !memcmp(f, station_mac, 6) && f[23] == 1 &&
		   f[34] == 3 && f[35] == 4 && get32(f + 26) == GATEWAY && get32(f + 58) == SERVER) {
		refused = get16(f + 40);
	} else if (stage == 5 && n >= 14 + LOAD + 28 && get16(f + 12) == 0x0800 && !memcmp(f, station_mac, 6)) {
		arrived += loaded(f + 14, n - 14, SERVER, STATION);
	} else if (stage == 2 && n >= 58 && get16(f + 12) == 0x0800 && !memcmp(f, station_mac, 6) &&
		   get32(f + 26) == SERVER && get32(f + 30) == STATION && clamped(f + 14, n - 14, 0x12)) {
		if (get16(f + 56) != segment_limit())
			printf("peer: SYN-ACK arrived with MSS %u\n", get16(f + 56));
		else
			stage = 3;
	}
}

/* Everything the ONU sends on the fiber link, whatever interface it used. */
static void watch(void)
{
	union { struct cmsghdr head; u8 room[CMSG_SPACE(sizeof(struct tpacket_auxdata))]; } extra;
	struct sockaddr_ll from;
	u8 f[1600];
	struct iovec part = { f, sizeof(f) };
	struct msghdr m = { &from, sizeof(from), &part, 1, &extra, sizeof(extra), 0 };
	ssize_t n = recvmsg(wire, &m, 0);
	struct tpacket_auxdata *aux = NULL;
	int tag = 0;

	if (n < 14 || from.sll_pkttype == PACKET_OUTGOING)
		return;
	for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
		if (c->cmsg_level == SOL_PACKET && c->cmsg_type == PACKET_AUXDATA)
			aux = (void *)CMSG_DATA(c);
	if (aux && aux->tp_status & TP_STATUS_VLAN_VALID)
		tag = aux->tp_vlan_tci & 4095;
	if ((get16(f + 12) != 0x8863 && get16(f + 12) != 0x8864) || tag != vid)
		if (outside++ < 5)
			printf("peer: outside the tunnel, type %04x on VLAN %d\n", get16(f + 12), tag);
}

static void attack(uint32_t src);

/* What the orders ask for between two frames. */
static void beat(uint64_t at)
{
	u8 p[64];

	if (at < tick)
		return;
	tick = at + 100;
	if (stream && !stage) {
		sent++;
		ether(lan, router_mac, station_mac, 0x0800, p,
		      udp(p, STATION, SERVER, STREAM_PORT, ECHO, STREAM, 0x33));
	}
	if (opened && at < probing) {
		attack(BRAS);
		attack(SERVER);
	}
}

static void pump(int command, unsigned int ms)
{
	uint64_t end = now() + ms;
	struct pollfd fds[] = { { wan, POLLIN, 0 }, { lan, POLLIN, 0 }, { wire, POLLIN, 0 }, { command, POLLIN, 0 } };

	do {
		uint64_t at = now(), next = end;

		if (stream || at < probing) {
			beat(at);
			next = tick < end ? tick : end;
		}
		if (poll(fds, command < 0 ? 3 : 4, next > at ? next - at : 0) < 0)
			die("poll");
		for (int i = 0; i < 2; i++) {
			struct sockaddr_ll peer;
			socklen_t size = sizeof(peer);
			u8 f[1600];
			ssize_t n;

			if (!(fds[i].revents & POLLIN))
				continue;
			n = recvfrom(fds[i].fd, f, sizeof(f), 0, (void *)&peer, &size);
			if (n < 20 || peer.sll_pkttype == PACKET_OUTGOING)
				continue;
			if (i && get16(f + 12) == 0x86dd)
				station6(f, n);
			else if (i)
				station_frame(f, n);
			else if (plain && get16(f + 12) == 0x86dd)
				from_onu6(f + 14, n - 14);
			else if (plain)
				plain4(f, n);
			else if (get16(f + 12) == 0x8863)
				discovery(f, n);
			else if (get16(f + 12) == 0x8864) {
				/* IPv4 on the wire, even without a session here. */
				seen += get16(f + 20) == 0x0021;
				session_frame(f, n);
			}
		}
		if (fds[2].revents & POLLIN)
			watch();
		if (command >= 0 && fds[3].revents)
			return;
	} while (now() < end);
}

static void forward(void)
{
	u8 p[64];

	stage = 1;
	for (int i = 0; i < 5 && stage != 3; i++) {
		stage = 1;
		ether(lan, router_mac, station_mac, 0x0800, p,
		      segment(p, STATION, SERVER, 40000 + (now() & 1023), 80, 2));
		pump(-1, 1500);
	}
	printf("peer: forward %s\n", stage == 3 ? "ok" : "none");
	stage = 0;
}

/* Full packets through the NAT in one direction, eight at a time. */
static unsigned int burst(int down, unsigned int count, unsigned int *lost)
{
	u8 p[1500];
	unsigned int n = down ? datagram(p, SERVER, PUBLIC, 9, port) : datagram(p, STATION, SERVER, 5000, 9);
	uint64_t start = now();

	stage = 4 + down;
	arrived = 0;
	for (unsigned int sent = 0; sent < count;) {
		uint64_t limit = now() + 1000;

		for (unsigned int i = 0; i < 8 && sent < count; i++, sent++) {
			if (down)
				ppp(0x0021, p, n);
			else
				ether(lan, router_mac, station_mac, 0x0800, p, n);
		}
		while (arrived < sent && now() < limit)
			pump(-1, 0);
		if (arrived < sent)
			break;
	}
	*lost = count - arrived;
	return now() - start;
}

/* The first packets open the connection in both directions. */
static void load(void)
{
	unsigned int lost[4], up, down;

	burst(0, 1, &lost[0]);
	burst(1, 1, &lost[1]);
	up = burst(0, 4000, &lost[2]);
	down = burst(1, 4000, &lost[3]);
	stage = 0;
	printf("peer: load %s up=%u down=%u ms\n",
	       lost[0] | lost[1] | lost[2] | lost[3] ? "lost" : "ok", up, down);
}

/* Eight more packets of the load test. They may still leave only while the
 * service is open. */
static void probe(void)
{
	u8 p[1500];
	unsigned int n = datagram(p, STATION, SERVER, 5000, 9);

	pump(-1, 200);
	seen = 0;
	for (unsigned int i = 0; i < 8; i++)
		ether(lan, router_mac, station_mac, 0x0800, p, n);
	pump(-1, 1000);
	printf("peer: probe %u\n", seen);
}

/* One byte on the same connection. Ethernet pads it to 60 bytes, and the
 * PPPoE length must not count that padding. */
static void tiny(void)
{
	u8 p[64] = { 0 };

	put16(p + 20, 5000);
	put16(p + 22, 9);
	put16(p + 24, 9);
	p[28] = 0x5a;
	ipv4(p, 17, STATION, SERVER, 9);
	put16(p + 26, fold(sum(p + 20, 9, sum(p + 12, 8, 17 + 9))));
	stage = 7;
	small = 0;
	ether(lan, router_mac, station_mac, 0x0800, p, 29);
	pump(-1, 1000);
	stage = 0;
	printf("peer: tiny packet %s (%u)\n", small == 29 ? "ok" : "wrong", small);
}

/* Echo requests and a SYN to the panel address, the LAN station and the
 * public address. Nothing may answer, not even with an ICMP error. */
static void attack(uint32_t src)
{
	/* The last two are the router and a guest on the guest network. */
	const uint32_t targets[] = { GATEWAY, STATION, PUBLIC, ADDR(192, 168, 59, 1), ADDR(192, 168, 59, 101) };
	u8 p[64];

	for (unsigned int i = 0; i < sizeof(targets) / sizeof(*targets); i++) {
		memset(p + 20, 0, 8);
		p[20] = 8;
		put16(p + 22, fold(sum(p + 20, 8, 0)));
		ppp(0x0021, p, ipv4(p, 1, src, targets[i], 8));
		ppp(0x0021, p, segment(p, src, targets[i], 40000, 443, 2));
		/* A spoofed LAN source must not pass either. */
		ppp(0x0021, p, segment(p, STATION, GATEWAY, 40001, 443, 2));
	}
}

static void intrude(void)
{
	replies = 0;
	attack(SERVER);
	pump(-1, 1500);
	printf("peer: intrusion %s\n", opened && !replies ? "blocked" : "answered");
}

/* Someone on the internet uses one port of the public address: a new TCP
 * connection, and ten datagrams of the same conversation as in the last visit. */
static void visit(unsigned int to)
{
	u8 p[64];

	stage = 8;
	visited = to;
	reached = answered = echoed = 0;
	ppp(0x0021, p, segment(p, SERVER, PUBLIC, 42000 + (now() & 1023), to, 2));
	for (int i = 0; i < 10; i++) {
		ppp(0x0021, p, udp(p, SERVER, PUBLIC, 3001, to, STREAM, 0x33));
		pump(-1, 100);
	}
	pump(-1, 400);
	stage = 0;
	printf("peer: visit %u tcp=%u udp=%u\n", to, answered ? reached : 0, echoed);
}

/* Hangups, a termination and data that do not belong to the session. The fast
 * path of the kernel knows a session by its number only, not by the server's
 * address, so the data has another number. */
static void strays(void)
{
	unsigned int was = echoes;
	u8 p[66] = { 0, 0x21 };

	pppoe_from(!active, 0xa7, sid, p, 0);
	pppoe(0xa7, sid + 1, p, 0);
	pppoe(0xa7, 0, p, 0);
	pppoe_from(!active, 0, sid, (const u8 *)"\xc0\x21\x05\x09\x00\x04", 6);
	udp(p + 2, SERVER, PUBLIC, ECHO, port, STREAM, 0xee);
	pppoe(0, sid + 1, p, STREAM + 30);
	pump(-1, 3000);
	if (session && !forged && echoes > was)
		puts("peer: strays ignored");
	else
		printf("peer: strays accepted, session=%d forged=%u echoes=%u\n", session, forged, echoes - was);
}

/* One datagram of "size" bytes of IPv4 from the station. */
static int sized(unsigned int size, int whole, unsigned int from, unsigned int to, unsigned int error, unsigned int parts)
{
	u8 p[1500];

	udp(p, STATION, SERVER, from, to, size - 28, 0x44);
	if (whole) {
		p[6] = 0x40;
		put16(p + 10, 0);
		put16(p + 10, fold(sum(p, 20, 0)));
	}
	stage = 6;
	arrived = refused = pieces = 0;
	ether(lan, router_mac, station_mac, 0x0800, p, size);
	pump(-1, 500);
	stage = 0;
	if (refused == error && pieces == parts && arrived == (parts ? size - 20 : 0))
		return 1;
	printf("peer: %u bytes from port %u: limit %u, %u packets, %u bytes\n", size, from, refused, pieces, arrived);
	return 0;
}

/* The largest packet passes whole. One more byte is refused with an ICMP error
 * that names the limit or, without DF, leaves in two fragments. Try the
 * connection of the stream, which has the fast path, and a new one. */
static void large(void)
{
	unsigned int limit = segment_limit() + 40;
	int good = 1;

	for (unsigned int i = 0; i < 2; i++) {
		unsigned int to = i ? 9 : ECHO;

		good &= sized(limit + 1, 1, STREAM_PORT + i, to, limit, 0);
		good &= sized(limit, 1, STREAM_PORT + i, to, 0, 1);
		good &= sized(limit + 1, 0, STREAM_PORT + i, to, 0, 2);
		good &= sized(1500, 0, STREAM_PORT + i, to, 0, 2);
	}
	printf("peer: large %s\n", good ? "ok" : "wrong");
}

/* The frames since the last count. */
static void tally(void)
{
	printf("peer: tally outside=%u foreign=%u oversize=%u late=%u inside=%u echoes=%u sent=%u\n",
	       outside, foreign, oversize, late, inside, echoes, sent);
	outside = foreign = oversize = late = inside = echoes = sent = 0;
}

static void obey(const char *line)
{
	static const struct { const char *name; unsigned int *value; } settings[] = {
		{ "offer", &offer }, { "mru", &mru }, { "rival", &rival }, { "cookie", &cookie },
		{ "lose-offer", &lose_offer }, { "lose-session", &lose_session }, { "refuse", &refuse },
		{ "mute", &mute }, { "stuck", &stuck }, { "early", &early }, { "six", &six }, { "plain", &plain },
	};
	char word[16];
	unsigned int value;

	if (sscanf(line, "%15s %u", word, &value) == 2) {
		if (!strcmp(word, "visit")) {
			visit(value);
			return;
		}
		for (unsigned int i = 0; i < sizeof(settings) / sizeof(*settings); i++) {
			if (strcmp(word, settings[i].name))
				continue;
			*settings[i].value = value;
			if (offer >= sizeof(offers) / sizeof(*offers))
				die("offer");
			since = now();
			return;
		}
		die("unknown setting");
	}
	if (!strcmp(line, "forward"))
		forward();
	else if (!strcmp(line, "intrude"))
		intrude();
	else if (!strcmp(line, "load"))
		load();
	else if (!strcmp(line, "strays"))
		strays();
	else if (!strcmp(line, "large"))
		large();
	else if (!strcmp(line, "tiny"))
		tiny();
	else if (!strcmp(line, "probe"))
		probe();
	else if (!strcmp(line, "tally"))
		tally();
	else if (!strcmp(line, "verdict"))
		printf("peer: early intrusion %s\n", probing && now() > probing && !replies ? "blocked" : "answered");
	else if (!strcmp(line, "hangup"))
		hangup();
	else if (!strcmp(line, "terminate"))
		control(0xc021, 5, 9, (const u8 *)"", 0);
	else if (!strcmp(line, "renegotiate"))
		control(0x8021, 1, 2, (const u8 *)"\x03\x06\x64\x40\x00\x01", 6);
	else if (!strcmp(line, "stream") || !strcmp(line, "quiet"))
		stream = line[0] == 's';
	else if (!strcmp(line, "chap"))
		chap = 1;
	else if (!strcmp(line, "deny") || !strcmp(line, "allow"))
		deny = line[0] == 'd';
	else if (!obey6(line))
		die("unknown command");
}

int main(int argc, char **argv)
{
	int command;
	char line[128];
	size_t used = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	if (argc != 5 && argc != 6)
		return 2;
	wan = raw(argv[1], server_mac[0]);
	memcpy(server_mac[1], "\x02\x00\x00\x00\x00\xac", 6);
	lan = raw(argv[2], lan_mac);
	close(raw(argv[3], router_mac));
	command = open(argv[4], O_RDWR | O_CLOEXEC);
	if (command < 0)
		die("command pipe");
	vid = -1;
	if (argc == 6) {
		char *colon = strchr(argv[5], ':');
		u8 unused[6];
		int on = 1;

		if (!colon)
			return 2;
		*colon = 0;
		vid = atoi(colon + 1);
		wire = raw(argv[5], unused);
		if (setsockopt(wire, SOL_PACKET, PACKET_AUXDATA, &on, sizeof(on)))
			die("link tags");
	}
	since = now();
	puts("peer: ready");
	for (;;) {
		char text[128];
		struct pollfd fd = { command, POLLIN, 0 };
		ssize_t n;

		pump(command, 1000);
		if (poll(&fd, 1, 0) != 1)
			continue;
		n = read(command, text, sizeof(text));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			die("command");
		for (ssize_t i = 0; i < n; i++) {
			if (text[i] != '\n') {
				if (used == sizeof(line) - 1)
					die("command too long");
				line[used++] = text[i];
			} else if (used) {
				line[used] = 0;
				obey(line);
				if (vid >= 0)
					printf("peer: did %s\n", line);
				used = 0;
			}
		}
	}
}
