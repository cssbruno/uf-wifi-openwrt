/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_TX_FEEDBACK_H
#define UF_RTL9607C_TX_FEEDBACK_H

#ifdef __KERNEL__
#include "rtl9607c_rx_ring.h"
#endif

/* Optional, read-only observation of the dedicated OMCC transmitter.
 * The board must qualify a single uncached GMAC snapshot, valid even
 * during shutdown, with its own ready bit and a seven-bit stream ID.
 * A shared TX queue's empty bit cannot establish OMCC admission or idle. */
enum uf_tx_feedback_policy {
	UF_TX_FEEDBACK_UNKNOWN,
	UF_TX_FEEDBACK_TAGGED,
};

struct uf_tx_feedback {
	enum uf_tx_feedback_policy policy;
	unsigned int status_reg, status_valid, admitted, idle, inverted, sid_mask;
};

static inline bool uf_tx_feedback_valid(const struct uf_tx_feedback *f,
					const struct uf_rx_feedback *rx)
{
	return f && f->policy == UF_TX_FEEDBACK_TAGGED &&
	       uf_ring2_feedback_offset(f->status_reg) &&
	       (!rx || (f->status_reg != rx->status_reg && f->status_reg != rx->format_reg)) &&
	       uf_ring2_status_bits(f->status_valid, f->admitted, f->idle, f->inverted) &&
	       uf_ring2_sid_mask(f->sid_mask) &&
	       !(f->sid_mask & (f->status_valid | f->admitted | f->idle));
}

static inline bool uf_tx_feedback_same(const struct uf_tx_feedback *a,
				       const struct uf_tx_feedback *b)
{
	return a->policy == b->policy && a->status_reg == b->status_reg &&
	       a->status_valid == b->status_valid && a->admitted == b->admitted &&
	       a->idle == b->idle && a->inverted == b->inverted && a->sid_mask == b->sid_mask;
}

static inline int uf_tx_feedback_read(const struct uf_ring2 *q, const struct uf_tx_feedback *f,
				      unsigned int sid, unsigned int *open, unsigned int *idle)
{
	unsigned int value = 0;
	int rc;

	ASSERT_RTNL();
	if (!q || !open || !idle || open == idle || sid > 127 || !uf_tx_feedback_valid(f, q->feedback))
		return -EINVAL;
	if (!uf_ring2_dma_map(q))
		return -ENODEV;
	/* The owner holds RTNL. The map serializes this single observation
	 * with RX2 operations. Never hold the poller or TX reclaim lock here. */
	rc = regmap_read(q->source->map, f->status_reg, &value);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (!(value & f->status_valid) || value == ~0U)
		return -EIO;
	if ((value & f->sid_mask) != sid * uf_ring2_unit(f->sid_mask))
		return -ESTALE;
	value ^= f->inverted;
	*open = !!(value & f->admitted);
	*idle = !!(value & f->idle);
	return 0;
}

#endif
