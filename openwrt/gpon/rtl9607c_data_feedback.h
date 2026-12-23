/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DATA_FEEDBACK_H
#define UF_RTL9607C_DATA_FEEDBACK_H

#include "rtl9607c_tx_feedback.h"

/* Independent queue staging, including the identity of the pinned grant.
 * This must remain readable during teardown, after the grant expires.
 * Neither stage read receives the expected service or the engine bits. */
struct uf_queue_stage {
	u64 epoch;
	u32 revision, generation;
	struct uf_queue_layout layout;
};

enum uf_data_feedback_policy {
	UF_DATA_FEEDBACK_UNKNOWN,
	UF_DATA_FEEDBACK_DUPLEX,
};

/* Opt in only for a non-destructive, uncached GMAC snapshot of both
 * reserved data engines. Admission and idle are separate in each
 * direction. Both SID tags must remain present even when gated. */
struct uf_data_feedback {
	enum uf_data_feedback_policy policy;
	unsigned int status_reg, status_valid, rx_sid_mask, tx_sid_mask;
	unsigned int rx_enabled, rx_idle, tx_enabled, tx_idle, inverted;
	int (*stage)(void *, struct uf_queue_stage *);
	u64 interval_ns;
};

static inline bool uf_data_feedback_valid(const struct uf_data_feedback *f,
					 const struct uf_rx_feedback *rx,
					 const struct uf_tx_feedback *tx)
{
	unsigned int r, t, ids;

	if (!f || !f->stage || !f->interval_ns || f->policy != UF_DATA_FEEDBACK_DUPLEX ||
	    !uf_ring2_feedback_offset(f->status_reg) ||
	    (rx && (f->status_reg == rx->status_reg || f->status_reg == rx->format_reg)) ||
	    (tx && f->status_reg == tx->status_reg))
		return false;
	r = f->rx_enabled | f->rx_idle;
	t = f->tx_enabled | f->tx_idle;
	ids = f->rx_sid_mask | f->tx_sid_mask;
	return uf_ring2_sid_mask(f->rx_sid_mask) && uf_ring2_sid_mask(f->tx_sid_mask) &&
	       !(f->rx_sid_mask & f->tx_sid_mask) && !(ids & (r | t | f->status_valid)) &&
	       !(r & t) && !(f->inverted & ~(r | t)) &&
	       uf_ring2_status_bits(f->status_valid, f->rx_enabled, f->rx_idle, 0) &&
	       uf_ring2_status_bits(f->status_valid, f->tx_enabled, f->tx_idle, 0);
}

static inline int uf_data_stage_read(const struct uf_data_feedback *f, void *ctx,
				     struct uf_queue_stage *s)
{
	const struct uf_queue_layout *l = &s->layout;
	int rc;

	/* Zero is a valid entity or stream ID. Detect incomplete fills
	 * independently on both sides of the hardware read. */
	memset(&s->layout, 0xff, sizeof(s->layout));
	s->epoch = s->revision = s->generation = 0;
	rc = f->stage(ctx, s);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (!s->epoch || !s->revision || !s->generation || l->tcont > 0xffff ||
	    l->ctp > 0xffff || l->upstream > 0xffff || l->downstream > 0xffff ||
	    l->us_descriptor > 0xffff || l->ds_descriptor > 0xffff ||
	    l->rx_sid > UF_MAX_SID || l->tx_sid > UF_MAX_SID || l->tcont_slot >= 32 ||
	    (l->traffic & ~0x11U) != 2)
		return -ESTALE;
	return 0;
}

static inline int uf_data_feedback_read(const struct uf_ring2 *q, const struct uf_data_feedback *f,
					const struct uf_tx_feedback *tx, void *ctx,
					struct uf_queue_sample *out)
{
	struct uf_queue_stage a, b;
	unsigned int word = 0;
	struct regmap *map;
	u64 start, middle, end;
	int rc;

	ASSERT_RTNL();
	if (!q || !ctx || !out || !uf_data_feedback_valid(f, q->feedback, tx))
		return -EINVAL;
	if (!uf_ring2_dma_map(q))
		return -ENODEV;
	map = q->source->map;
	start = ktime_get_boottime_ns();
	rc = uf_data_stage_read(f, ctx, &a);
	if (rc)
		return rc;
	middle = ktime_get_boottime_ns();
	if (middle < start || middle - start >= f->interval_ns)
		return -ETIMEDOUT;
	if (!uf_ring2_dma_map(q) || q->source->map != map)
		return -ESTALE;
	rc = regmap_read(map, f->status_reg, &word);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (!(word & f->status_valid) || word == ~0U)
		return -EIO;
	if ((word & f->rx_sid_mask) != a.layout.rx_sid * uf_ring2_unit(f->rx_sid_mask) ||
	    (word & f->tx_sid_mask) != a.layout.tx_sid * uf_ring2_unit(f->tx_sid_mask))
		return -ESTALE;
	rc = uf_data_stage_read(f, ctx, &b);
	if (rc)
		return rc;
	end = ktime_get_boottime_ns();
	if (end < middle || end - start >= f->interval_ns)
		return -ETIMEDOUT;
	if (!uf_ring2_dma_map(q) || q->source->map != map ||
	    a.epoch != b.epoch || a.revision != b.revision || a.generation != b.generation ||
	    !uf_queue_layout_equal(&a.layout, &b.layout))
		return -ESTALE;
	word ^= f->inverted;
	*out = (struct uf_queue_sample){
		.epoch = a.epoch, .revision = a.revision, .generation = a.generation, .layout = a.layout,
		.rx_enabled = !!(word & f->rx_enabled), .rx_idle = !!(word & f->rx_idle),
		.tx_enabled = !!(word & f->tx_enabled), .tx_idle = !!(word & f->tx_idle),
	};
	return 0;
}

#endif
