// SPDX-License-Identifier: GPL-2.0-only
/* Long random runs of the rings that Ethernet, PON data and OMCI share. A
 * model of the engine takes descriptors in order, returns them in any order
 * and keeps its own copy of each frame. A second model predicts what the
 * driver must do with each frame, and all counters. With UF_DRIVER the real
 * open, stop, transmit and NAPI code runs, otherwise a small owner. */
#include "test_rings.h"
#define UF_GMAC_SHARED_BODY
#include "dma_code.h"
#include "rtl9607c_gmac_irq.h"
#include "rtl9607c_gmac_rx.h"

#define OWN BIT(31)
#define LAST BIT(30)
#define WHOLE (BIT(29) | BIT(28))
#define INFLIGHT 6U
enum { LAN, PON, OMCI, KINDS };

static struct device dma_device;
static const u8 address[6] = { 2, 0, 0, 0, 0, 1 };
static struct net_device conduit = {
	.name = "eth0", .present = true, .reg_state = NETREG_REGISTERED, .dev_addr = address,
};
static struct net_device pon0 = { .name = "pon0" };
static struct uf_controller { u32 id; } controllers[2] = { { 1 }, { 2 } };

/* The device side. */
struct wire { u8 kind; u32 id, len, epoch, sid; bool good, done; };
enum { RX_BAD, RX_LAN, RX_PON };
static struct {
	bool on, awake, quiet, second;
	u32 command, stall;
	u32 tx_next, tx_fly[INFLIGHT], tx_count;
	u32 rx_next, rx_fly[INFLIGHT], rx_count;
	struct wire slot[1024];
	u8 log[2048]; /* kinds in ring order, until NAPI has taken them */
	u32 log_in, log_out, rx_id;
	u32 last[KINDS], sent[KINDS];
	u16 isr, imr;
	u32 isr1, imr0;
	u32 words[0x2000 / 4];
} hw;

static void hw_command(u32 value);
static u32 rung;	/* doorbells from inside the poll */

/* The processor of the running code. NAPI has the first one. */
static int processor = 1;
#define smp_processor_id() processor

#ifdef UF_DRIVER
/* The registers as the driver sees them. */
struct regmap { u32 bits; };
struct regmap_config { const char *name; int reg_bits, val_bits, reg_stride; };
struct reset_control { int unused; };
typedef int irqreturn_t;
enum { IRQ_NONE, IRQ_HANDLED };
#define IFF_PROMISC 1
#define IFF_ALLMULTI 2
#include "gmac_registers.h"
enum rx1_test {
	NORMAL, ZERO_READ, LOST_BIT, BAD_READ,
	BAD_WRITE, START_ERROR, START_LOST, START_READ_ERROR, MASK_ERROR, RING_MASK_ERROR,
};
static enum rx1_test rx1_test;
static int regmap_write(struct regmap *map, u32 reg, u32 v)
{
	assert(reg < 0x2000 && !(reg % (map->bits / 8)));
	if (v && ((reg == GMAC_IO_CMD1 && rx1_test == BAD_WRITE) ||
		  (reg == GMAC_IO_CMD && rx1_test == START_ERROR) ||
		  (reg == GMAC_IMR && rx1_test == MASK_ERROR) ||
		  (reg == GMAC_IMR0 && rx1_test == RING_MASK_ERROR)))
		return -EIO;
	if (v && reg == GMAC_IO_CMD && rx1_test == START_LOST)
		return 0; /* The write reported success but never reached the engine. */
	if (map->bits == 16) {
		if (reg == GMAC_ISR)
			hw.isr &= ~v;
		else if (reg == GMAC_IMR)
			hw.imr = v;
		return 0;
	}
	hw.words[reg / 4] = v;
	if (reg == GMAC_IO_CMD)
		hw_command(v);
	else if (reg == GMAC_ISR1)
		hw.isr1 &= ~v;
	else if (reg == GMAC_IMR0)
		hw.imr0 = v;
	return 0;
}

static int regmap_read(struct regmap *map, u32 reg, u32 *v)
{
	if (map->bits == 16)
		*v = reg == GMAC_ISR ? hw.isr : reg == GMAC_IMR ? hw.imr : 0;
	else
		*v = reg == GMAC_ISR1 ? hw.isr1 : reg == GMAC_IMR0 ? hw.imr0 : hw.words[reg / 4];
	if (reg == GMAC_IO_CMD && *v && rx1_test == START_READ_ERROR)
		return -ETIMEDOUT;
	if (reg == GMAC_IO_CMD1 && *v) {
		if (rx1_test == BAD_READ)
			return -EIO;
		if (rx1_test == ZERO_READ || (rx1_test == LOST_BIT && hw.on))
			*v &= ~IO_CMD1_RX_RING1;
	}
	return 0;
}

static int regmap_update_bits(struct regmap *map, u32 reg, u32 mask, u32 v)
{
	u32 old;

	regmap_read(map, reg, &old);
	return regmap_write(map, reg, (old & ~mask) | v);
}
#define regmap_set_bits(map, reg, bits) regmap_update_bits(map, reg, bits, bits)
#define regmap_clear_bits(map, reg, bits) regmap_update_bits(map, reg, bits, 0)
static u8 window[0x2000];
static struct regmap map16 = { 16 }, map32 = { 32 };
/* The interrupt path skips the regmap. Only these registers may. */
static void writel(u32 v, u8 *at)
{
	assert(at == window + GMAC_IO_CMD || at == window + GMAC_ISR1);
	regmap_write(&map32, at - window, v);
}

static void writew(u16 v, u8 *at)
{
	assert(at == window + GMAC_IMR || at == window + GMAC_ISR);
	regmap_write(&map16, at - window, v);
}

static u32 readl(const u8 *at)
{
	assert(at == window + GMAC_ISR1);
	return hw.isr1;
}

static u16 readw(const u8 *at)
{
	assert(at == window + GMAC_ISR);
	return hw.isr;
}

static struct { int (*fn)(int, void *); void *ctx; } irq_line;
static int request_irq(int irq, int (*fn)(int, void *), int flags, const char *name, void *ctx)
{
	(void)irq, (void)flags, (void)name;
	assert(!irq_line.fn);
	if (chance(4))
		return -EBUSY;
	irq_line.fn = fn;
	irq_line.ctx = ctx;
	return 0;
}

static void free_irq(int irq, void *ctx)
{
	(void)irq;
	others();
	assert(irq_line.fn && irq_line.ctx == ctx);
	irq_line.fn = NULL;
}
static void napi_disable(struct napi_struct *n);
static u32 pad_failures;
static int skb_put_padto(struct sk_buff *skb, u32 len)
{
	if (skb->len >= len)
		return 0;
	if (chance(8)) {
		pad_failures++;
		free_skb(skb);
		return -ENOMEM;
	}
	memset(skb->data + skb->len, 0, len - skb->len);
	skb->len = len;
	return 0;
}

static struct sk_buff *netdev_alloc_skb(struct net_device *dev, u32 len);
static struct sk_buff *napi_alloc_skb(struct napi_struct *napi, u32 len);
/* A bare buffer is the room of a frame, and the skb around it comes later. */
#define NET_SKB_PAD 64
#define SMP_CACHE_BYTES 32
#define SKB_HEAD_ALIGN(x) ((((x) + 31) & ~31) + 256)
#define BUILD_BUG_ON(x) _Static_assert(!(x), "layout")
#define virt_to_page(p) ((u8 *)(p))
#define offset_in_page(p) 0
#define buffer_frame(buf) ((buf) ? container_of((u8 *)(buf), struct sk_buff, room[0]) : NULL)
#define skb_free_frag(buf) free_skb(buffer_frame(buf))
static void *bare(struct sk_buff *skb, u32 size)
{
	assert(size >= NET_SKB_PAD + 1600);
	return skb ? skb->room : NULL;
}
#define napi_alloc_frag_align(size, align) bare(napi_alloc_skb(&priv->napi, RX_BUF_SIZE), size)
#define netdev_alloc_frag_align(size, align) bare(netdev_alloc_skb(priv->dev, RX_BUF_SIZE), size)
static dma_addr_t dma_map_page(struct device *dev, u8 *buf, u32 offset, u32 size, enum dma_data_direction dir)
{
	assert(offset == NET_SKB_PAD);
	buffer_frame(buf)->data = buf + offset;
	return dma_map_single(dev, buf + offset, size, dir);
}
#define dma_unmap_page dma_unmap_single
static void dma_sync_single_for_cpu(struct device *dev, dma_addr_t dma, u32 size, enum dma_data_direction dir)
{
	struct sk_buff *skb = frame_at(lower_32_bits(dma));

	assert(dir == DMA_FROM_DEVICE && dir == skb->dir && size == skb->size);
	memcpy(skb->data, skb->device, size);
}
static void net_prefetch(const u8 *p)
{
	/* A line fetched while the device owns the buffer could go stale. */
	const struct sk_buff *skb = &frames[(p - (u8 *)frames) / sizeof(frames[0])];

	assert(skb->used && !skb->dir && p == skb->room + NET_SKB_PAD + NET_IP_ALIGN);
}
static struct sk_buff *napi_build_skb(void *buf, u32 size);
#define __skb_put skb_put
static u16 eth_type_trans(struct sk_buff *skb, struct net_device *dev);
#define LIST_HEAD(name) struct list_head name = { &name, &name }
/* Only the stack looks at the hash. */
#define rtl960x_gmac_rx_hash(priv, skb) assert(!(skb)->dir && (skb)->len >= 60)
#define INIT_LIST_HEAD(l) ((l)->next = (l)->prev = (l))
static void list_add_tail(struct list_head *n, struct list_head *head)
{
	n->prev = head->prev;
	n->next = head;
	head->prev->next = n;
	head->prev = n;
}
static void netif_receive_skb_list(struct list_head *ready);
#define this_cpu_ptr(p) (p)
#define u64_stats_update_begin(s) assert(!(*(s))++)
#define u64_stats_update_end(s) assert(!--(*(s)))
#define u64_stats_add(p, v) (*(p) += (v))
static void *netdev_priv(struct net_device *dev);
#include "gmac_code.h"
#else
static u32 pad_failures;
/* A small owner of the same rings, for a computer without OpenWrt's driver.
 * It keeps the driver's names. The ring sizes change from run to run. */
#define RX_BUF_SIZE 1600U
#define RX_MAX_FRAME_LEN 1598U
struct rtl960x_gmac {
	struct net_device *dev;
	struct napi_struct napi;
	struct sk_buff *rx_skb[1024];
	dma_addr_t rx_buf_dma[1024];
	u32 rx_head, io_cmd;
	struct uf_gmac_tx_ring tx;
	struct uf_gmac_tx_port management;
	spinlock_t tx_lock;
	struct timer_list tx_timer;
};
static struct rtl960x_gmac gm;
static void napi_disable(struct napi_struct *n);
static struct sk_buff *netdev_alloc_skb(struct net_device *dev, u32 len);
static struct sk_buff *napi_alloc_skb(struct napi_struct *napi, u32 len);
static void napi_gro_receive(struct napi_struct *napi, struct sk_buff *skb);

static int rtl960x_gmac_read_ring(struct uf_gmac_tx_port *p, enum uf_gmac_field f, u32 *v)
{
	u32 n = p->ingress.count - 1;
	const u32 words[UF_GMAC_FIELDS] = {
		hw.command, 0x30010000, 0xa, 0, p->ingress.base,
		(n & 0xff) << 8 | n >> 8, (n & 0xff) << 24 | (n >> 8) << 4, p->ring->base,
	};

	*v = words[f];
	return 0;
}

static int rtl960x_gmac_kick(struct uf_gmac_tx_port *p, bool empty)
{
	lockdep_assert_held(p->lock);
	if (!gm.io_cmd)
		return -ENETDOWN;
	if (empty)
		mod_timer(&gm.tx_timer, jiffies + 10);
	hw_command(gm.io_cmd | 1);
	return 0;
}

static void reclaim(struct sk_buff_head *finished)
{
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	bool valid, data;
	u64 cookie;

	while ((skb = uf_gmac_tx_reap(&gm.tx, &cookie, &valid, &data, &pass))) {
		if (!cookie && !data) {
			if (valid)
				conduit.sw_tx++;
			else
				conduit.stats.tx_errors++;
		}
		__skb_queue_tail(finished, skb);
	}
}

static int rtl960x_gmac_start_xmit(struct sk_buff *skb, struct net_device *dev)
{
	struct sk_buff_head finished;
	struct sk_buff *old;
	bool full, empty;
	dma_addr_t dma;
	int err = 0;

	if (uf_gmac_targets_pon(skb->data, skb->len) || uf_gmac_tx_map(&dma_device, skb, &dma))
		goto drop;
	__skb_queue_head_init(&finished);
	spin_lock(&gm.tx_lock);
	if (uf_gmac_lan_space(gm.tx.head, gm.tx.tail, gm.tx.count, gm.tx.pending,
			      !!gm.tx.omcc.owner) < gm.tx.count / 4)
		reclaim(&finished);
	full = uf_gmac_tx_lan_full(&gm.tx);
	if (!full) {
		empty = gm.tx.head == gm.tx.tail;
		err = uf_gmac_tx_place(&gm.tx, skb, dma, NULL, 0, 0);
		if (!err)
			uf_gmac_tx_ring_doorbell(&gm.management, empty);
	}
	spin_unlock(&gm.tx_lock);
	while ((old = __skb_dequeue(&finished)))
		free_skb(old);
	if (!full && !err)
		return NETDEV_TX_OK;
	dma_unmap_single(&dma_device, dma, skb->len, DMA_TO_DEVICE);
drop:
	dev->stats.tx_dropped++;
	free_skb(skb);
	return NETDEV_TX_OK;
}

static int receive(int budget)
{
	int done, len;

	for (done = 0; done < budget; done++) {
		u32 i = gm.rx_head;
		struct sk_buff *skb = gm.rx_skb[i], *fresh;
		struct uf_gmac_rx words;
		dma_addr_t dma;

		len = uf_gmac_ingress_done(&words, &gm.management.ingress, i, gm.rx_buf_dma[i], RX_MAX_FRAME_LEN);
		if (len == -EAGAIN)
			break;
		if (len < ETH_ZLEN + ETH_FCS_LEN) {
			conduit.stats.rx_errors++;
			goto again;
		}
		fresh = napi_alloc_skb(&gm.napi, RX_BUF_SIZE);
		if (!fresh) {
			conduit.stats.rx_dropped++;
			goto again;
		}
		skb_reserve(fresh, -NET_IP_ALIGN);
		dma = dma_map_single(&dma_device, fresh->data, RX_BUF_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(&dma_device, dma)) {
			free_skb(fresh);
			conduit.stats.rx_dropped++;
			goto again;
		}
		dma_unmap_single(&dma_device, gm.rx_buf_dma[i], RX_BUF_SIZE, DMA_FROM_DEVICE);
		skb_reserve(skb, 2);
		skb_put(skb, len - ETH_FCS_LEN);
		if (!uf_gmac_ingress_receive(&gm.management, i, skb)) {
			conduit.tstats->rx_packets++;
			napi_gro_receive(&gm.napi, skb);
		}
		gm.rx_skb[i] = fresh;
		gm.rx_buf_dma[i] = dma;
again:
		uf_gmac_ingress_rearm(&gm.management, i, gm.rx_buf_dma[i], RX_BUF_SIZE);
		gm.rx_head = (i + 1) % gm.management.ingress.count;
	}
	return done;
}

static void unmask(bool on)
{
	hw.imr = on ? 0xffff : 0;
	hw.imr0 = on;
}

static int rtl960x_gmac_poll(struct napi_struct *napi, int budget)
{
	struct sk_buff_head finished;
	struct sk_buff *skb;
	int done;

	__skb_queue_head_init(&finished);
	spin_lock(&gm.tx_lock);
	reclaim(&finished);
	if (gm.tx.tail != gm.tx.head)
		mod_timer(&gm.tx_timer, jiffies + 10);
	else
		timer_delete(&gm.tx_timer);
	spin_unlock(&gm.tx_lock);
	while ((skb = __skb_dequeue(&finished)))
		free_skb(skb);
	done = receive(budget);
	if (done < budget && napi_complete_done(napi, done))
		unmask(true);
	return done;
}

static void rtl960x_gmac_tx_timer(struct timer_list *t)
{
	(void)t;
	napi_schedule(&gm.napi);
}

static void drop_buffers(void)
{
	u32 i;

	for (i = 0; i < gm.management.ingress.count; i++) {
		if (!gm.rx_skb[i])
			continue;
		dma_unmap_single(&dma_device, gm.rx_buf_dma[i], RX_BUF_SIZE, DMA_FROM_DEVICE);
		free_skb(gm.rx_skb[i]);
		gm.rx_skb[i] = NULL;
	}
}

static int rtl960x_gmac_open(struct net_device *dev)
{
	u32 i;

	for (i = 0; i < gm.management.ingress.count; i++) {
		struct sk_buff *skb = netdev_alloc_skb(dev, RX_BUF_SIZE);
		dma_addr_t dma = MAP_FAILED_DMA;

		if (skb)
			dma = dma_map_single(&dma_device, skb->data, RX_BUF_SIZE, DMA_FROM_DEVICE);
		if (dma_mapping_error(&dma_device, dma)) {
			free_skb(skb);
			drop_buffers();
			return -ENOMEM;
		}
		gm.rx_skb[i] = skb;
		gm.rx_buf_dma[i] = dma;
		uf_gmac_ingress_rearm(&gm.management, i, dma, RX_BUF_SIZE);
	}
	gm.rx_head = 0;
	napi_enable(&gm.napi);
	hw_command(0x40000030);
	spin_lock_bh(&gm.tx_lock);
	gm.io_cmd = 0x40000030;
	spin_unlock_bh(&gm.tx_lock);
	unmask(true);
	netif_start_queue(dev);
	netif_carrier_on(dev);
	return 0;
}

static int rtl960x_gmac_stop(struct net_device *dev)
{
	netif_stop_queue(dev);
	netif_carrier_off(dev);
	spin_lock_bh(&gm.tx_lock);
	gm.io_cmd = 0;
	spin_unlock_bh(&gm.tx_lock);
	hw_command(0);
	settle_time();
	napi_disable(&gm.napi);
	unmask(false);
	timer_delete_sync(&gm.tx_timer);
	uf_gmac_tx_discard_fenced(&gm.tx);
	drop_buffers();
	return 0;
}
#endif
#ifdef UF_DRIVER
static struct rtl960x_gmac gm;
static void *netdev_priv(struct net_device *dev)
{
	assert(dev == &conduit);
	return &gm;
}

int uf_rx2_before_stop(struct uf_gmac_tx_port *p, const struct uf_gmac_irq_ref *ref)
{
	assert(uf_gmac_irq_live(ref, p, gm.irq));
	return chance(4) ? -EIO : 0;
}
#endif

/* The frame around the buffer in a slot, and the one that NAPI looks at. */
#ifdef UF_DRIVER
static struct sk_buff *building;
static struct sk_buff *slot_frame(u32 i) { return buffer_frame(gm.rx_buf[i]); }
static const struct sk_buff *received(void) { return building; }
#else
static struct sk_buff *slot_frame(u32 i) { return gm.rx_skb[i]; }
static const struct sk_buff *received(void) { return gm.rx_skb[gm.rx_head]; }
#endif

/* The expected state. A list holds the frames that the ring owns. */
struct list { struct sk_buff *f[FRAMES]; u32 in, out; };
static struct model {
	bool bound, live, failed, closed;
	u64 moved;
	u32 generation, rx_sid, tx_sid, timeout;
	bool native;
	struct uf_gmac_data_counts data;
	struct uf_gmac_rx_counts rx;
	u32 rx_errors, rx_dropped, rx_lan, tx_dropped, tx_lan;
	struct uf_controller *owner;
	u64 session, cookie, due;
	bool due_ok, ill, extended;
	u32 omcc_sid;
	struct sk_buff *hand; /* mapped by pon0, not yet in the ring */
} m;
static struct list pending[KINDS];
static u32 epoch, serials[KINDS], delivered;
/* The second receive ring, for OMCI only, in memory of its own. */
static struct {
	struct uf_gmac_omcc_rx *r;
	u32 next, full, id, taken, dropped, damaged;
	u32 ids[256];
	bool late, broken;
} second;
static bool raced[1024], accept_next, accepting, changing, settling;
static u32 depth, classify, moves, cut;
static u64 offered;
static struct uf_pon_service served;
static struct {
	u32 steps, opens, stops, failed_opens, tx_laps, rx_laps, full, refused, lost, late, reordered, binds,
	    snapshots, stale, missed, lost_irqs, timers, expired, overruns, corrupt, revoked, cut, batches, nested, settled, late_bells, forwarded, rung, lan, posted, answers, accepted;
} seen;

static u32 owned(const struct list *l) { return l->in - l->out; }
static void push(struct list *l, struct sk_buff *skb)
{
	assert(owned(l) < FRAMES);
	l->f[l->in++ % FRAMES] = skb;
}

/* ---- The engine ---- */

static void tx_fetch(void)
{
	struct uf_gmac_tx_desc *d = &gm.tx.desc[hw.tx_next];
	u32 word = d->opts1, len = word & 0xfff, i;
	struct sk_buff *skb;

	if (hw.tx_count == INFLIGHT)
		return;
	if (!(word & OWN)) {
		hw.awake = false;
		return;
	}
	for (i = 0; i < hw.tx_count; i++)
		assert(hw.tx_fly[i] != hw.tx_next);
	skb = frame_at(d->addr);
	assert(skb->dir == DMA_TO_DEVICE && !skb->fetched && skb->size == len && len);
	assert(!memcmp(skb->device, skb->data, len));
	assert((word & 0xbffff000U) == 0xb0800000U && !d->opts4);
	assert(d->opts2 == (skb->kind == OMCI ? 0x80200000U : 0));
	assert(d->opts3 == (skb->kind == OMCI ? 0xb00000U | m.omcc_sid : 0));
	/* Nobody overtakes within one source. */
	assert((s32)(skb->serial - hw.last[skb->kind]) > 0);
	hw.last[skb->kind] = skb->serial;
	skb->fetched = true;
	hw.sent[skb->kind]++;
	hw.tx_fly[hw.tx_count++] = hw.tx_next;
	hw.tx_next = word & LAST ? 0 : hw.tx_next + 1;
	assert(hw.tx_next < gm.tx.count);
	if (!hw.tx_next)
		seen.tx_laps++;
}

static void tx_finish(void)
{
	u32 n, i;
	struct uf_gmac_tx_desc *d;
	struct sk_buff *skb;

	if (!hw.tx_count)
		return;
	n = rnd() % hw.tx_count;
	seen.reordered += !!n;
	i = hw.tx_fly[n];
	memmove(&hw.tx_fly[n], &hw.tx_fly[n + 1], (--hw.tx_count - n) * sizeof(hw.tx_fly[0]));
	d = &gm.tx.desc[i];
	skb = frame_at(d->addr);
	/* The driver compares the words of a PON frame only. */
	if (skb->kind != LAN && chance(64)) {
		u32 bit = BIT(rnd() % 30);

		switch (rnd() % 5) {
		case 0: d->addr ^= bit; break;
		case 1: d->opts1 ^= bit; break;
		case 2: d->opts2 ^= bit; break;
		case 3: d->opts3 ^= bit; break;
		case 4: d->opts4 ^= bit; break;
		}
		skb->bad = true;
		seen.corrupt++;
	}
	skb->finished = true;
	d->opts1 &= ~OWN;
	if (rnd() % 8)
		hw.isr |= BIT(6);
	else
		seen.lost_irqs++;
}

static void rx_fetch(void)
{
	struct uf_gmac_rx_desc *d = &gm.management.ingress.desc[hw.rx_next];
	struct wire *w = &hw.slot[hw.rx_next];
	bool last = hw.rx_next == gm.management.ingress.count - 1;
	struct sk_buff *skb;
	u32 pick = rnd() % 16, i;

	if (hw.rx_count == INFLIGHT)
		return;
	/* Lapped by the others, while this one is still being written. */
	for (i = 0; i < hw.rx_count; i++)
		if (hw.rx_fly[i] == hw.rx_next)
			return;
	if (!(d->opts1 & OWN)) {
		hw.isr |= BIT(5);
		seen.overruns++;
		return;
	}
	assert(d->opts1 == (OWN | (last ? LAST : 0) | RX_BUF_SIZE) && !d->opts2 && !d->opts3);
	skb = frame_at(d->addr);
	assert(skb->dir == DMA_FROM_DEVICE && skb->size == RX_BUF_SIZE);
	*w = (struct wire){ .kind = pick < 7 ? RX_LAN : pick < 15 ? RX_PON : RX_BAD,
			    .id = ++hw.rx_id, .epoch = epoch, .sid = m.rx_sid, .good = pick != 14 };
	if (w->kind == RX_PON && hw.quiet)
		w->kind = RX_LAN;
	/* With the checksum of the wire. */
	w->len = (rnd() % 8 ? 72 + rnd() % 60 : 72 + rnd() % 1451) + ETH_FCS_LEN;
	if (w->kind == RX_LAN && !(w->id % 16))
		w->len = ETH_ZLEN + ETH_FCS_LEN;
	hw.log[hw.log_in++ % ARRAY_SIZE(hw.log)] = w->kind;
	hw.rx_fly[hw.rx_count++] = hw.rx_next;
	hw.rx_next = last ? 0 : hw.rx_next + 1;
	seen.rx_laps += last;
}

static void rx_finish(void)
{
	struct uf_gmac_rx_desc *d;
	struct wire *w;
	u32 n, i, word;
	u8 *p;

	if (!hw.rx_count)
		return;
	n = rnd() % hw.rx_count;
	i = hw.rx_fly[n];
	memmove(&hw.rx_fly[n], &hw.rx_fly[n + 1], (--hw.rx_count - n) * sizeof(hw.rx_fly[0]));
	d = &gm.management.ingress.desc[i];
	w = &hw.slot[i];
	p = frame_at(d->addr)->device + 2;
	memset(p, w->id, w->len);
	p[12] = 0x88, p[13] = 0x99, p[14] = 4, p[15] = 202;
	p[16] = 0, p[17] = rnd() % 4, p[18] = 0, p[19] = 1, p[20] = 8, p[21] = 0;
	if (w->kind == RX_PON) {
		u32 sid = w->sid;

		if (!w->good && rnd() % 2)
			sid ^= 1 << rnd() % 7;
		else if (!w->good)
			p[15] = 203;
		p[16] = sid >> 2;
		p[17] = sid << 6 | 5;
	}
	memcpy(p + 28, &w->id, 4);
	word = WHOLE | (d->opts1 & LAST) | w->len;
	if (w->kind == RX_BAD) {
		switch (rnd() % 5) {
		case 0: word &= ~BIT(28 + rnd() % 2); break;
		case 1: word = (word & ~0xfffU) | rnd() % 64; break;
		case 2: word = (word & ~0xfffU) | (1599 + rnd() % 2000); break;
		case 3: d->addr ^= BIT(rnd() % 32); break;
		case 4: word ^= LAST; break;
		}
	}
	d->opts2 = rnd();
	d->opts3 = rnd();
	d->opts1 = word;
	w->done = true;
	if (rnd() % 2)
		hw.isr |= BIT(0);
	else
		hw.isr1 |= BIT(0);
}

static void engine_step(void)
{
	bool stalled = hw.stall && (s32)(hw.stall - jiffies) > 0;

	switch (rnd() % 4) {
	case 0: if (hw.awake && !stalled) tx_fetch(); break;
	case 1: if (!stalled) tx_finish(); break;
	case 2: if (!settling) rx_fetch(); break;
	case 3: rx_finish(); break;
	}
}

static void omcc_arrive(void);
static void engine(void)
{
	if (hw.second && !(rnd() % 32))
		omcc_arrive();
	if (hw.on && !(rnd() % 6))
		engine_step();
}

/* The stop takes effect at once. What the engine still held stays as it is. */
static void hw_command(u32 value)
{
	bool on = (value & 0x30) == 0x30;

	hw.command = value & ~1U;
	if (on && !hw.on) {
		assert(!hw.tx_count && !hw.rx_count);
		hw.tx_next = hw.rx_next = 0;
		hw.awake = false;
	} else if (!on && hw.on) {
		while (hw.tx_count && rnd() % 2)
			tx_finish();
		while (hw.rx_count && rnd() % 2)
			rx_finish();
		hw.tx_count = hw.rx_count = 0;
		hw.awake = false;
	}
	hw.on = on;
	if (on && (value & 1)) {
		hw.awake = true;
		rung += !processor;
	}
}

/* ---- What the driver calls ---- */

static struct sk_buff *netdev_alloc_skb(struct net_device *dev, u32 len)
{
	assert(dev == &conduit && len == RX_BUF_SIZE);
	return chance(gm.management.ingress.count * 4) ? NULL : new_skb(64);
}

static struct sk_buff *napi_alloc_skb(struct napi_struct *napi, u32 len)
{
	struct sk_buff *skb;

	assert(napi == &gm.napi && (busy & ON_NAPI) && len == RX_BUF_SIZE);
	if (chance(24)) {
		m.rx_dropped++;
		return NULL;
	}
	skb = new_skb(66);
	skb->pfmemalloc = chance(64);
	return skb;
}

static struct wire *current_frame(void) { return &hw.slot[gm.rx_head]; }
static void check_payload(struct sk_buff *skb)
{
	const struct wire *w = current_frame();
	u32 id;

	assert(w->done && skb->used && !skb->dir && skb->len == w->len - ETH_FCS_LEN);
#ifdef UF_DRIVER
	/* The mark is only true for the place that the device writes to. */
	assert(skb->ring_frame && skb->data == skb->room + NET_SKB_PAD + NET_IP_ALIGN);
#endif
	memcpy(&id, skb->data + 28, 4);
	assert(id == w->id && (s32)(id - delivered) > 0);
	assert(skb->data[skb->len - 1] == (u8)id);
	delivered = id;
}

#ifdef UF_DRIVER
/* The receive loop sends most frames on by itself, inside its own poll. */
static void lan_send(void);
static void forward(void)
{
	if (rnd() % 4 && !depth)
		lan_send();
}

static struct sk_buff *napi_build_skb(void *buf, u32 size)
{
	struct sk_buff *skb = buffer_frame(buf);

	assert(size == RX_FRAG_SIZE && (busy & ON_NAPI) && !skb->dir);
	if (chance(24)) {
		m.rx_dropped++;
		return NULL;
	}
	skb->data = skb->room;
	skb->len = 0;
	return building = skb;
}

/* The last look at a LAN frame in its slot. The stack gets it a little later. */
static u16 eth_type_trans(struct sk_buff *skb, struct net_device *dev)
{
	assert(dev == &conduit && skb->dev == dev && current_frame()->kind == RX_LAN);
	check_payload(skb);
	m.rx_lan++;
	return 0x0800;
}

static void netif_receive_skb_list(struct list_head *ready)
{
	struct list_head *at = ready->next, *next;
	u32 count = 0;

	assert(!held && (busy & ON_NAPI));
	for (; at != ready; at = next) {
		next = at->next;
		free_skb(container_of(at, struct sk_buff, list));
		forward();
		count++;
	}
	assert(count <= RX_BATCH);
}
#else
static void napi_gro_receive(struct napi_struct *napi, struct sk_buff *skb)
{
	assert(napi == &gm.napi && !held && current_frame()->kind == RX_LAN);
	check_payload(skb);
	m.rx_lan++;
	free_skb(skb);
}
#define forward() ((void)0)
#endif

static void netif_receive_skb_core(struct sk_buff *skb)
{
	assert(!held && skb->accepted);
	free_skb(skb);
	forward();
}

/* In uf_gmac_ingress_receive(), just before the lock of the binding. Others
 * may still take that lock first, one level deeper. */
static void receiving(void)
{
	assert(busy & ON_NAPI);
	classify = depth + 1;
}

static void snapshot(void)
{
	epoch++;
	seen.snapshots++;
	/* The slot in NAPI's hands may already have passed its own check. */
	if (busy & ON_NAPI)
		raced[gm.rx_head] = true;
}

/* The lock is taken, so nothing below can change before the driver acts. */
static void locked(void)
{
	struct uf_gmac_ingress *rx = &gm.management.ingress;
	struct wire *w = current_frame();
	const struct sk_buff *skb = received();

	if (classify != depth + 1)
		return;
	classify = 0;
	assert(w->kind == RX_PON);
	if (test_bit(gm.rx_head, rx->stale)) {
		assert(w->epoch != epoch || raced[gm.rx_head]);
		if (w->epoch == epoch)
			seen.missed++;
		m.rx.stale++;
		seen.stale++;
		return;
	}
	/* Everything from before the last snapshot carries a mark. */
	assert(w->epoch == epoch);
	if (m.closed || !m.bound || !conduit.rx_handler || !m.live || !conduit.up || !conduit.carrier) {
		m.rx.inactive++;
	} else if (!w->good || w->sid != m.rx_sid || skb->pfmemalloc) {
		m.rx.rejected++;
	} else {
		accepting = true;
		accept_next = rnd() % 16;
		seen.accepted++;
		if (accept_next)
			m.rx.accepted++;
		else
			m.rx.rejected++;
	}
}

static bool pon_live(struct net_device *pon, u64 now)
{
	assert(pon == &pon0 && now == ktime_get_boottime_ns() && gm.tx_lock.held);
	return m.live;
}

static bool pon_receive(struct net_device *pon, u32 generation, struct sk_buff *skb)
{
	assert(pon == &pon0 && m.bound && generation == m.generation && accepting);
	accepting = false;
	check_payload(skb);
	skb->accepted = accept_next;
	return accept_next;
}

static int omcc_complete(struct uf_controller *c, u64 cookie, bool ok)
{
	assert(c == m.owner && cookie && cookie == m.due && ok == m.due_ok && gm.tx_lock.held);
	m.due = 0;
	return 0;
}

static int omcc_health(struct uf_controller *c)
{
	assert(c == m.owner);
	return m.ill ? -EIO : 0;
}

static bool expired(void)
{
	return m.bound && !m.failed && owned(&pending[PON]) &&
	       ktime_get_boottime_ns() >= pending[PON].f[pending[PON].out % FRAMES]->deadline &&
	       ktime_get_boottime_ns() >= m.moved + (u64)m.timeout * NSEC_PER_MSEC;
}

static void expire(void)
{
	if (!expired())
		return;
	m.failed = true;
	m.data.faults++;
	seen.expired++;
}

/* Every unmap of a transmitted frame, and with it the end of its slot. */
static void unmapping(struct sk_buff *skb)
{
	struct list *l = &pending[skb->kind];

	if (skb->dir == DMA_FROM_DEVICE) {
		if (hw.on)
			assert((busy & ON_NAPI) && slot_frame(gm.rx_head) == skb && current_frame()->done &&
			       !(gm.management.ingress.desc[gm.rx_head].opts1 & OWN));
		return;
	}
	if (skb == m.hand || (!skb->fetched && gm.tx.slot[gm.tx.tail].skb != skb && !changing)) {
		/* Mapped, then refused. The device never saw it. */
		assert(!skb->fetched);
		return;
	}
	if (changing && !gm.tx_lock.held) {
		/* The fenced stop walks the slots, not the order of posting. */
		assert(!hw.on);
		cut++;
		return;
	}
	assert(owned(l) && l->f[l->out % FRAMES] == skb);
	assert(gm.tx_lock.held && skb->finished && gm.tx.slot[gm.tx.tail].skb == skb);
	assert(!m.due);
	switch (skb->kind) {
	case LAN:
		l->out++;
		m.tx_lan++;
		break;
	case PON:
		expire();
		l->out++;
		m.data.faults += skb->bad;
		if (!m.bound || skb->generation != m.generation) {
			m.data.discarded++;
			seen.late++;
		} else if (skb->bad || m.failed || !m.live) {
			m.failed |= skb->bad;
			m.data.discarded++;
		} else {
			m.data.completed++;
		}
		if (m.bound && skb->generation == m.generation)
			m.moved = ktime_get_boottime_ns();
		break;
	case OMCI:
		l->out++;
		if (m.owner) {
			m.due = skb->cookie;
			m.due_ok = !skb->bad;
		}
		break;
	}
}

/* ---- The model checks everything ---- */

static u32 space(void)
{
	return uf_gmac_lan_space(gm.tx.head, gm.tx.tail, gm.tx.count, gm.tx.pending, !!gm.tx.omcc.owner);
}

static void audit(void)
{
	const struct uf_gmac_tx_ring *r = &gm.tx;
	const struct uf_gmac_ingress *rx = &gm.management.ingress;
	u32 at[KINDS], i, marks = 0, used = (r->head - r->tail) & (r->count - 1);
	bool oldest = false;

	assert(r->head < r->count && r->tail < r->count);
	assert(used == owned(&pending[LAN]) + owned(&pending[PON]) + owned(&pending[OMCI]));
	for (i = 0; i < KINDS; i++)
		at[i] = pending[i].out;
	for (i = 0; i < r->count; i++) {
		u32 n = (r->tail + i) & (r->count - 1);
		const struct uf_gmac_tx_slot *s = &r->slot[n];
		const struct uf_gmac_tx_desc *d = &r->desc[n];
		struct sk_buff *skb = s->skb;

		if (i >= used) {
			assert(!skb && !s->dma && !s->cookie && !s->generation && !(d->opts1 & OWN));
			continue;
		}
		assert(skb && skb->used && skb->dir == DMA_TO_DEVICE && skb->dma == s->dma);
		assert(pending[skb->kind].f[at[skb->kind]++ % FRAMES] == skb);
		assert(s->generation == (skb->kind == PON ? skb->generation : 0));
		assert(s->cookie == (skb->kind == OMCI ? skb->cookie : 0));
		assert(!(d->opts1 & OWN) == skb->finished);
		if (!skb->bad)
			assert(d->addr == s->dma && !!(d->opts1 & LAST) == (n == r->count - 1));
		if (skb->kind == PON && !oldest) {
			oldest = true;
			assert(r->oldest_data == n);
		}
		if (skb->kind == OMCI && m.owner)
			assert(r->omcc_index[s->cookie % UF_OMCC_DEPTH] == n);
	}
	for (i = 0; i < rx->count; i++) {
		marks += test_bit(i, rx->stale);
		if (conduit.up) {
			assert(slot_frame(i) && slot_frame(i)->dma == gm.rx_buf_dma[i]);
			assert(slot_frame(i)->dir == DMA_FROM_DEVICE);
		} else {
			assert(!slot_frame(i));
		}
	}
	assert(marks == rx->marked);
	assert(mapped_rx == (conduit.up ? rx->count : 0));
	assert(mapped_tx == used && in_use == used + mapped_rx);
}

/* Between two moves, with nobody in the driver. */
static void check(void)
{
	const struct uf_gmac_tx_ring *r = &gm.tx;
	const struct uf_gmac_data_counts *c = &r->counts;
	const struct uf_gmac_rx_counts *x = &gm.management.ingress.counts;

	assert(!busy && !held && !depth && !m.due && !accepting && !classify);
	assert(c->posted == m.data.posted && c->completed == m.data.completed && c->discarded == m.data.discarded);
	assert(c->busy == m.data.busy && c->faults == m.data.faults);
	assert(c->posted == c->completed + c->discarded + r->data_pending);
	assert(r->data_pending == owned(&pending[PON]) && r->pending == owned(&pending[OMCI]));
	assert(r->pending <= UF_OMCC_DEPTH && r->data_pending <= r->data_limit + r->data_limit / 4);
	assert(!r->data.pon || (r->data.room <= r->data_limit && r->data.room >= min(32U, r->data_limit)));
	assert(!!r->data.pon == m.bound && r->data.failed == m.failed && r->omcc.owner == m.owner);
	assert(x->accepted == m.rx.accepted && x->stale == m.rx.stale);
	assert(x->inactive == m.rx.inactive && x->rejected == m.rx.rejected);
	assert(conduit.stats.rx_errors == m.rx_errors && conduit.stats.rx_dropped == m.rx_dropped);
	assert(conduit.tstats->rx_packets == m.rx_lan && conduit.sw_tx == m.tx_lan);
	assert(!conduit.stats.tx_errors && conduit.stats.tx_dropped == m.tx_dropped);
	if (!conduit.up) {
		assert(!hw.on && r->head == r->tail && !gm.tx_timer.pending && !gm.napi.enabled);
	} else {
		/* No frame waits for a doorbell, and somebody will reclaim it. */
		assert(hw.on && !r->unkicked && !r->was_empty);
		assert(hw.awake || !(r->desc[hw.tx_next].opts1 & OWN));
		assert(r->head == r->tail || gm.tx_timer.pending || gm.napi.scheduled);
		assert(!conduit.stopped);
		/* A frame that NAPI has not seen has an interrupt on its way. */
		if (!(gm.management.ingress.desc[gm.rx_head].opts1 & OWN))
			assert(gm.napi.scheduled || (hw.isr & hw.imr) || (hw.isr1 & hw.imr0));
		/* The bound session always has room for all its answers. */
		if (m.owner)
			assert(((r->tail - r->head - 1) & (r->count - 1)) >= UF_OMCC_DEPTH - r->pending);
	}
	if (r->count <= 128 || !(moves % 16))
		audit();
	if (!gm.management.ingress.marked)
		memset(raced, 0, sizeof(raced));
}

/* ---- The moves ---- */

static struct sk_buff *make(u32 kind, u32 len)
{
	struct sk_buff *skb = new_skb(64);

	skb->kind = kind;
	skb->serial = ++serials[kind];
	skb->dev = &conduit;
	skb->len = len;
	memset(skb->data, skb->serial, len < 1600 ? len : 1600);
	/* Every other frame passed through and has only its headers in the cache. */
	if (rnd() % 2)
		skb->written = 1 + rnd() % 128;
	return skb;
}

static bool posted_last(const struct sk_buff *skb)
{
	return gm.tx.slot[(gm.tx.head - 1) & (gm.tx.count - 1)].skb == skb;
}

static void lan_send(void)
{
	u32 pick = rnd() % 64, was, failures = map_failures + wide_maps + pad_failures, pads = pad_failures, nested, len;
	struct sk_buff *skb;
	int rc;

	if ((busy & ON_LAN) || !conduit.up || !conduit.carrier || conduit.stopped || changing)
		return;
	busy |= ON_LAN;
	len = pick < 8 ? 60 + rnd() % 1455 : 60 + rnd() % 64;
#ifdef UF_DRIVER
	if (pick > 55)
		len = 20 + rnd() % 40;
#endif
	skb = make(LAN, pick == 1 ? 4100 : len);
	skb->data[12] = 0x88, skb->data[13] = 0x99, skb->data[14] = 4;
	skb->data[15] = pick == 2 ? 0x2f : 0x0f;
	skb->nonlinear = pick == 3;
	was = conduit.stats.tx_dropped + pad_failures;
	nested = seen.nested;
	rc = rtl960x_gmac_start_xmit(skb, &conduit);
	/* No queue above the ring takes a frame back. */
	assert(rc == NETDEV_TX_OK);
	if (posted_last(skb)) {
		assert(!pick || pick > 3);
		push(&pending[LAN], skb);
		seen.lan++;
	} else {
		assert(!skb->used && conduit.stats.tx_dropped + pad_failures == was + 1);
		if ((!pick || pick > 3) && failures == map_failures + wide_maps + pad_failures) {
			/* The ring was full, or somebody took the last room meanwhile. */
			assert(!space() || nested != seen.nested);
			seen.lost++;
		}
		m.tx_dropped += pads == pad_failures;
	}
	seen.full += !space();
	busy &= ~ON_LAN;
}

/* The answer and every counter follow from the state under the lock. No
 * other processor can act between that lock and the return. */
static void pon_send(void)
{
	u32 count = rnd() % 4 ? 1 : 2 + rnd() % 12, generation = m.generation;
	bool sloppy = !(rnd() % 4), late = !(rnd() % 32);

	if (busy & ON_PON)
		return;
	busy |= ON_PON;
	seen.batches += count > 1;
	generation -= late;
	while (count--) {
		u32 pick = rnd() % 48, failures = map_failures + wide_maps, nested = seen.nested;
		bool tagged = pick & 1, bad = pick == 1 || pick == 3 || pick == 4, ours, may;
		struct sk_buff *skb = make(PON, pick < 10 ? 68 + rnd() % 1455 : 68 + rnd() % 60);
		int rc;

		assert(!uf_tag_tx(skb->data + 12, m.tx_sid));
		memcpy(skb->data + 20, tagged ? "\x81\0\x02\x58\x08\0" : "\x08\0EEEE", 6);
		switch (pick) {
		case 1: skb->data[19] ^= 1; break;
		case 2: skb->gso = true; break;
		case 3: skb->data[22] = 1; break;
		case 4: skb->len = 67; break;
		case 6: skb->dev = &pon0; break;
		}
		skb->generation = generation;
		m.hand = skb;
		rc = uf_gmac_data_send(&gm.management, &pon0, generation, skb, count || sloppy);
		m.hand = NULL;
		bad |= !tagged && !m.native;
		ours = m.bound && generation == m.generation && !m.failed;
		/* What could not be mapped is refused after the clock was read. */
		if (ours && (!bad || rc == -EBUSY || rc == -EIO || rc == -ERANGE || rc == -ENOLINK))
			expire();
		may = ours && !m.failed && !bad && pick != 2 && pick != 6 && m.live && conduit.up && conduit.carrier;
		if (posted_last(skb)) {
			assert(may && !rc);
			skb->deadline = ktime_get_boottime_ns() + (u64)m.timeout * NSEC_PER_MSEC;
			push(&pending[PON], skb);
			m.data.posted++;
			seen.posted++;
			continue;
		}
		assert(!skb->used && !skb->fetched && rc);
		if (may && rc == -EBUSY)
			assert(owned(&pending[PON]) >= gm.tx.data.room + (skb->len <= 160 ? gm.tx.data.room / 4 : 0) ||
			       !space() || nested != seen.nested);
		else if (may)
			assert(failures != map_failures + wide_maps && (rc == -EIO || rc == -ERANGE));
		m.data.busy += rc == -EBUSY;
		m.data.faults += rc == -EIO || rc == -ERANGE;
		seen.refused++;
	}
	/* The last frame of a list may never come. Then the list ends in a flush. */
	if (sloppy)
		uf_gmac_data_flush(&gm.management);
	seen.full += !space();
	busy &= ~ON_PON;
}

static struct sk_buff *alloc_skb(u32 len, int gfp)
{
	struct sk_buff *skb;

	(void)gfp;
	if (chance(24))
		return NULL;
	skb = make(OMCI, 0);
	assert(len <= UF_9607C_OMCI_MAX);
	skb->cookie = offered;
	return skb;
}

static void omci_send(void)
{
	static u8 wire[UF_9607C_OMCI_MAX];
	struct uf_gmac_omcc_tx tx = {
		.owner = m.owner, .epoch = m.session, .cookie = m.cookie + 1, .sid = m.omcc_sid, .gem = 427,
	};
	u32 pick = rnd() % 32, nested = seen.nested, len = UF_9607C_OMCI_BYTES, failures = map_failures + wide_maps;
	int rc;

	if ((busy & ON_RTNL) || !m.owner)
		return;
	busy |= ON_RTNL;
	assert(!uf_gmac_mgmt_tx(&tx.route, m.omcc_sid));
	if (m.extended && rnd() % 2) {
		len = 14 + rnd() % 1500;
		tx.extended = true;
		wire[3] = 11;
		wire[8] = (len - 14) >> 8;
		wire[9] = len - 14;
	} else {
		wire[3] = wire[8] = wire[9] = 0;
	}
	switch (pick) {
	case 0: tx.epoch--; break;
	case 1: tx.cookie = m.cookie; break;
	case 2: tx.sid ^= 1; break;
	case 3: tx.owner = &controllers[m.owner == controllers]; break;
	case 4: m.ill = true; break;
	case 5: tx.route.opts3 ^= 4; break;
	}
	offered = tx.cookie;
	rc = uf_gmac_port_submit(&gm.management, &tx, wire, len);
	m.ill = false;
	if (!rc) {
		struct sk_buff *skb = gm.tx.slot[(gm.tx.head - 1) & (gm.tx.count - 1)].skb;

		assert(pick > 5 && skb && skb->kind == OMCI && skb->cookie == tx.cookie && conduit.up);
		push(&pending[OMCI], skb);
		m.cookie = tx.cookie;
		seen.answers++;
	} else if (pick > 5 && rc != -ENOMEM) {
		/* Ethernet can never take the room that was reserved. */
		assert(rc == -EBUSY ? owned(&pending[OMCI]) == UF_OMCC_DEPTH :
		       failures != map_failures + wide_maps || nested != seen.nested);
	}
	busy &= ~ON_RTNL;
}

static void timer(void)
{
	if (!gm.tx_timer.pending || (s32)(jiffies - gm.tx_timer.expires) < 0)
		return;
	gm.tx_timer.pending = false;
	seen.timers++;
	rtl960x_gmac_tx_timer(&gm.tx_timer);
}

static void interrupt(void)
{
	if (!(hw.isr & hw.imr) && !(hw.isr1 & hw.imr0))
		return;
#ifdef UF_DRIVER
	if (irq_line.fn)
		assert(irq_line.fn(gm.irq, irq_line.ctx) == IRQ_HANDLED);
#else
	hw.isr = hw.isr1 = 0;
	unmask(false);
	napi_schedule(&gm.napi);
#endif
}

static void napi_run(void)
{
	u32 lan = m.rx_lan, lost, maps = rx_map_failures, bad = 0, i, handled = m.rx.accepted + m.rx.stale +
		m.rx.inactive + m.rx.rejected;
	int done, budget = 1 + rnd() % 64, was;
	u32 full, sent;

	if ((busy & ON_NAPI) || !gm.napi.enabled || !gm.napi.scheduled)
		return;
	busy |= ON_NAPI;
	lost = m.rx_dropped;
	was = processor;
	processor = 0;
	rung = 0;
	full = seen.full;
	sent = seen.lan;
#ifdef UF_DRIVER
	/* A final NAPI poll can flush a PON batch after stop has fenced
	 * the engine. A nested end_list may get to that batch first. */
	bool late = !gm.io_cmd && gm.tx.unkicked;
	u32 late_before = seen.late_bells;
#endif
	done = rtl960x_gmac_poll(&gm.napi, budget);
	processor = was;
#ifndef UF_DRIVER
	(void)full, (void)sent;
#else
	if (late && seen.late_bells == late_before) {
		assert(!gm.tx.unkicked && changing && !hw.on);
		m.data.faults++;
		m.failed = true;
		seen.late_bells++;
	}
	/* No frame waits for a doorbell that nobody rings, and the loop rings
	 * once for eight frames of the ring, unless its own ring is full. */
	assert(!gm.tx.unkicked || (busy & ON_PON));
	assert(rung <= (u32)done / RX_BATCH + 1 || full != seen.full);
	if (sent != seen.lan) {
		seen.forwarded += seen.lan - sent;
		seen.rung += rung;
	}
#endif
	assert(done <= budget && gm.napi.scheduled >= (done == budget));
	m.rx_dropped += rx_map_failures - maps;
	assert((u32)done <= hw.log_in - hw.log_out);
	for (i = 0; i < (u32)done; i++)
		bad += hw.log[hw.log_out++ % ARRAY_SIZE(hw.log)] == RX_BAD;
	m.rx_errors += bad;
	/* Each frame has exactly one end. */
	handled = m.rx.accepted + m.rx.stale + m.rx.inactive + m.rx.rejected - handled;
	assert((u32)done == bad + handled + m.rx_lan - lan + m.rx_dropped - lost);
	busy &= ~ON_NAPI;
}

static void napi_disable(struct napi_struct *n)
{
	others();
	if (n->scheduled && rnd() % 2)
		napi_run();
	n->enabled = n->scheduled = n->missed = false;
}

/* The board owner has closed and drained the old stream by then. */
static void drain(void)
{
	hw.quiet = true;
	while (hw.rx_count)
		rx_finish();
}

static void bind(void)
{
	static u32 generations;
	struct uf_pon_service s = {
		.lower = &conduit, .generation = ++generations, .epoch = m.owner ? m.session : 1,
		.rx_sid = 3 + rnd() % 3, .tx_sid = 3 + rnd() % 3,
		.vlans = { .native = rnd() % 4 != 0, .count = 2, .vid = { 5, 600 } },
	};
	u32 timeout = 5 + rnd() % 60;
	int rc;

	drain();
	conduit.rx_handler = conduit.rx_handler_data = &pon0;
	rc = uf_gmac_data_bind(&gm.management, &pon0, pon_live, pon_receive, &s, timeout);
	hw.quiet = false;
	if (!conduit.up)
		assert(rc == -ENETDOWN);
	else if (m.bound || owned(&pending[PON]))
		assert(rc == -EBUSY);
	else
		assert(!rc);
	if (rc)
		return;
	m.bound = m.live = true;
	m.failed = false;
	m.moved = 0;
	m.generation = s.generation;
	m.rx_sid = s.rx_sid;
	m.tx_sid = s.tx_sid;
	m.native = s.vlans.native;
	m.timeout = timeout;
	served = s;
	seen.binds++;
}

static void verify(void)
{
	int rc = uf_gmac_data_verify(&gm.management, &pon0, &served);

	if (!conduit.up || !served.generation) {
		assert(rc < 0);
		return;
	}
	expire();
	assert(rc == (m.failed ? -EIO : m.bound ? 0 : -ESTALE));
}

static void unbind(void)
{
	assert(uf_gmac_data_unbind(&gm.management, &pon0, m.generation + 1) == -ESTALE);
	assert(uf_gmac_data_unbind(&gm.management, &pon0, m.generation) == (m.bound ? 0 : -ESTALE));
	m.bound = m.failed = false;
	if (rnd() % 2)
		conduit.rx_handler = conduit.rx_handler_data = NULL;
}

static void reserve(void)
{
	static u64 sessions;
	struct uf_gmac_omcc_binding b = {
		.owner = &controllers[rnd() % 2], .complete = omcc_complete, .health = omcc_health,
		.epoch = ++sessions, .sid = 120 + rnd() % 8, .gem = 427, .extended = rnd() % 2,
	};
	int rc = uf_gmac_port_reserve(&gm.management, &b);

	if (!conduit.up)
		assert(rc == -ENETDOWN);
	else if (m.owner || m.bound || owned(&pending[OMCI]) || owned(&pending[PON]))
		assert(rc == -EBUSY);
	else
		assert(rc == (uf_gmac_lan_space(gm.tx.head, gm.tx.tail, gm.tx.count, 0, 0) <
			      UF_OMCC_DEPTH ? -ENOSPC : 0));
	if (rc)
		return;
	m.owner = b.owner;
	m.session = b.epoch;
	m.omcc_sid = b.sid;
	m.extended = b.extended;
	m.cookie = 0;
}

static void release(void)
{
	if (!m.owner)
		return;
	assert(uf_gmac_port_release(&gm.management, &controllers[m.owner == controllers]) == -ESTALE);
	assert(uf_gmac_port_release(&gm.management, m.owner) == (owned(&pending[OMCI]) ? -EINPROGRESS : 0));
	m.owner = NULL;
}

static void service(void)
{
	bool open;

	if (busy & ON_RTNL)
		return;
	busy |= ON_RTNL;
	switch (rnd() % 12) {
	case 0: case 1: case 8: case 9:
		if (!m.owner && !m.bound)
			reserve();
		bind();
		break;
	case 2: bind(); break;
	case 3: unbind(); break;
	case 4:
		open = rnd() % 4;
		if (open)
			drain();
		assert(!uf_gmac_data_admit(&gm.management, open));
		hw.quiet = false;
		m.closed = !open;
		break;
	case 5: reserve(); break;
	case 6:
		if (rnd() % 2)
			unbind();
		release();
		break;
	case 7:
		/* The interrupt handler withdraws the service without any lock. */
		seen.revoked += m.live;
		m.live = false;
		break;
	default: verify(); break;
	}
	busy &= ~ON_RTNL;
}

static void stop(void)
{
	u32 i, left = 0;

	if ((busy & (ON_RTNL | ON_LAN | ON_NAPI)) || !conduit.up)
		return;
	busy |= ON_RTNL;
	/* The order of a clean stop, or a conduit that vanishes under a service. */
	if (rnd() % 2) {
		unbind();
		release();
	}
	changing = true;
	conduit.up = false;
	cut = 0;
	assert(!rtl960x_gmac_stop(&conduit));
	for (i = 0; i < KINDS; i++)
		left += owned(&pending[i]);
	assert(cut == left && !hw.on && !mapped_rx && mapped_tx == (m.hand && m.hand->dir));
	m.data.discarded += owned(&pending[PON]);
	for (i = 0; i < KINDS; i++)
		pending[i].out = pending[i].in;
	m.bound = m.failed = false;
	m.owner = NULL;
	hw.log_out = hw.log_in;
	seen.cut += cut;
	seen.stops++;
	changing = false;
	busy &= ~ON_RTNL;
}

static void open(void)
{
	if ((busy & (ON_RTNL | ON_LAN | ON_NAPI)) || conduit.up)
		return;
	busy |= ON_RTNL;
	changing = conduit.up = true;
	map_odds = 4 * gm.management.ingress.count;
	if (rtl960x_gmac_open(&conduit)) {
		conduit.up = false;
		assert(faults && !hw.on && !conduit.carrier && !mapped_rx);
		seen.failed_opens++;
	} else {
		assert(!gm.management.ingress.marked);
		seen.opens++;
	}
	map_odds = 40;
	changing = false;
	busy &= ~ON_RTNL;
}

static void move(void)
{
	u32 i;

	switch (rnd() % 32) {
	case 0 ... 8: lan_send(); break;
	case 9 ... 15: pon_send(); break;
	case 16 ... 18: omci_send(); break;
	case 19 ... 21: napi_run(); break;
	case 22 ... 24: interrupt(); break;
	case 25: timer(); break;
	case 26 ... 28:
		if (hw.on)
			for (i = rnd() % (48 + gm.tx.count / 8); i; i--)
				engine_step();
		break;
	case 29:
		jiffies += rnd() % 4;
		if (!(rnd() % 32))
			hw.stall = jiffies + rnd() % 100;
		break;
	case 30:
		if (!(rnd() % 6))
			service();
		break;
	case 31:
		if (!conduit.up)
			open();
		else if (!(rnd() % (16 + gm.tx.count / 16)))
			stop();
		break;
	}
}

/* A list of PON frames that ends on another processor, while the stop goes on.
 * Its doorbell must come too late. */
static void end_list(void)
{
	bool late = !gm.io_cmd, awake = hw.awake;

	/* The engine can still run here, but nobody may wake it again. */
	hw.awake = false;
	uf_gmac_data_flush(&gm.management);
	assert(!gm.tx.unkicked && (!late || !hw.awake));
	hw.awake |= awake && hw.on;
	m.data.faults += late;
	m.failed |= late;
	seen.late_bells += late;
}

static void others(void)
{
	int was;
	u32 i;

	if (held || depth >= 2 || settling || rnd() % 5)
		return;
	was = processor;
	processor = 1 + rnd() % 3;
	depth++;
	seen.nested++;
	/* Narrow races need some help. */
	if ((busy & ON_LAN) && space() < 3) {
		pon_send();
	} else if ((busy & ON_PON) && gm.tx.unkicked && changing) {
		end_list();
	} else if ((busy & ON_PON) && gm.tx.unkicked && !(rnd() % 64)) {
		stop();
	} else if ((busy & ON_PON) && gm.tx.unkicked && rnd() % 2) {
		/* The engine still runs, and NAPI empties the ring behind it. */
		for (i = 0; hw.on && i < 32; i++)
			engine_step();
		interrupt();
		napi_run();
	} else {
		move();
	}
	depth--;
	processor = was;
}

static void settle_time(void)
{
	others();
	if (second.late)
		omcc_arrive();
	second.late = false;
}

/* Without new work everything must finish, even with interrupts lost. */
static void settle(void)
{
	u32 i;

	if (!conduit.up)
		return;
	settling = true;
	hw.stall = 0;
	for (i = 0; i < 200000 && (gm.tx.head != gm.tx.tail || hw.log_in != hw.log_out); i++) {
		engine_step();
		if (!(i % 16)) {
			interrupt();
			timer();
			napi_run();
			jiffies++;
		}
	}
	check();
	audit();
	assert(gm.tx.head == gm.tx.tail && hw.log_in == hw.log_out);
	settling = false;
	seen.settled++;
}

#ifdef UF_DRIVER
static void check_rx1_start(void)
{
	/* A rejected start must run the whole stop even if DMA was already on.
	 * No forced carrier, IRQ callback or mapped LAN buffer may survive. */
	static const enum rx1_test failed[] = {
		BAD_WRITE, START_ERROR, START_LOST, START_READ_ERROR, MASK_ERROR, RING_MASK_ERROR,
	};
	/* Make the first received LAN descriptor the only source of proof.
	 * A stop and a fresh open must discard it even if the stats survive. */
	static const enum rx1_test cases[] = { ZERO_READ, ZERO_READ, LOST_BIT, BAD_READ, NORMAL };

	for (u32 i = 0; i < ARRAY_SIZE(failed); i++) {
		rx1_test = failed[i];
		busy |= ON_RTNL;
		settling = changing = conduit.up = true;
		assert(rtl960x_gmac_open(&conduit) == (rx1_test == START_READ_ERROR ? -ETIMEDOUT : -EIO));
		assert(!conduit.carrier && conduit.stopped && !gm.io_cmd && !hw.on && !mapped_rx);
		assert(!hw.imr && !hw.imr0 && !irq_line.fn && !gm.napi.enabled && !gm.tx_timer.pending);
		assert(!gm.stop_pending && gm.management.rx1 == UF_RX1_FAULT);
		settling = changing = conduit.up = false;
		busy &= ~ON_RTNL;
	}
	for (u32 i = 0; i < ARRAY_SIZE(cases); i++) {
		rx1_test = cases[i];
		settling = true;
		open();
		assert(conduit.up && hw.words[GMAC_IO_CMD1 / 4] == 0x32010000);
		busy |= ON_RTNL;
		if (rx1_test == ZERO_READ) {
			assert(gm.management.rx1 == UF_RX1_WAIT_FRAME);
			assert(uf_gmac_check_shared(&gm.management) == -EAGAIN);
			settling = false;
			for (u32 n = 0; n < 2000 && gm.management.rx1 == UF_RX1_WAIT_FRAME; n++) {
				engine_step();
				interrupt();
				napi_run();
			}
			settling = true;
			assert(gm.management.rx1 == UF_RX1_CONFIRMED);
			assert(!uf_gmac_check_shared(&gm.management));
		} else if (rx1_test == NORMAL) {
			assert(gm.management.rx1 == UF_RX1_NORMAL);
			assert(!uf_gmac_check_shared(&gm.management));
		} else {
			assert(gm.management.rx1 == UF_RX1_FAULT);
			assert(uf_gmac_check_shared(&gm.management) == -EIO);
		}
		busy &= ~ON_RTNL;
		stop();
		assert(gm.management.rx1 == UF_RX1_FAULT);
		settling = false;
	}
}
#endif

static void world(u32 tx_count, u32 rx_count, u32 steps, bool harsh)
{
	struct uf_gmac_ingress *rx = &gm.management.ingress;
	int rc;

	frames_reset();
	memset(&gm, 0, sizeof(gm));
	memset(&hw, 0, sizeof(hw));
	memset(&m, 0, sizeof(m));
	memset(&served, 0, sizeof(served));
	memset(pending, 0, sizeof(pending));
	memset(serials, 0, sizeof(serials));
	memset(&conduit.stats, 0, sizeof(conduit.stats));
	memset(raced, 0, sizeof(raced));
	conduit.tstats->rx_packets = conduit.sw_tx = delivered = 0;
	conduit.stopped = true;
	gm.dev = &conduit;
	gm.management = (struct uf_gmac_tx_port){
		.ndev = &conduit, .ring = &gm.tx, .lock = &gm.tx_lock, .dedicated_pon = true, .extended = true,
		.kick = rtl960x_gmac_kick, .read_ring = rtl960x_gmac_read_ring,
	};
	faults = false;
	rx->count = rx_count;
	rx->desc = block(rx_count * sizeof(*rx->desc), &rx->base);
#ifdef UF_DRIVER
	gm.dma_dev = &dma_device;
	gm.map16 = &map16;
	gm.map32 = &map32;
	gm.base = window;
	gm.irq = 29;
	gm.rx_ring = rx->desc;
	gm.rx_ring_dma = rx->base;
#endif
	faults = true;
	for (u32 attempt = 0; ; attempt++) {
		u32 kept = block_count;

		/* A permanent allocation failure must not spin forever. */
		assert(attempt < 64);

		rc = uf_gmac_tx_alloc(&gm.tx, &dma_device, tx_count);
		if (!rc)
			break;
		assert(rc == -ENOMEM || (WIDE_DMA && rc == -ERANGE));
		if (gm.tx.slot)
			unblock(gm.tx.slot);
		if (block_count != kept)
			unblock(gm.tx.desc);
		gm.tx.slot = NULL;
		assert(block_count == kept);
	}
	gm.tx.data_limit = tx_count / 4;
	faults = harsh;
#ifdef UF_DRIVER
	if (!harsh)
		check_rx1_start();
#endif
	while (steps--) {
		moves++;
		seen.steps++;
		move();
		check();
		if (!(rnd() % 4096))
			settle();
	}
	settle();
	stop();
	check();
	audit();
	unblock_all();
}

/* ---- The receive ring for OMCI ---- */

static void omcc_arrive(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	struct uf_gmac_rx_desc *d = &r->desc[second.next];
	u32 last = second.next == r->count - 1 ? LAST : 0, i;
	u8 *p = r->data + second.next * r->stride;

	assert(r->running);
	if (!(d->opts1 & OWN)) {
		seen.overruns++;
		return;
	}
	assert(d->opts1 == (OWN | last | r->stride) && d->addr == r->buffers + second.next * r->stride);
	assert(!d->opts2 && !d->opts3);
	/* Nothing of an earlier session is left in the buffer. */
	for (i = 0; i < 52; i++)
		assert(!p[i]);
	second.ids[second.next] = ++second.id;
	memset(p + r->shift, 0x55, 48);
	memcpy(p + r->shift, &second.id, 4);
	d->opts2 = rnd();
	d->opts3 = rnd();
	d->opts1 = WHOLE | last | 48;
	second.full++;
	second.next = last ? 0 : second.next + 1;
}

#ifndef UF_DRIVER
/* A dropped or read frame leaves in the order of arrival. */
static void omcc_left(u32 n)
{
	assert(n <= second.full);
	second.full -= n;
	second.taken += n;
}

static void omcc_checked(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	u32 i, full = 0;

	assert(r->dropped == second.dropped && !gm.tx_lock.held);
	if (!r->running)
		return;
	assert(r->head == (second.next + r->count - second.full) % r->count);
	for (i = 0; i < r->count; i++) {
		full += !(r->desc[i].opts1 & OWN);
		if (!((i - r->head) % r->count < second.full))
			assert(r->desc[i].opts1 & OWN);
	}
	assert(full == second.full);
	/* Whoever has no owner has a worker, unless the ring is damaged. */
	assert(r->owner || r->sweep.queued || second.broken);
}

static void omcc_read(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	struct uf_gmac_rx out;
	u32 n, id;
	int len;

	for (n = rnd() % 16; n; n--) {
		u32 i = r->head;
		dma_addr_t dma = r->buffers + i * r->stride;
		u8 *p = r->data + i * r->stride;

		len = uf_gmac_rx_done(&out, &r->desc[i], dma, r->stride - r->shift);
		if (len == -EAGAIN || (second.broken && i == second.damaged))
			return;
		assert(len == 48 && out.opts2 == r->desc[i].opts2 && out.opts3 == r->desc[i].opts3);
		memcpy(&id, p + r->shift, 4);
		assert(id == second.taken + 1 && id == second.ids[i]);
		memset(p, 0, r->stride);
		omcc_left(1);
		r->head = (i + 1) % r->count;
		uf_gmac_rx_arm(&r->desc[i], dma, r->stride, !r->head);
	}
}

static void omcc_wiped(void)
{
	const struct uf_gmac_omcc_rx *r = second.r;
	u32 i;

	assert(!r->head && !r->owner && !r->epoch && !r->sweep.queued);
	for (i = 0; i < r->count; i++)
		assert(!r->desc[i].opts1 && !r->desc[i].addr);
	for (i = 0; i < r->count * r->stride; i++)
		assert(!r->data[i]);
}

static void omcc_stop(void)
{
	struct uf_gmac_omcc_rx *r = second.r;

	hw.second = false;
	if (r->owner) {
		/* A controller that has not let go keeps the ring out of service. */
		assert(uf_gmac_omcc_rx_stopped(r) == -EBUSY && !r->running);
		assert(uf_gmac_omcc_rx_retire(r, &controllers[r->owner == controllers]) == -ESTALE && r->owner);
		assert(!uf_gmac_omcc_rx_retire(r, r->owner));
	} else {
		assert(!uf_gmac_omcc_rx_stopped(r));
	}
	omcc_wiped();
	second.id = second.taken = second.full = second.next = 0;
	second.broken = false;
	seen.stops++;
}

/* The first session publishes the ring, a later one takes it over. */
static void omcc_attach(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	u32 i, waiting = second.full;
	int rc;

	if (!r->running) {
		assert(uf_gmac_omcc_rx_resume(r) == -EBUSY);
		assert(uf_gmac_omcc_rx_ready(r));
		for (i = 0; i < r->count; i++)
			uf_gmac_rx_arm(&r->desc[i], r->buffers + i * r->stride, r->stride, i == r->count - 1);
		assert(!uf_gmac_omcc_rx_ready(r));
		r->running = hw.second = true;
	} else {
		/* The old stream is closed. One frame may still be on its way. */
		hw.second = false;
		second.late = rnd() % 2;
		rc = uf_gmac_omcc_rx_resume(r);
		if (second.late)
			omcc_arrive();
		second.late = false;
		hw.second = true;
		if (second.broken) {
			assert(rc < 0 && r->head == second.damaged);
			i = (second.damaged + r->count - (second.next + r->count - second.full)) % r->count;
			second.dropped += i;
			omcc_left(i);
			assert(uf_gmac_omcc_rx_ready(r) < 0);
			return;
		}
		assert(!rc && second.full >= waiting && r->dropped == second.dropped + second.full);
		second.dropped += second.full;
		omcc_left(second.full);
		assert(!r->sweep.queued);
	}
	r->owner = &controllers[rnd() % 2];
	r->epoch = 1 + rnd() % 100;
	r->gem = 427;
}

static void omcc_sweep(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	u32 was = r->dropped, done, limit;

	if (!r->sweep.queued)
		return;
	assert(!r->owner && r->running);
	r->sweep.queued = false;
	r->sweep.run(&r->sweep.work);
	done = r->dropped - was;
	assert(done <= UF_GMAC_SWEEP_BUDGET);
	second.dropped += done;
	omcc_left(done);
	if (second.broken && r->head == second.damaged) {
		assert(!r->sweep.queued || done == UF_GMAC_SWEEP_BUDGET);
		return;
	}
	limit = done == UF_GMAC_SWEEP_BUDGET ? 0 : UF_GMAC_SWEEP_MS;
	assert(r->sweep.queued && r->sweep.delay == limit);
}

static void omcc_damage(void)
{
	struct uf_gmac_omcc_rx *r = second.r;
	struct uf_gmac_rx_desc *d;

	if (!second.full || second.broken)
		return;
	second.damaged = (r->head + rnd() % second.full) % r->count;
	d = &r->desc[second.damaged];
	if (rnd() % 2)
		d->addr ^= BIT(rnd() % 32);
	else
		d->opts1 ^= LAST;
	second.broken = true;
	assert(uf_gmac_omcc_rx_intact(r) < 0);
	seen.corrupt++;
}

static void second_ring(u32 count, u32 stride, u32 steps)
{
	struct uf_gmac_tx_ring tx = { .dev = &dma_device };
	struct uf_gmac_tx_port port = { .ring = &tx, .extended = true };
	struct uf_gmac_rx_owner record = { 0 };
	struct uf_gmac_omcc_rx *r;
	bool extended = uf_gmac_omci_fits(stride, 2, true);
	u32 n;

	memset(&hw, 0, sizeof(hw));
	memset(&second, 0, sizeof(second));
	settling = true;
	busy = ON_RTNL;
	faults = true;
	for (n = 0; n < 64;) {
		r = uf_gmac_rx_prepare(&record, &port, count, stride, 2, extended);
		if (!IS_ERR(r)) {
			assert(port.rx == r && record.ring == r);
			if (++n == 64)
				break;
			release_fn(release_arg);
			unblock(r);
			memset(&record, 0, sizeof(record));
			port.rx = NULL;
			assert(!block_count);
			continue;
		}
		assert(PTR_ERR(r) == -ENOMEM || (WIDE_DMA && PTR_ERR(r) == -ERANGE));
		assert(!block_count && !port.rx && !record.self);
		seen.failed_opens++;
	}
	faults = false;
	second.r = r;
	omcc_wiped();
	while (steps--) {
		seen.steps++;
		switch (rnd() % 16) {
		case 0 ... 6:
			if (hw.second)
				omcc_arrive();
			break;
		case 7: case 8:
			if (r->owner && r->running)
				omcc_read();
			break;
		case 9: case 10: omcc_sweep(); break;
		case 11:
			assert(uf_gmac_rx_prepare(&record, &port, count, stride, 2, extended) ==
			       (r->owner ? ERR_PTR(-EBUSY) : r));
			assert(uf_gmac_rx_prepare(&record, &port, 2 * count, stride, 2, extended) == ERR_PTR(-EBUSY));
			break;
		case 12:
			if (!r->owner)
				omcc_attach();
			break;
		case 13:
			if (r->owner && !(rnd() % 4)) {
				assert(uf_gmac_omcc_rx_retire(r, &controllers[r->owner == controllers]) == -ESTALE);
				assert(!uf_gmac_omcc_rx_retire(r, r->owner) && r->sweep.queued == r->running);
			}
			break;
		case 14:
			if (r->running && !second.broken)
				assert(!uf_gmac_omcc_rx_ready(r));
			break;
		case 15:
			if (!(rnd() % 16))
				omcc_damage();
			else if (r->running && !(rnd() % (second.broken ? 8 : 256)))
				omcc_stop();
			break;
		}
		omcc_checked();
	}
	/* Memory that a running engine can reach is never given back. */
	if (!r->running)
		omcc_attach();
	assert(!warned);
	release_fn(release_arg);
	assert(warned == 1 && block_count == 3);
	warned = 0;
	omcc_stop();
	release_fn(release_arg);
	assert(block_count == 1);
	unblock_all();
	settling = false;
	busy = 0;
}
#endif

int main(void)
{
	static const u32 bad[] = { 0, 1, 3, 24, 4096 };
	struct uf_gmac_tx_ring none = { 0 };
	u32 i;

	for (i = 0; i < ARRAY_SIZE(bad); i++)
		assert(uf_gmac_tx_alloc(&none, &dma_device, bad[i]) == -EINVAL && !block_count);
	for (i = 0; i < 2; i++) {
#ifdef UF_DRIVER
		world(TX_RING_SIZE, RX_RING_SIZE, 60000, i);
#else
		static const u32 sizes[][2] = { { 16, 16 }, { 32, 16 }, { 64, 32 }, { 256, 64 }, { 2048, 1024 } };
		u32 n;

		for (n = 0; n < ARRAY_SIZE(sizes); n++)
			world(sizes[n][0], sizes[n][1], 20000, i);
#endif
	}
	assert(!warned);
#if defined(UF_DRIVER) && TX_RING_SIZE > 256
	const bool fills = false; /* not so large a ring in this time */
#else
	const bool fills = true;
#endif
	/* A run that never met one of these would prove little. */
	assert(!fills || (seen.full && seen.lost));
	assert(partly_written);
	assert(seen.failed_opens && seen.stops && seen.cut && seen.tx_laps && seen.rx_laps &&
	       seen.reordered && seen.corrupt && seen.stale &&
	       seen.missed && seen.revoked && seen.late && seen.expired && seen.lost_irqs && seen.timers && seen.overruns && seen.settled &&
	       seen.late_bells);
	printf("GMAC rings: %u moves, %u more in between, %u LAN, %u PON and %u OMCI frames posted, %u from PON, "
	       "%u refused, %u without room, %u out of order, %u corrupt, %u + %u laps\n",
	       seen.steps, seen.nested, seen.lan, seen.posted, seen.answers, seen.accepted, seen.refused,
	       seen.lost, seen.reordered, seen.corrupt, seen.tx_laps, seen.rx_laps);
	printf("Their service: %u opens, %u failed, %u stops cut %u frames, %u bindings, %u revoked, %u late returns, "
	       "%u expired, %u stale and %u marked frames, %u lost interrupts, %u timers, "
	       "%u late doorbells\n",
	       seen.opens, seen.failed_opens, seen.stops, seen.cut, seen.binds, seen.revoked, seen.late, seen.expired,
	       seen.stale, seen.missed, seen.lost_irqs, seen.timers, seen.late_bells);
#ifdef UF_DRIVER
	assert(seen.forwarded);
	printf("The receive loop sent %u frames on with %u doorbells\n", seen.forwarded, seen.rung);
#endif
#ifndef UF_DRIVER
	memset(&seen, 0, sizeof(seen));
	second_ring(8, 56, 40000);
	second_ring(16, 2044, 20000);
	second_ring(256, 1600, 20000);
	printf("OMCI ring: %u moves, %u failed allocations, %u stops, %u overruns, %u damaged descriptors\n",
	       seen.steps, seen.failed_opens, seen.stops, seen.overruns, seen.corrupt);
#endif
	return 0;
}
