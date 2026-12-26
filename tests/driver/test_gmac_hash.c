// SPDX-License-Identifier: GPL-2.0-only
/* The connection hash of openwrt/gpon/gmac-hash.patch. Compare it with a plain
 * reading of the frame, for good frames and for frames with random damage. */
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <arpa/inet.h>
#include <linux/ip.h>
#include <netinet/in.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
#define __force
#define ETH_ALEN 6
#define ETH_ZLEN 60
#define ETH_P_IP 0x0800
#define ETH_P_REALTEK 0x8899
#define UF_TAG_LEN 8
#define IP_MF 0x2000
#define IP_OFFSET 0x1fff
#define BUILD_BUG_ON(x) _Static_assert(!(x), "layout")
#define PKT_HASH_TYPE_L4 3
#define LEN ETH_ZLEN

struct sk_buff { u8 *data; u32 len, hash; bool l4_hash; };
struct rtl960x_gmac { u32 rx_seed; };
static void skb_set_hash(struct sk_buff *skb, u32 hash, int type)
{
	assert(type == PKT_HASH_TYPE_L4 && hash);
	skb->hash = hash;
	skb->l4_hash = true;
}
static inline u32 rol32(u32 word, unsigned int shift) { return word << (shift & 31) | word >> (-shift & 31); }
#include "jhash.inc"
#include "gmac_hash.inc"

static u32 rnd(void)
{
	static u32 seed = 0x9607c0de;

	seed ^= seed << 13;
	seed ^= seed >> 17;
	return seed ^= seed << 5;
}

static u32 run(const struct rtl960x_gmac *priv, const u8 *frame)
{
	/* The ring puts a frame 2 bytes behind a word. A wrong step from there
	 * traps here, and costs an exception on the board. */
	static _Alignas(8) u8 room[2 + LEN];
	struct sk_buff skb = { .data = room + 2, .len = LEN };

	memcpy(skb.data, frame, LEN);
	rtl960x_gmac_rx_hash(priv, &skb);
	assert(!memcmp(skb.data, frame, LEN) && skb.l4_hash == !!skb.hash);
	return skb.hash;
}

static u32 word(const u8 *p) { return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

/* Which frames may get a hash, byte by byte. */
static bool common(const u8 *f)
{
	return f[12] == 0x88 && f[13] == 0x99 && f[20] == 8 && !f[21] && f[22] == 0x45 &&
	       !(f[28] & 0x3f) && !f[29] && (f[31] == 6 || f[31] == 17);
}

static void build(u8 *f, u32 saddr, u32 daddr, u32 ports, u8 protocol)
{
	for (u32 i = 0; i < LEN; i++)
		f[i] = rnd();
	memcpy(f + 12, "\x88\x99\x04\0\0\0\0\x03\x08\0\x45", 11);
	f[28] = rnd() % 2 ? 0x40 : 0;
	f[29] = 0;
	f[31] = protocol;
	for (u32 i = 0; i < 4; i++) {
		f[34 + i] = saddr >> (24 - 8 * i);
		f[38 + i] = daddr >> (24 - 8 * i);
		f[42 + i] = ports >> (24 - 8 * i);
	}
}

int main(void)
{
	struct rtl960x_gmac priv = { .rx_seed = 0x12345678 };
	u32 hashed = 0, left = 0, half = 0, moved = 0, i;
	u8 f[LEN], g[LEN];

	for (i = 0; i < 1000000; i++) {
		u32 s = 0xc0a83a00 | (rnd() & 0xff), d = rnd(), ports = rnd(), was, now;
		u8 protocol = rnd() % 4 ? 6 : 17;

		build(f, s, d, ports, protocol);
		was = run(&priv, f);
		assert(common(f) && was);
		/* The rest of the header changes nothing, or a connection would
		 * lose its order. */
		build(g, s, d, ports, protocol);
		assert(run(&priv, g) == was);
		/* Now damage one or two bytes of the headers. */
		u32 at = 12 + rnd() % 34;

		g[at] ^= 1U << rnd() % 8;
		if (rnd() % 2) {
			at = 12 + rnd() % 34;
			g[at] = rnd();
		}
		now = run(&priv, g);
		assert(!!now == common(g));
		if (now && (word(g + 34) != s || word(g + 38) != d || word(g + 42) != ports))
			moved += now != was;
		else if (now)
			assert(now == was);
		hashed += !!now;
		left += !now;
	}
	assert(hashed > 100000 && left > 100000 && moved > 50000);

	/* The kernel takes the CPU from the top of the hash. One computer that
	 * opens connections to one server must use both. */
	for (i = 0; i < 4096; i++) {
		build(f, 0xc0a83a64, 0x08080808, (40000 + i) << 16 | 443, 6);
		half += (uint64_t)run(&priv, f) * 2 >> 32;
	}
	assert(half > 1900 && half < 2196);
	printf("Connection hash: %u damaged frames hashed, %u left to the kernel, %u of 4096 connections on the second CPU\n",
	       hashed, left, half);
	return 0;
}
