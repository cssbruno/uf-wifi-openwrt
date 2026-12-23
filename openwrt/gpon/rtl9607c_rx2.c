// SPDX-License-Identifier: GPL-2.0-only
/* Optional board owner. No device is registered by this translation unit. */
#include <linux/xarray.h>
#include <linux/slab.h>
#include "rtl9607c_rx2.h"
#include "rtl8290_status.h"

struct uf_rx2_data {
	struct uf_qmap queues;
	struct uf_gem_source gem;
	struct uf_data_feedback feedback;
};

static bool uf_rx2_data_busy(const struct uf_rx2 *b)
{
	const struct uf_rx2_data *d = b->data;

	return d && (d->queues.pinned || d->queues.held.generation || d->queues.blocked);
}

static void uf_rx2_data_free(struct uf_rx2_data *d)
{
	if (d) {
		kfree(d->queues.routes);
		kfree(d->queues.pairs);
		kfree(d);
	}
}

/* RTNL serializes publication and removal. IRQ and NAPI look up only their
 * own controller, without taking RTNL or walking the other claims. */
static DEFINE_XARRAY(uf_rx2_claims);

static inline struct uf_rx2 *uf_rx2_claim(const struct uf_controller *c)
{
	return xa_load(&uf_rx2_claims, (unsigned long)c);
}

/* Safe in IRQ context. In particular, do not look up a platform device
 * or acquire RTNL from a callback holding the poller lock. */
static inline bool uf_rx2_identity(const struct uf_rx2 *b, const struct uf_controller *c)
{
	return b && b->self == b && c && b->owner == c && b->port && b->gate &&
	       b->ring && b->source && b->lower && b->port->ndev == b->lower &&
	       b->port->dedicated_pon && b->lower->dev.parent == b->dma &&
	       uf_gmac_irq_original(&b->registration, b->port) &&
	       b->tx_ring && b->port->ring == b->tx_ring && b->tx_ring->dev == b->dma &&
	       b->tx_lock && b->port->lock == b->tx_lock &&
	       b->gate->ring == b->ring && b->ring->port == b->port &&
	       b->ring->source == b->source && b->source->map == b->map &&
	       b->source->lock == &b->port->poller.lock &&
	       b->source->enable == UF_RING2_ENABLE && b->pending == b->source->pending;
}

static inline bool uf_rx2_registered(const struct uf_rx2 *b)
{
	return b->irq && b->irq_data && b->irq != b->owner->switch_irq &&
	       uf_gmac_irq_live(&b->registration, b->port, b->irq) &&
	       irq_get_irq_data(b->irq) == b->irq_data && irq_has_action(b->irq);
}

/* The owner reserves the coherent storage before attach. In a later
 * session the controller may have a new, internally consistent snapshot.
 * Still insist on the allocation that belonged to the original GMAC. */
static inline bool uf_rx2_storage(const struct uf_rx2 *b)
{
	const struct uf_rx_storage *s = &b->storage;
	const struct uf_gmac_omcc_rx *r = b->port->rx;

	return r && r == s->ring && r->desc == s->desc && r->data == s->data &&
	       r->base == s->layout.base && r->buffers == s->buffers &&
	       r->count == s->layout.count && r->stride == s->layout.stride &&
	       r->shift == s->layout.shift;
}

/* Check the exact, inactive coherent allocation outside the IRQ lock.
 * Two idle observations precede this check. On release the caller also
 * synchronizes the handler. Never erase evidence or assume ownership
 * merely because the software owner and epoch were cleared. */
static int uf_rx2_clean(const struct uf_rx2 *b)
{
	const struct uf_rx_storage *s = &b->storage;
	const struct uf_gmac_omcc_rx *r = s->ring;

	ASSERT_RTNL();
	if (!uf_rx2_storage(b) || !uf_gmac_omcc_rx_valid(r))
		return -ESTALE;
	if (r->owner || r->epoch || r->head || r->held_revision || r->gem)
		return -EBUSY;
	dma_rmb();
	if (memchr_inv(s->desc, 0, s->layout.count * sizeof(*s->desc)) ||
	    memchr_inv(s->data, 0, s->layout.count * s->layout.stride))
		return -EBUSY;
	return 0;
}

static inline bool uf_rx2_attached(const struct uf_rx2 *b, const struct uf_controller *c)
{
	return uf_rx2_identity(b, c) && c->net.conduit == b->lower &&
	       c->omcc.ops.tx_dev == b->lower && c->omcc.poller == &b->port->poller &&
	       c->omcc.rx == b->port->rx && uf_rx2_storage(b) &&
	       (!b->port->poller.owner || b->port->poller.owner == c);
}

bool uf_rx2_bound(struct uf_rx2 *b, struct uf_controller *c)
{
	ASSERT_RTNL();
	return uf_rx2_identity(b, c) && uf_rx2_claim(c) == b &&
	       uf_rx2_registered(b) && rtl9607c_gmac_rx_owned(b->lower) && uf_rx2_storage(b);
}

/* Probe only. Neither a stale event nor an ambiguous admission state may
 * be repaired by the new owner. Check both sides of the status read. */
static inline int uf_rx2_quiet(const struct uf_rx2 *b, struct uf_rx_gate *gate)
{
	const struct uf_ring2 *q = gate->ring;
	struct uf_omcc_poller *p = &q->port->poller;
	struct uf_rx_state state;
	struct uf_rx_layout layout;
	unsigned long flags;
	int pass, rc = -EBUSY;

	spin_lock_irqsave(&p->lock, flags);
	if (!uf_rx2_storage(b)) {
		rc = -ESTALE;
		goto out;
	}
	if (p->owner || p->enabled || p->armed || p->interrupt ||
	    q->port->rx->owner || q->port->rx->epoch)
		goto out;
	for (pass = 0; pass < 2; pass++) {
		rc = uf_gate_state_locked(gate, &state);
		if (rc)
			break;
		if (!uf_rx2_storage(b)) {
			rc = -ESTALE;
			break;
		}
		if (state.gate_open || !state.irq_masked || !state.idle) {
			rc = -EBUSY;
			break;
		}
		rc = uf_ring2_format(q, &layout);
		if (rc)
			break;
		rc = uf_rx_source_pending(q->source);
		if (rc) {
			if (rc > 0)
				rc = -EBUSY;
			break;
		}
		if (!uf_rx2_storage(b)) {
			rc = -ESTALE;
			break;
		}
	}
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

/* Match the driver: the DMA device is the platform parent, the first
 * platform IRQ is requested by ndo_open and freed by ndo_stop. No IRQ
 * number, map or alternate NAPI slot can be supplied by the scheduler. */
static int uf_rx2_claim_ring(struct uf_rx2 *b, struct uf_controller *c, struct net_device *lower,
			     struct uf_rx_gate *gate, const struct uf_rx_irq_route *route,
			     const struct uf_rx2_format *format)
{
	struct uf_rx_source source = {};
	struct uf_gmac_irq_ref registration;
	struct uf_rx2 next, *claim;
	struct uf_rx_gate probe;
	struct uf_ring2 ring;
	struct uf_gmac_tx_port *p;
	struct uf_gmac_omcc_rx *r;
	struct irq_data *data;
	struct device *dev;
	struct regmap *map;
	unsigned long index;
	int irq, rc;

	ASSERT_RTNL();
	if (!b || !c || !lower || !gate || !gate->ring || !gate->ring->source ||
	    !route || route->enable != UF_RING2_ENABLE || !c->switch_irq ||
	    gate->policy != UF_GATE_ISOLATED_RX2 || !uf_gate_route_valid(gate))
		return -EINVAL;
	if (b->owner || c->net.conduit || c->omcc.poller || c->omcc.rx ||
	    gate->ring->source->map || gate->uncertain)
		return -EBUSY;
	p = rtl9607c_gmac_data_port(lower);
	dev = lower->dev.parent;
	if (!p || p != gate->ring->port || !p->dedicated_pon || p->ndev != lower ||
	    !p->ring || !p->lock || !dev || !dev_is_platform(dev) || p->ring->dev != dev ||
	    rtl9607c_gmac_rx_poller(lower) != &p->poller || lower == c->net.pon)
		return -ENODEV;
	xa_for_each(&uf_rx2_claims, index, claim)
		if (claim->dma == dev || claim->port == p || claim->owner == c)
			return -EBUSY;
	if (!netif_running(lower) || !netif_device_present(lower))
		return -ENETDOWN;
	r = p->rx;
	/* Reject replaced CPU pointers before the first descriptor or payload
	 * scan. The original allocation predates even the first binding. */
	if (r && (!rtl9607c_gmac_rx_owned(lower) || !uf_gmac_omcc_rx_valid(r)))
		return -ESTALE;
	if (!r && !format)
		return -ESTALE;
	ring = *gate->ring;
	if (!uf_ring2_readers(&ring) || ring.encoding != UF_RING2_COUNT_MINUS_ONE ||
	    !uf_ring2_profile(&ring, format ? format->count : r->count))
		return -EINVAL;
	irq = platform_get_irq(to_platform_device(dev), 0);
	if (irq <= 0)
		return irq ?: -ENODEV;
	data = irq_get_irq_data(irq);
	if (!data || irq == c->switch_irq || !irq_has_action(irq))
		return -ENODEV;
	rc = uf_gmac_irq_capture(&registration, rtl9607c_gmac_irq_owner(lower), p, irq);
	if (rc)
		return rc;
	rc = uf_gmac_check_shared(p);
	if (rc)
		return rc;
	map = dev_get_regmap(dev, "32-bit");
	rc = uf_rx_source_bind(&source, dev, map, &p->poller.lock, route);
	if (rc)
		return rc;
	if (r != p->rx || (r && !rtl9607c_gmac_rx_owned(lower)))
		return -ESTALE;
	if (format) {
		struct uf_gmac_omcc_rx *prepared;

		prepared = rtl9607c_gmac_prepare_rx(lower, format->count, format->stride,
						     format->shift, format->extended);
		if (IS_ERR(prepared))
			return PTR_ERR(prepared);
		if (!prepared || prepared != p->rx || (r && r != prepared) ||
		    !rtl9607c_gmac_rx_owned(lower))
			return -ESTALE;
		/* The first pass could not check overlap with a new allocation.
		 * The GMAC retains the storage even if this probe fails. */
		if (!r) {
			rc = uf_gmac_check_shared(p);
			if (rc)
				return rc;
		}
		r = prepared;
		if (!rtl9607c_gmac_rx_owned(lower) || r != p->rx ||
		    r->count != format->count || r->stride != format->stride ||
		    r->shift != format->shift)
			return -ESTALE;
	}
	next = (struct uf_rx2){
		.self = b, .owner = c, .lower = lower, .port = p, .dma = dev,
		.tx_ring = p->ring, .tx_lock = p->lock,
		.storage = { .ring = r, .desc = r->desc, .data = r->data,
			     .buffers = lower_32_bits(r->buffers),
			     .layout = { lower_32_bits(r->base), r->count, r->stride, r->shift } },
		.gate = gate, .ring = gate->ring, .source = gate->ring->source,
		.irq = irq, .pending = route->pending, .irq_data = data, .registration = registration,
	};
	/* The board can reuse its input profile after bind. The active gate
	 * and the final DMA fence always use the exact layout we probed. */
	if (ring.feedback) {
		next.original_ring = gate->ring;
		next.feedback = *ring.feedback;
		next.reserved_ring = ring;
		ring.feedback = &next.feedback;
	}
	ring.source = &source;
	probe = *gate;
	probe.ring = &ring;
	rc = uf_rx2_quiet(&next, &probe);
	if (rc)
		return rc;
	if (!uf_rx2_registered(&next))
		return -ENODEV;
	rc = uf_rx2_clean(&next);
	if (rc)
		return rc;
	next.map = map;
	/* No callbacks are reachable until the controller attaches under
	 * RTNL. Allocate the index before modifying either caller object. */
	rc = xa_insert(&uf_rx2_claims, (unsigned long)c, b, GFP_KERNEL);
	if (rc)
		return rc;
	*gate->ring->source = source;
	*b = next;
	if (b->original_ring) {
		b->reserved_ring.feedback = &b->feedback;
		b->ring = gate->ring = &b->reserved_ring;
	}
	return 0;
}

int uf_rx2_bind(struct uf_rx2 *b, struct uf_controller *c, struct net_device *lower,
		struct uf_rx_gate *gate, const struct uf_rx_irq_route *route)
{
	return uf_rx2_claim_ring(b, c, lower, gate, route, NULL);
}

int uf_rx2_acquire(struct uf_rx2 *b, struct uf_controller *c, struct net_device *lower,
		   struct uf_rx_gate *gate, const struct uf_rx_irq_route *route,
		   const struct uf_rx2_format *format)
{
	struct uf_rx2_format request;

	if (!format)
		return -EINVAL;
	request = *format;
	if (!uf_gmac_rx_dimensions(request.count, request.stride, request.shift))
		return -EINVAL;
	if (request.extended && request.stride - request.shift < UF_9607C_OMCI_MAX)
		return -EMSGSIZE;
	return uf_rx2_claim_ring(b, c, lower, gate, route, &request);
}

int uf_rx2_pending(struct uf_rx2 *b, struct uf_controller *c)
{
	if (!uf_rx2_attached(b, c) || !uf_rx2_registered(b))
		return -ESTALE;
	return uf_rx_source_pending(b->source);
}

int uf_rx2_ack(struct uf_rx2 *b, struct uf_controller *c)
{
	if (!uf_rx2_attached(b, c) || !uf_rx2_registered(b))
		return -ESTALE;
	return uf_rx_source_ack(b->source);
}

int uf_rx2_mask(struct uf_rx2 *b, struct uf_controller *c, bool mask)
{
	if (!uf_rx2_attached(b, c))
		return -ESTALE;
	if (!mask && (!uf_rx2_registered(b) || !netif_running(b->lower) ||
		      b->port->poller.owner != c || !b->port->poller.enabled))
		return -ENOLINK;
	return uf_rx_source_mask(b->source, mask);
}

int uf_rx2_state(struct uf_rx2 *b, struct uf_controller *c, struct uf_rx_state *out)
{
	if (!uf_rx2_attached(b, c))
		return -ESTALE;
	return uf_gate_state_locked(b->gate, out);
}

static inline int uf_rx2_check(struct uf_rx2 *b, struct uf_controller *c)
{
	ASSERT_RTNL();
	if (!uf_rx2_attached(b, c) || rtl9607c_gmac_data_port(b->lower) != b->port ||
	    rtl9607c_gmac_rx_poller(b->lower) != &b->port->poller || !uf_omcc_rx_bound(c))
		return -ESTALE;
	return uf_rx2_registered(b) ? 0 : -ENODEV;
}

int uf_rx2_publish(struct uf_rx2 *b, struct uf_controller *c,
		   const struct uf_rx_layout *layout)
{
	int rc = uf_rx2_check(b, c);

	if (rc)
		return rc;
	if (!uf_gmac_port_live(b->port) || b->gate->uncertain ||
	    c->omcc.rx->owner != c || c->omcc.rx->epoch != c->gtc.epoch)
		return -ENOLINK;
	return uf_ring2_publish(b->ring, layout);
}

int uf_rx2_readback(struct uf_rx2 *b, struct uf_controller *c, struct uf_rx_layout *out)
{
	int rc = uf_rx2_check(b, c);

	if (rc)
		return rc;
	if (c->omcc.rx->owner != c || c->omcc.rx->epoch != c->gtc.epoch)
		return -ESTALE;
	return uf_ring2_readback(b->ring, out);
}

/* RX only. The caller still gates TX and controls the physical inhibit.
 * A broken route, missing IRQ or lost carrier must not prevent closing
 * the original device. Never redirect a close onto replacement hardware. */
int uf_rx2_gate(struct uf_rx2 *b, struct uf_controller *c, bool open)
{
	int rc;

	ASSERT_RTNL();
	if (!open)
		return uf_rx2_identity(b, c) && uf_rx2_claim(c) == b ?
		       uf_gate_close(b->gate, c) : -ESTALE;
	rc = uf_rx2_check(b, c);
	if (rc)
		return rc;
	/* Configure_Port-ID runs inside uf_channel_revise(). The packet
	 * path is suspended until the new OMCC has passed both checks. */
	if (!uf_gmac_port_live(b->port) || !c->io.running || !c->gtc.automatic ||
	    c->state.phase != UF_OPERATION || c->gtc.fault || c->gtc.operational ||
	    c->omcc.active || c->queues.accepting || !c->gtc.revision ||
	    c->omcc.service.revision != c->gtc.revision ||
	    c->omcc.service.epoch != c->gtc.epoch || !uf_supervision_current(c))
		return -ENOLINK;
	return uf_gate_open(b->gate, c, c->gtc.epoch);
}

/* The ring and its lock are pinned by the original reservation. Inspect
 * only management slots. Copper traffic may remain in the shared ring. */
static int uf_rx2_tx_check(struct uf_rx2 *b, struct uf_controller *c, bool opening)
{
	struct uf_gmac_tx_ring *r = b->tx_ring;
	const struct uf_gmac_omcc_binding *m = &r->omcc;
	int rc = 0;

	ASSERT_RTNL();
	if (!uf_rx2_bound(b, c))
		return -ESTALE;
	if (opening && (!c->io.running || c->gtc.fault || c->gtc.operational ||
			c->omcc.active || c->queues.accepting || !uf_supervision_current(c) ||
			c->state.phase != UF_OPERATION || c->omcc.service.epoch != c->gtc.epoch ||
			c->omcc.service.revision != c->gtc.revision))
		return -ENOLINK;
	spin_lock_bh(b->tx_lock);
	if (r->pending || b->tx.closing || (!opening && (m->owner || b->tx.open)))
		rc = -EBUSY;
	else if (opening && (!uf_gmac_port_live(b->port) || m->owner != c ||
			      m->epoch != c->gtc.epoch || m->sid != c->omcc.ops.sid ||
			      m->gem != c->omcc.service.gem || m->last_cookie != c->queues.last_cookie ||
			      m->complete != c->complete_omcc || m->health != uf_omcc_health ||
			      m->extended != !!c->gtc.profile.extended))
		rc = -ESTALE;
	spin_unlock_bh(b->tx_lock);
	return rc;
}

static int uf_rx2_tx_idle(struct uf_rx2 *b, struct uf_controller *c,
			   const struct uf_omcc_tx_gate *tx)
{
	int rc = uf_rx2_tx_check(b, c, false);

	if (!rc && tx->control.sense)
		rc = uf_omcc_tx_sample(tx, c, false);
	return rc ?: uf_rx2_tx_check(b, c, false);
}

/* Stop TX first. A failed or delayed stop must never skip RX closure.
 * The independent optical inhibit belongs to the line owner. Neither
 * this call nor a successful idle sample releases a TX mapping. */
int uf_rx2_halt(struct uf_rx2 *b, struct uf_controller *c)
{
	int tx, rx;

	ASSERT_RTNL();
	if (!uf_rx2_identity(b, c) || uf_rx2_claim(c) != b || !b->tx.control.set)
		return -ESTALE;
	spin_lock_bh(b->tx_lock);
	tx = b->tx_ring->omcc.owner && b->tx_ring->omcc.owner != c ? -ESTALE : 0;
	spin_unlock_bh(b->tx_lock);
	if (!tx && (c->io.running || b->tx.open || b->tx.closing ||
		    uf_omcc_tx_sample(&b->tx, c, false)))
		tx = uf_omcc_tx_close(&b->tx, c);
	rx = uf_rx2_gate(b, c, false);
	return tx ?: rx;
}

/* Roll back an opening before the first IRQ is enabled. Unlike an
 * ordinary close, the new NAPI context is still attached. The controller
 * drains it on fault and checks DMA idle separately before reuse. */
static void uf_rx2_abort_open(struct uf_rx2 *b, struct uf_controller *c)
{
	struct uf_omcc_poller *p = &b->port->poller;
	unsigned long flags;

	if (!uf_rx2_identity(b, c) || uf_rx2_claim(c) != b)
		return;
	spin_lock_irqsave(&p->lock, flags);
	if (p->owner == c && p->enabled && !p->armed && !p->waiting &&
	    b->port->rx && b->port->rx->owner == c)
		uf_gate_shut_locked(b->gate);
	spin_unlock_irqrestore(&p->lock, flags);
}

static int uf_rx2_duplex(struct uf_controller *c, bool enable)
{
	struct uf_rx2 *b;
	int rc;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	if (!b || !b->tx.control.set || !uf_rx2_attached(b, c))
		return -ESTALE;
	if (!enable)
		return uf_rx2_halt(b, c);
	if (b->tx.open || b->tx.closing)
		return -EBUSY;
	rc = uf_rx2_tx_check(b, c, true);
	if (!rc)
		rc = uf_omcc_tx_sample(&b->tx, c, false);
	if (!rc)
		rc = uf_rx2_gate(b, c, true);
	if (rc)
		return rc;
	rc = uf_rx2_tx_check(b, c, true);
	if (!rc)
		rc = uf_omcc_tx_open(&b->tx, c);
	if (!rc) {
		rc = uf_rx2_tx_check(b, c, true);
		if (rc && uf_rx2_identity(b, c))
			uf_omcc_tx_close(&b->tx, c);
	}
	if (rc)
		uf_rx2_abort_open(b, c);
	return rc;
}

static inline int uf_rx2_engine(void *ctx, unsigned int *open, unsigned int *idle)
{
	struct uf_rx2 *b = ctx;
	struct uf_rx_state state;
	int rc = uf_gate_state_locked(b->gate, &state);

	if (rc)
		return rc;
	if (!state.irq_masked)
		return -EBUSY;
	*open = state.gate_open;
	*idle = state.idle;
	return 0;
}

static inline int uf_rx2_sync(struct uf_rx2 *b)
{
	return uf_rx_source_fence(b->source, &b->port->poller, b->irq, uf_rx2_engine, b);
}

int uf_rx2_fenced(struct uf_rx2 *b, struct uf_controller *c)
{
	int rc = uf_rx2_check(b, c);

	if (!rc)
		rc = uf_rx2_sync(b);
	return rc ?: uf_rx2_check(b, c);
}

/* A completion can latch after a fault has stopped the poller. Only the
 * still-attached owner of that epoch may retire it, before detach. A new
 * attachment and unbind must always refuse a pending source. Never clear a
 * second edge or retry an uncertain write within the same epoch. */
int uf_rx2_retire_irq(struct uf_rx2 *b, struct uf_controller *c, u64 epoch)
{
	struct uf_omcc_poller *p;
	struct uf_gmac_omcc_rx *r;
	struct uf_rx_state state;
	unsigned long flags;
	int rc;

	ASSERT_RTNL();
	if (!epoch || !c || c->io.epoch != epoch || c->gtc.epoch != epoch ||
	    !uf_rx2_bound(b, c))
		return -ESTALE;
	if (b->retired_irq_epoch == epoch)
		return -EALREADY;
	if (!c->gtc.automatic || !c->gtc.fault || c->gtc.operational || c->io.running ||
	    c->io.power_fault || c->io.staged || c->io.monitor.inhibited || c->online ||
	    c->state.phase != UF_INITIAL || c->omcc.active || c->queues.accepting)
		return -EBUSY;
	rc = uf_rx2_check(b, c);
	if (rc)
		return rc;
	r = c->omcc.rx;
	p = c->omcc.poller;
	if (r->owner || r->epoch || r->head || r->held_revision || r->gem)
		return -EBUSY;
	rc = uf_rx2_fenced(b, c);
	if (rc)
		return rc;
	dma_rmb();
	if (memchr_inv(r->desc, 0, r->count * sizeof(*r->desc)))
		return -EBUSY;
	spin_lock_irqsave(&p->lock, flags);
	rc = uf_rx2_state(b, c, &state);
	if (rc)
		goto out;
	if (state.gate_open || !state.irq_masked || !state.idle ||
	    p->owner || p->enabled || p->armed || p->interrupt || r->owner ||
	    r->epoch || !uf_omcc_rx_bound(c)) {
		rc = -EBUSY;
		goto out;
	}
	rc = uf_rx2_pending(b, c);
	if (rc == 1) {
		b->retired_irq_epoch = epoch;
		rc = uf_rx2_ack(b, c);
		if (!rc) {
			rc = uf_rx2_pending(b, c);
			if (rc > 0)
				rc = -EBUSY;
		}
	} else if (!rc) {
		rc = -EAGAIN;
	}
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

/* The controller passes only itself to the management callbacks. Pin
 * the original claim for the entire non-sleeping operation. Never take
 * the poller lock again here: the GMAC or the controller already owns it. */
static struct uf_rx2 *uf_rx2_irq_owner(struct uf_controller *c)
{
	struct uf_rx2 *b;

	if (!c || !c->omcc.poller || !irqs_disabled())
		return NULL;
	b = uf_rx2_claim(c);
	if (!b || !b->port || c->omcc.poller != &b->port->poller)
		return NULL;
	lockdep_assert_held(&b->port->poller.lock);
	return b;
}

static int uf_rx2_irq_pending(struct uf_controller *c)
{
	guard(rcu)();
	return uf_rx2_pending(uf_rx2_irq_owner(c), c);
}

static int uf_rx2_irq_mask(struct uf_controller *c, bool mask)
{
	guard(rcu)();
	return uf_rx2_mask(uf_rx2_irq_owner(c), c, mask);
}

static int uf_rx2_irq_ack(struct uf_controller *c)
{
	guard(rcu)();
	return uf_rx2_ack(uf_rx2_irq_owner(c), c);
}

static int uf_rx2_irq_state(struct uf_controller *c, struct uf_rx_state *out)
{
	guard(rcu)();
	return uf_rx2_state(uf_rx2_irq_owner(c), c, out);
}

/* These operations may sleep. RTNL excludes unbind; do not hold an
 * RCU read-side critical section across IRQ synchronization. */
static int uf_rx2_ops_publish(struct uf_controller *c, const struct uf_rx_layout *layout)
{
	ASSERT_RTNL();
	return uf_rx2_publish(uf_rx2_claim(c), c, layout);
}

static int uf_rx2_ops_readback(struct uf_controller *c, struct uf_rx_layout *out)
{
	struct uf_rx2 *b;
	struct uf_rx_layout observed;
	int rc;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	if (!out)
		return -EINVAL;
	rc = uf_rx2_readback(b, c, &observed);
	if (!rc) {
		if (!b->tx.control.sense || b->tx.closing || (c->omcc.active && !b->tx.open))
			return -ENOLINK;
		rc = uf_omcc_tx_sample(&b->tx, c, b->tx.open);
		if (!rc && !uf_rx2_attached(b, c))
			return -ESTALE;
	}
	if (!rc)
		*out = observed;
	if (!rc && b->readbacks != U32_MAX)
		b->readbacks++;
	return rc;
}

static int uf_rx2_ops_fenced(struct uf_controller *c)
{
	struct uf_rx2 *b;
	int rc;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	rc = uf_rx2_fenced(b, c);
	if (!rc && b->fences != U32_MAX)
		b->fences++;
	return rc;
}

static int uf_rx2_gmac_sense(struct uf_controller *c, unsigned int *open, unsigned int *idle)
{
	struct uf_rx2 *b;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	if (!uf_rx2_identity(b, c))
		return -ESTALE;
	return uf_tx_feedback_read(b->ring, &b->tx_feedback, b->feedback_sid, open, idle);
}

/* Only the optional SID backend uses these wrappers. RTNL pins the
 * reservation across the switch accesses and independent board read. */
static int uf_rx2_sid_set(struct uf_controller *c, bool enable)
{
	struct uf_rx2 *b;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	if (!uf_rx2_identity(b, c) || !b->sense_tx)
		return -ESTALE;
	if (enable && (!uf_rx2_bound(b, c) || !uf_rx2_attached(b, c) ||
		       c->omcc.service.tx_sid != b->upstream.sid ||
		       c->omcc.service.rx_sid != b->upstream.sid ||
		       c->omcc.service.alloc != c->omcc.service.onu_id))
		return -ESTALE;
	return uf_omcc_sid_command(&b->upstream, c, enable);
}

static int uf_rx2_sid_sense(struct uf_controller *c, unsigned int *open, unsigned int *idle)
{
	struct uf_rx2 *b;
	unsigned int admitted = 2, stopped = 2;
	int rc;

	ASSERT_RTNL();
	b = uf_rx2_claim(c);
	if (!uf_rx2_identity(b, c) || !b->sense_tx || !uf_omcc_sid_valid(&b->upstream, c))
		return -ESTALE;
	rc = b->sense_tx(c, &admitted, &stopped);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (admitted > 1 || stopped > 1)
		return -EIO;
	/* After detach the old route is gone. A pending close still owns
	 * its bit and must report a busy engine until both sources agree. */
	rc = uf_omcc_sid_path(&b->upstream, c, admitted, admitted && !b->tx.closing);
	if (!rc) {
		*open = admitted;
		*idle = stopped;
	}
	return rc;
}

static bool uf_rx2_same_tx(const struct uf_rx2 *b, const struct uf_rx2_service *service)
{
	const struct uf_omcc_sid *p = service->upstream;
	const struct uf_tx_feedback *f = service->tx_feedback;
	typeof(service->tx.sense) sense = f ? uf_rx2_gmac_sense : service->tx.sense;

	if (!b->tx.control.set)
		return true;
	if (f && (b->feedback_sid != service->sid || !uf_tx_feedback_same(&b->tx_feedback, f)))
		return false;
	if (!p)
		return !b->upstream.map && b->tx.control.set == service->tx.set &&
		       b->tx.control.sense == sense;
	return b->tx.control.set == uf_rx2_sid_set && b->tx.control.sense == uf_rx2_sid_sense &&
	       b->sense_tx == sense && b->upstream.policy == p->policy &&
	       b->upstream.map == p->map && b->upstream.sid == p->sid &&
	       b->upstream.tcont_slot == p->tcont_slot && b->upstream.local_us == p->local_us;
}

/* Probe the candidate before installing the callback. A failed probe
 * must not replace the observation source of a previous reservation. */
static int uf_rx2_probe_feedback(struct uf_rx2 *b, struct uf_controller *c,
				 const struct uf_tx_feedback *f, unsigned int sid)
{
	unsigned int open, idle;
	int rc = uf_rx2_tx_check(b, c, false);

	if (!rc)
		rc = uf_tx_feedback_read(b->ring, f, sid, &open, &idle);
	if (rc)
		return rc;
	if (open || !idle)
		return -EBUSY;
	return uf_rx2_tx_check(b, c, false);
}

/* Construct the entire OMCC receive interface before controller attach.
 * Never infer a service, TX gate, timeout or classifier from a queue
 * number. Failed preparation leaves the caller's operations untouched. */
int uf_rx2_management(struct uf_rx2 *b, struct uf_controller *c,
		      const struct uf_rx2_service *service, struct uf_omcc_ops *out)
{
	const struct uf_rx_layout *layout;
	struct uf_omcc_tx_gate tx;
	struct uf_tx_feedback feedback = {};
	int rc;

	ASSERT_RTNL();
	if (!b || !service || !out || !c || out == &c->omcc.ops ||
	    !!service->tx.set == !!service->upstream || !!service->tx.sense == !!service->tx_feedback ||
	    service->tx.set == uf_rx2_sid_set || service->tx.sense == uf_rx2_sid_sense ||
	    service->tx.sense == uf_rx2_gmac_sense ||
	    !uf_gmac_mgmt_reason(service->rx_reason) || service->sid > UF_MAX_SID ||
	    service->tcont_slot >= 32 || !service->completion_timeout_ms || !service->rx_timeout_ms)
		return -EINVAL;
	if (!uf_rx2_bound(b, c) || b->gate->uncertain ||
	    rtl9607c_gmac_data_port(b->lower) != b->port ||
	    rtl9607c_gmac_rx_poller(b->lower) != &b->port->poller)
		return -ESTALE;
	if (uf_rx2_data_busy(b) || c->net.conduit || c->omcc.poller || c->omcc.rx ||
	    b->port->poller.owner || b->port->poller.enabled || b->port->poller.armed ||
	    b->port->poller.interrupt || b->port->rx->owner || b->port->rx->epoch)
		return -EBUSY;
	if (!netif_running(b->lower) || !netif_device_present(b->lower))
		return -ENETDOWN;
	if (!uf_rx2_same_tx(b, service))
		return -ESTALE;
	if (service->upstream && (!uf_omcc_sid_valid(service->upstream, c) ||
				  service->upstream->sid != service->sid ||
				  service->upstream->tcont_slot != service->tcont_slot))
		return -EINVAL;
	tx = (struct uf_omcc_tx_gate){ .control = service->tx };
	if (service->tx_feedback) {
		feedback = *service->tx_feedback;
		rc = uf_rx2_probe_feedback(b, c, &feedback, service->sid);
		tx.control.sense = uf_rx2_gmac_sense;
	} else {
		rc = uf_rx2_tx_idle(b, c, &tx);
	}
	if (rc)
		return rc;
	if (service->upstream) {
		rc = uf_omcc_sid_path(service->upstream, c, false, false);
		if (rc)
			return rc;
		b->upstream = *service->upstream;
		b->sense_tx = tx.control.sense;
		tx.control.set = uf_rx2_sid_set;
		tx.control.sense = uf_rx2_sid_sense;
	}
	if (service->tx_feedback) {
		b->tx_feedback = feedback;
		b->feedback_sid = service->sid;
	}
	b->tx = tx;
	layout = &b->storage.layout;
	*out = (struct uf_omcc_ops) {
		.sid = service->sid, .tcont_slot = service->tcont_slot,
		.completion_timeout_ms = service->completion_timeout_ms,
		.rx_timeout_ms = service->rx_timeout_ms, .rx_reason = service->rx_reason,
		.rx_count = layout->count, .rx_stride = layout->stride, .rx_shift = layout->shift,
		.tx_dev = b->lower, .gate = uf_rx2_duplex,
		.rx_pending = uf_rx2_irq_pending, .rx_mask = uf_rx2_irq_mask,
		.rx_ack = uf_rx2_irq_ack, .rx_state = uf_rx2_irq_state,
		.rx_publish = uf_rx2_ops_publish, .rx_readback = uf_rx2_ops_readback,
		.rx_fenced = uf_rx2_ops_fenced,
	};
	return 0;
}

/* Rebuild the operations for every attachment. Neither an earlier
 * successful bind nor a saved set of callbacks qualifies a new session.
 * The status owner checks its own controller, bus and target immediately
 * before calling attach. The controller copies omcc before we return. */
int uf_rx2_attach(struct uf_rx2 *b, struct uf_status_claim *status, struct uf_controller *c,
		  const struct uf_rx2_service *service, const struct uf_scheduler *scheduler)
{
	struct uf_scheduler request;
	struct uf_omcc_ops omcc;
	int rc;

	ASSERT_RTNL();
	if (!scheduler || !scheduler->optics || scheduler->management || !status)
		return -EINVAL;
	if (!c || status->self != status || status->owner != c ||
	    status->target != scheduler->optics->calibration)
		return -ESTALE;
	rc = uf_rx2_management(b, c, service, &omcc);
	if (rc)
		return rc;
	rc = uf_gmac_check_shared(b->port);
	if (!rc)
		rc = uf_rx2_quiet(b, b->gate);
	if (!rc)
		rc = uf_rx2_tx_idle(b, c, &b->tx);
	if (rc)
		return rc;
	if (!uf_rx2_bound(b, c))
		return -ESTALE;
	rc = uf_rx2_clean(b);
	if (rc)
		return rc;
	request = *scheduler;
	request.management = &omcc;
	return uf_status_attach(status, c, b->lower, &request);
}

/* Scheduler callbacks have only the controller as context. Recover the
 * exclusive reservation under RTNL. A lost IRQ or expired grant must not
 * prevent the owner from masking gates and retiring its original lease. */
static struct uf_rx2_data *uf_rx2_data_get(struct uf_controller *c, bool opening)
{
	struct uf_rx2 *b;
	struct uf_rx2_data *d;

	ASSERT_RTNL();
	b = c ? uf_rx2_claim(c) : NULL;
	if (!b || b->self != b || b->owner != c || !b->data ||
	    !uf_gmac_irq_original(&b->registration, b->port))
		return NULL;
	d = b->data;
	if (uf_qmap_binding(&d->queues, c))
		return NULL;
	if (opening && (!uf_rx2_bound(b, c) || !uf_rx2_attached(b, c) ||
			!c->gtc.automatic || d->queues.routes != c->routes ||
			d->queues.count != c->route_count || d->queues.blocked || c->net.bank.blocked))
		return NULL;
	return d;
}

static bool uf_rx2_offer_current(struct uf_controller *c, const struct uf_pon_service *s)
{
	struct uf_pon_service active;

	return s && c->net.resolve && !c->net.resolve(c, c->state.serial.bytes, &active) &&
	       uf_qmap_same(&active, s);
}

static bool uf_rx2_authorized(struct uf_qmap *q, const struct uf_pon_service *s)
{
	struct uf_rx2_data *d = uf_rx2_data_get(q->owner, true);

	return d && &d->queues == q && uf_rx2_offer_current(q->owner, s);
}

static int uf_rx2_reserve(void *ctx, const struct uf_pon_service *s, struct uf_table_lease *lease)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, true);

	return d ? uf_qmap_acquire(&d->queues, ctx, s, lease, uf_rx2_authorized) : -ESTALE;
}

/* The stage remains pinned until drop, including the checks after
 * generation expiry. Never consult the current offer for these tags. */
static int uf_rx2_data_sense(void *ctx, struct uf_queue_sample *out)
{
	struct uf_controller *c = ctx;
	struct uf_rx2_data *d = uf_rx2_data_get(c, false);
	struct uf_rx2 *b;
	struct uf_queue_sample sample;
	int rc;

	if (!d || !d->queues.pinned || !out)
		return -ESTALE;
	b = uf_rx2_claim(c);
	if (!uf_rx2_bound(b, c))
		return -ESTALE;
	rc = uf_data_feedback_read(b->ring, &d->feedback, &b->tx_feedback, c, &sample);
	if (rc)
		return rc;
	if (uf_rx2_data_get(c, false) != d || !d->queues.pinned || !uf_rx2_bound(b, c))
		return -ESTALE;
	*out = sample;
	return 0;
}

static int uf_rx2_read_queues(void *ctx, struct uf_queue_sample *out)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, false);

	if (!d || !d->queues.pinned || (!d->queues.stopped && uf_rx2_data_get(ctx, true) != d))
		return -ESTALE;
	return uf_qmap_read(&d->queues, ctx, out);
}

static int uf_rx2_read_gem(void *ctx, struct uf_encryption_sample *out)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, true);

	return d && d->queues.pinned ? uf_gem_read(&d->gem, ctx, out) : -ESTALE;
}

int uf_rx2_measure_gem(struct uf_rx2 *b, struct uf_controller *c, struct uf_gem_measurement *out)
{
	struct uf_rx2_data *d;
	struct uf_gem_measurement m;
	int rc;

	ASSERT_RTNL();
	if (!b || !c || !out)
		return -EINVAL;
	d = uf_rx2_data_get(c, true);
	if (!d || b != uf_rx2_claim(c) || !d->queues.pinned || !d->queues.live ||
	    d->queues.stopped || !uf_rx2_offer_current(c, &d->queues.held))
		return -ESTALE;
	rc = uf_gem_measure(&d->gem, c, &m);
	if (rc)
		return rc;
	if (uf_rx2_data_get(c, true) != d || !d->queues.pinned ||
	    !uf_rx2_offer_current(c, &d->queues.held) || !c->net.live(c, m.sample.generation))
		return -ESTALE;
	/* A known but unexpected state is evidence of disagreement. Keep
	 * it for comparison. This operation never authorizes a service. */
	*out = m;
	return 0;
}

static int uf_rx2_publish_data(void *ctx, const struct uf_pon_service *s)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, true);
	struct uf_controller *c = ctx;

	if (!d || !d->queues.pinned || !uf_rx2_offer_current(c, s) ||
	    c->net.bank.generation != s->generation || !uf_vlans_equal(&c->net.bank.grant, &s->vlans))
		return -ESTALE;
	return uf_qmap_publish(&d->queues, c, s);
}

static int uf_rx2_quiesce(void *ctx, const struct uf_pon_service *s)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, false);

	return d && d->queues.pinned ? uf_qmap_stop(&d->queues, ctx, s) : -ESTALE;
}

static void uf_rx2_release(void *ctx, const struct uf_pon_service *s, bool quarantine)
{
	struct uf_rx2_data *d = uf_rx2_data_get(ctx, false);
	struct uf_controller *c = ctx;

	if (!d || uf_qmap_return(&d->queues, c, s, quarantine)) {
		if (c && uf_rx2_claim(c))
			c->net.bank.blocked = true;
	}
}

/* Own the two parallel arrays through detach. A rejected replacement
 * leaves the previous allocation intact. No service can start until
 * attach returns and the caller explicitly starts the controller. */
int uf_rx2_attach_queues(struct uf_rx2 *b, struct uf_status_claim *status, struct uf_controller *c,
			 const struct uf_rx2_service *service, const struct uf_scheduler *scheduler,
			 const struct uf_rx2_profile *p)
{
	struct uf_rx2_data *d;
	struct uf_scheduler request;
	int rc;

	ASSERT_RTNL();
	if (!p || p->policy != UF_QMAP_GPON_EXCLUSIVE || !p->claim || !p->drop ||
	    !uf_qmap_drain_valid(&p->drain) ||
	    !!p->observe == !!p->data_feedback || p->observe == uf_rx2_data_sense ||
	    !p->receive || !p->gem || !p->interval_ns || !service ||
	    !scheduler || scheduler->reserve || scheduler->publish || scheduler->read_queues ||
	    scheduler->read_encryption || scheduler->quiesce || scheduler->release ||
	    scheduler->management || p->count != scheduler->route_count ||
	    !uf_qmap_profile_valid(scheduler->routes, p->pairs, p->count, scheduler->tcont, service->sid))
		return -EINVAL;
	if (!uf_rx2_bound(b, c) || p->lower != b->lower || !p->map ||
	    p->map != c->map || p->map != c->net.bank.map)
		return -ESTALE;
	if (uf_rx2_data_busy(b) || c->net.conduit || c->net.bank.generation || c->net.bank.blocked)
		return -EBUSY;
	if (p->data_feedback &&
	    !uf_data_feedback_valid(p->data_feedback, b->ring->feedback, service->tx_feedback))
		return -EINVAL;
	if (service->upstream) {
		unsigned int i;

		for (i = 0; i < p->count; i++)
			if (scheduler->routes[i].layout.tcont_slot / 8 == service->tcont_slot / 8 &&
			    p->pairs[i].local_us == service->upstream->local_us)
				return -EACCES;
	}
	d = kzalloc(sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	if (p->data_feedback)
		d->feedback = *p->data_feedback;
	d->queues = (struct uf_qmap){
		.policy = p->policy, .owner = c, .lower = p->lower, .map = p->map,
		.count = p->count, .observe = p->data_feedback ? uf_rx2_data_sense : p->observe,
		.receive = p->receive, .drain = p->drain,
		.claim = p->claim, .drop = p->drop,
	};
	d->queues.routes = kmemdup(scheduler->routes, array_size(p->count, sizeof(*scheduler->routes)),
				   GFP_KERNEL);
	d->queues.pairs = kmemdup(p->pairs, array_size(p->count, sizeof(*p->pairs)), GFP_KERNEL);
	if (!d->queues.routes || !d->queues.pairs) {
		uf_rx2_data_free(d);
		return -ENOMEM;
	}
	d->gem = (struct uf_gem_source){ .scheduler = &d->queues, .ctx = c, .observe = p->gem,
					.interval_ns = p->interval_ns };
	request = *scheduler;
	request.routes = d->queues.routes;
	request.reserve = uf_rx2_reserve;
	request.read_queues = uf_rx2_read_queues;
	request.read_encryption = uf_rx2_read_gem;
	request.publish = uf_rx2_publish_data;
	request.quiesce = uf_rx2_quiesce;
	request.release = uf_rx2_release;
	rc = uf_rx2_attach(b, status, c, service, &request);
	if (rc) {
		uf_rx2_data_free(d);
		return rc;
	}
	uf_rx2_data_free(b->data);
	b->data = d;
	return 0;
}

/* Unbind only after controller detach, while the GMAC still has its IRQ.
 * On uncertainty leave both the source and the binding intact. */
int uf_rx2_unbind(struct uf_rx2 *b, struct uf_controller *c)
{
	int rc;

	ASSERT_RTNL();
	if (!uf_rx2_bound(b, c))
		return -ESTALE;
	if (uf_rx2_data_busy(b) || c->net.conduit || c->omcc.poller || c->omcc.rx)
		return -EBUSY;
	/* A withdrawn service can still have mappings owned by the shared
	 * TX ring. Do not release RX2 on the strength of OMCC idle alone. */
	spin_lock_bh(b->tx_lock);
	rc = b->tx_ring->data.pon || b->tx_ring->data_pending ? -EBUSY : 0;
	spin_unlock_bh(b->tx_lock);
	if (rc)
		return rc;
	rc = uf_rx2_tx_idle(b, c, &b->tx);
	if (!rc)
		rc = uf_rx2_quiet(b, b->gate);
	if (!rc)
		rc = uf_rx2_sync(b);
	if (!rc && !uf_rx2_bound(b, c))
		return -ESTALE;
	if (!rc)
		rc = uf_rx2_quiet(b, b->gate);
	if (!rc)
		rc = uf_rx2_tx_idle(b, c, &b->tx);
	if (rc)
		return rc;
	if (!uf_rx2_bound(b, c))
		return -ESTALE;
	rc = uf_rx2_clean(b);
	if (rc)
		return rc;
	xa_erase(&uf_rx2_claims, (unsigned long)c);
	synchronize_rcu();
	uf_rx2_data_free(b->data);
	if (b->original_ring)
		b->gate->ring = b->original_ring;
	*b->source = (struct uf_rx_source){};
	*b = (struct uf_rx2){};
	return 0;
}

/* The GMAC sees a port, not a controller. Only the original registration
 * may retire its claim. An explicit unbind, or a LAN-only device, leaves
 * nothing to do. Never force detach or acknowledge a pending source. */
int uf_rx2_before_stop(struct uf_gmac_tx_port *port, const struct uf_gmac_irq_ref *registration)
{
	struct uf_rx2 *b;
	unsigned long index;

	ASSERT_RTNL();
	if (!port || !port->ndev || !registration || !registration->owner ||
	    !uf_gmac_irq_live(registration, port, registration->owner->irq))
		return -ESTALE;
	xa_for_each(&uf_rx2_claims, index, b) {
		if (b->port != port && b->lower != port->ndev)
			continue;
		if (b->port != port || b->lower != port->ndev ||
		    b->registration.owner != registration->owner ||
		    b->registration.sequence != registration->sequence ||
		    index != (unsigned long)b->owner)
			return -ESTALE;
		return uf_rx2_unbind(b, b->owner);
	}
	return 0;
}
