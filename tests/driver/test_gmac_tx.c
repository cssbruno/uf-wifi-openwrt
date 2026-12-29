// SPDX-License-Identifier: GPL-2.0-only
/* The transmit path of the Ethernet driver, before and after gmac-tx.patch,
 * against a model of the engine, the timer and NAPI. Both builds must accept,
 * publish, return and count the same frames in the same order.
 *   test_gmac_tx trace     one digest and the work per frame
 *   test_gmac_tx backstop  no completion interrupt, only the timer reclaims */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint32_t dma_addr_t;
typedef int spinlock_t;
typedef int netdev_tx_t;
#define __iomem
#define likely(x) (x)
#define unlikely(x) (x)
#define BIT(n) (1U << (n))
#define U32_MAX UINT32_MAX
#define ETH_ZLEN 60
#define ETH_FRAME_LEN 1514
#define VLAN_ETH_FRAME_LEN 1518
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88a8
#define ETH_P_REALTEK 0x8899
#define VLAN_VID_MASK 0xfff
#define get_unaligned_be16(p) ((u16)((p)[0] << 8 | (p)[1]))
#define get_unaligned_be32(p) ((u32)get_unaligned_be16(p) << 16 | get_unaligned_be16((p) + 2))
#define CHECKSUM_PARTIAL 3
#define NETDEV_TX_OK 0
#define GMAC_IO_CMD 0x1434
#define IO_CMD_TX_POLL BIT(0)
#define TX_RING_SIZE 2048
#define TX_MIN_LEN ETH_ZLEN
#define TX_TIMER_DELAY 1
#define msecs_to_jiffies(ms) ((ms) / 10)
#define DMA_TO_DEVICE 1
#define DMA_ATTR_SKIP_CPU_SYNC 32
#define NSEC_PER_MSEC 1000000ULL
#define container_of(p, type, field) ((type *)((char *)(p) - offsetof(type, field)))
#define lockdep_assert_held(p) assert(*(p))
#define WARN_ON_ONCE(x) ({ assert(!(x)); 0; })
#define lower_32_bits(x) ((u32)(x))
#define upper_32_bits(x) ((u32)((u64)(x) >> 32))
#define clamp(v, low, high) ((v) < (low) ? (low) : (v) > (high) ? (high) : (v))
#define is_power_of_2(n) ((n) && !((n) & ((n) - 1)))

struct device { int unused; };
struct uf_controller { int unused; };
struct net_device;
struct sk_buff {
	struct sk_buff *next, *prev;
	struct net_device *dev;
	u8 *data;
	u32 len, id, ip_summed;
	bool busy;
	u8 room[96];
};
struct sk_buff_head { struct sk_buff *first, *last; };
struct net_device_stats { unsigned long tx_dropped, tx_errors; };
struct timer_list { bool pending; unsigned long expires; };
struct napi_struct { bool scheduled; };
struct net_device {
	struct net_device_stats stats;
	void *priv;
	u64 packets, bytes;
};

/* Every read of a descriptor is an uncached load on the board. */
static struct { u64 reads, syncs, timers, doorbells, stats, frames; } work;
static const void *ring_start, *ring_end;
static void loaded(const volatile void *p)
{
	const void *at = (const void *)p;

	if (at >= ring_start && at < ring_end)
		work.reads++;
}
#define READ_ONCE(x) (*({ const volatile __typeof__(x) *at_ = &(x); loaded(at_); at_; }))
#define WRITE_ONCE(x, v) (*(volatile __typeof__(x) *)&(x) = (v))
#define dma_wmb() (work.syncs++)
#define dma_rmb() (work.syncs++)

static u64 digest = 0xcbf29ce484222325ULL;
static void note(u64 what, u64 value)
{
	digest = (digest ^ what) * 0x100000001b3ULL;
	digest = (digest ^ value) * 0x100000001b3ULL;
}

static unsigned long jiffies = 1000;
static u64 clock_ns = 1000000;
static u64 ktime_get_boottime_ns(void) { return clock_ns; }

static void spin_lock(spinlock_t *l) { assert(!*l); *l = 1; }
static void spin_unlock(spinlock_t *l) { assert(*l); *l = 0; }
#define spin_lock_bh spin_lock
#define spin_unlock_bh spin_unlock

/* Mapping: one live entry per frame, with its address and length. */
static struct { struct sk_buff *skb; u32 len; } mapped[4096];
static u32 mappings;
static dma_addr_t dma_map_single(struct device *dev, void *data, u32 len, int dir)
{
	struct sk_buff *skb = container_of((u8 (*)[96])data, struct sk_buff, room);

	(void)dev;
	assert(dir == DMA_TO_DEVICE && !mapped[skb->id].skb && len == skb->len);
	mapped[skb->id].skb = skb;
	mapped[skb->id].len = len;
	mappings++;
	return 0x01000000 + (skb->id << 12);
}
static int dma_mapping_error(struct device *dev, dma_addr_t dma) { (void)dev; return dma == ~0U; }
static void dma_unmap_single_attrs(struct device *dev, dma_addr_t dma, u32 len, int dir, unsigned long attrs)
{
	u32 id = (dma - 0x01000000) >> 12;

	(void)dev;
	assert(dir == DMA_TO_DEVICE && (!attrs || attrs == DMA_ATTR_SKIP_CPU_SYNC));
	assert(id < 4096 && mapped[id].skb && mapped[id].len == len);
	mapped[id].skb = NULL;
	mappings--;
}
#define dma_unmap_single(dev, dma, len, dir) dma_unmap_single_attrs(dev, dma, len, dir, 0)
/* Here the CPU wrote every frame itself. test_passing.py has the others. */
#define skb_written(s) ((s)->len)
#define dma_map_single_attrs(dev, data, len, dir, attrs) (assert((attrs) == 0), dma_map_single(dev, data, len, dir))
#define dma_sync_single_for_device(dev, dma, len, dir) assert(0)

static void __skb_queue_head_init(struct sk_buff_head *q) { q->first = q->last = NULL; }
static void __skb_queue_tail(struct sk_buff_head *q, struct sk_buff *skb)
{
	skb->next = NULL;
	if (q->last)
		q->last->next = skb;
	else
		q->first = skb;
	q->last = skb;
}
static struct sk_buff *__skb_dequeue(struct sk_buff_head *q)
{
	struct sk_buff *skb = q->first;

	if (skb && !(q->first = skb->next))
		q->last = NULL;
	return skb;
}
static void release(struct sk_buff *skb, int how)
{
	assert(skb->busy && !mapped[skb->id].skb);
	skb->busy = false;
	note(how, skb->id);
}
#define dev_kfree_skb_any(skb) release(skb, 'k')
#define kfree_skb(skb) release(skb, 'k')
#define dev_consume_skb_any(skb) release(skb, 'c')
#define napi_consume_skb(skb, budget) ((void)(budget), release(skb, 'c'))
#define skb_headlen(skb) ((skb)->len)
#define skb_is_nonlinear(skb) false
#define skb_is_gso(skb) false
#define skb_vlan_tag_present(skb) false
static int skb_put_padto(struct sk_buff *skb, u32 len)
{
	if (skb->len < len)
		skb->len = len;
	return 0;
}

static void dev_sw_netstats_tx_add(struct net_device *d, unsigned int packets, unsigned int bytes)
{
	d->packets += packets;
	d->bytes += bytes;
	work.stats++;
}
#define netdev_priv(dev) ((dev)->priv)

static inline bool timer_pending(const struct timer_list *t) { return t->pending; }
static inline void mod_timer(struct timer_list *t, unsigned long at)
{
	if (!t->pending || t->expires != at)
		work.timers++;
	t->pending = true;
	t->expires = at;
}
static inline void add_timer_on(struct timer_list *t, int cpu)
{
	assert(!t->pending && !cpu);
	work.timers++;
	t->pending = true;
}
static inline void timer_delete(struct timer_list *t) { work.timers += t->pending; t->pending = false; }

#include "rtl9607c_data.h"
struct uf_gmac_omcc_tx {
	struct uf_controller *owner;
	u64 epoch, cookie;
	u32 sid, gem;
	bool extended;
	struct uf_gmac_tx_route route;
};
#include "gmac_tx_ring.h"
struct uf_gmac_tx_port {
	struct net_device *ndev;
	struct uf_gmac_tx_ring *ring;
	bool dedicated_pon;
	spinlock_t *lock;
	int (*kick)(struct uf_gmac_tx_port *, bool);
};
static bool uf_gmac_port_live(const struct uf_gmac_tx_port *p) { return p->ndev; }
struct rtl960x_gmac {
	struct net_device *dev;
	u8 *base;
	u32 io_cmd;
	struct uf_gmac_tx_ring tx;
	struct uf_gmac_tx_port management;
	struct napi_struct napi;
	spinlock_t tx_lock;
	struct timer_list tx_timer;
	int rx_cpu;
	unsigned long tx_since;
	bool tx_watching, tx_reported;
};
static unsigned int warnings;
static char message[128];
#define netdev_err(dev, ...) do { \
	assert(!((struct rtl960x_gmac *)netdev_priv(dev))->tx_lock); \
	warnings++; \
	snprintf(message, sizeof(message), __VA_ARGS__); \
} while (0)

/* Nothing here sends from the receive loop. test_rings.py does. */
#define smp_processor_id() 1
static void writel(u32 value, void *at);
static void napi_schedule(struct napi_struct *n) { n->scheduled = true; }
static bool napi_complete_done(struct napi_struct *n, int done) { (void)done; n->scheduled = false; return true; }
static void rtl960x_gmac_unmask_irqs(struct rtl960x_gmac *priv) { (void)priv; }
static int rtl960x_gmac_rx(struct rtl960x_gmac *priv, int budget) { (void)priv; (void)budget; return 0; }
#define timer_container_of(var, t, field) container_of(t, __typeof__(*var), field)
#include "gmac_tx_code.h"

static u8 bus[0x1500];
static struct uf_gmac_tx_desc descriptors[2048];
static struct uf_gmac_tx_slot slots[2048];
static struct device device;
static struct net_device eth, pon;
static struct rtl960x_gmac gmac;
#define G (&gmac)
#define R (&gmac.tx)
static struct uf_controller controller;
static struct sk_buff *pool;
static u32 engine, next_skb;
static u64 cookies, finished_cookies;
static bool pon_up = true;

/* The doorbell. The engine stops at the first descriptor that it does not
 * own. Everything published so far must be complete in memory. */
static void writel(u32 value, void *at)
{
	u32 i;

	assert(at == bus + GMAC_IO_CMD && value == (G->io_cmd | IO_CMD_TX_POLL) && G->tx_lock);
	work.doorbells++;
	for (i = engine; i != R->head; i = (i + 1) % R->count) {
		const struct uf_gmac_tx_desc *d = &descriptors[i];
		const struct sk_buff *skb = slots[i].skb;

		assert(d->opts1 == (0xb0800000U | skb->len | (i == R->count - 1 ? BIT(30) : 0)) || !(d->opts1 >> 31));
		assert(d->addr == slots[i].dma && !d->opts4);
		assert(slots[i].cookie ? d->opts2 && d->opts3 : !d->opts2 && !d->opts3);
	}
	note('D', R->head);
}

static u32 state = 0x2545f491;
static u32 rnd(u32 n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

/* Hand back up to n frames, in order, as the engine does. Now and then it
 * damages the descriptor of a PON frame, which reclaim must notice. */
static void transmit(u32 n)
{

	for (; n && engine != R->head && descriptors[engine].opts1 >> 31; n--) {
		struct uf_gmac_tx_desc *d = &descriptors[engine];

		if ((slots[engine].cookie || slots[engine].generation) && !rnd(200))
			switch (rnd(5)) {
			case 0: d->addr ^= 4; break;
			case 1: d->opts1 ^= 1; break;
			case 2: d->opts2 ^= 1; break;
			case 3: d->opts3 ^= 1; break;
			case 4: d->opts4 ^= 1; break;
			}
		d->opts1 &= ~BIT(31);
		engine = (engine + 1) % R->count;
	}
}

static bool live(struct net_device *dev, u64 now) { (void)now; return dev == &pon && pon_up; }
static bool receive(struct net_device *dev, u32 generation, struct sk_buff *skb)
{
	(void)dev; (void)generation; (void)skb;
	return false;
}
static int complete(struct uf_controller *c, u64 cookie, bool ok)
{
	assert(c == &controller && cookie == ++finished_cookies);
	note('O', ok);
	return 0;
}

static struct sk_buff *frame(u32 len, bool to_pon)
{
	struct sk_buff *skb = &pool[next_skb];

	if (skb->busy)
		return NULL;
	next_skb = (next_skb + 1) % 4096;
	skb->busy = true;
	skb->dev = &eth;
	skb->data = skb->room;
	skb->len = len;
	memset(skb->room, 0, sizeof(skb->room));
	uf_tag_tx(skb->room + 12, 9);
	if (!to_pon)
		skb->room[15] = 2;
	skb->room[20] = 8;
	return skb;
}

static void poll(void)
{
	if (!G->napi.scheduled)
		return;
	rtl960x_gmac_poll(&G->napi, 64);
}

static void tick(void)
{
	jiffies++;
	clock_ns += 10 * NSEC_PER_MSEC;
	if (G->tx_timer.pending && G->tx_timer.expires <= jiffies) {
		G->tx_timer.pending = false;
		rtl960x_gmac_tx_timer(&G->tx_timer);
	}
}

/* Frames that the engine was told about, with nobody to reclaim them if
 * their interrupt is lost. */
static u32 gaps;
static void watched(void)
{
	if (R->head != R->tail && !R->unkicked && !G->tx_timer.pending && !G->napi.scheduled)
		gaps++;
}

static void lan(u32 len, bool misrouted)
{
	struct sk_buff *skb = frame(len, misrouted);
	int rc;

	if (!skb)
		return;
	rc = rtl960x_gmac_start_xmit(skb, &eth);
	/* No queue above the ring takes a frame back. */
	assert(rc == NETDEV_TX_OK);
	work.frames++;
	watched();
}

static void upstream(u32 len, bool more)
{
	struct sk_buff *skb = frame(len, true);

	if (!skb)
		return;
	note('P', (u32)uf_gmac_data_send(&G->management, &pon, 7, skb, more));
	work.frames++;
	if (!more)
		watched();
}

static void omci(void)
{
	struct sk_buff *skb = frame(48, false);
	struct uf_gmac_omcc_tx tx = { .owner = &controller, .epoch = 5, .sid = 64, .gem = 427, .cookie = cookies + 1 };
	bool empty = R->head == R->tail;
	int err;

	if (!skb)
		return;
	assert(!uf_gmac_mgmt_tx(&tx.route, 64));
	spin_lock(&G->tx_lock);
	err = uf_gmac_tx_post(R, skb, &tx);
	if (!err)
		uf_gmac_tx_ring_doorbell(&G->management, empty);
	spin_unlock(&G->tx_lock);
	note('M', (u32)err);
	if (err)
		release(skb, 'b');
	else
		cookies++;
}

static void setup(void)
{
	G->tx = (struct uf_gmac_tx_ring){
		.dev = &device, .desc = descriptors, .slot = slots, .count = 2048, .data_limit = 512,
	};
	descriptors[2047].opts1 = BIT(30);
	eth.priv = G;
	G->dev = &eth;
	G->base = bus;
	G->io_cmd = 0x40000030;
	G->management = (struct uf_gmac_tx_port){
		.ndev = &eth, .ring = R, .dedicated_pon = true, .lock = &G->tx_lock, .kick = rtl960x_gmac_kick,
	};
	R->omcc = (struct uf_gmac_omcc_binding){
		.owner = &controller, .complete = complete, .epoch = 5, .sid = 64, .gem = 427,
	};
	R->data = (struct uf_gmac_data_binding){
		.pon = &pon, .live = live, .receive = receive, .generation = 7, .sid = 9,
		.timeout_ns = 10000 * NSEC_PER_MSEC, .vlans = { .native = 1 },
	};
#ifdef UF_GMAC_DATA_FEW
	/* Only the cost per frame is compared here, so leave the whole share. */
	R->data.room = R->data_limit;
#endif
	ring_start = descriptors;
	ring_end = descriptors + 2048;
	pool = calloc(4096, sizeof(*pool));
	assert(pool);
	for (u32 i = 0; i < 4096; i++)
		pool[i].id = i;
}

static void settle(void)
{
	transmit(4096);
	napi_schedule(&G->napi);
	poll();
	assert(R->head == R->tail && !R->pending && !R->data_pending && !mappings);
	assert(cookies == finished_cookies && R->counts.posted == R->counts.completed + R->counts.discarded);
}

/* Mixed traffic with phases that starve the engine until the ring is full. */
static void trace(void)
{
	u32 step, phase = 0;

	for (step = 0; step < 400000; step++) {
		if (!(step & 4095))
			phase = rnd(4);
		if (!rnd(5000))
			pon_up = !pon_up;
		if (!rnd(500))
			R->data.failed = false; /* as a new service would */
		switch (rnd(16)) {
		case 0 ... 8: {
			bool misroute = !rnd(500);

			lan(20 + rnd(1500), misroute);
			break;
		}
		case 9 ... 11: {
			bool tagged = rnd(2);

			upstream(68 + rnd(1455), tagged);
			break;
		}
		case 12: if (!rnd(8)) omci(); break;
		default:
			transmit(phase == 3 ? 1 : 1 + rnd(phase == 2 ? 8 : 40));
			/* Without the interrupt, the sender itself reclaims in time. */
			if (rnd(phase ? 8 : 400) < (phase ? 7 : 1)) {
				napi_schedule(&G->napi);
				poll();
			}
		}
	}
	uf_gmac_data_flush(&G->management);
	settle();
	note('N', eth.packets);
	note('B', eth.bytes);
	note('E', eth.stats.tx_errors + eth.stats.tx_dropped);
	note('C', R->counts.completed);
	note('X', R->counts.discarded);
	note('F', R->counts.faults);
	/* Many frames found the ring full. */
	assert(eth.stats.tx_dropped > 1000);
	printf("gaps=%u\ntrace %016llx sent=%llu dropped=%lu pon=%u/%u busy=%u omci=%llu\n",
	       gaps, (unsigned long long)digest, (unsigned long long)eth.packets, eth.stats.tx_dropped,
	       R->counts.completed, R->counts.discarded, R->counts.busy, (unsigned long long)cookies);
}

/* Then Ethernet frames alone, one per poll, to count the work of each. */
static void count(void)
{
	u32 i;

	memset(&work, 0, sizeof(work));
	for (i = 0; i < 10000; i++) {
		lan(1522, false);
		transmit(1);
		napi_schedule(&G->napi);
		poll();
	}
	printf("work reads=%llu syncs=%llu timers=%llu doorbells=%llu per=%u\n", (unsigned long long)work.reads,
	       (unsigned long long)work.syncs, (unsigned long long)work.timers, (unsigned long long)work.doorbells, i);
}

static void backstop(void)
{
	u32 round, i, wait, longest = 0;

	/* A poll empties the ring in the middle of a PON batch, and the timer
	 * runs out. The end of the batch must arm it again. */
	lan(1522, false);
	upstream(1522, true);
	transmit(2);
	for (i = 0; i < 3; i++) {
		tick();
		napi_schedule(&G->napi);
		poll();
	}
	assert(R->head == R->tail && !G->tx_timer.pending && R->unkicked);
	upstream(1522, false);
	assert(G->tx_timer.pending);
	for (round = 0; round < 4000; round++) {
		u32 n = 1 + rnd(rnd(20) ? 4 : 2100);

		for (i = 0; i < n; i++) {
			if (rnd(4))
				lan(1522, false);
			else
				upstream(1522, rnd(2));
			/* An unrelated receive interrupt may poll at any point. */
			if (!rnd(8)) {
				transmit(rnd(4));
				napi_schedule(&G->napi);
				poll();
			}
			if (!rnd(6))
				tick();
			if (rnd(2))
				poll();
		}
		uf_gmac_data_flush(&G->management);
		watched();
		transmit(4096);
		for (wait = 0; R->head != R->tail; wait++) {
			assert(wait < 3);
			tick();
			poll();
		}
		if (wait > longest)
			longest = wait;
	}
	settle();
	/* An idle ring must not keep the timer running. */
	for (i = 0; i < 3; i++) {
		tick();
		poll();
	}
	assert(!G->tx_timer.pending && !G->napi.scheduled && !gaps);
	printf("backstop sent=%llu longest=%u\n", (unsigned long long)eth.packets, longest);
}

static void stalled(void)
{
	/* Start across a tick wrap. An ordinary slow completion must cancel the
	 * watch even when the ring does not empty. */
	jiffies = ~0UL - 100;
	lan(1522, false);
	lan(1522, false);
	tick();
	poll();
	for (unsigned int i = 0; i < 199; i++) {
		tick();
		poll();
	}
	assert(!warnings && mappings == 2);
	transmit(1);
	tick();
	poll();
	assert(!warnings && mappings == 1 && eth.packets == 1);
	for (unsigned int i = 0; i < 600; i++) {
		tick();
		poll();
		assert(warnings == (i >= 199));
	}
	assert(strstr(message, "GMAC TX") && strstr(message, "pending=1"));
	assert(mappings == 1 && G->tx_timer.pending);
	settle();
	lan(1522, false);
	for (unsigned int i = 0; i < 202; i++) {
		tick();
		poll();
	}
	assert(warnings == 2);
	settle();
	assert(eth.packets == 3 && !eth.stats.tx_dropped && !eth.stats.tx_errors);
	puts("GMAC TX: one warning per stall and all three frames reclaimed");
}

int main(int argc, char **argv)
{
	assert(argc == 2);
	setup();
	if (!strcmp(argv[1], "stall")) {
		stalled();
	} else if (!strcmp(argv[1], "backstop")) {
		backstop();
	} else {
		trace();
		count();
	}
	return 0;
}
