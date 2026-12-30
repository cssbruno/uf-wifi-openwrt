/* SPDX-License-Identifier: GPL-2.0-only */
/* The few kernel services that the GMAC rings use, in plain memory and in one
 * thread. Every mapping has an address of its own and a copy that only the
 * device sees. Allocations fail on request. Where the driver holds no lock,
 * another processor may act, and the engine may act at every barrier. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int32_t s32;
#if UINTPTR_MAX == UINT32_MAX
typedef u32 dma_addr_t;
#define WIDE_DMA 0
#else
typedef u64 dma_addr_t;
#define WIDE_DMA 1
#endif

#define __KERNEL__
#define __iomem
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((UINT32_MAX >> (31 - (h))) & (UINT32_MAX << (l)))
#define FIELD_PREP(mask, v) (((u32)(v) << __builtin_ctz(mask)) & (mask))
#define U32_MAX UINT32_MAX
#define NSEC_PER_MSEC 1000000U
#define ETH_ALEN 6
#define ETH_HLEN 14
#define ETH_FCS_LEN 4
#define ETH_ZLEN 60
#define ETH_FRAME_LEN 1514
#define VLAN_ETH_FRAME_LEN 1518
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88a8
#define ETH_P_REALTEK 0x8899
#define VLAN_VID_MASK 0xfff
#define VLAN_HLEN 4
#define NET_IP_ALIGN 2
#define CHECKSUM_PARTIAL 3
#define GFP_KERNEL 0
#define likely(x) (x)
#define unlikely(x) (x)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define IS_ALIGNED(x, n) (((x) & ((n) - 1)) == 0)
#define min(a, b) ((a) < (b) ? (a) : (b))
#define clamp(v, low, high) ((v) < (low) ? (low) : (v) > (high) ? (high) : (v))
#define is_power_of_2(x) ((x) && !((x) & ((x) - 1)))
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)(((x) >> 16) >> 16))
#define ERR_PTR(n) ((void *)(intptr_t)(n))
#define PTR_ERR(p) ((int)(intptr_t)(p))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define IS_ERR_OR_NULL(p) (!(p) || IS_ERR(p))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define memzero_explicit(p, n) memset(p, 0, n)
#define get_unaligned_be16(p) ((u16)((p)[0] << 8 | (p)[1]))
#define get_unaligned_be32(p) ((u32)get_unaligned_be16(p) << 16 | get_unaligned_be16((p) + 2))
#define WARN_ON_ONCE(x) ({ bool bad_ = !!(x); warned += bad_; bad_; })

/* One fixed sequence for the whole program. */
static u32 seed = 0x9607c0de;
static unsigned int warned;
static u32 rnd(void)
{
	seed ^= seed << 13;
	seed ^= seed >> 17;
	seed ^= seed << 5;
	return seed;
}

static bool faults; /* allocations, mappings and descriptors may fail */
static bool chance(u32 n) { return faults && !(rnd() % n); }

/* Who runs now. A second processor never enters the same context. */
enum { ON_LAN = 1, ON_PON = 2, ON_NAPI = 4, ON_RTNL = 8 };
static unsigned int busy, held;
static u32 jiffies;
static void engine(void);
static void others(void);
static void locked(void);
#define ASSERT_RTNL() assert(busy & ON_RTNL)
#define READ_ONCE(x) ({ engine(); (x); })
#define WRITE_ONCE(x, v) do { (x) = (v); engine(); } while (0)
#define dma_rmb() engine()
#define dma_wmb() do { engine(); others(); } while (0)
#define smp_load_acquire(p) (*(p))
#define smp_store_release(p, v) (*(p) = (v))
#define msecs_to_jiffies(n) (n)
#define ktime_get_boottime_ns() ((u64)jiffies * NSEC_PER_MSEC)

typedef struct { bool held; } spinlock_t;
static void spin_lock(spinlock_t *l)
{
	others();
	assert(!l->held);
	l->held = true;
	held++;
	locked();
}

static void spin_unlock(spinlock_t *l)
{
	assert(l->held && held);
	l->held = false;
	held--;
}

#define spin_lock_bh spin_lock
#define spin_unlock_bh spin_unlock
#define spin_lock_irqsave(l, flags) ((flags) = 0, spin_lock(l))
#define spin_unlock_irqrestore(l, flags) ((void)(flags), spin_unlock(l))
#define lockdep_assert_held(l) assert((l)->held)

struct device { int unused; };
struct work_struct { int unused; };
struct delayed_work { struct work_struct work; void (*run)(struct work_struct *); bool queued; u32 delay; };
#define to_delayed_work(w) container_of(w, struct delayed_work, work)
#define INIT_DELAYED_WORK(w, fn) ((w)->run = (fn))
#define schedule_delayed_work(w, ticks) ((w)->queued = true, (w)->delay = (ticks))
#define cancel_delayed_work_sync(w) ((w)->queued = false)
static void settle_time(void);
#define usleep_range(a, b) settle_time()

struct timer_list { bool pending; u32 expires; };
#define mod_timer(t, when) ((t)->pending = true, (t)->expires = (when))
#define timer_pending(t) ((t)->pending)
#define add_timer_on(t, cpu) do { assert(!(t)->pending && !(cpu)); (t)->pending = true; } while (0)
#define timer_delete(t) ((t)->pending = false)
#define timer_delete_sync(t) do { others(); (t)->pending = false; } while (0)
#define timer_container_of(var, t, field) container_of(t, __typeof__(*(var)), field)

struct napi_struct { bool enabled, scheduled, missed; };
#define napi_schedule_irqoff napi_schedule
#define napi_enable(n) ((n)->enabled = true)
static void napi_schedule(struct napi_struct *n)
{
	/* A request during a poll asks for one more poll. */
	n->missed |= n->scheduled;
	n->scheduled = n->enabled;
}

static bool napi_complete_done(struct napi_struct *n, int done)
{
	(void)done;
	assert(n->enabled && n->scheduled);
	n->scheduled = n->missed;
	n->missed = false;
	return !n->scheduled;
}

struct sk_buff;
typedef int netdev_tx_t;
enum { NETDEV_TX_OK };
#define NETREG_REGISTERED 1
struct pcpu_sw_netstats { u32 syncp, rx_packets, rx_bytes; };
struct list_head { struct list_head *next, *prev; };
struct net_device {
	bool up, present, carrier, stopped;
	int reg_state;
	const char *name;
	const u8 *dev_addr;
	u32 flags, needed_headroom;
	void *rx_handler, *rx_handler_data;
	u32 core_drops, sw_tx;
	struct pcpu_sw_netstats tstats[1];
	struct { u32 rx_errors, rx_dropped, rx_over_errors, tx_errors, tx_dropped; } stats;
};
#define netif_running(d) ((d)->up)
#define netif_device_present(d) ((d)->present)
#define netif_carrier_ok(d) ((d)->carrier)
#define netdev_mc_empty(d) ((void)(d), true)
#define netif_carrier_on(d) ((d)->carrier = true)
#define netif_carrier_off(d) ((d)->carrier = false)
#define netif_stop_queue(d) ((d)->stopped = true)
#define netif_start_queue(d) ((d)->stopped = false)
#define dev_sw_netstats_tx_add(d, k, n) ((void)(n), (d)->sw_tx += (k))
#define dev_core_stats_rx_dropped_inc(d) ((d)->core_drops++)
#define netdev_err(d, ...) ((void)(d))
#define netdev_info(d, ...) ((void)(d))
#define rcu_dereference(p) (p)
#define capable(x) true
#define rtnl_trylock() true
#define rtnl_unlock() ((void)0)
#define sysfs_emit sprintf

/* Room for a filled transmit ring, a receive ring and the frames in hand. */
#define FRAMES 4096U
#define FRAME_ROOM 1664U
enum dma_data_direction { DMA_NONE, DMA_TO_DEVICE, DMA_FROM_DEVICE };
struct sk_buff {
	struct list_head list;	/* first, as in the kernel */
	struct sk_buff *next;
	u8 *data;
	u32 len;
	struct net_device *dev;
	u16 protocol, vlan_proto, vlan_tci;	/* the last two for test_joined.c */
	u8 ip_summed, pkt_type;
	bool gso, vlan, nonlinear, shared, pfmemalloc, ring_frame;
	/* The model. */
	bool used, fetched, finished, bad, accepted;
	u8 kind;
	u32 serial, generation, salt, size;
	u32 written; /* bytes that wait in the cache, or 0 for all */
	u64 cookie, deadline;
	dma_addr_t dma;
	enum dma_data_direction dir;
	u8 device[FRAME_ROOM];
	u8 room[FRAME_ROOM + 64];
};
static struct sk_buff frames[FRAMES];
static struct sk_buff *spare[FRAMES];
static u32 spare_in, spare_out, in_use, mapped_tx, mapped_rx;

static void frames_reset(void)
{
	assert(!in_use && !mapped_tx && !mapped_rx);
	for (spare_in = spare_out = 0; spare_in < FRAMES; spare_in++)
		spare[spare_in] = &frames[spare_in];
}

/* The one freed first returns first, so that a late use meets a free frame. */
static struct sk_buff *new_skb(u32 headroom)
{
	struct sk_buff *skb;

	assert(spare_in != spare_out);
	skb = spare[spare_out++ % FRAMES];
	assert(!skb->used && !skb->dir);
	skb->next = NULL;
	skb->data = skb->room + headroom;
	skb->len = skb->protocol = skb->ip_summed = 0;
	skb->gso = skb->vlan = skb->nonlinear = skb->shared = skb->pfmemalloc = skb->ring_frame = false;
	skb->fetched = skb->finished = skb->bad = skb->accepted = false;
	skb->kind = skb->written = 0;
	skb->generation = 0;
	skb->used = true;
	in_use++;
	return skb;
}

static void free_skb(struct sk_buff *skb)
{
	if (!skb)
		return;
	assert(skb->used && !skb->dir);
	skb->used = false;
	in_use--;
	spare[spare_in++ % FRAMES] = skb;
}

#define kfree_skb free_skb
#define dev_kfree_skb free_skb
#define dev_kfree_skb_any free_skb
#define dev_consume_skb_any free_skb
#define napi_consume_skb(skb, budget) ((void)(budget), free_skb(skb))
#define skb_is_nonlinear(s) ((s)->nonlinear)
#define skb_is_gso(s) ((s)->gso)
#define skb_shared(s) ((s)->shared)
#define skb_pfmemalloc(s) ((s)->pfmemalloc)
#define skb_vlan_tag_present(s) ((s)->vlan)
#define skb_headlen(s) ((s)->len)
#define skb_written(s) ((s)->written && (s)->written < (s)->len ? (s)->written : (s)->len)
#define skb_reserve(s, n) ((s)->data += (n))
#define skb_put(s, n) ((s)->len += (n))
#define skb_put_data(s, p, n) (memcpy((s)->data + (s)->len, p, n), (s)->len += (n))
static struct sk_buff *alloc_skb(u32 len, int gfp);

struct sk_buff_head { struct sk_buff *first, **last; };
#define __skb_queue_head_init(q) ((q)->first = NULL, (q)->last = &(q)->first)
static void __skb_queue_tail(struct sk_buff_head *q, struct sk_buff *skb)
{
	skb->next = NULL;
	*q->last = skb;
	q->last = &skb->next;
}

static struct sk_buff *__skb_dequeue(struct sk_buff_head *q)
{
	struct sk_buff *skb = q->first;

	if (!skb)
		return NULL;
	q->first = skb->next;
	if (!q->first)
		q->last = &q->first;
	return skb;
}

/* A device address names one frame and one use of it. */
#define FRAME_DMA 0x20000000U
static struct sk_buff *frame_at(u32 addr)
{
	struct sk_buff *skb = &frames[(addr - FRAME_DMA) >> 12];

	assert(addr >= FRAME_DMA && skb < frames + FRAMES);
	assert(skb->used && skb->dir && skb->dma == addr);
	return skb;
}

#define MAP_FAILED_DMA ((dma_addr_t)~0U)
#define dma_mapping_error(dev, dma) ((void)(dev), (dma) == MAP_FAILED_DMA)
static u32 map_odds = 40, map_failures, rx_map_failures, wide_maps;
static dma_addr_t dma_map_single(struct device *dev, void *data, u32 size, enum dma_data_direction dir)
{
	u32 i = ((u8 *)data - (u8 *)frames) / sizeof(frames[0]);
	struct sk_buff *skb = &frames[i];

	(void)dev;
	assert(i < FRAMES && skb->used && !skb->dir && data == skb->data);
	if (chance(map_odds)) {
		map_failures++;
		rx_map_failures += dir == DMA_FROM_DEVICE;
		return MAP_FAILED_DMA;
	}
	skb->dma = FRAME_DMA | i << 12 | (++skb->salt & 0x3ff) << 2;
#if WIDE_DMA
	if (dir == DMA_TO_DEVICE && chance(64)) {
		wide_maps++;
		skb->dma |= 1ULL << 32;
	}
#endif
	skb->dir = dir;
	skb->size = size;
	if (dir == DMA_TO_DEVICE) {
		mapped_tx++;
		memcpy(skb->device, data, size < FRAME_ROOM - 64 ? size : FRAME_ROOM - 64);
	} else {
		/* What is read before the unmap has nothing of the frame. */
		assert((u8 *)data + size <= skb->room + sizeof(skb->room));
		mapped_rx++;
		memset(data, 0xa5, 64);
	}
	/* The caller holds no lock while the cache is written back. */
	others();
	return skb->dma;
}

static void unmapping(struct sk_buff *skb);
static void dma_unmap_single(struct device *dev, dma_addr_t dma, u32 size, enum dma_data_direction dir)
{
	struct sk_buff *skb = &frames[(lower_32_bits(dma) - FRAME_DMA) >> 12];

	(void)dev;
	assert(skb < frames + FRAMES && skb->used && skb->dma == dma && skb->dir == dir && skb->size == size);
	unmapping(skb);
	skb->dir = DMA_NONE;
	if (dir == DMA_TO_DEVICE) {
		mapped_tx--;
	} else {
		mapped_rx--;
		memcpy(skb->data, skb->device, size);
	}
}

#define DMA_ATTR_SKIP_CPU_SYNC 1
static void dma_unmap_single_attrs(struct device *dev, dma_addr_t dma, u32 size, enum dma_data_direction dir, u32 attrs)
{
	/* Only a buffer that the device cannot write may skip the caches. */
	assert(dir == DMA_TO_DEVICE && attrs == DMA_ATTR_SKIP_CPU_SYNC);
	dma_unmap_single(dev, dma, size, dir);
}

/* Of a frame that passes through, the device memory lacks only the headers. */
static dma_addr_t dma_map_single_attrs(struct device *dev, void *data, u32 size, enum dma_data_direction dir, u32 attrs)
{
	dma_addr_t dma = dma_map_single(dev, data, size, dir);

	assert(dir == DMA_TO_DEVICE && (!attrs || attrs == DMA_ATTR_SKIP_CPU_SYNC));
	if (attrs && dma != MAP_FAILED_DMA) {
		struct sk_buff *skb = &frames[(lower_32_bits(dma) - FRAME_DMA) >> 12];

		assert(skb_written(skb) < size);
		memset(skb->device, ~skb->data[0], skb_written(skb));
	}
	return dma;
}

static u32 partly_written;
static void dma_sync_single_for_device(struct device *dev, dma_addr_t dma, u32 size, enum dma_data_direction dir)
{
	struct sk_buff *skb = frame_at(lower_32_bits(dma));

	(void)dev;
	if (dir == DMA_FROM_DEVICE) {
		assert(skb->dir == dir && size == skb->size && !memcmp(skb->data, skb->device, size));
		memset(skb->data, 0xa5, 64);
		return;
	}
	assert(dir == DMA_TO_DEVICE && !skb->fetched && size == skb_written(skb));
	memcpy(skb->device, skb->data, size);
	partly_written++;
	others();
}

/* Coherent and managed memory, released in one go like a device does. */
static struct { void *cpu; u32 size; dma_addr_t dma; } blocks[8];
static u32 block_count, next_base = 0x100000;
static void *block(u32 size, dma_addr_t *dma)
{
	u32 i;

	if (chance(4))
		return NULL;
	for (i = 0; i < ARRAY_SIZE(blocks) && blocks[i].cpu; i++)
		;
	assert(i < ARRAY_SIZE(blocks));
	blocks[i].cpu = calloc(1, size);
	assert(blocks[i].cpu);
	blocks[i].size = size;
	blocks[i].dma = next_base;
	next_base += (size + 0xfffU) & ~0xfffU;
	if (next_base > 0x10000000)
		next_base = 0x100000;
#if WIDE_DMA
	if (dma && chance(8))
		blocks[i].dma |= 1ULL << 32;
#endif
	if (dma)
		*dma = blocks[i].dma;
	block_count++;
	return blocks[i].cpu;
}

static void unblock(void *cpu)
{
	u32 i;

	for (i = 0; i < ARRAY_SIZE(blocks) && blocks[i].cpu != cpu; i++)
		;
	assert(cpu && i < ARRAY_SIZE(blocks));
	free(cpu);
	blocks[i].cpu = NULL;
	block_count--;
}

static void unblock_all(void)
{
	u32 i;

	for (i = 0; i < ARRAY_SIZE(blocks); i++)
		if (blocks[i].cpu)
			unblock(blocks[i].cpu);
}

static void dma_free_coherent(struct device *dev, u32 size, void *cpu, dma_addr_t dma)
{
	u32 i;

	(void)dev;
	for (i = 0; i < ARRAY_SIZE(blocks) && blocks[i].cpu != cpu; i++)
		;
	assert(i < ARRAY_SIZE(blocks) && blocks[i].size == size && blocks[i].dma == dma);
	unblock(cpu);
}

#define devm_kzalloc(dev, size, gfp) block(size, NULL)
#define devm_kcalloc(dev, n, size, gfp) block((n) * (size), NULL)
#define devm_kfree(dev, p) unblock(p)
#define dma_alloc_coherent(dev, size, dma, gfp) block(size, dma)
#define dmam_alloc_coherent dma_alloc_coherent
static void (*release_fn)(void *);
static void *release_arg;
static int devm_add_action_or_reset(struct device *dev, void (*fn)(void *), void *arg)
{
	(void)dev;
	if (chance(4)) {
		fn(arg);
		return -ENOMEM;
	}
	release_fn = fn;
	release_arg = arg;
	return 0;
}

#define DECLARE_BITMAP(name, bits) u32 name[(bits) / 32]
#define test_bit(i, map) (!!((map)[(i) / 32] & BIT((i) % 32)))
#define __set_bit(i, map) ((map)[(i) / 32] |= BIT((i) % 32))
static bool __test_and_clear_bit(u32 i, u32 *map)
{
	bool was = test_bit(i, map);

	map[i / 32] &= ~BIT(i % 32);
	return was;
}
/* Only a snapshot of the receive ring clears the whole map. */
static void snapshot(void);
#define bitmap_zero(map, bits) (memset(map, 0, ((bits) + 31) / 32 * 4), snapshot())
static void receiving(void);
#define rcu_read_lock() receiving()
#define rcu_read_unlock() ((void)0)
static void netif_receive_skb_core(struct sk_buff *skb);
