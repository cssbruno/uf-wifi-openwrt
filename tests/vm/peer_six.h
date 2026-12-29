/* SPDX-License-Identifier: GPL-2.0-only */
/* IPv6 for test_pppoe_peer.c: the provider's side with IPV6CP, router
 * advertisements and DHCPv6, and a LAN station. With "plain 1" the provider
 * delivers DHCP without PPPoE, and with "plain 2" an address without a network. All prefixes are from the documentation range. */
static unsigned int six;	/* 0 refuse IPV6CP, 1 a /56, 2 no prefix, 3 another one, a /64 */
static unsigned int plain;
static u8 probe_address[16];
static unsigned int six_heard, six_syn, six_back, six_udp, six_noise, six_error, six_foreign, six_mss;

static const u8 near[16] = { 0xfe, 0x80, [15] = 1 }, all_nodes[16] = { 0xff, 2, [15] = 1 };
static const u8 all_routers[16] = { 0xff, 2, [15] = 2 }, beside[16] = { 0xfe, 0x80, [15] = 0x64 };
static const u8 server6[16] = { 0x20, 1, 0x0d, 0xb8, 0xff, 0xff, [15] = 7 };
static const u8 lent[2][16] = { { 0x20, 1, 0x0d, 0xb8, 0, 7, 1 }, { 0x20, 1, 0x0d, 0xb8, 0, 9, 1, 0x40 } };
static const u8 stale6[16] = { 0x20, 1, 0x0d, 0xb8, 0, 5, [15] = 0x64 };

static const u8 *prefix6(void) { return lent[six == 3]; }

static const u8 *host6(u8 last)
{
	static u8 a[2][16];
	static int turn;
	u8 *p = a[turn ^= 1];

	memcpy(p, prefix6(), 16);
	p[15] = last;
	return p;
}

static unsigned int sum6(const u8 *p, unsigned int proto, unsigned int n)
{
	return fold(sum(p + 40, n, sum(p + 8, 32, proto + n)));
}

/* The body is at p + 40, with a zero where "at" says that the checksum goes. */
static unsigned int ipv6(u8 *p, unsigned int proto, const u8 *src, const u8 *dst, unsigned int n, unsigned int at)
{
	memset(p, 0, 8);
	p[0] = 0x60;
	put16(p + 4, n);
	p[6] = proto;
	p[7] = 255;
	memcpy(p + 8, src, 16);
	memcpy(p + 24, dst, 16);
	put16(p + 40 + at, sum6(p, proto, n));
	return n + 40;
}

static unsigned int udp6(u8 *p, const u8 *src, const u8 *dst, unsigned int from, unsigned int to, unsigned int size)
{
	put16(p + 40, from);
	put16(p + 42, to);
	put16(p + 44, size + 8);
	put16(p + 46, 0);
	return ipv6(p, 17, src, dst, size + 8, 6);
}

static unsigned int segment6(u8 *p, const u8 *src, const u8 *dst, unsigned int from, unsigned int to, unsigned int flags)
{
	u8 *t = p + 40;

	memset(t, 0, 24);
	put16(t, from);
	put16(t + 2, to);
	put32(t + 4, 1000);
	put32(t + 8, flags & 0x10 ? 1001 : 0);
	t[12] = 6 << 4;
	t[13] = flags;
	put16(t + 14, 8192);
	put32(t + 20, 0x020405a0);		/* 1440, a full Ethernet segment */
	return ipv6(p, 6, src, dst, 24, 16);
}

static void provide6(const u8 *p, unsigned int n)
{
	if (plain)
		ether(wan, p[24] == 0xff ? (const u8 *)"\x33\x33\0\0\0\1" : onu_mac, server_mac[0], 0x86dd, p, n);
	else
		ppp(0x0057, p, n);
}

static void lan6(const u8 *p, unsigned int n) { ether(lan, router_mac, station_mac, 0x86dd, p, n); }

/* A DHCPv6 server that lends one prefix. */
static void lend(const u8 *p, unsigned int n)
{
	const u8 *q = p + 48, *end = p + n;
	unsigned int kind = q[0], at, used = 4;
	u8 a[600] = { 0 }, *r = a + 48;

	if (six == 2 && kind != 1)
		return;
	memcpy(r, q, 4);
	r[0] = kind == 1 ? 2 : 7;
	for (q += 4; q + 4 <= end; q += 4 + get16(q + 2)) {
		unsigned int size = get16(q + 2);

		if (q + 4 + size > end || used + size + 60 > 500)
			return;
		if (get16(q) == 1) {
			memcpy(r + used, q, size + 4);
			used += size + 4;
		} else if (get16(q) == 25 && size >= 12) {
			at = used;
			put16(r + at, 25);
			memcpy(r + at + 4, q + 4, 4);
			put32(r + at + 8, 600);
			put32(r + at + 12, 960);
			if (six == 2) {
				put16(r + at + 2, 18);
				memcpy(r + at + 16, "\0\15\0\2\0\6", 6);
				used += 22;
				continue;
			}
			put16(r + at + 2, 41);
			put16(r + at + 16, 26);
			put16(r + at + 18, 25);
			put32(r + at + 20, 1800);
			put32(r + at + 24, 3600);
			r[at + 28] = six == 3 ? 64 : 56;
			memcpy(r + at + 29, prefix6(), 16);
			used += 45;
		}
	}
	memcpy(r + used, "\0\2\0\12\0\3\0\1\2\0\0\0\0\xaa", 14);
	used += 14;
	if (kind == 8)
		puts("peer: prefix released");
	else if (r[0] == 7)
		puts("peer: prefix lent");
	provide6(a, udp6(a, near, p + 8, 547, 546, used));
}

/* What the router sends to the provider. */
static void from_onu6(const u8 *p, unsigned int n)
{
	u8 a[128] = { 0 };
	unsigned int size;

	if (n < 48 || p[0] >> 4 != 6 || (size = get16(p + 4)) + 40 > n)
		return;
	/* A virtual cable leaves the checksum of the router's own UDP to the network card. */
	if (sum6(p, p[6], size) && !(plain && p[6] == 17 && get16(p + 42) == 547))
		return;
	if (p[6] == 58 && p[40] == 133) {
		a[40] = 134;
		a[44] = 64;
		a[45] = 0xc0;
		put16(a + 46, 1800);
		provide6(a, ipv6(a, 58, near, all_nodes, 16, 2));
		return;
	}
	if (p[6] == 58 && p[40] == 135 && !memcmp(p + 48, near, 16)) {
		a[40] = 136;
		a[44] = 0xe0;
		memcpy(a + 48, near, 16);
		a[64] = 2;
		a[65] = 1;
		memcpy(a + 66, server_mac[0], 6);
		provide6(a, ipv6(a, 58, near, p[8] || p[9] ? p + 8 : all_nodes, 32, 2));
		return;
	}
	if (p[6] == 17 && get16(p + 42) == 547) {
		lend(p, size + 40);
		return;
	}
	if (p[8] == 0xfe || p[24] == 0xff)
		return;			/* Neighbors among themselves */
	six_noise++;
	if (memcmp(p + 8, prefix6(), 8))
		six_foreign++;
	if (memcmp(p + 24, server6, 16))
		return;
	if (p[6] == 17 && get16(p + 42) == ECHO) {
		six_heard++;
		provide6(a, udp6(a, server6, p + 8, ECHO, get16(p + 40), 16));
	} else if (p[6] == 6 && p[53] == 2 && get16(p + 60) == 0x0204) {
		six_syn++;
		six_mss = get16(p + 62);
		provide6(a, segment6(a, server6, p + 8, 80, get16(p + 40), 0x12));
	}
}

/* What the router sends to the station. */
static void station6(const u8 *f, unsigned int n)
{
	const u8 *p = f + 14;
	u8 a[128] = { 0 };
	unsigned int size;

	n -= 14;
	if (n < 48 || (size = get16(p + 4)) + 40 > n || sum6(p, p[6], size) || memcmp(f + 6, router_mac, 6))
		return;
	if (p[6] == 58 && p[40] == 134) {
		char line[200];
		int at = sprintf(line, "peer: advert life=%u flags=%02x", get16(p + 46), p[45]);

		for (unsigned int i = 56; i + 8 <= size + 40 && p[i + 1] && at < 150; i += p[i + 1] * 8U) {
			if (p[i] == 3)
				at += sprintf(line + at, " %08x%08x/%u+%u+%u", get32(p + i + 16), get32(p + i + 20), p[i + 2],
					      (get32(p + i + 8) + 9) / 10 * 10, (get32(p + i + 4) + 9) / 10 * 10);
			else if (p[i] == 5)
				at += sprintf(line + at, " mtu=%u", get32(p + i + 4));
			else if (p[i] == 25)
				at += sprintf(line + at, " dns");
		}
		puts(line); /* A repeated solicitation can get an identical reply. */
	} else if (p[6] == 58 && p[40] == 135 && p[63] == 0x64 && (p[8] || p[9])) {
		a[40] = 136;
		a[44] = 0x60;
		memcpy(a + 48, p + 48, 16);
		a[64] = 2;
		a[65] = 1;
		memcpy(a + 66, station_mac, 6);
		lan6(a, ipv6(a, 58, p + 48, p + 8, 32, 2));
	} else if (p[6] == 58 && p[40] == 1) {
		six_error = 100 + p[41];
	} else if (!memcmp(p + 8, server6, 16)) {
		if (p[6] == 17 && get16(p + 40) == ECHO && get16(p + 42) == 5002 &&
		    !memcmp(p + 24, probe_address, 16))
			six_udp++;
		else if (p[6] == 6 && p[53] == 0x12 && get16(p + 62) <= six_mss)
			six_back++;
		else
			six_noise++;
	}
}

static void probe6(const u8 *from, const char *name)
{
	u8 p[128] = { 0 };

	memcpy(probe_address, from, sizeof(probe_address));
	six_heard = six_syn = six_back = six_udp = six_noise = six_error = six_foreign = six_mss = 0;
	for (unsigned int i = 0; i < 3; i++) {
		lan6(p, segment6(p, from, server6, 40000 + (now() & 1023), 80, 2));
		pump(-1, 100);
	}
	for (unsigned int i = 0; i < 10; i++) {
		lan6(p, udp6(p, from, server6, 5002, ECHO, 16));
		pump(-1, 100);
	}
	pump(-1, 300);
	printf("peer: %s tcp=%u/%u mss=%u udp=%u/%u error=%u foreign=%u\n", name, six_syn, six_back, six_mss,
	       six_heard, six_udp, six_error, six_foreign);
}

/* Someone on the internet who knows every address. */
static void intrude6(void)
{
	const u8 *const from[] = { server6, near };
	u8 to[3][16], p[128];

	memcpy(to[0], host6(1), 16);
	memcpy(to[1], host6(0x64), 16);
	memcpy(to[2], all_nodes, 16);
	six_noise = six_udp = six_back = 0;
	for (unsigned int i = 0; i < 6; i++) {
		memset(p, 0, sizeof(p));
		p[40] = 128;
		provide6(p, ipv6(p, 58, from[i / 3], to[i % 3], 8, 2));
		provide6(p, segment6(p, from[i / 3], to[i % 3], 40000, 443, 2));
		provide6(p, udp6(p, from[i / 3], to[i % 3], 4000, 5002 + i, 16));
	}
	pump(-1, 1500);
	printf("peer: intrusion6 %s\n", six_noise || six_udp || six_back ? "answered" : "blocked");
}

static int obey6(const char *line)
{
	u8 p[64] = { 0 };

	if (!strcmp(line, "solicit")) {
		p[40] = 133;
		lan6(p, ipv6(p, 58, beside, all_routers, 8, 2));
	} else if (!strcmp(line, "forward6")) {
		probe6(host6(0x64), "forward6");
	} else if (!strcmp(line, "stale6")) {
		probe6(stale6, "stale6");
	} else if (!strcmp(line, "intrude6")) {
		intrude6();
	} else {
		return 0;
	}
	return 1;
}

/* DHCP and ARP for a provider without PPPoE. */
static void plain4(const u8 *f, unsigned int n)
{
	const u8 *q, *end = f + n;
	u8 a[400] = { 0 }, *r = a + 28;
	unsigned int kind = 0;

	if (get16(f + 12) == 0x0806 && n >= 42 && get16(f + 20) == 1 && get32(f + 38) == BRAS) {
		memcpy(a, f + 14, 28);
		put16(a + 6, 2);
		memcpy(a + 8, server_mac[0], 6);
		put32(a + 14, BRAS);
		memcpy(a + 18, f + 22, 10);
		ether(wan, f + 6, server_mac[0], 0x0806, a, 28);
		return;
	}
	if (get16(f + 12) != 0x0800 || n < 290 || f[23] != 17 || get16(f + 36) != 67)
		return;
	memcpy(onu_mac, f + 6, 6);
	for (q = f + 282; q + 2 < end && *q != 0xff; q += *q ? q[1] + 2 : 1)
		if (*q == 53)
			kind = q[2];
	if (kind != 1 && kind != 3)
		return;
	memcpy(r, f + 42, 240);
	r[0] = 2;
	put32(r + 16, offers[0][0]);
	memcpy(r + 240, "\x35\1\2\x36\4\x64\x40\0\1\x33\4\0\0\2\x58\1\4\xff\xff\0\0\3\4\x64\x40\0\1\6\4\xcb\0\x71\x35\xff", 34);
	if (plain == 2)		/* A lone address, with its gateway outside */
		put32(r + 257, 0xffffffff);
	if (kind == 3)
		r[242] = 5;
	put16(a + 20, 67);
	put16(a + 22, 68);
	put16(a + 24, 288);
	ether(wan, onu_mac, server_mac[0], 0x0800, a, ipv4(a, 17, BRAS, offers[0][0], 288));
	if (kind == 3)
		opened = session = 1;
}
