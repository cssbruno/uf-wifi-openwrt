// SPDX-License-Identifier: GPL-2.0-only
/*
 * One Wi-Fi station of the virtual board. It shares the kernel with the router,
 * so it reads and writes whole frames and has no address in that kernel.
 *
 * station INTERFACE dhcp                     offer=ADDRESS router=ADDRESS dns=N, or none
 * station INTERFACE arp OWN TARGET           the MAC address that answers, or none
 * station INTERFACE echo OWN TARGET MAC      a datagram to port 7, "ok" or "none"
 * station INTERFACE try OWN TARGET MAC PORT  a ping and a SYN, "none" or what came back
 * station INTERFACE hear MILLISECONDS        frames for this station and for everyone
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
	memcpy(f + 14, body, n);
	if (write(fd, f, n + 14) < 0) {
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

		if (at >= end || poll(&wait, 1, end - at) != 1)
			return 0;
		memset(f, 0, size);
		n = recvfrom(fd, f, size, 0, (void *)&from, &length);
		if (n < 14 || from.sll_pkttype == PACKET_OUTGOING || !memcmp(f + 6, mac, 6))
			continue;
		if (own && get16(f + 12) == 0x0806 && get16(f + 20) == 1 && get32(f + 38) == own)
			arp(2, f + 6, f + 22, get32(f + 28));
		return n;
	}
}

static void dhcp(void)
{
	u8 q[300] = { 1, 1, 6, 0, 0x5a, 1, 2, 3 }, f[1600];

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
	struct sockaddr_ll at = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL) };
	struct ifreq req = { 0 };
	const char *order = argc > 2 ? argv[2] : "";
	uint32_t target;
	u8 f[1600], to[6];

	if (argc < 3)
		return 2;
	fd = socket(AF_PACKET, SOCK_RAW, htons(ETH_P_ALL));
	strncpy(req.ifr_name, argv[1], IFNAMSIZ - 1);
	if (fd < 0 || ioctl(fd, SIOCGIFHWADDR, &req))
		return 1;
	memcpy(mac, req.ifr_hwaddr.sa_data, 6);
	at.sll_ifindex = if_nametoindex(argv[1]);
	if (bind(fd, (void *)&at, sizeof(at)))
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
	if (argc < 6 || sscanf(argv[5], "%hhx:%hhx:%hhx:%hhx:%hhx:%hhx", to, to + 1, to + 2, to + 3, to + 4, to + 5) != 6)
		return 2;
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
