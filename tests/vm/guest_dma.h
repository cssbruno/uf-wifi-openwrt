/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest only. A platform device exercises the Linux streaming DMA API. No
 * MMIO, physical NIC, descriptor fetch or optical transmitter. The test
 * emulates the engine returning OWN and its interrupt latches.
 */
#include <linux/delay.h>
#include <linux/dma-mapping.h>

/* Count the streaming mappings and let one test act while a frame is being
 * mapped, where the sender holds no lock. */
static unsigned int guest_maps, guest_unmaps;
static void (*guest_map_hook)(void);

static dma_addr_t guest_map_single(struct device *dev, void *data, size_t len,
				   enum dma_data_direction dir)
{
	dma_addr_t dma = dma_map_single(dev, data, len, dir);
	void (*hook)(void) = guest_map_hook;

	guest_maps++;
	guest_map_hook = NULL;
	if (hook)
		hook();
	return dma;
}

static void guest_unmap_single(struct device *dev, dma_addr_t dma, size_t len,
			       enum dma_data_direction dir)
{
	dma_unmap_single(dev, dma, len, dir);
	guest_unmaps++;
}
#undef dma_map_single
#undef dma_unmap_single
#define dma_map_single guest_map_single
#define dma_unmap_single guest_unmap_single
#define UF_GMAC_SHARED_BODY
#include "rtl9607c_dma.h"
#include "rtl9607c_queues.h"

static struct uf_gmac_tx_ring guest_tx;
static DEFINE_SPINLOCK(guest_tx_lock);
static struct uf_gmac_tx_port guest_port = { .ring = &guest_tx, .lock = &guest_tx_lock };
static unsigned int guest_kicks;
static unsigned int guest_data_kicks, guest_data_done;
static bool guest_data_fail;
static bool guest_kick_error;
static struct uf_gmac_omcc_rx *guest_rx;
static struct uf_gmac_rx_owner guest_allocation;
static const u8 guest_lan[ETH_ZLEN] = { [0] = 2, [12] = 0x88, [13] = 0x99, [14] = 4 };
/* A second Linux IRQ in the simulated domain represents the GMAC. Each
 * ring has its own latch bit, as after the interrupt split. */
#define GUEST_MGMT UF_RING2_PENDING
#define GUEST_LAN  UF_RING1_EVENT
#define guest_poller (guest_port.poller)
static struct {
	unsigned int irq, status, acks, masks, lan, race, fault;
	bool masked;
} rx_hw = { .masked = true };
static struct {
	unsigned int at, reads, fault, published;
} rx_prepare;

#include "guest_rx_irq.h"

/* Test hooks below can inject a failure but delegate every real
 * operation to the same controller adapter as a board owner. */
static struct uf_omcc_ops guest_rx2_ops;

struct uf_omcc_poller *rtl9607c_gmac_rx_poller(struct net_device *dev)
{
	ASSERT_RTNL();		/* as in the real driver */
	return dev == guest_port.ndev ? &guest_poller : NULL;
}

static int guest_pending(struct uf_controller *c)
{
	lockdep_assert_held(&guest_poller.lock);
	if (c != ctl || !irqs_disabled() || rx_hw.fault == 1)
		return -EIO;
	if (rx_prepare.at && ++rx_prepare.reads == rx_prepare.at) {
		switch (rx_prepare.fault) {
		case 1:
			rx_hw.status |= GUEST_MGMT;
			break;
		case 2: return -ENXIO;
		case 3: return 2;
		case 4:
			guest_rx->desc[guest_rx->count - 1].opts1 &= ~BIT(31);
			break;
		}
	}
	return guest_rx2_ops.rx_pending(c);
}

static int guest_mask(struct uf_controller *c, bool mask)
{
	int rc;

	lockdep_assert_held(&guest_poller.lock);
	if (c != ctl || !irqs_disabled())
		return -EINVAL;
	if (rx_hw.fault == (mask ? 6 : 7)) {
		/* Report success but leave the actual source unchanged once. */
		rx_hw.fault = 0;
		return 0;
	}
	rc = guest_rx2_ops.rx_mask(c, mask);
	if (rc)
		return rc;
	if (mask)
		rx_hw.masks++;
	if (rx_hw.fault == (mask ? 2 : 4))
		return -EIO;
	if (!mask && rx_hw.race) {
		/* Publish exactly in the empty-poll to unmask window. */
		struct uf_gmac_rx_desc *d = &guest_rx->desc[guest_rx->head];

		dma_wmb();
		WRITE_ONCE(d->opts1, d->opts1 & ~BIT(31));
		if (rx_hw.race == 2)
			rx_hw.status |= GUEST_MGMT;
		rx_hw.race = 0;
	}
	if (!mask && rx_hw.fault == 5)
		rx_hw.status |= GUEST_MGMT;
	return 0;
}

static int guest_ack(struct uf_controller *c)
{
	int rc;

	lockdep_assert_held(&guest_poller.lock);
	if (c != ctl || !irqs_disabled())
		return -EPROTO;
	rc = guest_rx2_ops.rx_ack(c);
	if (rc)
		return rc;
	return rx_hw.fault == 3 ? -EIO : 0;
}

static irqreturn_t guest_gmac_irq(int irq, void *ctx)
{
	unsigned long flags;
	bool handled = uf_gmac_rx_irq(&guest_poller);

	spin_lock_irqsave(&guest_poller.lock, flags);
	if (rx_hw.status & GUEST_LAN) {
		rx_hw.status &= ~GUEST_LAN;
		rx_hw.lan++;
		handled = true;
	}
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	return handled ? IRQ_HANDLED : IRQ_NONE;
}

enum guest_rx_state { GUEST_ARMED, GUEST_WAIT, GUEST_ERROR };

static int guest_wait_poll(enum guest_rx_state state)
{
	struct uf_omcc_poller *p = &guest_poller;
	unsigned long end = jiffies + msecs_to_jiffies(2000), flags;

	do {
		bool ok, failed;

		spin_lock_irqsave(&p->lock, flags);
		failed = p->failed;
		ok = p->enabled && p->owner == ctl && (state == GUEST_ERROR ?
			failed && rx_hw.masked : state == GUEST_WAIT ?
			p->waiting && rx_hw.masked : p->armed && !rx_hw.masked);
		spin_unlock_irqrestore(&p->lock, flags);
		if (ok || failed)
			return ok ? 0 : -EIO;
		usleep_range(100, 200);
	} while (time_before(jiffies, end));
	return -ETIMEDOUT;
}

static int guest_raise(unsigned int bits)
{
	unsigned int lan = rx_hw.lan;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	spin_lock_irqsave(&guest_poller.lock, flags);
	rx_hw.status |= bits;
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	err = generic_handle_irq_safe(rx_hw.irq);
	synchronize_irq(rx_hw.irq);
	return err ?: (rx_hw.lan == lan + !!(bits & GUEST_LAN) ? 0 : -EPROTO);
}

/* The two-byte shift and 2048-byte stride are guest choices. Check every
 * ownership handoff, including EOR and the wipe on recycling. */
static int guest_put(u32 n, const struct uf_gmac_rx *meta, const u8 *wire, size_t len)
{
	struct uf_gmac_omcc_rx *r = guest_rx;
	struct uf_gmac_rx_desc *d = &r->desc[n];
	u32 end = n == r->count - 1 ? BIT(30) : 0;
	u8 *data = r->data + n * r->stride;

	ASSERT_RTNL();
	if (!(READ_ONCE(d->opts1) & BIT(31)))
		return -EBUSY;
	dma_rmb();
	if (len > r->stride - r->shift || d->opts1 != (BIT(31) | end | r->stride) ||
	    d->addr != r->buffers + n * r->stride ||
	    d->opts2 || d->opts3 || memchr_inv(data, 0, r->stride))
		return -EPROTO;
	memcpy(data + r->shift, wire, len);
	d->opts2 = meta->opts2;
	d->opts3 = meta->opts3;
	dma_wmb();
	WRITE_ONCE(d->opts1, meta->opts1 | end);
	return 0;
}

/* A frame for the session that owns the ring. */
static int guest_supply_len(u32 n, const struct uf_gmac_rx *meta, const u8 *wire, size_t len)
{
	return guest_rx->owner == ctl ? guest_put(n, meta, wire, len) : -ENOLINK;
}

static int guest_supply(u32 n, const struct uf_gmac_rx *meta, const u8 *wire)
{
	return guest_supply_len(n, meta, wire, UF_OMCI_SIZE);
}

static int guest_poll(u32 budget, u32 expected)
{
	unsigned long flags;
	u32 done = ~0U;
	int rc;

	ASSERT_RTNL();
	local_irq_save(flags);
	rc = ctl->poll_omcc(ctl, budget, &done);
	local_irq_restore(flags);
	return done == expected ? rc : -EPROTO;
}

/* No session has the ring. One that never ran is blank. One that runs is
 * fully armed as soon as the worker has dropped what arrived. */
static bool guest_rx_idle(void)
{
	struct uf_gmac_omcc_rx *r = guest_rx;
	u32 i;

	if (r->owner || r->epoch || r->gem || r->held_revision || guest_poll(1, 0) != -ENOLINK)
		return false;
	if (!r->running)
		return !r->head && !memchr_inv(r->desc, 0, r->count * sizeof(*r->desc)) &&
		       !memchr_inv(r->data, 0, r->stride * r->count);
	/* The first flush can end a pass that began before the last frame. */
	flush_delayed_work(&r->sweep);
	flush_delayed_work(&r->sweep);
	if (uf_gmac_omcc_rx_intact(r))
		return false;
	for (i = 0; i < r->count; i++)
		if (!(READ_ONCE(r->desc[i].opts1) & BIT(31)) || r->desc[i].opts2 || r->desc[i].opts3)
			return false;
	return !memchr_inv(r->data, 0, r->stride * r->count);
}

static int guest_enqueue(u64 epoch, u32 revision, const struct uf_gmac_rx *meta,
			 u32 gem, const u8 *wire, size_t len)
{
	int rc;

	ASSERT_RTNL();
	/* Inject explicit stale software snapshots at the admission boundary.
	 * The DMA path obtains these fields from its binding and the controller. */
	if (epoch != guest_rx->epoch || gem != guest_rx->gem ||
	    revision != ctl->gtc.revision || len != UF_OMCI_SIZE)
		return ctl->enqueue_omcc(ctl, epoch, revision, meta, gem, wire, len);
	rc = guest_supply(guest_rx->head, meta, wire);
	return rc ?: guest_poll(1, 1);
}

static int guest_rx_checks(void)
{
	struct uf_gmac_rx_desc *d = guest_rx->desc;
	struct uf_gmac_rx sample;
	u32 n;

	/* Descriptor-only faults. No DMA is started from this sentinel. */
	uf_gmac_rx_arm(d, 0x100, 1600, false);
	if (d->opts1 != 0x80000640 || d->addr != 0x100 || d->opts2 || d->opts3)
		return -EPROTO;
	d->opts2 = d->opts3 = 1;
	d->opts1 = 0x30000030;
	if (uf_gmac_rx_done(&sample, d, 0x104, 1598) != -EIO ||
	    memchr_inv(&sample, 0, sizeof(sample)))
		return -EPROTO;
	d->opts1 ^= BIT(28);
	if (uf_gmac_rx_done(&sample, d, 0x100, 1598) != -EBADMSG)
		return -EPROTO;
	for (n = 0; n < 4096; n++) {
		int expected = n && n <= 1598 ? (int)n : -EMSGSIZE;

		d->opts1 = 0x30000000 | n;
		if (uf_gmac_rx_done(&sample, d, 0x100, 1598) != expected)
			return -EPROTO;
	}
	/* Retire the CPU-only sentinel before offering this unused ring. */
	*d = (struct uf_gmac_rx_desc){};
	return 0;
}

/* Observe published descriptors without reading the mapped payload. */
static int guest_kick(struct uf_gmac_tx_port *p, bool empty)
{
	struct uf_gmac_tx_ring *r = p->ring;
	u32 n = (r->head - 1) & (r->count - 1);
	struct uf_gmac_tx_desc *d = &r->desc[n];
	u32 flags = 0xb0800000 | (n == r->count - 1 ? BIT(30) : 0);

	if (!r->slot[n].skb)
		return -EPROTO;
	flags |= r->slot[n].skb->len;

	lockdep_assert_held(&guest_tx_lock);
	if (r->slot[n].generation) {
		if (p != &guest_port || !in_softirq() || empty != (r->tail == n) ||
		    d->opts1 != flags || d->addr != r->slot[n].dma ||
		    d->opts2 || d->opts3 || d->opts4 || r->slot[n].cookie ||
		    r->slot[n].generation != r->data.generation || !r->data_pending)
			return -EPROTO;
		guest_data_kicks++;
		return guest_data_fail ? -EIO : 0;
	}
	if (p != &guest_port || !in_softirq() || empty != (r->tail == n) ||
	    d->opts1 != flags || d->addr != r->slot[n].dma ||
	    d->opts2 != 0x80200000 || d->opts3 != 0x00b00040 || d->opts4 ||
	    !r->slot[n].skb || !r->slot[n].cookie || r->slot[n].cookie != r->omcc.last_cookie)
		return -EPROTO;
	guest_kicks++;
	return guest_kick_error ? -EIO : 0;
}

static int guest_post(const struct uf_gmac_omcc_tx *tx, const void *frame)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	u32 n = r->head, len = tx ? UF_OMCI_SIZE : sizeof(guest_lan);
	struct uf_gmac_tx_desc *d = &r->desc[n];
	struct sk_buff *skb = alloc_skb(len, GFP_KERNEL);
	u32 flags = tx ? 0xb0800030 : 0xb080003c;
	int rc;

	ASSERT_RTNL();
	if (!skb)
		return -ENOMEM;
	skb_put_data(skb, frame, len);
	rc = uf_gmac_tx_post(r, skb, tx);
	if (rc) {
		kfree_skb(skb);
		return rc;
	}
	if (n == r->count - 1)
		flags |= BIT(30);
	if (d->opts1 != flags || d->addr != r->slot[n].dma ||
	    d->opts2 != (tx ? 0x80200000 : 0) ||
	    d->opts3 != (tx ? 0x00b00040 : 0) || d->opts4 ||
	    r->slot[n].skb != skb || r->slot[n].cookie != (tx ? tx->cookie : 0) ||
	    r->head != (n + 1) % r->count)
		return -EPROTO;
	return 0;
}

/* Never retain DMA addresses, cookies or payloads in the observer. */
struct guest_tx_controls {
	u32 before[4], after[4];
};

static void guest_tx_words(u32 *out, const struct uf_gmac_tx_desc *d)
{
	out[0] = READ_ONCE(d->opts1);
	out[1] = d->opts2;
	out[2] = d->opts3;
	out[3] = d->opts4;
}

static int guest_observe_complete(u64 expected, const void *frame, size_t len,
				  struct guest_tx_controls *sample)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_tx_desc *d = &r->desc[r->tail];
	u32 n = r->tail;
	bool revoked = expected && !r->omcc.owner;
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	bool valid;
	u64 cookie;
	int rc = 0;

	ASSERT_RTNL();
	if (r->head == n || !(d->opts1 & BIT(31)) || r->slot[n].cookie != expected)
		return -EPROTO;
	if (sample) {
		if (d->addr != r->slot[n].dma)
			return -EPROTO;
		guest_tx_words(sample->before, d);
	}
	WRITE_ONCE(d->opts1, d->opts1 & ~BIT(31));
	if (sample)
		guest_tx_words(sample->after, d);
	spin_lock_bh(&guest_tx_lock);
	skb = uf_gmac_tx_reap(r, &cookie, &valid, NULL, &pass);
	if (guest_port.ndev && !uf_gmac_tx_lan_full(r) && netif_queue_stopped(guest_port.ndev))
		netif_wake_queue(guest_port.ndev);
	spin_unlock_bh(&guest_tx_lock);
	if (!skb)
		return -EPROTO;
	/* The CPU may inspect the payload only after unmapping. */
	if (valid == revoked || cookie != expected || skb->len != len || memcmp(skb->data, frame, len) ||
	    r->slot[n].skb || r->slot[n].cookie || r->tail != (n + 1) % r->count)
		rc = -EPROTO;
	kfree_skb(skb);
	return !rc && revoked ? -ECANCELED : rc;
}

static int guest_complete_len(u64 expected, const void *frame, size_t len)
{
	return guest_observe_complete(expected, frame, len, NULL);
}

static int guest_complete(u64 expected, const void *frame)
{
	return guest_complete_len(expected, frame, expected ? UF_OMCI_SIZE : sizeof(guest_lan));
}

static bool guest_empty(void)
{
	struct uf_gmac_tx_ring *r = &guest_tx;

	return !r->pending && !r->data_pending && r->head == r->tail &&
		!memchr_inv(r->slot, 0, r->count * sizeof(*r->slot));
}

/* The ring must have eight spare descriptors at bind. A busy LAN may
 * delay binding, but cannot steal any space once the binding succeeds. */
static int guest_bind(const struct uf_gmac_omcc_binding *b)
{
	struct net_device *dev = guest_port.ndev;
	unsigned int i;

	ASSERT_RTNL();
	for (i = 0; i < UF_OMCC_DEPTH; i++)
		if (guest_post(NULL, guest_lan))
			return -EPROTO;
	if (uf_gmac_port_reserve(&guest_port, b) != -ENOSPC || guest_tx.omcc.owner ||
	    guest_complete(0, guest_lan) || uf_gmac_port_reserve(&guest_port, b) ||
	    !netif_queue_stopped(dev) || uf_gmac_port_release(&guest_port, ctl) ||
	    netif_queue_stopped(dev) || uf_gmac_port_reserve(&guest_port, b) ||
	    !netif_queue_stopped(dev) || uf_gmac_port_reserve(&guest_port, b) != -EBUSY ||
	    !uf_gmac_tx_lan_full(&guest_tx) || guest_post(NULL, guest_lan) != -EBUSY)
		return -EPROTO;
	for (i = 1; i < UF_OMCC_DEPTH; i++)
		if (guest_complete(0, guest_lan) || uf_gmac_tx_lan_full(&guest_tx) ||
		    netif_queue_stopped(dev))
			return -EPROTO;
	return guest_empty() ? 0 : -EPROTO;
}

/* Each rejected submission must leave ownership and the cookie intact. */
static int guest_check_request(const struct uf_gmac_omcc_tx *tx, const void *frame)
{
	struct uf_gmac_omcc_tx stale = *tx;
	u32 head = guest_tx.head;
	u64 cookie = guest_tx.omcc.last_cookie;

	stale.epoch--;
	if (uf_gmac_port_submit(&guest_port, &stale, frame, UF_OMCI_SIZE) != -ESTALE)
		return -EPROTO;
	stale = *tx;
	stale.sid ^= 1;
	if (uf_gmac_port_submit(&guest_port, &stale, frame, UF_OMCI_SIZE) != -ESTALE)
		return -EPROTO;
	stale = *tx;
	stale.gem ^= 1;
	if (uf_gmac_port_submit(&guest_port, &stale, frame, UF_OMCI_SIZE) != -ESTALE)
		return -EPROTO;
	stale = *tx;
	stale.cookie = cookie;
	if (uf_gmac_port_submit(&guest_port, &stale, frame, UF_OMCI_SIZE) != -ESTALE)
		return -EPROTO;
	stale = *tx;
	stale.route.opts3 ^= 1;
	if (uf_gmac_port_submit(&guest_port, &stale, frame, UF_OMCI_SIZE) != -EPROTO ||
	    uf_gmac_port_submit(&guest_port, tx, frame, UF_OMCI_SIZE - 1) != -EINVAL || !guest_empty() ||
	    guest_tx.head != head || guest_tx.omcc.last_cookie != cookie)
		return -EPROTO;
	return 0;
}

static int guest_unhealthy(struct uf_controller *c)
{
	lockdep_assert_held(&guest_tx_lock);
	return c == ctl ? -ETIMEDOUT : -EINVAL;
}

/* Private DMA ring, no doorbell or peer. The completion callback must
 * observe a failure, not merely have its return value overridden later. */
static u64 returned_cookie;
static bool returned_success;

static int guest_tx_notice(struct uf_controller *owner, u64 cookie, bool success)
{
	if (owner != ctl || returned_cookie)
		return -ESTALE;
	returned_cookie = cookie;
	returned_success = success;
	return 0;
}

static bool guest_tx_live(struct net_device *pon, u64 now)
{
	return pon == ctl->net.pon;
}

static int guest_return_trial(struct uf_gmac_tx_ring *r, bool management, u32 bit)
{
	struct uf_gmac_omcc_tx tx = {
		.owner = ctl, .epoch = 1, .cookie = bit + 1, .sid = 64, .gem = 0x1ab,
	};
	struct uf_gmac_tx_desc *d = &r->desc[r->head];
	u32 *words[] = { &d->opts1, &d->addr, &d->opts2, &d->opts3, &d->opts4 };
	bool intact = bit == 160, valid, data;
	u32 len = management ? UF_OMCI_SIZE : 68;
	struct sk_buff *skb = alloc_skb(len, GFP_KERNEL), *done;
	struct uf_gmac_reap pass = {};
	dma_addr_t dma;
	u64 cookie;
	int err;

	if (!skb)
		return -ENOMEM;
	skb_put_zero(skb, len);
	uf_gmac_mgmt_tx(&tx.route, tx.sid);
	r->data = (struct uf_gmac_data_binding){
		.pon = ctl->net.pon, .generation = 1, .live = guest_tx_live,
		.timeout_ns = 60ULL * NSEC_PER_SEC,
	};
	returned_cookie = 0;
	err = uf_gmac_tx_map(r->dev, skb, &dma);
	if (!err) {
		err = uf_gmac_tx_place(r, skb, dma, management ? &tx : NULL,
				       management ? 0 : 1, ktime_get_boottime_ns());
		if (err)
			dma_unmap_single(r->dev, dma, skb->len, DMA_TO_DEVICE);
	}
	if (err) {
		kfree_skb(skb);
		return err;
	}
	if (uf_gmac_tx_reap(r, &cookie, &valid, &data, &pass) || returned_cookie ||
	    r->slot[r->tail].skb != skb)
		return -EPROTO;
	if (!intact)
		*words[bit / 32] ^= BIT(bit % 32);
	d->opts1 &= ~BIT(31);
	done = uf_gmac_tx_reap(r, &cookie, &valid, &data, &pass);
	err = done != skb || valid != intact || data == management ||
	      cookie != (management ? tx.cookie : 0) || returned_cookie != cookie ||
	      (management && returned_success != intact) ||
	      r->data.failed != (!management && !intact) || r->head != r->tail ||
	      r->pending || r->data_pending ? -EPROTO : 0;
	kfree_skb(done);
	return err;
}

static int guest_return_checks(void)
{
	struct uf_gmac_tx_ring r = {};
	struct uf_gmac_omcc_binding b = {
		.owner = ctl, .epoch = 1, .complete = guest_tx_notice, .sid = 64, .gem = 0x1ab,
	};
	u32 bit, mode;
	int err = uf_gmac_tx_alloc(&r, guest_tx.dev, 16);

	if (err)
		return err;
	err = uf_gmac_tx_bind(&r, &b);
	for (mode = 0; !err && mode < 2; mode++)
		for (bit = 0; !err && bit <= 160; bit++)
			if (bit != 31) /* OWN is tested before every return. */
				err = guest_return_trial(&r, mode, bit);
	if (!err && (r.counts.posted != 160 || r.counts.completed != 1 ||
		     r.counts.faults != 159 || r.counts.discarded != 159))
		err = -EPROTO;
	uf_gmac_tx_discard_fenced(&r);
	return err;
}

/* A rejected health check must leave the descriptor untouched. A bus
 * failure after publication instead retains it until late reclaim. */
static int guest_port_faults(bool down)
{
	struct uf_gmac_omcc_binding b = {
		.owner = ctl, .complete = ctl->complete_omcc, .health = guest_unhealthy,
		.sid = 64, .gem = 0x1ab, .epoch = ctl->gtc.epoch + 1,
	};
	struct uf_gmac_omcc_tx tx = {
		.owner = ctl, .epoch = b.epoch, .cookie = 1, .sid = b.sid, .gem = b.gem,
	};
	u8 frame[UF_OMCI_SIZE] = { 1, 2, 3 };
	unsigned int before = guest_kicks;
	int err;

	if (!guest_empty() || guest_tx.omcc.owner || uf_gmac_mgmt_tx(&tx.route, tx.sid))
		return -EPROTO;
	if (down)
		return uf_gmac_port_reserve(&guest_port, &b) == -ENETDOWN &&
		       uf_gmac_port_submit(&guest_port, &tx, frame, sizeof(frame)) == -ENETDOWN &&
		       !guest_tx.omcc.owner && guest_kicks == before ? 0 : -EPROTO;
	if (uf_gmac_port_reserve(&guest_port, &b) ||
	    uf_gmac_port_submit(&guest_port, &tx, frame, sizeof(frame)) != -ETIMEDOUT ||
	    guest_kicks != before || !guest_empty() || uf_gmac_port_release(&guest_port, ctl))
		return -EPROTO;
	b.health = uf_omcc_health;
	if (uf_gmac_port_reserve(&guest_port, &b))
		return -EPROTO;
	guest_kick_error = true;
	err = uf_gmac_port_submit(&guest_port, &tx, frame, sizeof(frame));
	guest_kick_error = false;
	if (err != -EIO || guest_tx.pending != 1 ||
	    uf_gmac_port_submit(&guest_port, &tx, frame, sizeof(frame)) != -ESTALE ||
	    guest_kicks != before + 1 || uf_gmac_port_release(&guest_port, ctl) != -EINPROGRESS ||
	    uf_gmac_port_reserve(&guest_port, &b) != -EBUSY ||
	    guest_complete(tx.cookie, frame) != -ECANCELED || !guest_empty())
		return -EPROTO;
	return 0;
}

/* A changed DMA address must reach the controller as a failed TX. A
 * correct address is also insufficient when the deadline has expired. */
static int guest_failed_completion(u64 cookie, bool corrupt)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_omcc_binding binding = {
		.owner = ctl, .complete = ctl->complete_omcc, .epoch = ctl->gtc.epoch,
		.sid = 64, .gem = 0x1ab, .last_cookie = cookie - 1,
	};
	struct uf_gmac_omcc_tx tx = {
		.owner = ctl, .epoch = binding.epoch, .cookie = cookie,
		.sid = binding.sid, .gem = binding.gem,
	};
	struct uf_omci_frame frame = { 0 };
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	unsigned long flags;
	bool valid;
	u64 returned;

	if (uf_gmac_tx_bind(r, &binding) || uf_gmac_mgmt_tx(&tx.route, tx.sid) ||
	    guest_post(&tx, &frame))
		return -EPROTO;
	if (corrupt)
		r->desc[r->tail].addr ^= 4;
	r->desc[r->tail].opts1 &= ~BIT(31);
	local_irq_save(flags);
	skb = uf_gmac_tx_reap(r, &returned, &valid, NULL, &pass);
	local_irq_restore(flags);
	if (!skb)
		return -EPROTO;
	kfree_skb(skb);
	if (valid || returned != cookie || !guest_empty())
		return -EPROTO;
	return ctl->queues.failure;
}

static bool guest_data_open(void)
{
	return qhw.direct ? !guest_port.ingress.closed : hw.queues.rx_enabled;
}

/* A drained stream has nothing left for the GMAC to feed it, so the GMAC
 * finishes and returns that stream's descriptors. This runs as the
 * transmit interrupt would, outside the switch access. */
static struct {
	unsigned long pending;
	struct tasklet_struct task;
} tx_return;

static void guest_tx_return(struct tasklet_struct *task)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	unsigned long pending = xchg(&tx_return.pending, 0UL);
	bool valid;
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	u64 cookie;

	spin_lock(&guest_tx_lock);
	while (r->head != r->tail &&
	       ((r->slot[r->tail].cookie && (pending & BIT(1))) ||
		(r->slot[r->tail].generation && (pending & BIT(0))))) {
		struct uf_gmac_tx_desc *d = &r->desc[r->tail];

		WRITE_ONCE(d->opts1, d->opts1 & ~BIT(31));
		skb = uf_gmac_tx_reap(r, &cookie, &valid, NULL, &pass);
		if (!skb)
			break;
		dev_kfree_skb_any(skb);
		pon.returned++;
	}
	if (guest_port.ndev && netif_queue_stopped(guest_port.ndev) && !uf_gmac_tx_lan_full(r))
		netif_wake_queue(guest_port.ndev);
	spin_unlock(&guest_tx_lock);
}

static void guest_tx_returned(unsigned int sid)
{
	if (pon.hold && sid == 64)
		return;
	/* A single tasklet run may cover both OMCC and data. */
	set_bit(sid == 64, &tx_return.pending);
	tasklet_schedule(&tx_return.task);
}

/* Delay the first descriptor while a later one returns. Then corrupt
 * the latter's device-visible address. Reclaim must use the CPU copy.
 */
static int guest_dma_init(struct device *dev)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_reap pass = {};
	struct sk_buff *skb;
	u64 cookie;
	bool valid;
	int rc;

	tasklet_setup(&tx_return.task, guest_tx_return);
	rc = dma_coerce_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (rc)
		return rc;
	if (PTR_ERR_OR_ZERO(uf_gmac_omcc_rx_alloc(dev, 7, 64, 2)) != -EINVAL ||
	    PTR_ERR_OR_ZERO(uf_gmac_omcc_rx_alloc(dev, 8, 64, 17)) != -EINVAL ||
	    PTR_ERR_OR_ZERO(uf_gmac_omcc_rx_alloc(dev, 8, 64, U32_MAX)) != -EINVAL ||
	    PTR_ERR_OR_ZERO(uf_gmac_omcc_rx_alloc(dev, 8, 4096, 0)) != -EINVAL)
		return -EPROTO;
	rc = uf_gmac_tx_alloc(r, dev, 2 * UF_OMCC_DEPTH);
	if (rc)
		return rc;
	/* The first RX2 claim exercises the real GMAC allocation path. */
	rtnl_lock();
	rc = -EPROTO;
	if (guest_post(NULL, guest_lan) || guest_post(NULL, guest_lan))
		goto out;
	r->desc[1].addr ^= 4;
	r->desc[1].opts1 &= ~BIT(31);
	skb = uf_gmac_tx_reap(r, &cookie, &valid, NULL, &pass);
	if (skb || valid || cookie || r->tail || !r->slot[1].skb) {
		kfree_skb(skb);
		goto out;
	}
	if (guest_complete(0, guest_lan))
		goto out;
	skb = uf_gmac_tx_reap(r, &cookie, &valid, NULL, &pass);
	if (skb && !valid && !cookie && guest_empty())
		rc = 0;
	kfree_skb(skb);
out:
	uf_gmac_tx_discard_fenced(r);
	rtnl_unlock();
	return rc;
}
