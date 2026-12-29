/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX_GATE_H
#define UF_RTL9607C_RX_GATE_H

#ifdef __KERNEL__
#include "rtl9607c_rx_ring.h"
#endif

#define UF_GATE_PRI_FIELDS 0x77777777U

enum uf_gate_policy {
	UF_GATE_UNKNOWN,
	/* The GMAC owner programmed the ring map, the multi-ring mode and
	 * the interrupt split at open, and nobody else writes IO1. */
	UF_GATE_ISOLATED_RX2,
};

/* Admission to ring 2. The chip has one enable bit, and no source says when
 * a ring stops after that bit is cleared. So the bit is set once per GMAC
 * start and only the full stop clears it. In between, "admitted" decides
 * whether frames reach the controller. While it is clear, no poller runs on
 * the ring and every frame is dropped unread. */
struct uf_rx_gate {
	const struct uf_ring2 *ring;
	enum uf_gate_policy policy;
	unsigned int route, selector, priorities;
	bool admitted;
	/* The enable bit was written and not yet read back. */
	bool starting;
	/* A failed command requires an observed close before any new open. */
	bool uncertain;
	/* Under RTNL. The cleanup may read a different enable bit. */
	const char *open_step;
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
	if (!g || g->policy != UF_GATE_ISOLATED_RX2 || !g->ring)
		return -EINVAL;
	return uf_ring2_binding(g->ring);
}

/* What ring 2 needs from the GMAC as a whole: the descriptor format, more
 * than one ring, one interrupt bit per ring, and the priority map. The map
 * is seven words. Stock gives all of them the same value, and so must we,
 * because no source says which traffic each one serves. */
static inline int uf_gate_audit_locked(const struct uf_rx_gate *g)
{
	const struct uf_ring2 *q = g->ring;
	enum uf_rx1_mode mode = READ_ONCE(q->port->rx1);
	unsigned int value = 0, i;
	int rc;

	if ((mode != UF_RX1_NORMAL && mode != UF_RX1_CONFIRMED) || !uf_gate_route_valid(g))
		return -ESTALE;
	rc = uf_ring2_read(q, UF_GATE_IO1, &value);
	if (rc)
		return rc;
	if ((value & (uf_rx1_mask(mode) | UF_GATE_MULTI)) != (uf_rx1_expected(mode) | UF_GATE_MULTI))
		return -ESTALE;
	value = 0;
	rc = uf_ring2_read(q, UF_GMAC_CONFIG, &value);
	if (rc)
		return rc;
	if (!(value & UF_GMAC_CONFIG_SPLIT))
		return -ESTALE;
	for (i = 0; i < UF_GATE_ROUTES; i++) {
		value = ~g->route;
		rc = uf_ring2_read(q, UF_GATE_ROUTE + 4 * i, &value);
		if (rc)
			return rc;
		if ((value & UF_GATE_PRI_FIELDS) != g->route)
			return -ESTALE;
	}
	return 0;
}

/* A close skips the route audit, but still checks the IO1 readback mode. */
static inline int uf_gate_sample_locked(const struct uf_rx_gate *g, bool audit,
					struct uf_rx_state *out, const char **step)
{
	const struct uf_ring2 *q = g->ring;
	const struct uf_gmac_omcc_rx *r = q->port->rx;
	int rc;

	lockdep_assert_held(q->source->lock);
	lockdep_assert_irqs_disabled();
	if (!r)
		return -ESTALE;
	rc = audit ? uf_gate_audit_locked(g) : 0;
	if (!rc) {
		if (step)
			*step = "rx2-read";
		rc = uf_ring2_enabled(q, r->running, step);
	}
	if (rc)
		return rc;
	if (step)
		*step = "rx-mask";
	rc = uf_rx_source_masked(q->source);
	if (rc < 0)
		return rc;
	*out = (struct uf_rx_state){ .gate_open = g->admitted && r->running, .irq_masked = rc };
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
	return uf_gate_sample_locked(g, true, out, NULL);
}

/* A close can run before the first grant, or during optical halt with IRQ
 * dispatch stopped and NAPI still attached. It never writes a register, so
 * it cannot fail to revoke. It reports an error if the hardware disagrees
 * with the record. A closed gate is not a DMA fence. */
static inline int uf_gate_shut_locked(struct uf_rx_gate *g)
{
	const struct uf_ring2 *q = g->ring;
	struct uf_gmac_omcc_rx *r = q->port->rx;
	struct uf_rx_state state;
	unsigned int io = 0;
	int rc;

	lockdep_assert_held(q->source->lock);
	g->admitted = false;
	g->uncertain = true;
	if (g->starting && r) {
		/* A zero on the command-only GMAC cannot establish a stop.
		 * Keep the allocation pinned after an uncertain first write. */
		rc = uf_ring2_read(q, UF_GATE_IO1, &io);
		if (rc)
			return rc;
		if (r->running && !(io & UF_GATE_RX2) &&
		    READ_ONCE(q->port->rx1) == UF_RX1_CONFIRMED)
			return -EIO;
		r->running = !!(io & UF_GATE_RX2);
		g->starting = false;
	}
	rc = uf_gate_sample_locked(g, false, &state, NULL);
	if (rc)
		return rc;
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
	rc = uf_ring2_snapshot_locked(q, &layout);
	if (rc)
		return rc;
	rc = uf_gate_state_locked(g, &state);
	if (rc)
		return rc;
	if (state.gate_open || !state.irq_masked)
		return -EBUSY;
	/* A running ring latches events with no session behind them. */
	rc = uf_rx_source_pending(q->source);
	return rc > 0 && !r->running ? -EBUSY : rc < 0 ? rc : 0;
}

/* Only the first command on a GMAC that proved RX1 with a LAN frame
 * can select this mode. Require both complete observations to agree. */
static inline int uf_gate_first_readback(const struct uf_ring2 *q, struct uf_gmac_omcc_rx *r)
{
	unsigned int first = ~0U, second = ~0U;
	int rc = uf_ring2_read(q, UF_GATE_IO1, &first);

	if (!rc)
		rc = uf_ring2_read(q, UF_GATE_IO1, &second);
	if (rc)
		return rc;
	if (((first ^ second) & UF_RX1_START_MASK) ||
	    (first & (UF_RX1_START_MASK & ~UF_GATE_RX2)) != (UF_RX1_START & ~UF_GATE_RX1))
		return -EIO;
	r->no_echo = !(first & UF_GATE_RX2);
	return 0;
}

/* No-echo mode needs a live layout and space for at least one new
 * completion. Do not wait for traffic under RTNL. With the IRQ still
 * masked, the controller will quarantine old completions at cutover.
 * NAPI must then validate a new descriptor before a reply can be posted. */
static inline int uf_gate_rx2_space(const struct uf_gmac_omcc_rx *r)
{
	unsigned int i;
	int rc = uf_gmac_omcc_rx_ready(r);

	if (rc)
		return rc;
	for (i = 0; i < r->count; i++)
		if (READ_ONCE(r->desc[i].opts1) & BIT(31))
			return 0;
	return -EBUSY;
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
	if (g)
		g->open_step = "rx-binding";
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
	g->open_step = "rx-ready";
	spin_lock_irqsave(&p->lock, flags);
	rc = uf_gate_ready_locked(g, r, owner, epoch);
	spin_unlock_irqrestore(&p->lock, flags);
	if (!rc) {
		g->open_step = "descriptors";
		rc = uf_gmac_omcc_rx_ready(r);
	}
	if (rc)
		return rc;
	g->open_step = "rx-recheck";
	spin_lock_irqsave(&p->lock, flags);
	rc = uf_gate_ready_locked(g, r, owner, epoch);
	if (rc)
		goto out;
	if (!r->running) {
		unsigned int enable = UF_GATE_RX2;

		/* A read/modify/write would otherwise withdraw the ring 1
		 * request on hardware that reads that command bit as zero. */
		if (READ_ONCE(q->port->rx1) == UF_RX1_CONFIRMED)
			enable |= UF_GATE_RX1;
		/* From here on the device may own the memory. */
		g->uncertain = g->starting = r->running = true;
		g->open_step = "rx2-write";
		rc = regmap_update_bits(q->source->map, UF_GATE_IO1, enable, enable);
		if (rc > 0)
			rc = -EIO;
		if (!rc && (enable & UF_GATE_RX1)) {
			g->open_step = "rx2-read";
			rc = uf_gate_first_readback(q, r);
			if (!rc)
				g->starting = g->uncertain = false;
		}
	}
	if (!rc && r->no_echo) {
		g->open_step = "descriptors";
		spin_unlock_irqrestore(&p->lock, flags);
		rc = uf_gate_rx2_space(r);
		spin_lock_irqsave(&p->lock, flags);
		if (rc == -EBUSY)
			g->open_step = "rx2-full";
		if (!rc) {
			g->open_step = "rx2-confirm";
			rc = uf_gate_ready_locked(g, r, owner, epoch);
			if (!rc && !uf_supervision_current(owner))
				rc = -ETIMEDOUT;
		}
	}
	if (!rc) {
		g->admitted = true;
		g->open_step = "rx-route";
		rc = uf_gate_sample_locked(g, true, &state, &g->open_step);
	}
	if (!rc && (!state.gate_open || !state.irq_masked))
		rc = -EIO;
	if (rc)
		uf_gate_shut_locked(g);
	else {
		g->uncertain = g->starting = false;
		g->open_step = NULL;
	}
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

#endif
