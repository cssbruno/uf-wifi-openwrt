/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DMA_H
#define UF_RTL9607C_DMA_H

#include <linux/bitmap.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/etherdevice.h>
#include <linux/if_vlan.h>
#include <linux/ktime.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include "rtl9607c_data.h"

/* The GMAC overlay checks both layouts against the pinned driver's ABI. */
struct uf_gmac_rx_desc {
	u32 opts1, addr, opts2, opts3;
};

/* Caller owns a valid 32-bit mapping for the entire buffer. Reset the
 * address and both tag words even when recycling an unsuccessful RX.
 */
static inline void uf_gmac_rx_arm(struct uf_gmac_rx_desc *d, dma_addr_t dma,
				 u32 size, bool last)
{
	d->addr = lower_32_bits(dma);
	d->opts2 = 0;
	d->opts3 = 0;
	dma_wmb();
	WRITE_ONCE(d->opts1, BIT(31) | (last ? BIT(30) : 0) | size);
}

/* Snapshot only a complete single-buffer descriptor. The owner still
 * needs to unmap or sync the payload before touching it. max_len excludes
 * any RX shift. FCS and minimum length depend on the selected path.
 */
static inline int uf_gmac_rx_check(struct uf_gmac_rx *out, const struct uf_gmac_rx_desc *d,
				   dma_addr_t expected, u32 max_len)
{
	u32 flags = READ_ONCE(d->opts1);
	u32 len = flags & 0xfff;

	*out = (struct uf_gmac_rx){ 0 };
	if (flags & BIT(31))
		return -EAGAIN;
	dma_rmb();
	if (READ_ONCE(d->addr) != expected)
		return -EIO;
	if ((flags & (BIT(29) | BIT(28))) != (BIT(29) | BIT(28)))
		return -EBADMSG;
	if (!len || len > max_len)
		return -EMSGSIZE;
	out->opts1 = flags;
	return len;
}

/* Ring 2 also routes by the two tag words. The in-band ring never uses
 * them, and each one is an uncached read. */
static inline int uf_gmac_rx_done(struct uf_gmac_rx *out, const struct uf_gmac_rx_desc *d,
				  dma_addr_t expected, u32 max_len)
{
	int len = uf_gmac_rx_check(out, d, expected, max_len);

	if (len > 0) {
		out->opts2 = READ_ONCE(d->opts2);
		out->opts3 = READ_ONCE(d->opts3);
	}
	return len;
}

/* Dedicated sideband RX only. The owner supplies the actual ring size,
 * buffer stride and hardware shift. Neither allocation is shared with
 * the in-band Ethernet path. Only the two coherent arrays are visible
 * to DMA. Derive each address from the saved base, never from a tag.
 *
 * No register reports that this ring is idle, and stock never closes one
 * ring alone. Once enabled the ring runs until the full GMAC stop. The
 * memory stays with the GMAC, and the descriptors stay armed. While no
 * controller owns the ring, a worker drops its frames, so that a full
 * ring 2 cannot hold up the LAN behind it.
 */
struct uf_gmac_omcc_rx {
	struct uf_gmac_rx_desc *desc;
	u8 *data;
	dma_addr_t base, buffers;
	u32 count, stride, shift, head, held_revision;
	struct uf_controller *owner;
	u64 epoch;
	u32 gem;
	/* The enable bit may be set. Cleared only after a full stop. */
	bool running;
	/* The first RX2 command read back zero twice on a confirmed RX1.
	 * This pins the storage. Each opening still needs a DMA completion. */
	bool no_echo;
	u32 dropped;
	struct device *dev;
	struct delayed_work sweep;
};

static inline void uf_gmac_count(u32 *n)
{
	if (*n != U32_MAX)
		(*n)++;
}

static inline bool uf_gmac_rx_dimensions(u32 count, u32 stride, u32 shift)
{
	return count >= UF_OMCC_DEPTH && count <= UF_OMCC_MAX_RX && is_power_of_2(count) &&
	       stride <= 0xfff && IS_ALIGNED(stride, 4) && shift <= stride &&
	       stride - shift >= UF_9607C_OMCI_BYTES;
}

static inline bool uf_gmac_omcc_rx_valid(const struct uf_gmac_omcc_rx *r)
{
	u32 desc_span, data_span;

	if (IS_ERR_OR_NULL(r) || !r->desc || !r->data ||
	    !uf_gmac_rx_dimensions(r->count, r->stride, r->shift) ||
	    !IS_ALIGNED(r->base, 4) || !IS_ALIGNED(r->buffers, 4))
		return false;
	desc_span = r->count * sizeof(*r->desc) - 1;
	data_span = r->count * r->stride - 1;
	return r->base <= U32_MAX - desc_span && r->buffers <= U32_MAX - data_span &&
	       (r->base + desc_span < r->buffers || r->buffers + data_span < r->base);
}

/* Only while the management stream is gated and NAPI is disarmed.
 * A completion here predates the grant, even behind an empty slot.
 * Never rearm a suspect slot until the owner has fenced the engine. */
static inline int uf_gmac_omcc_rx_pristine(const struct uf_gmac_omcc_rx *r)
{
	u32 i;

	if (!uf_gmac_omcc_rx_valid(r) || r->head || r->held_revision)
		return -ESTALE;
	for (i = 0; i < r->count; i++) {
		const struct uf_gmac_rx_desc *d = &r->desc[i];
		u32 expected = BIT(31) | r->stride | (i + 1 == r->count ? BIT(30) : 0);

		if (READ_ONCE(d->opts1) != expected)
			return -ESTALE;
		dma_rmb();
		if (READ_ONCE(d->addr) != r->buffers + i * r->stride ||
		    READ_ONCE(d->opts2) || READ_ONCE(d->opts3) ||
		    READ_ONCE(d->opts1) != expected)
			return -EIO;
	}
	return 0;
}

/* A running engine may be writing any descriptor it owns, so do not look
 * at the tag words of those. The rest of the layout must still be ours. */
static inline int uf_gmac_omcc_rx_intact(const struct uf_gmac_omcc_rx *r)
{
	u32 i;

	if (!uf_gmac_omcc_rx_valid(r) || r->head >= r->count || r->held_revision)
		return -ESTALE;
	for (i = 0; i < r->count; i++) {
		const struct uf_gmac_rx_desc *d = &r->desc[i];
		u32 flags = READ_ONCE(d->opts1), end = i + 1 == r->count ? BIT(30) : 0;

		if (flags & BIT(31) ? flags != (BIT(31) | end | r->stride) : (flags & BIT(30)) != end)
			return -ESTALE;
		if (READ_ONCE(d->addr) != r->buffers + i * r->stride)
			return -EIO;
	}
	return 0;
}

/* A ring that never ran is untouched. One that runs only keeps its layout. */
static inline int uf_gmac_omcc_rx_ready(const struct uf_gmac_omcc_rx *r)
{
	return r->running ? uf_gmac_omcc_rx_intact(r) : uf_gmac_omcc_rx_pristine(r);
}

/* Hand back completed frames without reading them. Return how many. */
static inline int uf_gmac_omcc_rx_drop(struct uf_gmac_omcc_rx *r, u32 budget)
{
	u32 n;

	if (!uf_gmac_omcc_rx_valid(r) || r->head >= r->count)
		return -EIO;
	for (n = 0; n < budget; n++) {
		struct uf_gmac_rx_desc *d = &r->desc[r->head];
		u32 offset = r->head * r->stride, flags = READ_ONCE(d->opts1);
		bool last = r->head == r->count - 1;

		if (flags & BIT(31))
			break;
		dma_rmb();
		/* After a damaged descriptor nothing more may be armed. */
		if (READ_ONCE(d->addr) != r->buffers + offset || !!(flags & BIT(30)) != last)
			return -EIO;
		memzero_explicit(r->data + offset, r->stride);
		uf_gmac_rx_arm(d, r->buffers + offset, r->stride, last);
		r->head = last ? 0 : r->head + 1;
		uf_gmac_count(&r->dropped);
	}
	return n;
}

#define UF_GMAC_SWEEP_BUDGET 64U
#define UF_GMAC_SWEEP_MS     10U

/* Runs only between two owners, over coherent memory. It takes no lock and
 * touches no register. Damage ends it, and the next owner is refused. */
static inline void uf_gmac_omcc_rx_sweep(struct work_struct *work)
{
	struct uf_gmac_omcc_rx *r = container_of(to_delayed_work(work), struct uf_gmac_omcc_rx, sweep);
	int done = uf_gmac_omcc_rx_drop(r, UF_GMAC_SWEEP_BUDGET);

	if (done >= 0)
		schedule_delayed_work(&r->sweep, done == UF_GMAC_SWEEP_BUDGET ? 0 :
				      msecs_to_jiffies(UF_GMAC_SWEEP_MS));
}

static inline void uf_gmac_omcc_rx_free(void *data)
{
	struct uf_gmac_omcc_rx *r = data;

	cancel_delayed_work_sync(&r->sweep);
	/* Without a confirmed stop the device may still write here, and an
	 * owner may still read. Losing the memory is the lesser harm. */
	if (WARN_ON_ONCE(r->running || r->owner))
		return;
	dma_free_coherent(r->dev, r->count * r->stride, r->data, r->buffers);
	dma_free_coherent(r->dev, r->count * sizeof(*r->desc), r->desc, r->base);
}

static inline struct uf_gmac_omcc_rx *
uf_gmac_omcc_rx_alloc(struct device *dev, u32 count, u32 stride, u32 shift)
{
	struct uf_gmac_omcc_rx *r;
	size_t descriptors, bytes;
	int err = -ERANGE;

	if (!uf_gmac_rx_dimensions(count, stride, shift))
		return ERR_PTR(-EINVAL);
	descriptors = count * sizeof(*r->desc);
	bytes = count * stride;
	r = devm_kzalloc(dev, sizeof(*r), GFP_KERNEL);
	if (!r)
		return ERR_PTR(-ENOMEM);
	r->desc = dma_alloc_coherent(dev, descriptors, &r->base, GFP_KERNEL);
	if (!r->desc)
		goto free_ring;
	r->data = dma_alloc_coherent(dev, bytes, &r->buffers, GFP_KERNEL);
	if (!r->data)
		goto free_desc;
	r->count = count;
	r->stride = stride;
	r->shift = shift;
	r->dev = dev;
	INIT_DELAYED_WORK(&r->sweep, uf_gmac_omcc_rx_sweep);
	if (uf_gmac_omcc_rx_valid(r)) {
		err = devm_add_action_or_reset(dev, uf_gmac_omcc_rx_free, r);
		if (!err)
			return r;
	} else {
		uf_gmac_omcc_rx_free(r);
	}
	devm_kfree(dev, r);
	return ERR_PTR(err);
free_desc:
	dma_free_coherent(dev, descriptors, r->desc, r->base);
free_ring:
	devm_kfree(dev, r);
	return ERR_PTR(-ENOMEM);
}

static inline void uf_gmac_omcc_rx_wipe(struct uf_gmac_omcc_rx *r)
{
	memzero_explicit(r->data, r->count * r->stride);
	memset(r->desc, 0, r->count * sizeof(*r->desc));
	r->head = 0;
}

/* The owner must first mask the source and synchronize its poller. Leave
 * the ring bound to it if either is uncertain. A ring that never ran is
 * wiped. One that runs keeps its place, and the worker takes over. */
static inline int uf_gmac_omcc_rx_retire(struct uf_gmac_omcc_rx *r, struct uf_controller *c)
{
	ASSERT_RTNL();
	if (!c || (r->owner && r->owner != c))
		return -ESTALE;
	r->held_revision = r->gem = 0;
	r->epoch = 0;
	r->owner = NULL;
	if (r->running)
		schedule_delayed_work(&r->sweep, 0);
	else
		uf_gmac_omcc_rx_wipe(r);
	return 0;
}

/* Take a running ring back for a new session. The old stream lost its GEM
 * and SID entries long before. The pause only lets a frame that had already
 * left the switch reach memory, so that the second pass drops it as well. */
static inline int uf_gmac_omcc_rx_resume(struct uf_gmac_omcc_rx *r)
{
	unsigned int pass;
	int err = 0;

	ASSERT_RTNL();
	if (!r->running || r->owner || r->epoch)
		return -EBUSY;
	cancel_delayed_work_sync(&r->sweep);
	for (pass = 0; pass < 2 && err >= 0; pass++) {
		if (pass)
			usleep_range(200, 400);
		err = uf_gmac_omcc_rx_drop(r, r->count);
	}
	return err < 0 ? err : uf_gmac_omcc_rx_intact(r);
}

/* Only after the full stop: both engines off, all sources masked and
 * cleared, handlers finished, and the four words read back as zero. */
static inline int uf_gmac_omcc_rx_stopped(struct uf_gmac_omcc_rx *r)
{
	ASSERT_RTNL();
	cancel_delayed_work_sync(&r->sweep);
	r->running = false;
	r->no_echo = false;
	/* A controller that did not let go keeps the ring out of service. It
	 * can now confirm its closed gate and retire the ring itself. */
	if (r->owner || r->epoch)
		return -EBUSY;
	uf_gmac_omcc_rx_wipe(r);
	return 0;
}

/* The GMAC owns this slot for its entire lifetime. Only the controller
 * that reserved the dedicated RX ring may install a dispatch function.
 * The ISR never dereferences an owner outside the slot lock. Disabling
 * dispatch takes the same lock before waiting for NAPI in process context.
 */
struct uf_omcc_poller {
	struct napi_struct napi;
	spinlock_t lock;
	struct uf_controller *owner;
	bool (*interrupt)(struct uf_omcc_poller *);
	bool enabled, armed, waiting, failed, replay;
};

/* Invoked alongside the Ethernet ISR. A dormant slot never touches a
 * register and cannot claim a shared interrupt. */
static inline bool uf_gmac_rx_irq(struct uf_omcc_poller *p)
{
	unsigned long flags;
	bool handled = false;

	if (!READ_ONCE(p->enabled))
		return false;
	spin_lock_irqsave(&p->lock, flags);
	if (p->enabled && p->armed)
		handled = p->interrupt(p);
	spin_unlock_irqrestore(&p->lock, flags);
	return handled;
}

struct uf_gmac_tx_desc {
	u32 opts1, addr, opts2, opts3, opts4;
};

/* Only the descriptor array is device-visible. Never take the unmap
 * address, size or completion cookie from a device-written descriptor. */
struct uf_gmac_tx_slot {
	struct sk_buff *skb;
	dma_addr_t dma;
	u64 cookie; /* zero for in-band DSA Ethernet */
	u64 deadline_ns; /* absolute PON TX reclaim deadline */
	u32 generation; /* PON data only, never sent to the switch */
};

struct uf_gmac_data_binding {
	struct net_device *pon;
	bool (*live)(struct net_device *, u64 now); /* boot-time sample */
	bool (*receive)(struct net_device *, u32, struct sk_buff *);
	struct uf_service_vlans vlans;
	u64 timeout_ns;
	u32 generation, sid, rx_sid;
	bool failed;
};

/* Accumulate across service changes, including revoked returns. Count
 * descriptors, never bytes on the wire. A full GMAC stop cancels any
 * outstanding descriptors after the engine has been fenced. */
struct uf_gmac_data_counts {
	u32 posted, completed, discarded, busy, faults;
};

struct uf_gmac_omcc_binding {
	struct uf_controller *owner;
	int (*complete)(struct uf_controller *, u64, bool);
	int (*health)(struct uf_controller *);
	int (*inband)(struct uf_controller *, u64, u32, u32, u32, const u8 *, size_t);
	u32 rx_revision;
	u64 epoch, last_cookie;
	u32 sid, gem;
	bool extended;
};

struct uf_gmac_tx_ring {
	struct device *dev;
	struct uf_gmac_tx_desc *desc;
	struct uf_gmac_tx_slot *slot;
	dma_addr_t base;
	u32 count, head, tail;
	struct uf_gmac_omcc_binding omcc;
	u32 pending;
	/* Only live, consecutive controller cookies have an index here.
	 * Validate it against the slot and occupancy before using it. */
	u32 omcc_index[UF_OMCC_DEPTH];
	struct uf_gmac_data_binding data;
	struct uf_gmac_data_counts counts;
	u32 data_pending, oldest_data;
	u32 data_limit; /* PON share of the ring, from the ring owner */
	/* Frames published since the last doorbell, and whether the first
	 * of them found the ring empty and still needs the timer. */
	bool unkicked, was_empty;
};

/* Deadlines increase in posting order within one generation. Monitor
 * the oldest PON slot even when copper or OMCI is at the ring tail.
 * A timeout closes the service but never transfers buffer ownership. */
static inline bool uf_gmac_data_failed(struct uf_gmac_tx_ring *r, u64 now)
{
	if (r->data.pon && !r->data.failed && r->data_pending &&
	    now >= r->slot[r->oldest_data].deadline_ns) {
		uf_gmac_count(&r->counts.faults);
		WRITE_ONCE(r->data.failed, true);
	}
	return r->data.failed;
}

/* One reclaim pass, zeroed by the caller. The first PON slot samples the
 * clock and the service for all of them. The answer only separates
 * completed from discarded in the counters. */
struct uf_gmac_reap {
	u64 now;
	bool sampled, live;
};

/* The device owner sets the 32-bit DMA mask first. One owner serializes
 * both producers and reclaim with the same TX lock. Only it may ring the
 * doorbell, after advancing head. This code never accesses registers.
 */
static inline int uf_gmac_tx_alloc(struct uf_gmac_tx_ring *r, struct device *dev, u32 count)
{
	if (count < 2 || count > 2048 || !is_power_of_2(count))
		return -EINVAL;
	r->dev = dev;
	r->count = count;
	r->slot = devm_kcalloc(dev, count, sizeof(*r->slot), GFP_KERNEL);
	if (!r->slot)
		return -ENOMEM;
	r->desc = dmam_alloc_coherent(dev, count * sizeof(*r->desc), &r->base, GFP_KERNEL);
	if (!r->desc)
		return -ENOMEM;
	if (upper_32_bits(r->base))
		return -ERANGE;
	r->counts = (struct uf_gmac_data_counts){};
	r->head = r->tail = r->pending = r->data_pending = 0;
	r->data_limit = count;
	r->unkicked = r->was_empty = false;
	r->data = (struct uf_gmac_data_binding){};
	r->omcc = (struct uf_gmac_omcc_binding){ 0 };
	memset(r->desc, 0, count * sizeof(*r->desc));
	r->desc[count - 1].opts1 = BIT(30);
	return 0;
}

static inline bool uf_gmac_tx_lan_full(const struct uf_gmac_tx_ring *r)
{
	return !uf_gmac_lan_space(r->head, r->tail, r->count, r->pending, !!r->omcc.owner);
}

/* Hint for a PON producer without the lock, to spare a full ring the
 * cache writeback. Only uf_gmac_tx_place() decides. */
static inline bool uf_gmac_tx_data_full(const struct uf_gmac_tx_ring *r)
{
	return READ_ONCE(r->data_pending) >= r->data_limit ||
	       !uf_gmac_lan_space(READ_ONCE(r->head), READ_ONCE(r->tail), r->count,
				  READ_ONCE(r->pending), !!READ_ONCE(r->omcc.owner));
}

/* Bind and unbind under the same lock as post and reap. The owner must
 * update the netdev stop/wake state when changing the reservation. The
 * completion callback runs with this lock held and cannot take it again.
 */
static inline int uf_gmac_tx_bind(struct uf_gmac_tx_ring *r,
				  const struct uf_gmac_omcc_binding *b)
{
	if (!b || !b->owner || !b->complete || !b->epoch ||
	    b->sid > UF_MAX_SID || b->gem > 0xfff || r->count <= UF_OMCC_DEPTH + 1)
		return -EINVAL;
	if (r->omcc.owner || r->pending || r->data_pending || r->data.pon)
		return -EBUSY;
	if (uf_gmac_lan_space(r->head, r->tail, r->count, 0, 0) < UF_OMCC_DEPTH)
		return -ENOSPC;
	r->omcc = *b;
	return 0;
}

/* Stop callbacks immediately. This does not fence the optical stream.
 * Keep mappings until hardware returns OWN. The pending count prevents
 * late completions from reaching a replacement controller.
 */
static inline int uf_gmac_tx_unbind(struct uf_gmac_tx_ring *r, struct uf_controller *owner)
{
	if (!owner || (r->omcc.owner && r->omcc.owner != owner))
		return -ESTALE;
	r->omcc = (struct uf_gmac_omcc_binding){ 0 };
	return r->pending ? -EINPROGRESS : 0;
}

/* Writes the cache back, so Ethernet producers call it before taking the
 * lock they share. A mapping alone gives the device nothing. */
static inline int uf_gmac_tx_map(struct device *dev, struct sk_buff *skb, dma_addr_t *dma)
{
	if (!skb || skb_is_nonlinear(skb))
		return -EINVAL;
	*dma = dma_map_single(dev, skb->data, skb->len, DMA_TO_DEVICE);
	if (dma_mapping_error(dev, *dma))
		return -EIO;
	if (upper_32_bits(*dma)) {
		dma_unmap_single(dev, *dma, skb->len, DMA_TO_DEVICE);
		return -ERANGE;
	}
	return 0;
}

/* On success the ring owns the mapped linear skb until reclaim or a
 * fenced shutdown. On failure the caller retains skb and mapping.
 * Only the in-kernel management binding may pass a non-NULL tx. A PON
 * producer passes its generation and the clock sample of its decision.
 */
static inline int uf_gmac_tx_place(struct uf_gmac_tx_ring *r, struct sk_buff *skb, dma_addr_t dma,
				   const struct uf_gmac_omcc_tx *tx, u32 generation, u64 now)
{
	struct uf_gmac_tx_desc *d = &r->desc[r->head];
	struct uf_gmac_tx_slot *slot = &r->slot[r->head];
	struct uf_gmac_omcc_binding *b = &r->omcc;
	struct uf_gmac_tx_plan plan;
	int err;

	if (generation && tx)
		return -EINVAL;
	if (tx) {
		if (!b->owner)
			return -ENOLINK;
		if ((tx->extended && !b->extended) || tx->owner != b->owner || tx->epoch != b->epoch ||
		    tx->sid != b->sid || tx->gem != b->gem || tx->cookie <= b->last_cookie)
			return -ESTALE;
		if (r->pending >= UF_OMCC_DEPTH)
			return -EBUSY;
	} else if (uf_gmac_tx_lan_full(r) || (generation && r->data_pending >= r->data_limit)) {
		return -EBUSY;
	}
	if (slot->skb)
		return -EBUSY;
	err = uf_gmac_tx_plan_size(&plan, tx ? &tx->route : NULL, tx ? tx->sid : 0,
			      skb->len, r->head, r->tail,
			      r->count, READ_ONCE(d->opts1), tx && tx->extended);
	if (err)
		return err;
	*slot = (struct uf_gmac_tx_slot){ .skb = skb, .dma = dma, .generation = generation };
	if (generation) {
		slot->deadline_ns = now + r->data.timeout_ns;
		if (!r->data_pending)
			r->oldest_data = r->head;
		r->data_pending++;
		uf_gmac_count(&r->counts.posted);
	}
	if (tx) {
		slot->cookie = b->last_cookie = tx->cookie;
		r->omcc_index[tx->cookie % UF_OMCC_DEPTH] = r->head;
		r->pending++;
	}
	d->addr = lower_32_bits(dma);
	d->opts2 = plan.opts2;
	d->opts3 = plan.opts3;
	d->opts4 = plan.opts4;
	dma_wmb();
	WRITE_ONCE(d->opts1, plan.opts1 | BIT(31));
	dma_wmb();
	r->head = plan.next;
	return 0;
}

static inline int uf_gmac_tx_post(struct uf_gmac_tx_ring *r, struct sk_buff *skb,
				  const struct uf_gmac_omcc_tx *tx)
{
	dma_addr_t dma;
	int err = uf_gmac_tx_map(r->dev, skb, &dma);

	if (err)
		return err;
	err = uf_gmac_tx_place(r, skb, dma, tx, 0, 0);
	if (err)
		dma_unmap_single(r->dev, dma, skb->len, DMA_TO_DEVICE);
	return err;
}

/* PON requires a TX mode that preserves the submitted command and route
 * on return. Reconstruct them from CPU state after OWN and dma_rmb().
 * Never infer the stream, length, mapping or ring end from the device.
 * A real owner must still qualify the writeback format on its silicon. */
static inline bool uf_gmac_pon_tx_returned(const struct uf_gmac_tx_desc *d, u32 opts1, u32 len,
					  bool last, bool management, u32 sid)
{
	struct uf_gmac_tx_route route = {};

	if (management && uf_gmac_mgmt_tx(&route, sid))
		return false;
	return opts1 == uf_gmac_tx_control(len, last) &&
	       READ_ONCE(d->opts2) == route.opts2 && READ_ONCE(d->opts3) == route.opts3 &&
	       !READ_ONCE(d->opts4);
}

/* Never skip a busy descriptor, even if a later one has completed.
 * A returned skb belongs to the caller, including on address mismatch.
 * OWN clear alone says nothing about delivery on the optical line.
 */
static inline struct sk_buff *uf_gmac_tx_reap(struct uf_gmac_tx_ring *r,
					      u64 *cookie, bool *valid, bool *is_data,
					      struct uf_gmac_reap *pass)
{
	struct uf_gmac_tx_desc *d = &r->desc[r->tail];
	struct uf_gmac_tx_slot *slot = &r->slot[r->tail];
	struct sk_buff *skb = slot->skb;
	u32 generation = slot->generation, opts1;

	*cookie = 0;
	*valid = false;
	if (is_data)
		*is_data = false;
	if (r->head == r->tail)
		return NULL;
	opts1 = READ_ONCE(d->opts1);
	if (opts1 & BIT(31))
		return NULL;
	dma_rmb();
	if (WARN_ON_ONCE(!skb))
		return NULL;
	*valid = READ_ONCE(d->addr) == slot->dma;
	*cookie = slot->cookie;
	if (*valid && (*cookie || generation))
		*valid = uf_gmac_pon_tx_returned(d, opts1, skb->len, r->tail == r->count - 1,
					       !!*cookie, r->omcc.sid);
	if (generation) {
		if (!pass->sampled) {
			pass->sampled = true;
			pass->now = ktime_get_boottime_ns();
			pass->live = r->data.pon && r->data.live(r->data.pon, pass->now);
		}
		uf_gmac_data_failed(r, pass->now);
	}
	dma_unmap_single(r->dev, slot->dma, skb->len, DMA_TO_DEVICE);
	*slot = (struct uf_gmac_tx_slot){ 0 };
	r->tail = (r->tail + 1) & (r->count - 1);
	if (generation) {
		if (is_data)
			*is_data = true;
		if (WARN_ON_ONCE(!r->data_pending)) {
			*valid = false;
			return skb;
		}
		r->data_pending--;
		if (r->data_pending) {
			u32 i = r->tail;

			while (i != r->head && !r->slot[i].generation)
				i = (i + 1) & (r->count - 1);
			r->oldest_data = i;
		}
		if (!*valid)
			uf_gmac_count(&r->counts.faults);
		/* A revoked descriptor retains no pointer to the old owner. */
		if (generation != r->data.generation || !r->data.pon) {
			*valid = false;
		} else if (!*valid) {
			WRITE_ONCE(r->data.failed, true);
		} else if (r->data.failed || !pass->live) {
			*valid = false;
		}
		uf_gmac_count(*valid ? &r->counts.completed : &r->counts.discarded);
	}
	if (*cookie) {
		if (WARN_ON_ONCE(!r->pending)) {
			*valid = false;
			return skb;
		}
		r->pending--;
		if (!r->omcc.owner || r->omcc.complete(r->omcc.owner, *cookie, *valid))
			*valid = false;
	}
	return skb;
}

/* Only after the owner has stopped the engine and all callbacks. This is
 * cancellation, never a successful completion. Do not flush a live LAN
 * ring merely to revoke one management stream.
 */
static inline void uf_gmac_tx_discard_fenced(struct uf_gmac_tx_ring *r)
{
	u32 i;

	for (i = 0; i < r->count; i++) {
		struct uf_gmac_tx_slot *slot = &r->slot[i];

		if (!slot->skb)
			continue;
		if (slot->generation)
			uf_gmac_count(&r->counts.discarded);
		dma_unmap_single(r->dev, slot->dma, slot->skb->len, DMA_TO_DEVICE);
		dev_kfree_skb_any(slot->skb);
		*slot = (struct uf_gmac_tx_slot){ 0 };
	}
	memset(r->desc, 0, r->count * sizeof(*r->desc));
	r->desc[r->count - 1].opts1 = BIT(30);
	r->head = r->tail = r->pending = r->data_pending = 0;
	r->unkicked = r->was_empty = false;
	r->data = (struct uf_gmac_data_binding){};
	r->omcc = (struct uf_gmac_omcc_binding){ 0 };
}

/* One shared in-band RX ring, separate from the management RX ring.
 * The bitmap is CPU-only. Use the same lock as the data binding. */
#define UF_GMAC_INGRESS_MAX 1024
struct uf_gmac_rx_counts {
	u32 accepted, stale, inactive, rejected;
};

struct uf_gmac_ingress {
	struct uf_gmac_rx_desc *desc;
	dma_addr_t base;
	u32 count;
	DECLARE_BITMAP(stale, UF_GMAC_INGRESS_MAX);
	u32 marked; /* bits set in stale, so that NAPI can test it unlocked */
	/* Downstream data admission. The chip has no gate for it alone. */
	bool closed;
	struct uf_gmac_rx_counts counts;
};

/* Shared LAN/PON rings only. This list deliberately excludes the ISR,
 * statistics, payloads, queue 2 and all writable entry points. */
enum uf_gmac_field {
	UF_GMAC_IO, UF_GMAC_IO1, UF_GMAC_CMD, UF_GMAC_TAG,
	UF_GMAC_RX_BASE, UF_GMAC_RX_SIZE, UF_GMAC_RX_NUM, UF_GMAC_TX_BASE,
	UF_GMAC_FIELDS,
};

/* Built into the conduit driver. Management and Ethernet producers use
 * the same lock as NAPI reclaim. The port lives until netdev teardown.
 * The board owner must validate framing and inhibit the stream before
 * asking for a reservation. No userspace entry point or raw TX API.
 */
struct uf_gmac_tx_port {
	struct net_device *ndev;
	struct uf_gmac_tx_ring *ring;
	struct uf_gmac_ingress ingress;
	struct uf_gmac_omcc_rx *rx;
	struct uf_omcc_poller poller;
	bool dedicated_pon;
	enum uf_rx1_mode rx1;
	/* Only an owner with a verified variable-length TX mode may set this. */
	bool extended;
	spinlock_t *lock;
	int (*kick)(struct uf_gmac_tx_port *, bool);
	int (*read_ring)(struct uf_gmac_tx_port *, enum uf_gmac_field, u32 *);
};

/* Allocate once on the same DMA device as the LAN. One fixed layout for the
 * lifetime of the GMAC. Merely preparing storage publishes no address,
 * claims no interrupt, and never writes the ring selection registers. */
static inline struct uf_gmac_omcc_rx *
uf_gmac_port_prepare_rx(struct uf_gmac_tx_port *p, u32 count, u32 stride, u32 shift, bool extended)
{
	struct uf_gmac_omcc_rx *rx;

	ASSERT_RTNL();
	if (!p || !p->ring || !p->ring->dev)
		return ERR_PTR(-ENODEV);
	if (!uf_gmac_rx_dimensions(count, stride, shift))
		return ERR_PTR(-EINVAL);
	if (extended && !p->extended)
		return ERR_PTR(-EOPNOTSUPP);
	if (!uf_gmac_omci_fits(stride, shift, extended))
		return ERR_PTR(-EMSGSIZE);
	rx = p->rx;
	if (!rx) {
		rx = uf_gmac_omcc_rx_alloc(p->ring->dev, count, stride, shift);
		if (!IS_ERR(rx))
			p->rx = rx;
		return rx;
	}
	if (!uf_gmac_omcc_rx_valid(rx))
		return ERR_PTR(-EINVAL);
	if (rx->owner || rx->epoch || (rx->head && !rx->running) || rx->held_revision ||
	    rx->count != count || rx->stride != stride || rx->shift != shift)
		return ERR_PTR(-EBUSY);
	return rx;
}

static inline bool uf_gmac_port_live(const struct uf_gmac_tx_port *p)
{
	return netif_running(p->ndev) && netif_device_present(p->ndev) &&
	       netif_carrier_ok(p->ndev);
}

static inline bool uf_gmac_ingress_valid(const struct uf_gmac_tx_port *p)
{
	return p->dedicated_pon && p->ingress.desc && p->ingress.count >= 16 &&
	       p->ingress.count <= UF_GMAC_INGRESS_MAX && is_power_of_2(p->ingress.count);
}

/* The masks are compile-time checked against rtl960x_gmac.h in the
 * conduit. Ignore the moving current offset, thresholds and TX poll.
 * No software register cache, IRQ acknowledgements or queue writes. */
#define UF_GMAC_IO_REQUIRED (BIT(30) | BIT(5) | BIT(4))
#define UF_GMAC_SIZE_MASK (GENMASK(15, 8) | GENMASK(3, 0))
#define UF_GMAC_NUM_MASK (GENMASK(31, 24) | GENMASK(7, 4))

static inline bool uf_gmac_rings_disjoint(dma_addr_t a, u32 bytes, dma_addr_t b, u32 size)
{
	/* Check the last byte before addition, including on 32-bit MIPS. */
	if (!bytes || !size || !IS_ALIGNED(a, 4) || !IS_ALIGNED(b, 4) ||
	    a > U32_MAX - (bytes - 1) || b > U32_MAX - (size - 1))
		return false;
	return a + (bytes - 1) < b || b + (size - 1) < a;
}

/* RTNL pins the netdev, allocations and register mapping. NAPI and TX
 * producers may run, so compare only the immutable layout and mode bits.
 * Two matching passes are a prerequisite for using the rings. They do
 * not establish engine idle or certify the separate management queue. The
 * Ethernet driver holds the only body, so it never depends on the switch. */
int uf_gmac_check_shared(struct uf_gmac_tx_port *p);
#ifdef UF_GMAC_SHARED_BODY
/* Only the explicit sysfs reading asks for the first mismatch. Never take
 * another sample to explain a failure, as the field may have changed. */
struct uf_gmac_difference {
	enum uf_gmac_field field;
	u32 seen, expected;
};

static int uf_gmac_compare_shared(struct uf_gmac_tx_port *p, struct uf_gmac_difference *diff)
{
	const struct uf_gmac_tx_ring *tx;
	const struct uf_gmac_ingress *rx;
	const struct uf_gmac_omcc_rx *m;
	u32 rb, tb, n, pass, i;
	enum uf_rx1_mode mode;
	u32 masks[UF_GMAC_FIELDS] = {
		UF_GMAC_IO_REQUIRED, UF_GMAC_IO1_MASK, BIT(2), BIT(31),
		U32_MAX, UF_GMAC_SIZE_MASK, UF_GMAC_NUM_MASK, U32_MAX,
	};
	u32 expected[UF_GMAC_FIELDS] = {
		[UF_GMAC_IO] = UF_GMAC_IO_REQUIRED, [UF_GMAC_IO1] = UF_GMAC_IO1_REQUIRED,
	};

	ASSERT_RTNL();
	if (!p || !p->ndev || !p->read_ring || !p->ring || !uf_gmac_ingress_valid(p))
		return -ENODEV;
	if (!uf_gmac_port_live(p))
		return -ENETDOWN;
	mode = READ_ONCE(p->rx1);
	if (mode != UF_RX1_NORMAL && mode != UF_RX1_WAIT_FRAME && mode != UF_RX1_CONFIRMED)
		return -EIO;
	masks[UF_GMAC_IO1] = uf_rx1_mask(mode);
	expected[UF_GMAC_IO1] = uf_rx1_expected(mode);
	tx = p->ring;
	rx = &p->ingress;
	m = p->rx;
	if (!tx->desc || !tx->slot || !is_power_of_2(tx->count) ||
	    tx->count <= UF_OMCC_DEPTH + 1 || tx->count > 2048)
		return -ERANGE;
	rb = rx->count * sizeof(*rx->desc);
	tb = tx->count * sizeof(*tx->desc);
	if (!uf_gmac_rings_disjoint(rx->base, rb, tx->base, tb))
		return -ERANGE;
	if (m) {
		u32 descriptors, payload;

		if (!uf_gmac_omcc_rx_valid(m))
			return -ERANGE;
		descriptors = m->count * sizeof(*m->desc);
		payload = m->count * m->stride;
		if (!uf_gmac_rings_disjoint(rx->base, rb, m->base, descriptors) ||
		    !uf_gmac_rings_disjoint(tx->base, tb, m->base, descriptors) ||
		    !uf_gmac_rings_disjoint(rx->base, rb, m->buffers, payload) ||
		    !uf_gmac_rings_disjoint(tx->base, tb, m->buffers, payload))
			return -ERANGE;
	}
	n = rx->count - 1;
	expected[UF_GMAC_RX_BASE] = lower_32_bits(rx->base);
	expected[UF_GMAC_TX_BASE] = lower_32_bits(tx->base);
	expected[UF_GMAC_RX_SIZE] = ((n & 0xff) << 8) | (n >> 8);
	expected[UF_GMAC_RX_NUM] = ((n & 0xff) << 24) | ((n >> 8) << 4);
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < UF_GMAC_FIELDS; i++) {
			u32 value = ~expected[i];
			int err = p->read_ring(p, i, &value);

			if (err)
				return err < 0 ? err : -EIO;
			if ((value & masks[i]) != expected[i]) {
				if (diff) {
					diff->field = i;
					if (i != UF_GMAC_RX_BASE && i != UF_GMAC_TX_BASE) {
						diff->seen = value & masks[i];
						diff->expected = expected[i];
					}
				}
				return -ESTALE;
			}
		}
	}
	if (!uf_gmac_port_live(p))
		return -ENETDOWN;
	return mode == UF_RX1_WAIT_FRAME ? -EAGAIN : 0;
}

int uf_gmac_check_shared(struct uf_gmac_tx_port *p)
{
	return uf_gmac_compare_shared(p, NULL);
}

static inline ssize_t uf_gmac_ring_report(struct uf_gmac_tx_port *p, char *buf)
{
	static const char * const fields[UF_GMAC_FIELDS] = {
		"io_cmd", "io_cmd1", "cmd", "cputagcr", "rx_base", "rx_size", "rx_num", "tx_base",
	};
	struct uf_gmac_difference diff = { .field = UF_GMAC_FIELDS };
	const char *state;
	int err;

	if (!capable(CAP_NET_ADMIN))
		return -EPERM;
	if (!rtnl_trylock())
		return -EBUSY;
	err = p && p->ndev && p->ndev->reg_state == NETREG_REGISTERED ?
		uf_gmac_compare_shared(p, &diff) : -ENODEV;
	rtnl_unlock();
	if (err == -ESTALE && diff.field < UF_GMAC_FIELDS) {
		/* Neither the hardware nor the allocation address may leave the driver. */
		if (diff.field == UF_GMAC_RX_BASE || diff.field == UF_GMAC_TX_BASE)
			return sysfs_emit(buf, "gmac=v1 shared=mismatch field=%s\n", fields[diff.field]);
		return sysfs_emit(buf, "gmac=v1 shared=mismatch field=%s seen=%08x expected=%08x\n",
				  fields[diff.field], diff.seen, diff.expected);
	}
	switch (err) {
	case 0: state = "matched"; break;
	case -EAGAIN: state = "waiting_rx"; break;
	case -ENETDOWN: state = "down"; break;
	case -ESTALE: state = "mismatch"; break;
	case -ERANGE: state = "layout"; break;
	default: state = "unavailable"; break;
	}
	return sysfs_emit(buf, "gmac=v1 shared=%s\n", state);
}
#endif

/* NAPI owns the current index until rearm. Check the end marker before
 * reading a buffer or using its contents to classify the source port. */
static inline int uf_gmac_ingress_done(struct uf_gmac_rx *out, const struct uf_gmac_ingress *rx,
				      u32 i, dma_addr_t expected, u32 max_len)
{
	int len;

	if (i >= rx->count)
		return -EINVAL;
	len = uf_gmac_rx_check(out, &rx->desc[i], expected, max_len);
	if (len > 0 && !!(out->opts1 & BIT(30)) != (i == rx->count - 1))
		return -EIO;
	return len;
}

/* Called before the scheduler opens the stream. The owner must already
 * have inhibited and drained the old stream. Check every slot, including
 * completed descriptors beyond a gap or in the middle of a NAPI poll. */
static inline void uf_gmac_ingress_snapshot(struct uf_gmac_tx_port *p)
{
	struct uf_gmac_ingress *rx = &p->ingress;
	u32 i, marked = 0;

	lockdep_assert_held(p->lock);
	bitmap_zero(rx->stale, rx->count);
	for (i = 0; i < rx->count; i++)
		if (!(READ_ONCE(rx->desc[i].opts1) & BIT(31))) {
			__set_bit(i, rx->stale);
			marked++;
		}
	WRITE_ONCE(rx->marked, marked);
}

/* Marks exist only during the first lap after a generation change. NAPI
 * takes the lock for that lap alone, even when allocation failed and it
 * reuses the same buffer. A mark that this unlocked test misses stays set
 * and costs one new PON frame. It never admits an old one. */
static inline void uf_gmac_ingress_rearm(struct uf_gmac_tx_port *p, u32 i,
					 dma_addr_t dma, u32 size)
{
	struct uf_gmac_ingress *rx = &p->ingress;

	if (unlikely(READ_ONCE(rx->marked))) {
		spin_lock_bh(p->lock);
		if (__test_and_clear_bit(i, rx->stale))
			WRITE_ONCE(rx->marked, rx->marked - 1);
		spin_unlock_bh(p->lock);
	}
	uf_gmac_rx_arm(&rx->desc[i], dma, size, i == rx->count - 1);
}

/* Both RX1 paths keep the descriptor CPU-owned until the controller
 * has checked the binding and copied the request under its queue lock. */
static inline bool uf_gmac_ingress_omcc_locked(struct uf_gmac_tx_port *p, u32 i,
					       const u8 *frame, u32 len, u32 raw)
{
	struct uf_gmac_omcc_binding *m = &p->ring->omcc;
	u32 opts = READ_ONCE(p->ingress.desc[i].opts1);

	lockdep_assert_held(p->lock);
	return m->inband && m->owner && m->rx_revision && uf_gmac_port_live(p) &&
	       READ_ONCE(p->rx1) == UF_RX1_CONFIRMED &&
	       (opts & 0xb9203fffU) == (0x30000000U | raw) &&
	       !!(opts & BIT(30)) == (i == p->ingress.count - 1) &&
	       !m->inband(m->owner, m->epoch, m->rx_revision, m->sid, m->gem, frame, len);
}

/* No Ethernet padding. The MIC must be present with or without the
 * additional four GMAC bytes. A short descriptor never enters DSA. */
static inline bool uf_gmac_ingress_compact(struct uf_gmac_tx_port *p, u32 i,
					   const u8 *frame, u32 raw)
{
	struct uf_gmac_ingress *rx = &p->ingress;
	const u32 size = UF_9607C_OMCI_BYTES + UF_TAG_LEN;
	bool accepted = false;

	if (!p->dedicated_pon || (raw != size && raw != size + UF_9607C_OMCI_EXTRA) ||
	    !uf_gmac_from_pon(frame + 12, UF_TAG_LEN) || frame[15] != UF_OMCC_REASON)
		return false;
	spin_lock_bh(p->lock);
	if (!uf_gmac_ingress_valid(p) || i >= rx->count)
		uf_gmac_count(&rx->counts.rejected);
	else if (test_bit(i, rx->stale))
		uf_gmac_count(&rx->counts.stale);
	else if (!uf_gmac_ingress_omcc_locked(p, i, frame, size, raw))
		uf_gmac_count(&rx->counts.rejected);
	else
		accepted = true;
	spin_unlock_bh(p->lock);
	return accepted;
}

/* Called by NAPI after unmapping, with the complete linear Ethernet
 * frame, no FCS. False leaves a copper skb untouched for DSA/GRO.
 * The lower RX handler holds the exclusive attachment. Its unregister
 * waits for this RCU section before the service can be replaced. */
static inline bool uf_gmac_ingress_receive(struct uf_gmac_tx_port *p, u32 i,
					    struct sk_buff *skb)
{
	struct uf_gmac_ingress *rx = &p->ingress;
	struct uf_gmac_data_binding *b = &p->ring->data;
	struct uf_gmac_omcc_binding *m = &p->ring->omcc;
	bool accepted = false;

	if (!p->dedicated_pon || skb_headlen(skb) < 2 * ETH_ALEN ||
	    !uf_gmac_from_pon(skb->data + 2 * ETH_ALEN, skb_headlen(skb) - 2 * ETH_ALEN))
		return false;
	rcu_read_lock();
	spin_lock_bh(p->lock);
	if (!uf_gmac_ingress_valid(p) || i >= rx->count) {
		uf_gmac_count(&rx->counts.rejected);
	} else if (test_bit(i, rx->stale)) {
		uf_gmac_count(&rx->counts.stale);
	} else if (m->inband && m->owner && m->rx_revision && uf_gmac_port_live(p) &&
		   (skb->data[15] == UF_OMCC_REASON || (!b->pon && skb->len <= 68))) {
		/* The regular NAPI loop checked the DMA address and EOR before
		 * unmapping. Keep this slot CPU-owned until the copy is complete.
		 * A trap must never be handed to the Ethernet service. */
		if (skb_headlen(skb) != skb->len || skb_shared(skb) || skb_pfmemalloc(skb) ||
		    skb_vlan_tag_present(skb) ||
		    !uf_gmac_ingress_omcc_locked(p, i, skb->data, skb->len, skb->len + 4))
			uf_gmac_count(&rx->counts.rejected);
	} else if (rx->closed || !b->pon || !rcu_dereference(p->ndev->rx_handler) ||
		   rcu_dereference(p->ndev->rx_handler_data) != b->pon ||
		   !uf_gmac_port_live(p) || !b->live(b->pon, ktime_get_boottime_ns())) {
		uf_gmac_count(&rx->counts.inactive);
	} else {
		/* Only the unshared DMA buffer may be transformed. Do not
		 * pass memory-reserve skbs to netif_receive_skb_core(). */
		if (skb->len >= ETH_ZLEN + UF_TAG_LEN && !skb_is_nonlinear(skb) &&
		    skb->len <= ETH_FRAME_LEN + UF_TAG_LEN +
				(get_unaligned_be16(skb->data + 20) == ETH_P_8021Q ? VLAN_HLEN : 0) &&
		    !skb_shared(skb) && !skb_pfmemalloc(skb) && !skb_vlan_tag_present(skb) &&
		    !uf_tag_rx(skb->data + 2 * ETH_ALEN, b->rx_sid))
			accepted = b->receive(b->pon, b->generation, skb);
		if (!accepted)
			dev_core_stats_rx_dropped_inc(b->pon);
		uf_gmac_count(accepted ? &rx->counts.accepted : &rx->counts.rejected);
	}
	spin_unlock_bh(p->lock);
	/* Never defer PON traffic to a lower GRO list or an RPS backlog
	 * that can outlive this attachment. Never call the stack locked. */
	if (accepted)
		netif_receive_skb_core(skb);
	else
		dev_kfree_skb_any(skb);
	rcu_read_unlock();
	return true;
}

/* Admission of downstream data for an owner without a hardware gate. A
 * frame that completed before the opening belongs to an earlier grant. */
static inline int uf_gmac_data_admit(struct uf_gmac_tx_port *p, bool open)
{
	ASSERT_RTNL();
	if (!p || !p->ring || !p->lock || !uf_gmac_ingress_valid(p))
		return -ENODEV;
	spin_lock_bh(p->lock);
	if (open)
		uf_gmac_ingress_snapshot(p);
	p->ingress.closed = !open;
	spin_unlock_bh(p->lock);
	return 0;
}

/* Call before reserve(), with no CAM or VLAN changes yet. Old mappings
 * stay on the shared ring until OWN is returned. LAN remains usable. */
static inline int uf_gmac_data_idle(struct uf_gmac_tx_port *p)
{
	int err;

	ASSERT_RTNL();
	if (!p || !p->ring || !p->kick || !p->lock || !uf_gmac_ingress_valid(p))
		return -ENODEV;
	err = uf_gmac_check_shared(p);
	if (err)
		return err;
	spin_lock_bh(p->lock);
	err = p->ring->data.pon ? -EBUSY : p->ring->data_pending ? -EAGAIN : 0;
	spin_unlock_bh(p->lock);
	return err;
}

static inline int uf_gmac_data_bind(struct uf_gmac_tx_port *p, struct net_device *pon,
				    bool (*live)(struct net_device *, u64),
				    bool (*receive)(struct net_device *, u32, struct sk_buff *),
				    const struct uf_pon_service *s,
				    u32 timeout_ms)
{
	struct uf_gmac_tx_ring *r = p->ring;
	int err = 0;

	ASSERT_RTNL();
	if (!pon || !live || !receive || !timeout_ms || !s->generation || s->lower != p->ndev ||
	    !uf_gmac_ingress_valid(p) || s->rx_sid > UF_MAX_SID ||
	    s->tx_sid > UF_MAX_SID || !uf_vlans_valid(&s->vlans))
		return -EINVAL;
	err = uf_gmac_check_shared(p);
	if (err)
		return err;
	spin_lock_bh(p->lock);
	if (!uf_gmac_port_live(p))
		err = -ENETDOWN;
	else if (r->data.pon || r->data_pending)
		err = -EBUSY;
	else if (r->omcc.owner && (r->omcc.epoch != s->epoch || r->omcc.sid == s->tx_sid ||
				   r->omcc.sid == s->rx_sid))
		err = -ESTALE;
	else {
		uf_gmac_ingress_snapshot(p);
		r->data = (struct uf_gmac_data_binding){
			.pon = pon, .live = live, .generation = s->generation,
			.receive = receive, .rx_sid = s->rx_sid,
			.timeout_ns = (u64)timeout_ms * NSEC_PER_MSEC,
			.sid = s->tx_sid, .vlans = s->vlans,
		};
	}
	spin_unlock_bh(p->lock);
	return err;
}

static inline int uf_gmac_data_unbind(struct uf_gmac_tx_port *p, struct net_device *pon,
				      u32 generation)
{
	struct uf_gmac_data_binding *b = &p->ring->data;
	int err = 0;

	ASSERT_RTNL();
	spin_lock_bh(p->lock);
	if (b->pon != pon || b->generation != generation)
		err = -ESTALE;
	else
		*b = (struct uf_gmac_data_binding){};
	spin_unlock_bh(p->lock);
	return err;
}

static inline int uf_gmac_data_verify(struct uf_gmac_tx_port *p, struct net_device *pon,
				      const struct uf_pon_service *s)
{
	struct uf_gmac_data_binding *b;
	int err = 0;

	ASSERT_RTNL();
	if (!p || p->ndev != s->lower)
		return -ENODEV;
	err = uf_gmac_check_shared(p);
	if (err)
		return err;
	spin_lock_bh(p->lock);
	b = &p->ring->data;
	if (uf_gmac_data_failed(p->ring, ktime_get_boottime_ns()))
		err = -EIO;
	else if (!b->live || !b->receive || !uf_gmac_ingress_valid(p) ||
		 b->pon != pon || b->generation != s->generation || b->rx_sid != s->rx_sid ||
		 b->sid != s->tx_sid || !uf_vlans_equal(&b->vlans, &s->vlans))
		err = -ESTALE;
	spin_unlock_bh(p->lock);
	return err;
}

/* One doorbell starts the engine for every published descriptor. Whoever
 * rings it also passes on the timer request of a pending batch. */
static inline int uf_gmac_tx_ring_doorbell(struct uf_gmac_tx_port *p, bool empty)
{
	struct uf_gmac_tx_ring *r = p->ring;

	lockdep_assert_held(p->lock);
	if (r->unkicked && r->was_empty)
		empty = true;
	WRITE_ONCE(r->unkicked, false);
	r->was_empty = false;
	return p->kick(p, empty);
}

static inline int uf_gmac_data_kick(struct uf_gmac_tx_port *p)
{
	int err = p->ring->unkicked ? uf_gmac_tx_ring_doorbell(p, false) : 0;

	if (err) {
		uf_gmac_count(&p->ring->counts.faults);
		WRITE_ONCE(p->ring->data.failed, true);
	}
	return err;
}

/* A list can end in a frame that never reaches the ring. Its producer
 * sees its own frames here without the lock. */
static inline void uf_gmac_data_flush(struct uf_gmac_tx_port *p)
{
	if (!READ_ONCE(p->ring->unkicked))
		return;
	spin_lock_bh(p->lock);
	uf_gmac_data_kick(p);
	spin_unlock_bh(p->lock);
}

/* Called from pon0 ndo_start_xmit. Consume the skb on every path. A
 * successful place transfers ownership even if the subsequent kick fails.
 * No lower qdisc can retain an unversioned PON packet across cutover.
 * With more, the doorbell waits for the end of the list. */
static inline int uf_gmac_data_send(struct uf_gmac_tx_port *p, struct net_device *pon,
				    u32 generation, struct sk_buff *skb, bool more)
{
	struct uf_gmac_tx_ring *r = p->ring;
	struct uf_gmac_data_binding *b = &r->data;
	int mapped, err, rc;
	dma_addr_t dma = 0;
	bool empty;
	u64 now;

	if (skb->dev != p->ndev || skb_is_gso(skb) || skb_vlan_tag_present(skb) ||
	    skb->ip_summed == CHECKSUM_PARTIAL)
		mapped = -EINVAL;
	else
		mapped = uf_gmac_tx_data_full(r) ? -EBUSY : uf_gmac_tx_map(r->dev, skb, &dma);
	spin_lock_bh(p->lock);
	if (!pon || !generation || b->pon != pon || b->generation != generation)
		err = -ESTALE;
	else if (b->failed)
		err = -ENOLINK;
	else
		err = mapped ? 0 : uf_gmac_data_frame(skb->data, skb->len, b->sid, &b->vlans);
	if (!err) {
		/* An IRQ can revoke online without this lock. Take the clock
		 * and the only full answer last, right before OWN. */
		empty = r->head == r->tail;
		now = ktime_get_boottime_ns();
		if (uf_gmac_data_failed(r, now) || !uf_gmac_port_live(p) || !b->live(pon, now))
			err = -ENOLINK;
		else
			err = mapped ?: uf_gmac_tx_place(r, skb, dma, NULL, generation, now);
		if (err == -EBUSY)
			uf_gmac_count(&r->counts.busy);
		else if (err == -EIO || err == -ERANGE)
			uf_gmac_count(&r->counts.faults);
	}
	if (!err) {
		skb = NULL;
		if (!r->unkicked)
			r->was_empty = empty;
		WRITE_ONCE(r->unkicked, true);
		if (uf_gmac_tx_lan_full(r)) {
			netif_stop_queue(p->ndev);
			more = false;
		}
	}
	/* A refused frame may be the last of its list. */
	rc = more ? 0 : uf_gmac_data_kick(p);
	spin_unlock_bh(p->lock);
	if (skb) {
		if (!mapped)
			dma_unmap_single(r->dev, dma, skb->len, DMA_TO_DEVICE);
		dev_kfree_skb_any(skb);
	}
	return err ?: rc;
}

static inline int uf_gmac_port_reserve(struct uf_gmac_tx_port *p,
				       const struct uf_gmac_omcc_binding *b)
{
	int err;

	ASSERT_RTNL();
	if (!p || !p->kick || !b || !b->health)
		return -EINVAL;
	if (b->extended && !p->extended)
		return -EOPNOTSUPP;
	err = uf_gmac_check_shared(p);
	if (err)
		return err;
	spin_lock_bh(p->lock);
	err = uf_gmac_port_live(p) ? uf_gmac_tx_bind(p->ring, b) : -ENETDOWN;
	if (!err && uf_gmac_tx_lan_full(p->ring))
		netif_stop_queue(p->ndev);
	spin_unlock_bh(p->lock);
	return err;
}

static inline int uf_gmac_port_release(struct uf_gmac_tx_port *p, struct uf_controller *owner)
{
	bool full;
	int err;

	ASSERT_RTNL();
	if (!p)
		return -ENODEV;
	spin_lock_bh(p->lock);
	full = uf_gmac_tx_lan_full(p->ring);
	err = uf_gmac_tx_unbind(p->ring, owner);
	if (full && !uf_gmac_tx_lan_full(p->ring) && uf_gmac_port_live(p))
		netif_wake_queue(p->ndev);
	spin_unlock_bh(p->lock);
	return err;
}

/* Allocate outside the lock. A completion can latch an error during
 * allocation. Recheck it under the reclaim lock before publishing OWN.
 * A failed doorbell leaves the posted mapping with the ring. The caller
 * must halt the stream and must never retry this ambiguous submission.
 */
static inline int uf_gmac_port_submit(struct uf_gmac_tx_port *p,
				      const struct uf_gmac_omcc_tx *tx,
				      const u8 *wire, size_t len)
{
	struct uf_gmac_tx_ring *r;
	struct sk_buff *skb;
	bool empty;
	int err;

	ASSERT_RTNL();
	if (!p || !tx || !tx->owner || !wire ||
	    (tx->extended ? !p->extended || len < 14 || len > UF_9607C_OMCI_MAX ||
	     wire[3] != 11 || (size_t)((wire[8] << 8) | wire[9]) != len - 14 :
	     len != UF_9607C_OMCI_BYTES))
		return -EINVAL;
	skb = alloc_skb(len, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	skb_put_data(skb, wire, len);
	r = p->ring;
	spin_lock_bh(p->lock);
	empty = r->head == r->tail;
	if (!uf_gmac_port_live(p))
		err = -ENETDOWN;
	else if (r->omcc.owner != tx->owner || !r->omcc.health)
		err = -ENOLINK;
	else
		err = r->omcc.health(tx->owner);
	if (!err)
		err = uf_gmac_tx_post(r, skb, tx);
	if (!err) {
		skb = NULL;
		err = uf_gmac_tx_ring_doorbell(p, empty);
	}
	spin_unlock_bh(p->lock);
	kfree_skb(skb);
	return err;
}

/* Linked once with the actual GMAC, or with the diskless guest fixture. */
struct uf_gmac_tx_port *rtl9607c_gmac_data_port(struct net_device *);
int rtl9607c_gmac_data_submit(struct uf_gmac_tx_port *, struct net_device *, u32, struct sk_buff *,
			      bool more);
void rtl9607c_gmac_data_flush(struct uf_gmac_tx_port *);
struct uf_omcc_poller *rtl9607c_gmac_rx_poller(struct net_device *);
struct uf_gmac_omcc_rx *rtl9607c_gmac_prepare_rx(struct net_device *, u32, u32, u32, bool);
int rtl9607c_gmac_reserve(struct net_device *, const struct uf_gmac_omcc_binding *);
int rtl9607c_gmac_submit(struct net_device *, const struct uf_gmac_omcc_tx *,
			  const u8 *, size_t);
int rtl9607c_gmac_release(struct net_device *, struct uf_controller *);
#endif
