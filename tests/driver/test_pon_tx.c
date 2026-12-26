// SPDX-License-Identifier: GPL-2.0-only
/* Drive the shared transmit ring with random traffic. test_pon_tx.py builds
 * this once with the plain header and once with pon-tx.patch, and compares
 * every line. Neither run models a DMA device, only what the CPU does. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl9607c_data.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef u32 dma_addr_t;
#define U32_MAX UINT32_MAX
#define BIT(n) (1U << (n))
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) 0U
#define is_power_of_2(x) ((x) && !((x) & ((x) - 1)))
#define ETH_ZLEN 60
#define ETH_FRAME_LEN 1514
#define VLAN_ETH_FRAME_LEN 1518
#define ETH_P_REALTEK 0x8899
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88a8
#define VLAN_VID_MASK 0xfff
#define CHECKSUM_PARTIAL 3
#define DMA_TO_DEVICE 1
#define GFP_KERNEL 0
#define NSEC_PER_MSEC 1000000ULL
#define unlikely(x) (x)
#define WARN_ON_ONCE(x) ({ bool bad = !!(x); assert(!bad); bad; })

struct device { int unused; };
struct net_device { bool up, stopped; };
struct sk_buff {
	struct net_device *dev;
	u8 *data;
	u32 len;
	bool gso, tag, nonlinear;
	int ip_summed;
};
struct uf_controller { int unused; };
static struct net_device lower = { .up = true }, pon;
static struct device device;
static bool locked, bottom_half_off = true, map_fails;
static unsigned int uncached, barriers, maps, unmaps, freed, rings, timers, broken;
static u64 clock_ns = 1;

static void look(const volatile void *p);
#define READ_ONCE(x) (look(&(x)), (x))
#define WRITE_ONCE(x, v) ((x) = (v))
#define dma_wmb() (++barriers)
#define dma_rmb() ((void)0)
#define lockdep_assert_held(l) assert(locked)
#define ASSERT_RTNL() ((void)0)
/* Without _bh, whoever calls has to have them off already. */
#define spin_lock(l) (assert(!locked && bottom_half_off), locked = true)
#define spin_unlock(l) (assert(locked), locked = false)
#define spin_lock_bh(l) (assert(!locked), locked = true)
#define spin_unlock_bh(l) (assert(locked), locked = false)
#define skb_is_gso(s) ((s)->gso)
#define skb_vlan_tag_present(s) ((s)->tag)
#define skb_is_nonlinear(s) ((s)->nonlinear)
#define netif_stop_queue(d) ((d)->stopped = true)
#define ktime_get_boottime_ns() (clock_ns)
#define dma_mapping_error(dev, d) ((void)(dev), !(d))
#define devm_kcalloc(dev, n, size, flags) ((void)(dev), calloc(n, size))
#define dmam_alloc_coherent(dev, size, dma, flags) ((void)(dev), *(dma) = 0x1000, calloc(1, size))

static inline u32 get_unaligned_be32(const u8 *p)
{
	return (u32)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static inline u16 get_unaligned_be16(const u8 *p)
{
	return p[0] << 8 | p[1];
}

/* A frame leaves the cache with its mapping. Nothing may look at it again
 * until the ring returns it, so the copy that the CPU sees turns to noise. */
static u8 kept[26];
static void (*on_map)(void);

static dma_addr_t dma_map_single(struct device *dev, u8 *data, u32 len, int dir)
{
	(void)dev; (void)len; (void)dir;
	if (map_fails)
		return 0;
	maps++;
	memcpy(kept, data, sizeof(kept));
#ifdef UF_PATCHED
	memset(data, 0xa5, sizeof(kept));
#endif
	if (on_map)
		on_map();
	return 0x100000 + maps * 2048;
}

static void dma_unmap_single(struct device *dev, dma_addr_t dma, u32 len, int dir)
{
	(void)dev; (void)dma; (void)len; (void)dir;
	unmaps++;
}

/* Here the CPU wrote every frame itself. test_passing.py has the others. */
#define DMA_ATTR_SKIP_CPU_SYNC 1
#define skb_written(s) ((s)->len)
#define dma_map_single_attrs(dev, data, len, dir, attrs) (assert((attrs) == 0), dma_map_single(dev, data, len, dir))
#define dma_sync_single_for_device(dev, dma, len, dir) assert(0)

static void dev_kfree_skb_any(struct sk_buff *skb)
{
	freed++;
	free(skb->data);
	free(skb);
}

struct uf_gmac_tx_port;
static bool uf_gmac_port_live(const struct uf_gmac_tx_port *p);
#include "pon_tx_ring.h"
struct uf_gmac_tx_port {
	struct net_device *ndev;
	struct uf_gmac_tx_ring *ring;
	void *lock;
	int (*kick)(struct uf_gmac_tx_port *, bool);
};
#include "pon_tx_send.h"

static struct uf_gmac_tx_ring ring;
static struct uf_gmac_tx_port port;
static bool alive = true, kick_fails;
static unsigned int kinds[4], codes[256];

static void look(const volatile void *p)
{
	if (ring.desc && (const u8 *)p >= (u8 *)ring.desc &&
	    (const u8 *)p < (u8 *)(ring.desc + ring.count))
		uncached++;
}

static bool uf_gmac_port_live(const struct uf_gmac_tx_port *p) { return p->ndev->up; }
static bool pon_live(struct net_device *dev, u64 t) { return dev == &pon && t && alive; }
static bool pon_receive(struct net_device *d, u32 g, struct sk_buff *s)
{
	(void)d; (void)g; (void)s;
	return false;
}

static int bell(struct uf_gmac_tx_port *p, bool empty)
{
	struct uf_gmac_tx_ring *r = p->ring;

	rings++;
	timers += empty;
	for (u32 i = r->tail; i != r->head; i = (i + 1) & (r->count - 1))
		if (!r->slot[i].skb || (!(r->desc[i].opts1 & BIT(31)) && i == ((r->head - 1) & (r->count - 1))))
			broken++;
	return kick_fails ? -EIO : 0;
}

static u32 seed = 1;
static u32 pick(u32 n)
{
	seed = seed * 1103515245 + 12345;
	return (seed >> 8) % n;
}

static void bind_service(u32 generation)
{
	static const struct uf_service_vlans grants[] = {
		{ .native = 0, .count = 1, .vid = { 600 } },
		{ .native = 1, .count = 0 },
		{ .native = 1, .count = 3, .vid = { 10, 600, 4083 } },
	};

	ring.data = (struct uf_gmac_data_binding){
		.pon = &pon, .live = pon_live, .receive = pon_receive, .timeout_ns = 5000,
		.generation = generation, .sid = generation & 1 ? 87 : 3, .rx_sid = 87,
		.vlans = grants[generation % 3],
	};
}

static u32 generation = 1;
static void revoke(void) { alive = false; }
static void unbind(void) { ring.data = (struct uf_gmac_data_binding){}; }
static void rebind(void) { bind_service(generation + 1); }
static void fail(void) { ring.data.failed = true; }

static struct sk_buff *frame(u32 len, u32 sid)
{
	static const u16 vids[] = { 0, 10, 303, 600, 4083, 4095 };
	static const u16 types[] = { 0x0800, 0x8864, 0x8100, 0x88a8 };
	struct sk_buff *skb = calloc(1, sizeof(*skb));
	u8 *f = skb->data = malloc(len + 32);
	u16 outer = pick(4) ? 0x8100 : types[pick(4)], inner = pick(8) ? 0x0800 : types[pick(4)];
	u32 tci = pick(16) << 12 | vids[pick(2) ? 3 : pick(6)];

	memset(f, 0x5a, len + 32);
	uf_tag_tx(f + 12, sid);
	f[20] = outer >> 8, f[21] = outer;
	f[22] = tci >> 8, f[23] = tci;
	f[24] = inner >> 8, f[25] = inner;
	skb->dev = &lower;
	skb->len = len;
	return skb;
}

static void send(void)
{
	static const u32 lengths[] = { 67, 68, 68, 1522, 1523, 1526, 1527 };
	static void (*const hooks[])(void) = { revoke, unbind, rebind, fail };
	u32 len = pick(4) ? 68 + pick(1455) : lengths[pick(7)];
	u32 sid = pick(16) ? (generation & 1 ? 87 : 3) : pick(128), g = generation;
	struct sk_buff *skb = frame(len, sid);
	bool more = pick(3) == 0, formed;
	const u8 *f;
	struct net_device *dev = &pon;
	unsigned int before = freed, mapped = maps, head = ring.head;
	int err;

	switch (pick(40)) {
	case 0: skb->gso = true; break;
	case 1: skb->tag = true; break;
	case 2: skb->nonlinear = true; break;
	case 3: skb->ip_summed = CHECKSUM_PARTIAL; break;
	case 4: skb->dev = &pon; break;
	case 5: g--; break;
	case 6: g = 0; break;
	case 7: dev = &lower; break;
	case 8: skb->data[12 + pick(8)] ^= 1 << pick(8); break;
	case 9: lower.up = false; break;
	case 10: kick_fails = true; break;
	case 11: on_map = hooks[pick(4)]; break;
	case 12: map_fails = true; break;
	}
	/* The patch refuses a malformed frame before the mapping, so nothing
	 * can go wrong or change during it. Let that happen to the others. */
	f = skb->data;
	formed = get_unaligned_be32(f + 12) == 0x88990420 && len >= 68 && len <= 1526 &&
		 !f[21] && !f[25] && f[24] == 8 && (f[20] == 0x81 || len <= 1522);
	if (!formed) {
		map_fails = false;
		on_map = NULL;
	}
	uncached = barriers = 0;
	err = uf_gmac_data_send(&port, dev, g, skb, more);
	assert(!locked && (err && err != -EIO ? freed == before + 1 : true));
	assert(-err < 256);
	/* Only the name of the refusal differs, for a frame that is both too
	 * long and on a foreign stream. The caller drops it either way. */
	if (err == -EMSGSIZE)
		err = -EACCES;
	codes[-err]++;
	printf("send %d g%u h%u t%u p%u o%u u%u e%u s%u f%u c%u %u %u %u %u r%u %u m%d\n", err, g,
	       ring.head, ring.tail, ring.data_pending, ring.oldest_data, ring.unkicked, ring.was_empty,
	       lower.stopped, ring.data.failed, ring.counts.posted, ring.counts.completed,
	       ring.counts.discarded, ring.counts.busy, ring.counts.faults, rings, timers, more);
	if (head != ring.head) {
		struct uf_gmac_tx_desc *d = &ring.desc[head];

		assert(maps == mapped + 1);
		printf("desc %08x %08x %08x %08x %08x\n", d->opts1, d->addr - maps * 2048,
		       d->opts2, d->opts3, d->opts4);
#ifdef UF_PATCHED
		assert(!uncached && barriers == 1);
#else
		assert(uncached == 1 && barriers == 2);
#endif
		kinds[0]++;
	}
	alive = lower.up = true;
	kick_fails = map_fails = false;
	on_map = NULL;
}

static void copper(void)
{
	struct sk_buff *skb = frame(68, 0);
	bool empty = ring.head == ring.tail;
	int err;

	spin_lock(port.lock);
	err = uf_gmac_tx_post(&ring, skb, NULL);
	if (!err)
		uf_gmac_tx_ring_doorbell(&port, empty);
	spin_unlock(port.lock);
	if (err)
		dev_kfree_skb_any(skb);
	else
		kinds[1]++;
	printf("copper %d h%u r%u %u\n", err, ring.head, rings, timers);
}

static void give_back(u32 n, bool all)
{
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	bool valid, data;
	u64 cookie;

	for (u32 i = ring.tail; n-- && i != ring.head; i = (i + 1) & (ring.count - 1)) {
		ring.desc[i].opts1 &= ~BIT(31);
		if (!all && !pick(60))
			ring.desc[i].addr ^= 4;
		if (!all && !pick(60))
			ring.desc[i].opts3 ^= 1;
	}
	spin_lock(port.lock);
	while ((skb = uf_gmac_tx_reap(&ring, &cookie, &valid, &data, &pass))) {
		kinds[2]++;
		printf("back v%d d%d l%u p%u o%u f%u c%u %u %u\n", valid, data, skb->len, ring.data_pending,
		       ring.oldest_data, ring.data.failed, ring.counts.completed, ring.counts.discarded,
		       ring.counts.faults);
		dev_kfree_skb_any(skb);
	}
	if (lower.stopped && !uf_gmac_tx_lan_full(&ring))
		lower.stopped = false;
	spin_unlock(port.lock);
}

int main(void)
{
	assert(!uf_gmac_tx_alloc(&ring, &device, 16));
	ring.data_limit = 9;
	port = (struct uf_gmac_tx_port){ .ndev = &lower, .ring = &ring, .kick = bell };
	bind_service(generation);
	for (unsigned int i = 0; i < 400000; i++) {
		clock_ns += pick(200);
		switch (pick(12)) {
		case 0: case 1: copper(); break;
		case 2: case 3: give_back(pick(8), false); break;
		case 4: uf_gmac_data_flush(&port); printf("flush u%u r%u\n", ring.unkicked, rings); break;
		default: send();
		}
		/* A lost or failed service returns with the next generation, once
		 * the ring is empty, as in the controller. */
		if (ring.data.failed || ring.data.generation != generation || !pick(500)) {
			ring.data = (struct uf_gmac_data_binding){};
			give_back(16, true);
			assert(ring.head == ring.tail && !ring.data_pending);
			ring.unkicked = ring.was_empty = false;
			bind_service(++generation);
			kinds[3]++;
		}
	}
	give_back(16, true);
	assert(maps == unmaps && !broken);
	fprintf(stderr, "PON transmit ring: %u frames, %u copper, %u returned, %u generations. "
		"Refused: %u stale, %u not granted, %u closed, %u full, %u malformed, %u faults.\n",
		kinds[0], kinds[1], kinds[2], kinds[3], codes[ESTALE], codes[EACCES], codes[ENOLINK],
		codes[EBUSY], codes[EINVAL], codes[EIO]);
	return !(codes[ESTALE] && codes[EACCES] && codes[ENOLINK] && codes[EBUSY] && codes[EINVAL] && codes[EIO]);
}
