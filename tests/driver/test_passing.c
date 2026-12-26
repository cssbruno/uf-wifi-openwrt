// SPDX-License-Identifier: GPL-2.0-only
/* A frame between the receive ring and the transmit ring, with the memory and
 * the cache apart. The device writes and reads the memory. What the CPU writes
 * waits in the cache until uf_gmac_tx_map() writes the line back. Whatever the
 * path did to the frame, the device has to read what the CPU sees. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef u32 dma_addr_t;
#define DMA_TO_DEVICE 1
#define DMA_ATTR_SKIP_CPU_SYNC 32
#define NET_SKB_PAD 64
#define NET_IP_ALIGN 2
#define upper_32_bits(x) 0U
#define ROOM 1664
#define LINE 32

struct device { int unused; };
struct sk_buff {
	u8 *head, *data;
	u32 len, data_len;
	bool ring_frame, ring_passed, head_frag;
};
#define skb_headroom(s) ((u32)((s)->data - (s)->head))
#define skb_is_nonlinear(s) ((s)->data_len)

static u8 cached[ROOM], memory[ROOM];
static bool dirty[ROOM / LINE];
static u32 lines;	/* written back for this frame */

static void sync(dma_addr_t dma, u32 len)
{
	assert(len && dma + len <= ROOM);
	for (u32 i = dma / LINE; i <= (dma + len - 1) / LINE; i++) {
		if (dirty[i])
			memcpy(memory + i * LINE, cached + i * LINE, LINE);
		dirty[i] = false;
		lines++;
	}
}

static dma_addr_t dma_map_single_attrs(struct device *dev, u8 *data, u32 len, int dir, u32 attrs)
{
	(void)dev;
	assert(dir == DMA_TO_DEVICE && (!attrs || attrs == DMA_ATTR_SKIP_CPU_SYNC));
	if (!attrs)
		sync(data - cached, len);
	return data - cached;
}

static void dma_sync_single_for_device(struct device *dev, dma_addr_t dma, u32 len, int dir)
{
	(void)dev;
	assert(dir == DMA_TO_DEVICE);
	sync(dma, len);
}
#define dma_mapping_error(dev, dma) ((void)(dev), (void)(dma), false)
#define dma_unmap_single(dev, dma, len, dir) assert(0)

#include "passing.inc"

static u32 rnd(void)
{
	static u32 seed = 0x9607c0de;

	seed ^= seed << 13;
	seed ^= seed >> 17;
	return seed ^= seed << 5;
}

static void put(u8 *at, u32 len)
{
	while (len--) {
		*at = rnd();
		dirty[(at++ - cached) / LINE] = true;
	}
}

/* The ring wrote it, or the CPU did. */
static struct sk_buff frame(u32 len, bool ring)
{
	struct sk_buff skb = { .head = cached, .data = cached + NET_SKB_PAD + NET_IP_ALIGN, .len = len, .head_frag = true };

	memset(dirty, 0, sizeof(dirty));
	lines = 0;
	for (u32 i = 0; i < ROOM; i++)
		cached[i] = memory[i] = i * 7 + len;
	if (ring)
		skb.ring_frame = true;
	else
		put(skb.data, len);
	return skb;
}

/* Take off "in" bytes of tags and session headers, change the IP and TCP
 * headers, and put "out" bytes on. The MAC addresses are written anew. */
static void forward(struct sk_buff *skb, u32 in, u32 out, u32 ip)
{
	put(skb->data + 14 + in, ip + 20);
	skb->data += in;
	skb->data -= out;
	skb->len += out - in;
	put(skb->data, 14 + out);
	skb->ring_passed = skb->ring_frame && !skb_is_nonlinear(skb);
}

static void send(struct sk_buff *skb)
{
	struct device dev;
	dma_addr_t dma = 0;

	assert(!uf_gmac_tx_map(&dev, skb, &dma));
	assert(dma == (u32)(skb->data - cached) && !memcmp(memory + dma, skb->data, skb->len));
}

int main(void)
{
	/* The tag of the switch, two VLANs and PPPoE. */
	static const u32 above[] = { 8, 12, 16, 20, 24 };
	u32 most = 0, full = 0, frames = 0, padded = 0, i, in, out;

	for (i = 0; i < 400000; i++) {
		u32 way = rnd() % 8, len = 60 + rnd() % 1463;
		struct sk_buff skb;

		in = above[rnd() % 5];
		out = above[rnd() % 5];
		u32 ip = i % 4 ? 40 : 20;

		if (len < 14 + in + ip + 20)
			len = 14 + in + ip + 20;
		skb = frame(len, way != 1);
		if (way == 2) {
			/* It took the slow way. Anything may have changed. */
			put(skb.data, skb.len);
		} else {
			forward(&skb, in, out, ip);
		}
		if (way == 3) {
			/* A copy in a new head, which the CPU wrote. */
			memset(memory, 0, sizeof(memory));
			memset(dirty, 1, sizeof(dirty));
			skb.head_frag = false;
		}
		if (skb.len < 68) {
			put(skb.data + skb.len, 68 - skb.len);
			skb.len = 68;
			padded++;
		}
		send(&skb);
		if (way > 3 && skb.len > 300 && lines > most)
			most = lines;
		frames++;
	}
	for (in = 0; in < 5; in++)
		for (out = 0; out < 5; out++) {
			struct sk_buff skb = frame(14 + above[in] + 1500, true);

			forward(&skb, above[in], above[out], 20);
			send(&skb);
			assert(lines <= most);
			skb = frame(14 + above[in] + 1500, false);
			forward(&skb, above[in], above[out], 20);
			send(&skb);
			assert(lines >= 47);
			if (lines > full)
				full = lines;
		}
	{
		struct sk_buff skb = frame(1514, true);
		struct device dev;
		dma_addr_t dma;

		/* A frame of several parts never gets here, nor may it count. */
		skb.data_len = 100;
		forward(&skb, 8, 8, 20);
		assert(!skb.ring_passed && uf_gmac_tx_map(&dev, &skb, &dma) == -EINVAL);
	}
	printf("Passing frames: %u, at most %u lines of a large one written back, %u before\n", frames, most, full);
	assert(padded && most <= 7);
	return 0;
}
