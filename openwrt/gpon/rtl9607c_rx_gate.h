/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX_GATE_H
#define UF_RTL9607C_RX_GATE_H

#ifdef __KERNEL__
#include "rtl9607c_rx_ring.h"
#endif

/* GMAC offsets and masks checked against the pinned MIPS driver.
 * No default priority, selector, or multi-ring configuration. */
#define UF_GATE_PRI_FIELDS 0x77777777U
#define UF_GATE_MULTI (1U << 25)
#define UF_GATE_RX2 (1U << 17)

enum uf_gate_policy {
	UF_GATE_UNKNOWN,
	/* Verified active-high gate, non-destructive reads, independent
	 * engine feedback and safe serialized read/modify/write of IO1. */
	UF_GATE_ISOLATED_RX2,
};

struct uf_rx_gate {
	const struct uf_ring2 *ring;
	enum uf_gate_policy policy;
	unsigned int route, selector, priorities;
	/* A failed command requires an observed close before any new open. */
	bool uncertain;
};

/* All eight priority fields must match the owner's allocation, including
 * priorities reserved for other rings. The owner must also qualify the
 * switch classifier. A priority does not itself identify an OMCI frame. */
static inline bool uf_gate_route_valid(const struct uf_rx_gate *g)
{
	unsigned int i, found = 0;

	if (g->selector > 7 || !g->priorities || g->priorities >= 0xff ||
	    (g->route & ~UF_GATE_PRI_FIELDS))
		return false;
	for (i = 0; i < 8; i++)
		if (((g->route >> (4 * i)) & 7) == g->selector)
			found |= 1U << i;
	return found == g->priorities;
}

static inline int uf_gate_binding(const struct uf_rx_gate *g)
{
	const struct uf_ring2 *q;

	if (!g || g->policy != UF_GATE_ISOLATED_RX2 || !g->ring)
		return -EINVAL;
	q = g->ring;
	if (!q->port || !q->port->ring || !q->port->ring->dev ||
	    !q->source || !q->source->map || (!q->engine && !q->feedback) ||
	    q->source->enable != UF_RING2_ENABLE ||
	    q->source->lock != &q->port->poller.lock ||
	    regmap_get_device(q->source->map) != q->port->ring->dev)
		return -ENODEV;
	return 0;
}

/* Always sample the actual admission and activity independently of the
 * command. During close, a damaged route must not prevent disabling RX2. */
static inline int uf_gate_feedback_locked(const struct uf_rx_gate *g, bool audit,
					  struct uf_rx_state *out)
{
	const struct uf_ring2 *q = g->ring;
	unsigned int io, route, open = 2, idle = 2;
	int rc;

	lockdep_assert_held(q->source->lock);
	lockdep_assert_irqs_disabled();
	rc = uf_ring2_read(q, UF_GATE_IO1, &io);
	if (rc)
		return rc;
	if (audit) {
		if ((io & (UF_GMAC_IO1_MASK | UF_GATE_MULTI)) !=
		    (UF_GMAC_IO1_REQUIRED | UF_GATE_MULTI) || !uf_gate_route_valid(g))
			return -ESTALE;
		rc = uf_ring2_read(q, UF_GATE_ROUTE, &route);
		if (rc)
			return rc;
		if ((route & UF_GATE_PRI_FIELDS) != g->route)
			return -ESTALE;
	}
	rc = uf_ring2_sense(q, &open, &idle);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (open > 1 || idle > 1 || open != !!(io & UF_GATE_RX2))
		return -EIO;
	rc = uf_rx_source_masked(q->source);
	if (rc < 0)
		return rc;
	*out = (struct uf_rx_state){ .gate_open = open, .idle = idle, .irq_masked = rc };
	return 0;
}

static inline int uf_gate_state_locked(const struct uf_rx_gate *g, struct uf_rx_state *out)
{
	int rc = uf_gate_binding(g);

	if (rc)
		return rc;
	if (!out)
		return -EINVAL;
	if (g->uncertain)
		return -EIO;
	return uf_gate_feedback_locked(g, true, out);
}

/* A close can run before the first grant, or during optical halt with
 * IRQ dispatch stopped and NAPI still attached. A closed gate is not a
 * DMA fence. A separate idle check and IRQ synchronization remain required. */
static inline int uf_gate_shut_locked(struct uf_rx_gate *g)
{
	const struct uf_ring2 *q = g->ring;
	struct uf_rx_state state;
	int rc;

	lockdep_assert_held(q->source->lock);
	g->uncertain = true;
	rc = regmap_update_bits(q->source->map, UF_GATE_IO1, UF_GATE_RX2, 0);
	if (rc)
		return rc < 0 ? rc : -EIO;
	rc = uf_gate_feedback_locked(g, false, &state);
	if (rc)
		return rc;
	if (state.gate_open)
		return -EIO;
	g->uncertain = false;
	return 0;
}

static inline int uf_gate_close(struct uf_rx_gate *g, struct uf_controller *owner)
{
	struct uf_omcc_poller *p;
	struct uf_gmac_omcc_rx *r;
	unsigned long flags;
	int rc = uf_gate_binding(g);

	ASSERT_RTNL();
	if (rc)
		return rc;
	p = &g->ring->port->poller;
	r = g->ring->port->rx;
	spin_lock_irqsave(&p->lock, flags);
	if (!owner || (p->owner && p->owner != owner) || (r && r->owner && r->owner != owner))
		rc = -ESTALE;
	else if (p->enabled || p->armed || p->interrupt)
		rc = -EBUSY;
	else
		rc = uf_gate_shut_locked(g);
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

static inline int uf_gate_ready_locked(const struct uf_rx_gate *g,
				       const struct uf_gmac_omcc_rx *r,
				       const struct uf_controller *owner, u64 epoch)
{
	const struct uf_ring2 *q = g->ring;
	const struct uf_omcc_poller *p = &q->port->poller;
	struct uf_rx_layout layout;
	struct uf_rx_state state;
	int rc;

	lockdep_assert_held(q->source->lock);
	if (p->owner != owner || !p->enabled || p->armed || p->waiting || p->failed ||
	    !p->interrupt || r != q->port->rx || r->owner != owner || r->epoch != epoch)
		return -ESTALE;
	rc = uf_ring2_snapshot_locked(q, &layout, true);
	if (rc)
		return rc;
	rc = uf_gate_state_locked(g, &state);
	if (rc)
		return rc;
	if (state.gate_open || !state.idle || !state.irq_masked)
		return -EBUSY;
	rc = uf_rx_source_pending(q->source);
	return rc > 0 ? -EBUSY : rc;
}

/* Only the owner calls this after the controller's post-ACK switch,
 * service, descriptor and NAPI checks. Never rewrite the priority map. */
static inline int uf_gate_open(struct uf_rx_gate *g, struct uf_controller *owner, u64 epoch)
{
	const struct uf_ring2 *q;
	struct uf_gmac_omcc_rx *r;
	struct uf_omcc_poller *p;
	struct uf_rx_state state;
	unsigned long flags;
	int rc = uf_gate_binding(g);

	ASSERT_RTNL();
	if (rc)
		return rc;
	q = g->ring;
	r = q->port->rx;
	p = &q->port->poller;
	if (!owner || !epoch || !r || r->owner != owner || r->epoch != epoch)
		return -ESTALE;
	if (g->uncertain || !uf_gate_route_valid(g))
		return -EIO;
	rc = uf_ring2_validate(q);
	if (rc)
		return rc;
	/* RTNL serializes grants. Check before touching descriptor memory,
	 * then revalidate after the unlocked scan and before writing IO1. */
	spin_lock_irqsave(&p->lock, flags);
	rc = uf_gate_ready_locked(g, r, owner, epoch);
	spin_unlock_irqrestore(&p->lock, flags);
	if (!rc)
		rc = uf_gmac_omcc_rx_pristine(r);
	if (rc)
		return rc;
	spin_lock_irqsave(&p->lock, flags);
	rc = uf_gate_ready_locked(g, r, owner, epoch);
	if (rc)
		goto out;
	g->uncertain = true;
	rc = regmap_update_bits(q->source->map, UF_GATE_IO1, UF_GATE_RX2, UF_GATE_RX2);
	if (rc > 0)
		rc = -EIO;
	if (!rc)
		rc = uf_gate_feedback_locked(g, true, &state);
	if (!rc && (!state.gate_open || !state.irq_masked))
		rc = -EIO;
	if (rc) {
		/* A failed open can have reached the device. Close only RX2,
		 * preserve the original error and withhold reuse on doubt. */
		uf_gate_shut_locked(g);
	} else {
		g->uncertain = false;
	}
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

#endif
