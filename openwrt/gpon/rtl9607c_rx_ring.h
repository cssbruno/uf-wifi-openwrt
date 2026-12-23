/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX_RING_H
#define UF_RTL9607C_RX_RING_H

#ifdef __KERNEL__
#include "rtl9607c_rx_irq.h"
#include "rtl9607c_controller.h"
#endif

/* Fixed GMAC offsets. Kbuild checks these against the pinned driver.
 * The first RX ring has a split size field. No part of that encoding
 * or its flow control settings is assumed here. */
#define UF_RING2_BASE      0x1390U
#define UF_RING2_SIZE      0x1394U
#define UF_RING2_CPU       0x1398U
#define UF_RING2_THRESHOLD 0x139cU
#define UF_RING2_ENABLE    (1U << 1)
#define UF_GATE_ROUTE      0x1370U
#define UF_GATE_IO1        0x1438U

/* Optional independent RX2 feedback. Both words must be uncached,
 * non-destructive snapshots in the GMAC's 32-bit map. Each has its own
 * active-high sample-valid bit. The format fields encode bytes directly.
 * Only a board owner can qualify this layout. No register is selected by
 * the driver and no value is ever written to either word. */
enum uf_rx_feedback_policy {
	UF_RX_FEEDBACK_UNKNOWN,
	UF_RX_FEEDBACK_PACKED_BYTES,
};

struct uf_rx_feedback {
	enum uf_rx_feedback_policy policy;
	unsigned int status_reg, status_valid, admitted, idle, inverted;
	unsigned int format_reg, format_valid, stride_mask, shift_mask;
};

enum uf_ring2_encoding {
	UF_RING2_UNKNOWN,
	/* Owner qualified two contiguous, independently readable count-1
	 * fields, safe masked updates and publication by a final base write.
	 * The threshold and buffer format must already be configured. */
	UF_RING2_COUNT_MINUS_ONE,
};

struct uf_ring2 {
	struct uf_gmac_tx_port *port;
	struct uf_rx_source *source;
	enum uf_ring2_encoding encoding;
	unsigned int size_mask, offset_mask, cpu_mask;
	unsigned int threshold_mask, threshold;
	uf_rx_engine_read engine;
	/* Read the applied buffer format from the device, never from the
	 * request, a completed descriptor or a previous sample. */
	int (*shape)(void *ctx, unsigned int *stride, unsigned int *shift);
	void *ctx;
	const struct uf_rx_feedback *feedback; /* exclusive alternative to both callbacks */
};

static inline unsigned int uf_ring2_unit(unsigned int mask)
{
	return mask & (0U - mask);
}

static inline bool uf_ring2_field(unsigned int mask, unsigned int count)
{
	unsigned int step = uf_ring2_unit(mask);

	return step && !((mask + step) & mask) && count - 1 <= mask / step;
}

static inline bool uf_ring2_profile(const struct uf_ring2 *q, unsigned int count)
{
	return uf_ring2_field(q->size_mask, count) && uf_ring2_field(q->cpu_mask, count) &&
	       q->offset_mask && !(q->offset_mask & q->size_mask) &&
	       q->threshold_mask && !(q->threshold & ~q->threshold_mask);
}

/* Stay within the window already needed for IO_CMD1. Exclude the known
 * controls, counters, masks, events and shared and dedicated ring words.
 * An unused offset alone does not establish that a status word exists. */
static inline bool uf_ring2_feedback_offset(unsigned int reg)
{
	return !(reg & 3) && reg > 0x58 && reg < 0x142c &&
	       reg != UF_RX_IMR0 && reg != UF_RX_ISR1 &&
	       reg != 0x1300 && reg != 0x1304 && reg != UF_GATE_ROUTE &&
	       (reg < UF_RING2_BASE || reg > UF_RING2_THRESHOLD) &&
	       reg != 0x13f0 && reg != 0x13f4;
}

static inline bool uf_ring2_bit(unsigned int mask)
{
	return mask && !(mask & (mask - 1));
}

static inline bool uf_ring2_status_bits(unsigned int valid, unsigned int admitted,
					unsigned int idle, unsigned int inverted)
{
	return uf_ring2_bit(valid) && uf_ring2_bit(admitted) && uf_ring2_bit(idle) &&
	       admitted != idle && !(inverted & ~(admitted | idle)) && !(valid & (admitted | idle));
}

static inline bool uf_ring2_sid_mask(unsigned int mask)
{
	return uf_ring2_field(mask, 128) && mask / uf_ring2_unit(mask) == 127;
}

static inline bool uf_ring2_dma_map(const struct uf_ring2 *q)
{
	return q->source && q->source->map && q->port && q->port->ring &&
	       q->port->ring->dev && regmap_get_device(q->source->map) == q->port->ring->dev;
}

static inline bool uf_ring2_readers(const struct uf_ring2 *q)
{
	const struct uf_rx_feedback *f = q->feedback;

	if (!f)
		return q->engine && q->shape;
	return !q->engine && !q->shape && !q->ctx && f->policy == UF_RX_FEEDBACK_PACKED_BYTES &&
	       uf_ring2_feedback_offset(f->status_reg) && uf_ring2_feedback_offset(f->format_reg) &&
	       f->status_reg != f->format_reg &&
	       uf_ring2_status_bits(f->status_valid, f->admitted, f->idle, f->inverted) &&
	       uf_ring2_bit(f->format_valid) && uf_ring2_field(f->stride_mask, 2) &&
	       uf_ring2_field(f->shift_mask, 2) && !(f->stride_mask & f->shift_mask) &&
	       !(f->format_valid & (f->stride_mask | f->shift_mask));
}

/* RTNL pins the qualified profile, source and allocations. Only the
 * controller may publish, after both shared-ring and storage checks. */
static inline int uf_ring2_validate(const struct uf_ring2 *q)
{
	const struct uf_gmac_omcc_rx *r;
	const struct uf_rx_source *s;

	ASSERT_RTNL();
	if (!q || !q->port || !q->port->ring || !q->port->ring->dev ||
	    !q->source || !uf_ring2_readers(q) ||
	    q->encoding != UF_RING2_COUNT_MINUS_ONE)
		return -EINVAL;
	s = q->source;
	if (!s->map || regmap_get_device(s->map) != q->port->ring->dev ||
	    s->lock != &q->port->poller.lock || s->enable != UF_RING2_ENABLE)
		return -ENODEV;
	r = q->port->rx;
	if (!uf_gmac_omcc_rx_valid(r) || !r->owner || !r->epoch)
		return -ESTALE;
	if (!uf_ring2_profile(q, r->count))
		return -EINVAL;
	return 0;
}

static inline int uf_ring2_read(const struct uf_ring2 *q, unsigned int reg,
				unsigned int *value)
{
	int rc;

	lockdep_assert_held(q->source->lock);
	rc = regmap_read(q->source->map, reg, value);
	return rc > 0 ? -EIO : rc;
}

static inline int uf_ring2_sample(const struct uf_ring2 *q, bool format, unsigned int *word)
{
	const struct uf_rx_feedback *f = q->feedback;
	unsigned int value = 0;
	int rc;

	if (!f || !uf_ring2_readers(q))
		return -EINVAL;
	rc = uf_ring2_read(q, format ? f->format_reg : f->status_reg, &value);
	if (rc)
		return rc;
	if (!(value & (format ? f->format_valid : f->status_valid)) || value == ~0U)
		return -EIO;
	*word = value;
	return 0;
}

static inline int uf_ring2_sense(const struct uf_ring2 *q, unsigned int *open, unsigned int *idle)
{
	const struct uf_rx_feedback *f = q->feedback;
	unsigned int value;
	int rc;

	if (!f)
		return q->engine(q->ctx, open, idle);
	rc = uf_ring2_sample(q, false, &value);
	if (rc)
		return rc;
	value ^= f->inverted;
	*open = !!(value & f->admitted);
	*idle = !!(value & f->idle);
	return 0;
}

/* Check the mode separately from the two mutable size fields. An
 * incomplete format read must never inherit a previous observation. */
static inline int uf_ring2_format(const struct uf_ring2 *q, struct uf_rx_layout *layout)
{
	const struct uf_gmac_omcc_rx *r = q->port->rx;
	unsigned int threshold;
	int rc;

	if (!r)
		return -ESTALE;
	rc = uf_ring2_read(q, UF_RING2_THRESHOLD, &threshold);
	if (rc)
		return rc;
	if ((threshold & q->threshold_mask) != q->threshold)
		return -ESTALE;
	layout->stride = layout->shift = ~0U;
	if (q->feedback) {
		const struct uf_rx_feedback *f = q->feedback;
		unsigned int value;

		rc = uf_ring2_sample(q, true, &value);
		if (rc)
			return rc;
		layout->stride = (value & f->stride_mask) / uf_ring2_unit(f->stride_mask);
		layout->shift = (value & f->shift_mask) / uf_ring2_unit(f->shift_mask);
	} else {
		rc = q->shape(q->ctx, &layout->stride, &layout->shift);
	}
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (q->port->rx != r || layout->stride != r->stride || layout->shift != r->shift)
		return -ESTALE;
	return 0;
}

/* An active engine may advance its descriptor offset. A closed ring
 * must remain idle at the origin throughout both pre-open snapshots. */
static inline int uf_ring2_engine(const struct uf_ring2 *q, bool *active)
{
	const struct uf_gmac_omcc_rx *r = q->port->rx;
	unsigned int open = 2, idle = 2;
	int rc = uf_ring2_sense(q, &open, &idle);

	if (rc)
		return rc < 0 ? rc : -EIO;
	if (!r || q->port->rx != r)
		return -ESTALE;
	if (open > 1 || idle > 1)
		return -EIO;
	if (!open && !idle)
		return -EBUSY;
	*active = open;
	return 0;
}

enum uf_ring2_stage { UF_RING2_INITIAL, UF_RING2_SIZED, UF_RING2_READY };

static inline int uf_ring2_disarmed(const struct uf_ring2 *q)
{
	const struct uf_omcc_poller *p = &q->port->poller;
	bool active;
	int rc;

	lockdep_assert_held(q->source->lock);
	if (p->owner || p->enabled || p->armed || p->interrupt)
		return -EBUSY;
	rc = uf_rx_source_masked(q->source);
	if (rc != 1)
		return rc < 0 ? rc : -EBUSY;
	rc = uf_ring2_engine(q, &active);
	if (rc)
		return rc;
	return active ? -EBUSY : 0;
}

static inline int uf_ring2_quiet(const struct uf_ring2 *q, enum uf_ring2_stage stage)
{
	struct uf_rx_layout layout;
	unsigned int size, cpu, n = q->port->rx->count - 1;
	int rc = uf_ring2_disarmed(q);

	if (rc)
		return rc;
	rc = uf_ring2_read(q, UF_RING2_SIZE, &size);
	if (rc)
		return rc;
	if (size & q->offset_mask)
		return -EBUSY;
	if (stage >= UF_RING2_SIZED && (size & q->size_mask) != n * uf_ring2_unit(q->size_mask))
		return -ESTALE;
	if (stage == UF_RING2_READY) {
		rc = uf_ring2_read(q, UF_RING2_CPU, &cpu);
		if (rc)
			return rc;
		if ((cpu & q->cpu_mask) != n * uf_ring2_unit(q->cpu_mask))
			return -ESTALE;
	}
	rc = uf_ring2_format(q, &layout);
	if (rc)
		return rc;
	rc = uf_rx_source_pending(q->source);
	return rc > 0 ? -EBUSY : rc;
}

static inline int uf_ring2_update(const struct uf_ring2 *q, unsigned int reg,
				  unsigned int mask, unsigned int value)
{
	unsigned int actual;
	int rc = uf_ring2_quiet(q, reg == UF_RING2_SIZE ? UF_RING2_INITIAL : UF_RING2_SIZED);

	if (rc)
		return rc;
	rc = regmap_update_bits(q->source->map, reg, mask, value);
	if (rc)
		return rc < 0 ? rc : -EIO;
	rc = uf_ring2_read(q, reg, &actual);
	if (rc)
		return rc;
	return (actual & mask) == value ? 0 : -EIO;
}

/* No automatic retry or rollback. Even a reported write error may have
 * reached the device. The controller retains all DMA storage on error. */
static inline int uf_ring2_publish(const struct uf_ring2 *q, const struct uf_rx_layout *layout)
{
	const struct uf_gmac_omcc_rx *r;
	unsigned long flags;
	unsigned int n, base;
	int rc = uf_ring2_validate(q);

	if (rc)
		return rc;
	r = q->port->rx;
	if (!layout || layout->base != r->base || layout->count != r->count ||
	    layout->stride != r->stride || layout->shift != r->shift)
		return -ESTALE;
	/* A previous publication may still point at this allocation. */
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_disarmed(q);
	if (!rc)
		rc = uf_rx_source_pending(q->source);
	spin_unlock_irqrestore(q->source->lock, flags);
	if (rc)
		return rc > 0 ? -EBUSY : rc;
	rc = uf_gmac_omcc_rx_pristine(r);
	if (rc)
		return rc;
	n = r->count - 1;
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_update(q, UF_RING2_SIZE, q->size_mask, n * uf_ring2_unit(q->size_mask));
	if (!rc)
		rc = uf_ring2_update(q, UF_RING2_CPU, q->cpu_mask, n * uf_ring2_unit(q->cpu_mask));
	if (!rc)
		rc = uf_ring2_quiet(q, UF_RING2_READY);
	if (!rc) {
		dma_wmb();
		rc = regmap_write(q->source->map, UF_RING2_BASE, layout->base);
		if (rc > 0)
			rc = -EIO;
	}
	if (!rc)
		rc = uf_ring2_read(q, UF_RING2_BASE, &base);
	if (!rc && base != layout->base)
		rc = -EIO;
	if (!rc)
		rc = uf_ring2_quiet(q, UF_RING2_READY);
	spin_unlock_irqrestore(q->source->lock, flags);
	return rc;
}

/* Caller validated the binding under RTNL. Only a live observation may
 * accept an active engine or a moving descriptor offset. */
static inline int uf_ring2_snapshot_locked(const struct uf_ring2 *q,
					   struct uf_rx_layout *out, bool require_closed)
{
	const struct uf_gmac_omcc_rx *r = q->port->rx;
	struct uf_rx_layout layout;
	unsigned int size, cpu, n;
	bool active;
	int rc;

	lockdep_assert_held(q->source->lock);
	rc = uf_ring2_read(q, UF_RING2_BASE, &layout.base);
	if (!rc)
		rc = uf_ring2_read(q, UF_RING2_SIZE, &size);
	if (!rc)
		rc = uf_ring2_read(q, UF_RING2_CPU, &cpu);
	if (!rc)
		rc = uf_ring2_format(q, &layout);
	if (!rc)
		rc = uf_ring2_engine(q, &active);
	if (rc)
		return rc;
	if (require_closed && active)
		return -EBUSY;
	if (!active && (size & q->offset_mask))
		return -ESTALE;
	n = (size & q->size_mask) / uf_ring2_unit(q->size_mask);
	if (!r || q->port->rx != r || n != (cpu & q->cpu_mask) / uf_ring2_unit(q->cpu_mask) ||
	    n != r->count - 1 || layout.base != r->base)
		return -ESTALE;
	layout.count = n + 1;
	*out = layout;
	return 0;
}

/* The controller compares two complete observations with its immutable
 * attachment. The current descriptor offset may advance in service. */
static inline int uf_ring2_readback(const struct uf_ring2 *q, struct uf_rx_layout *out)
{
	unsigned long flags;
	int rc = uf_ring2_validate(q);

	if (rc)
		return rc;
	if (!out)
		return -EINVAL;
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_snapshot_locked(q, out, false);
	spin_unlock_irqrestore(q->source->lock, flags);
	return rc;
}

#endif
