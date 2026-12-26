/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DATA_FEEDBACK_H
#define UF_RTL9607C_DATA_FEEDBACK_H

/* Independent queue staging, including the identity of the pinned grant.
 * This must remain readable during teardown, after the grant expires.
 * Neither stage read receives the expected service or the engine bits. */
struct uf_queue_stage {
	u64 epoch;
	u32 revision, generation;
	struct uf_queue_layout layout;
};

/* The owner supplies only the staging. The driver reads the state of the
 * two data directions itself, from what the chip offers:
 *
 *   transmit  enabled is the PON_SIDVALID bit of the stream. Idle is
 *             described in rtl9607c_drain.h.
 *   receive   no gate of the chip covers downstream data alone. Admission
 *             is a flag in the LAN receive path, under the GMAC lock. A
 *             closed path hands nothing over, so it is idle at once. */
struct uf_data_feedback {
	int (*stage)(void *, struct uf_queue_stage *);
	u64 interval_ns;
};

static inline bool uf_data_feedback_valid(const struct uf_data_feedback *f)
{
	return f && f->stage && f->interval_ns;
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

/* The state of the stream that the stage names. */
typedef int (*uf_data_engine_read)(void *, unsigned int tx_sid, struct uf_queue_sample *);

/* The stage must name the same grant before and after the engine read. */
static inline int uf_data_feedback_read(const struct uf_data_feedback *f, void *ctx,
					uf_data_engine_read engine, struct uf_queue_sample *out)
{
	struct uf_queue_sample v = { .rx_enabled = 2, .rx_idle = 2, .tx_enabled = 2, .tx_idle = 2 };
	struct uf_queue_stage a, b;
	u64 start, end;
	int rc;

	ASSERT_RTNL();
	if (!ctx || !out || !engine || !uf_data_feedback_valid(f))
		return -EINVAL;
	start = ktime_get_boottime_ns();
	rc = uf_data_stage_read(f, ctx, &a);
	if (rc)
		return rc;
	rc = engine(ctx, a.layout.tx_sid, &v);
	if (rc)
		return rc < 0 ? rc : -EIO;
	rc = uf_data_stage_read(f, ctx, &b);
	if (rc)
		return rc;
	end = ktime_get_boottime_ns();
	if (end < start || end - start >= f->interval_ns)
		return -ETIMEDOUT;
	if (a.epoch != b.epoch || a.revision != b.revision || a.generation != b.generation ||
	    !uf_queue_layout_equal(&a.layout, &b.layout))
		return -ESTALE;
	if (v.rx_enabled > 1 || v.rx_idle > 1 || v.tx_enabled > 1 || v.tx_idle > 1)
		return -EIO;
	v.epoch = a.epoch;
	v.revision = a.revision;
	v.generation = a.generation;
	v.layout = a.layout;
	*out = v;
	return 0;
}

#endif
