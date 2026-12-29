/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX_RING_H
#define UF_RTL9607C_RX_RING_H

#ifdef __KERNEL__
#include "rtl9607c_rx_irq.h"
#include "rtl9607c_controller.h"
#endif
#include "rtl9607c_queues.h"

/* Receive ring 2 in the GMAC. The addresses, fields and thresholds come
 * from rtl9607c_queues.h. Kbuild checks them against the pinned driver. */
struct uf_ring2 {
	struct uf_gmac_tx_port *port;
	struct uf_rx_source *source;
};

static inline int uf_ring2_binding(const struct uf_ring2 *q)
{
	if (!q || !q->port || !q->port->ring || !q->port->ring->dev || !q->source || !q->source->map ||
	    regmap_get_device(q->source->map) != q->port->ring->dev ||
	    q->source->lock != &q->port->poller.lock || q->source->enable != UF_RING2_ENABLE)
		return -ENODEV;
	return 0;
}

/* RTNL pins the source and the allocations. Only the controller may
 * publish, after both shared-ring and storage checks. */
static inline int uf_ring2_validate(const struct uf_ring2 *q)
{
	const struct uf_gmac_omcc_rx *r;
	int rc = uf_ring2_binding(q);

	ASSERT_RTNL();
	if (rc)
		return rc;
	r = q->port->rx;
	if (!uf_gmac_omcc_rx_valid(r) || !r->owner || !r->epoch)
		return -ESTALE;
	return r->count - 1 > UF_RING2_SIZE_MASK ? -EINVAL : 0;
}

static inline int uf_ring2_read(const struct uf_ring2 *q, unsigned int reg,
				unsigned int *value)
{
	int rc;

	lockdep_assert_held(q->source->lock);
	rc = regmap_read(q->source->map, reg, value);
	return rc > 0 ? -EIO : rc;
}

/* The readback mode is fixed at the first enable until a full GMAC stop.
 * A later loss of a previously set bit must still fail. */
static inline int uf_ring2_enabled(const struct uf_ring2 *q, bool running, const char **step)
{
	unsigned int io = running ? 0 : UF_GATE_RX2;
	int rc = uf_ring2_read(q, UF_GATE_IO1, &io);

	if (rc)
		return rc;
	if (q->port->rx && q->port->rx->no_echo)
		return running && READ_ONCE(q->port->rx1) == UF_RX1_CONFIRMED &&
		       (io & UF_RX1_START_MASK) == (UF_RX1_START & ~UF_GATE_RX1) ? 0 : -EIO;
	if (!!(io & UF_GATE_RX2) == running)
		return 0;
	if (step)
		*step = running ? "rx2-clear" : "rx2-set";
	return -EIO;
}

/* The size, CPU number and threshold fields. Neither the buffer stride nor
 * the shift can be read back: the stride is in every armed descriptor, and
 * the shift is fixed in the chip. */
static inline int uf_ring2_fields(const struct uf_ring2 *q, unsigned int n, unsigned int *offset)
{
	unsigned int size = ~n, cpu = ~n, threshold = ~UF_RING2_THRESHOLDS;
	int rc = uf_ring2_read(q, UF_RING2_SIZE, &size);

	if (!rc)
		rc = uf_ring2_read(q, UF_RING2_CPU, &cpu);
	if (!rc)
		rc = uf_ring2_read(q, UF_RING2_THRESHOLD, &threshold);
	if (rc)
		return rc;
	if ((size & UF_RING2_SIZE_MASK) != n || (cpu & UF_RING2_CPU_MASK) != n ||
	    (threshold & UF_RING2_THRESHOLD_MASK) != UF_RING2_THRESHOLDS)
		return -ESTALE;
	*offset = size & UF_RING2_OFFSET_MASK;
	return 0;
}

/* The ring is off, so no engine can hold it. The source is masked, its
 * latch is empty and no poller is attached. */
static inline int uf_ring2_cold(const struct uf_ring2 *q)
{
	const struct uf_omcc_poller *p = &q->port->poller;
	int rc;

	lockdep_assert_held(q->source->lock);
	if (q->port->rx->running || p->owner || p->enabled || p->armed || p->interrupt)
		return -EBUSY;
	rc = uf_rx_source_masked(q->source);
	if (rc != 1)
		return rc < 0 ? rc : -EBUSY;
	rc = uf_ring2_enabled(q, false, NULL);
	if (!rc)
		rc = uf_rx_source_pending(q->source);
	return rc > 0 ? -EBUSY : rc;
}

static inline int uf_ring2_update(const struct uf_ring2 *q, unsigned int reg,
				  unsigned int mask, unsigned int value)
{
	unsigned int actual = ~value;
	int rc = uf_ring2_cold(q);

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

/* Once per GMAC start, before the ring is enabled. No automatic retry or
 * rollback. Even a reported write error may have reached the device. The
 * controller retains all DMA storage on error. */
static inline int uf_ring2_publish(const struct uf_ring2 *q, const struct uf_rx_layout *layout)
{
	const struct uf_gmac_omcc_rx *r;
	unsigned long flags;
	unsigned int n, base, offset;
	int rc = uf_ring2_validate(q);

	if (rc)
		return rc;
	r = q->port->rx;
	if (!layout || layout->base != r->base || layout->count != r->count ||
	    layout->stride != r->stride || layout->shift != r->shift)
		return -ESTALE;
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_cold(q);
	spin_unlock_irqrestore(q->source->lock, flags);
	if (rc)
		return rc;
	rc = uf_gmac_omcc_rx_pristine(r);
	if (rc)
		return rc;
	n = r->count - 1;
	base = ~layout->base;
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_update(q, UF_RING2_SIZE, UF_RING2_SIZE_MASK, n);
	if (!rc)
		rc = uf_ring2_update(q, UF_RING2_CPU, UF_RING2_CPU_MASK, n);
	if (!rc)
		rc = uf_ring2_update(q, UF_RING2_THRESHOLD, UF_RING2_THRESHOLD_MASK, UF_RING2_THRESHOLDS);
	if (!rc)
		rc = uf_ring2_cold(q);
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
		rc = uf_ring2_fields(q, n, &offset);
	/* Software starts at the first descriptor. So must the device. */
	if (!rc && offset)
		rc = -ESTALE;
	if (!rc)
		rc = uf_ring2_cold(q);
	spin_unlock_irqrestore(q->source->lock, flags);
	return rc;
}

/* Caller validated the binding under RTNL. A running ring may advance its
 * current descriptor at any time, with or without an owner. */
static inline int uf_ring2_snapshot_locked(const struct uf_ring2 *q, struct uf_rx_layout *out)
{
	const struct uf_gmac_omcc_rx *r = q->port->rx;
	unsigned int base = r ? ~r->base : 0, offset;
	int rc;

	lockdep_assert_held(q->source->lock);
	if (!r)
		return -ESTALE;
	rc = uf_ring2_read(q, UF_RING2_BASE, &base);
	if (!rc)
		rc = uf_ring2_fields(q, r->count - 1, &offset);
	if (!rc)
		rc = uf_ring2_enabled(q, r->running, NULL);
	if (rc)
		return rc;
	if (q->port->rx != r || base != r->base || (!r->running && offset))
		return -ESTALE;
	*out = (struct uf_rx_layout){ .base = base, .count = r->count,
				      .stride = r->stride, .shift = r->shift };
	return 0;
}

/* The controller compares two complete observations with its immutable
 * attachment. */
static inline int uf_ring2_readback(const struct uf_ring2 *q, struct uf_rx_layout *out)
{
	unsigned long flags;
	int rc = uf_ring2_validate(q);

	if (rc)
		return rc;
	if (!out)
		return -EINVAL;
	spin_lock_irqsave(q->source->lock, flags);
	rc = uf_ring2_snapshot_locked(q, out);
	spin_unlock_irqrestore(q->source->lock, flags);
	return rc;
}

#endif
