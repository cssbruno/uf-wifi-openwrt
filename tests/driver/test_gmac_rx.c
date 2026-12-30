// SPDX-License-Identifier: GPL-2.0-only
/* The receive loop of openwrt/gpon/gmac-rx.patch against a small model of the
 * ring. Every buffer has one owner at a time. Allocations, mappings and skb
 * builds fail at random, frames are bad at random, and some belong to the PON. */
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint32_t dma_addr_t;
#define EAGAIN 11
#define EIO 5
#define ENOMEM 12
#define dma_wmb() ((void)0)
#define ETH_ZLEN 60
#define ETH_FCS_LEN 4
#define UF_TAG_LEN 8
#define UF_9607C_OMCI_BYTES 48
#define UF_9607C_OMCI_EXTRA 4
#define PAGE_SIZE 4096
#define SMP_CACHE_BYTES 32
#define NET_SKB_PAD 64
#define DMA_FROM_DEVICE 2
#define RX_RING_SIZE 32
#define RX_BUF_SIZE 1600
#define RX_SHIFT 2
#define RX_MAX_FRAME_LEN (RX_BUF_SIZE - RX_SHIFT)
#define SHARED_INFO 256		/* as on this processor */
#define SKB_DATA_ALIGN(x) (((x) + SMP_CACHE_BYTES - 1) & ~(SMP_CACHE_BYTES - 1))
#define SKB_HEAD_ALIGN(x) (SKB_DATA_ALIGN(x) + SHARED_INFO)
#define IS_ALIGNED(x, a) (!((x) & ((a) - 1)))
#define BUILD_BUG_ON(x) _Static_assert(!(x), "layout")
#define likely(x) (x)
#define unlikely(x) (x)

#include "gmac_rx_defines.inc"

struct list_head { struct list_head *next, *prev; };
#define LIST_HEAD(name) struct list_head name = { &name, &name }
#define INIT_LIST_HEAD(l) ((l)->next = (l)->prev = (l))
static void list_add_tail(struct list_head *n, struct list_head *head)
{
	n->prev = head->prev;
	n->next = head;
	head->prev->next = n;
	head->prev = n;
}

struct pcpu_sw_netstats { u64 rx_packets, rx_bytes; bool syncp; };
#define this_cpu_ptr(p) (p)
#define u64_stats_update_begin(s) do { assert(!*(s)); *(s) = true; } while (0)
#define u64_stats_update_end(s) do { assert(*(s)); *(s) = false; } while (0)
#define u64_stats_add(p, v) do { assert(tstats.syncp); *(p) += (v); } while (0)
static struct pcpu_sw_netstats tstats;

struct net_device {
	struct { unsigned long rx_errors, rx_dropped; } stats;
	struct pcpu_sw_netstats *tstats;
};
struct sk_buff {
	struct list_head list;	/* first, as in the kernel */
	struct net_device *dev;
	u8 *head, *data;
	unsigned int len, protocol;
	unsigned int ring_frame;
};
struct uf_gmac_rx { u32 opts1; };
struct uf_gmac_ingress { u32 count; };
struct uf_gmac_tx_port { struct uf_gmac_ingress ingress; bool dedicated_pon; };
struct rtl960x_gmac {
	struct net_device *dev;
	int *dma_dev;
	void *rx_buf[RX_RING_SIZE];
	dma_addr_t rx_buf_dma[RX_RING_SIZE];
	u32 rx_head;
	struct uf_gmac_tx_port management;
#ifdef UF_RX_LOSS
	u32 rx_lost, rx_map_failed, rx_skb_failed;
	unsigned long rx_last_report;
	bool rx_reported, tx_watching;
	int rx_cpu;
#endif
};

#ifdef UF_RX_LOSS
static unsigned long jiffies;
static unsigned int warnings;
static char message[128];
static unsigned int *refuse;
#define netdev_err(dev, ...) do { \
	assert((dev) == &netdev); \
	warnings++; \
	snprintf(message, sizeof(message), __VA_ARGS__); \
} while (0)
#define msecs_to_jiffies(ms) (ms)
#define WRITE_ONCE(x, value) ((x) = (value))
#define smp_processor_id() 0
#define NET_IP_ALIGN RX_SHIFT
#define rtl960x_gmac_rx_hash(priv, skb) ((void)0)
#define uf_gmac_data_flush(port) ((void)0)
#endif

/* Buffers. The address of buffer n on the bus is (n + 1) << 12. */
#define BUFFERS 256
enum owner { FREE, CPU, DEVICE };
static struct buffer { u8 *mem; enum owner owner; } buffers[BUFFERS];
static unsigned int live, fail_rate, refused_buffer, refused_map, refused_skb;
static bool quiet;

static u32 next_random(void)
{
	static u32 x = 0x9607c;

	x ^= x << 13;
	x ^= x >> 17;
	return x ^= x << 5;
}

static bool fails(unsigned int *counter)
{
#ifdef UF_RX_LOSS
	if (refuse) {
		if (refuse != counter)
			return false;
		++*counter;
		return true;
	}
#endif
	if (quiet || !fail_rate || next_random() % fail_rate)
		return false;
	++*counter;
	return true;
}

static unsigned int find(const void *mem)
{
	unsigned int i;

	for (i = 0; i < BUFFERS; i++)
		if (buffers[i].mem == mem && mem)
			return i;
	abort();
}

static void *alloc_buffer(unsigned int size, unsigned int align)
{
	unsigned int i;

	assert(size == RX_FRAG_SIZE && align == SMP_CACHE_BYTES && size <= PAGE_SIZE / 2);
	if (fails(&refused_buffer))
		return NULL;
	for (i = 0; buffers[i].owner != FREE; i++)
		assert(i + 1 < BUFFERS);
	/* An exact block, so that a sanitizer sees any overrun. */
	buffers[i].mem = malloc(size);
	assert(buffers[i].mem);
	buffers[i].owner = CPU;
	live++;
	return buffers[i].mem;
}

static bool in_poll;
static void *napi_alloc_frag_align(unsigned int size, unsigned int align)
{
	assert(in_poll);
	return alloc_buffer(size, align);
}

static void *netdev_alloc_frag_align(unsigned int size, unsigned int align)
{
	assert(!in_poll);
	return alloc_buffer(size, align);
}

static void skb_free_frag(void *mem)
{
	unsigned int i = find(mem);

	assert(buffers[i].owner == CPU);
	buffers[i].owner = FREE;
	buffers[i].mem = NULL;
	free(mem);
	live--;
}

#define virt_to_page(p) (p)
#define offset_in_page(p) 0U
static dma_addr_t dma_map_page(int *dev, void *page, unsigned int offset, unsigned int size, int dir)
{
	unsigned int i = find(page);

	assert(dev && dir == DMA_FROM_DEVICE && buffers[i].owner == CPU);
	/* The device part starts on a line and ends before the shared info. */
	assert(offset == NET_SKB_PAD && size == RX_BUF_SIZE && offset + size <= RX_FRAG_SIZE - SHARED_INFO);
	if (fails(&refused_map))
		return ~0U;
	buffers[i].owner = DEVICE;
	return ((i + 1) << 12) + offset;
}

static bool dma_mapping_error(int *dev, dma_addr_t dma) { (void)dev; return dma == ~0U; }

static void dma_unmap_page(int *dev, dma_addr_t dma, unsigned int size, int dir)
{
	unsigned int i = (dma >> 12) - 1;

	assert(dev && dir == DMA_FROM_DEVICE && size == RX_BUF_SIZE && i < BUFFERS);
	assert(buffers[i].owner == DEVICE);
	buffers[i].owner = CPU;
}

/* The ring as the hardware sees it. */
enum kind { GOOD, PON, SHORT, BROKEN };
static struct slot { bool own; dma_addr_t dma; enum kind kind; int len; u32 number; bool stale; } ring[RX_RING_SIZE];
static u32 produce, sent[4], delivered, pon, batches, widest, last_number, bytes_seen;
static bool held;
static struct rtl960x_gmac gmac;
static struct net_device netdev;
static unsigned int compact;

static void dma_sync_single_for_cpu(int *dev, dma_addr_t dma, unsigned int size, int dir)
{
	assert(held && ring[gmac.rx_head].dma == dma && !ring[gmac.rx_head].own);
	dma_unmap_page(dev, dma, size, dir); /* model the ownership transition */
}

static void dma_sync_single_for_device(int *dev, dma_addr_t dma, unsigned int size, int dir)
{
	struct buffer *b = &buffers[(dma >> 12) - 1];

	assert(held && ring[gmac.rx_head].dma == dma && b->owner == CPU);
	assert(dev == gmac.dma_dev && size == RX_BUF_SIZE && dir == DMA_FROM_DEVICE);
	b->owner = DEVICE;
}

static bool uf_gmac_ingress_compact(struct uf_gmac_tx_port *p, u32 i, const u8 *frame, int len)
{
	assert(p == &gmac.management && p->dedicated_pon && i == gmac.rx_head);
	assert(held && !ring[i].own && (len == 56 || len == 60));
	assert(frame == (u8 *)gmac.rx_buf[i] + NET_SKB_PAD + RX_SHIFT);
	assert(buffers[find(gmac.rx_buf[i])].owner == CPU);
	compact++;
	return frame[0] == PON;
}

static void net_prefetch(const void *p)
{
	assert(p == (u8 *)gmac.rx_buf[gmac.rx_head] + NET_SKB_PAD + RX_SHIFT);
	assert(!ring[gmac.rx_head].own);
	/* A line fetched while the device owns the buffer could go stale. */
	assert(buffers[find((const u8 *)p - NET_SKB_PAD - RX_SHIFT)].owner == CPU);
}

static int uf_gmac_ingress_done(struct uf_gmac_rx *out, struct uf_gmac_ingress *rx, u32 i,
				dma_addr_t expected, u32 max_len)
{
	(void)out;
	assert(rx == &gmac.management.ingress && i == gmac.rx_head && max_len == RX_MAX_FRAME_LEN);
	if (ring[i].own)
		return -EAGAIN;
	assert(!held);
	held = true;
	assert(expected == ring[i].dma);
	return ring[i].kind == BROKEN ? -EIO : ring[i].len;
}

static void uf_gmac_ingress_rearm(struct uf_gmac_tx_port *p, u32 i, dma_addr_t dma, u32 size)
{
	assert(p == &gmac.management && !ring[i].own && size == RX_BUF_SIZE);
	/* The slot's bookkeeping is complete before the device owns it. */
	assert(dma == gmac.rx_buf_dma[i] && buffers[(dma >> 12) - 1].mem == gmac.rx_buf[i]);
	assert(buffers[(dma >> 12) - 1].owner == DEVICE);
	assert(held == in_poll);
	held = false;
	ring[i].dma = dma;
	ring[i].stale = false;
	ring[i].own = true;
}

static struct sk_buff *napi_build_skb(void *mem, unsigned int size)
{
	struct sk_buff *skb;

	assert(size == RX_FRAG_SIZE && buffers[find(mem)].owner == CPU);
	if (fails(&refused_skb))
		return NULL;
	skb = calloc(1, sizeof(*skb));
	assert(skb);
	memset((u8 *)mem + size - SHARED_INFO, 0, SHARED_INFO);
	skb->head = skb->data = mem;
	return skb;
}

static void skb_reserve(struct sk_buff *skb, int len) { assert(!skb->len); skb->data += len; }
static void __skb_put(struct sk_buff *skb, unsigned int len) { skb->len += len; }

static void check_frame(const struct sk_buff *skb, u8 first)
{
	u32 number;

	assert(skb->dev == &netdev && skb->data == skb->head + NET_SKB_PAD + RX_SHIFT);
	assert(skb->data[0] == first && skb->data[skb->len - 1] == 0xe5);
	memcpy(&number, skb->data + 1, sizeof(number));
	assert(number > last_number || first == PON);
	if (first == GOOD)
		last_number = number;
}

static void release(struct sk_buff *skb)
{
	skb_free_frag(skb->head);
	free(skb);
}

static bool uf_gmac_ingress_receive(struct uf_gmac_tx_port *p, u32 i, struct sk_buff *skb)
{
	assert(p == &gmac.management && i == gmac.rx_head);
	/* A stale mark must still be there when the frame is judged. */
	assert(!ring[i].own && ring[i].stale);
	if (skb->data[0] != PON)
		return false;
	check_frame(skb, PON);
	pon++;
	release(skb);
	return true;
}

static unsigned int eth_type_trans(struct sk_buff *skb, struct net_device *dev)
{
	assert(dev == skb->dev);
	return 0x00f8;
}

static void netif_receive_skb_list(struct list_head *head)
{
	struct list_head *at = head->next, *next;
	u32 n = 0;

	/* Do not enter the stack with an empty list or hold a slot while
	 * the stack processes the batch. */
	assert(at != head && !held);
	for (; at != head; at = next, n++) {
		struct sk_buff *skb = (struct sk_buff *)at;

		next = at->next;
		assert(skb->protocol == 0x00f8);
		check_frame(skb, GOOD);
		bytes_seen += skb->len;
		delivered++;
		release(skb);
	}
	batches++;
	if (n > widest)
		widest = n;
	/* As the kernel, leave the old links in the head. */
}

static void produce_frames(unsigned int count, bool good)
{
	static u32 number;

	for (; count && ring[produce].own; count--) {
		struct slot *s = &ring[produce];
		u8 *mem = buffers[(s->dma >> 12) - 1].mem + NET_SKB_PAD;
		u32 r = next_random() % 16;

		s->kind = good ? GOOD : r < 11 ? GOOD : r < 14 ? PON : r == 14 ? SHORT : BROKEN;
		/* The length includes the FCS. */
		s->len = s->kind == SHORT ? (int)(next_random() % (ETH_ZLEN + ETH_FCS_LEN)) :
			 (int)(ETH_ZLEN + ETH_FCS_LEN +
			       next_random() % (RX_MAX_FRAME_LEN - ETH_ZLEN - ETH_FCS_LEN + 1));
		s->number = ++number;
		if (s->kind == GOOD || s->kind == PON) {
			memset(mem, 0xc3, RX_BUF_SIZE);
			mem[RX_SHIFT] = s->kind;
			memcpy(mem + RX_SHIFT + 1, &s->number, sizeof(s->number));
			mem[RX_SHIFT + s->len - ETH_FCS_LEN - 1] = 0xe5;
		}
		sent[s->kind]++;
		s->stale = true;
		s->own = false;
		produce = (produce + 1) % RX_RING_SIZE;
	}
}

#include "gmac_rx.inc"

static int poll(int budget)
{
	int done;

	in_poll = true;
	done = rtl960x_gmac_rx(&gmac, budget);
	assert(!held);
	in_poll = false;
	return done;
}

static void check_ring(void)
{
	unsigned int i, j;

	assert(live == RX_RING_SIZE);
	for (i = 0; i < RX_RING_SIZE; i++) {
		assert(buffers[find(gmac.rx_buf[i])].owner == DEVICE);
		assert(gmac.rx_buf_dma[i] == ((find(gmac.rx_buf[i]) + 1) << 12) + NET_SKB_PAD);
		for (j = 0; j < i; j++)
			assert(gmac.rx_buf[i] != gmac.rx_buf[j]);
	}
}

#ifdef UF_RX_LOSS
static void burst(unsigned int *cause, unsigned int count)
{
	refuse = cause;
	while (count--) {
		produce_frames(1, true);
		assert(poll(1) == 1);
		check_ring();
	}
	refuse = NULL;
}

static u32 sustained_losses(void)
{
	u32 before = sent[GOOD];

	/* The previous sweep may already have produced a warning. */
	burst(NULL, 1);
	jiffies += 60000;
	warnings = 0;
	burst(&refused_buffer, 63);
	burst(NULL, 1);
	burst(&refused_buffer, 20);
	burst(&refused_map, 30);
	burst(&refused_skb, 13);
	assert(!warnings);
	burst(&refused_skb, 1);
	assert(warnings == 1 && strstr(message, "buffer=20 dma=30 skb=14"));
	jiffies += 59999;
	burst(&refused_map, 128);
	assert(warnings == 1);
	jiffies++;
	burst(&refused_map, 64);
	assert(warnings == 2 && strstr(message, "buffer=0 dma=64 skb=0"));
	burst(NULL, 1);
	puts("GMAC RX: buffer, DMA and skb losses distinguished, warnings rate limited");
	return sent[GOOD] - before;
}
#endif

int main(void)
{
	int device, i, done, polls = 0;
	u32 total = 0, calls;

	netdev.tstats = &tstats;
	gmac.dev = &netdev;
	gmac.dma_dev = &device;

	/* A failure halfway through the first fill returns every buffer. */
	fail_rate = 24;
	for (i = 0; i < 2000; i++) {
		int err = rtl960x_gmac_init_rings(&gmac);

		assert(err ? !live : live == RX_RING_SIZE);
		rtl960x_gmac_free_rx(&gmac);
		assert(!live);
		rtl960x_gmac_free_rx(&gmac);
		memset(ring, 0, sizeof(ring));
	}
	assert(refused_buffer && refused_map);
	fail_rate = refused_buffer = refused_map = 0;
	assert(!rtl960x_gmac_init_rings(&gmac));
	check_ring();

	/* An idle ring costs nothing and changes nothing. */
	assert(!poll(64) && !batches && !tstats.rx_packets);

	/* No short frame reaches the stack or qualifies a wired LAN.
	 * The tagged path inspects only 56 and 60 byte completions. */
	for (i = 0; i < RX_RING_SIZE; i++) {
		ring[i].kind = SHORT;
		ring[i].len = 48 + i % 16;
		ring[i].own = false;
		((u8 *)gmac.rx_buf[i])[NET_SKB_PAD + RX_SHIFT] = i < 16 ? PON : GOOD;
	}
	gmac.management.dedicated_pon = true;
	assert(poll(64) == RX_RING_SIZE && compact == 4);
	assert(!batches && !tstats.rx_packets && !gmac.rx_head && netdev.stats.rx_errors == RX_RING_SIZE-2);
	gmac.management.dedicated_pon = false;
	netdev.stats.rx_errors = 0;
	check_ring();

	/* Whole batches, in order, and the rest at the end of the poll. */
	produce_frames(RX_RING_SIZE, true);
	assert(!poll(0) && !batches && !gmac.rx_head);
	assert(poll(RX_BATCH + 3) == RX_BATCH + 3 && batches == 2 && widest == RX_BATCH);
	assert(delivered == RX_BATCH + 3 && tstats.rx_packets == delivered && tstats.rx_bytes == bytes_seen);
	assert(poll(64) == RX_RING_SIZE - RX_BATCH - 3 && delivered == RX_RING_SIZE);
	check_ring();

	/* Three full batches and nothing left over. */
	calls = batches;
	produce_frames(3 * RX_BATCH, true);
	assert(poll(3 * RX_BATCH) == 3 * RX_BATCH && batches - calls == 3 && widest == RX_BATCH);
	total = RX_RING_SIZE + 3 * RX_BATCH;

	fail_rate = 7;
	for (; polls < 200000; polls++) {
		int budget = 1 + next_random() % 40;

		if (polls == 100000)
			fail_rate = 1;	/* no memory at all: the same buffers go round */
		if (polls == 101000)
			fail_rate = 7;
		produce_frames(next_random() % (RX_RING_SIZE + 1), false);
		done = poll(budget);
		assert(done >= 0 && done <= budget);
		total += done;
		check_ring();
	}
	quiet = true;
	while ((done = poll(64)))
		total += done;
	check_ring();
	assert(refused_buffer && refused_map && refused_skb && widest == RX_BATCH);
#ifdef UF_RX_LOSS
	total += sustained_losses();
#endif
	assert(total == sent[GOOD] + sent[PON] + sent[SHORT] + sent[BROKEN]);
	assert(netdev.stats.rx_errors == sent[SHORT] + sent[BROKEN]);
	assert(netdev.stats.rx_dropped == refused_buffer + refused_map + refused_skb);
	assert(delivered + pon + netdev.stats.rx_dropped == sent[GOOD] + sent[PON]);
	assert(tstats.rx_packets == delivered && (u32)tstats.rx_bytes == bytes_seen);
	rtl960x_gmac_free_rx(&gmac);
	assert(!live);
	printf("GMAC receive: %u frames, %u for the LAN, %u for the PON, %lu bad, %lu without memory, %u batches\n",
	       total, delivered, pon, netdev.stats.rx_errors, netdev.stats.rx_dropped, batches);
	return 0;
}
