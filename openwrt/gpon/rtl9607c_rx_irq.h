/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX_IRQ_H
#define UF_RTL9607C_RX_IRQ_H

#ifdef __KERNEL__
#include <linux/err.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/regmap.h>
#include <linux/spinlock.h>
#include "rtl9607c_dma.h"
#endif

/* Byte offsets checked against rtl960x_gmac.h in the MIPS build.
 * ROK1 belongs to copper. No ISR1 bit is implied by an IMR0 bit.
 */
#define UF_RX_IMR0 0xd0U
#define UF_RX_ISR1 0xd8U
#define UF_RX_ENABLE_QUEUES 0x3eU

enum uf_rx_irq_policy {
	UF_RX_UNQUALIFIED,
	/* Owner verified an uncached, non-sleeping GMAC map with locked
	 * active-high enables, non-destructive reads and isolated W1C.
	 */
	UF_RX_ACTIVE_HIGH_W1C,
};

struct uf_rx_irq_route {
	enum uf_rx_irq_policy policy;
	unsigned int enable, pending;
	/* All other users of ISR1, including copper if routed here. */
	unsigned int reserved;
};

struct uf_rx_source {
	struct regmap *map;
	spinlock_t *lock;
	unsigned int enable, pending;
};

static inline int uf_rx_source_read(struct uf_rx_source *s, unsigned int reg,
				    unsigned int bit)
{
	unsigned int value;
	int err;

	lockdep_assert_held(s->lock);
	lockdep_assert_irqs_disabled();
	err = regmap_read(s->map, reg, &value);
	if (err)
		return err < 0 ? err : -EIO;
	return !!(value & bit);
}

static inline int uf_rx_source_pending(struct uf_rx_source *s)
{
	if (!s || !s->map)
		return -ENODEV;
	return uf_rx_source_read(s, UF_RX_ISR1, s->pending);
}

static inline int uf_rx_source_masked(struct uf_rx_source *s)
{
	int rc;

	if (!s || !s->map)
		return -ENODEV;
	rc = uf_rx_source_read(s, UF_RX_IMR0, s->enable);
	return rc < 0 ? rc : !rc;
}

/* Call once in process context before publishing a zero-initialized
 * source. The GMAC owner must exclude resets, queue reuse and competing
 * writers until IRQ/NAPI teardown. The poller lock and map outlive s.
 */
static inline int uf_rx_source_bind(struct uf_rx_source *s, struct device *dev,
				    struct regmap *map, spinlock_t *lock,
				    const struct uf_rx_irq_route *route)
{
	struct uf_rx_source probe;
	unsigned long flags;
	int rc;

	if (!s || !route || IS_ERR_OR_NULL(dev) || IS_ERR_OR_NULL(map) ||
	    IS_ERR_OR_NULL(lock))
		return -EINVAL;
	if (s->map)
		return -EBUSY;
	if (route->policy != UF_RX_ACTIVE_HIGH_W1C ||
	    !route->enable || (route->enable & (route->enable - 1)) ||
	    (route->enable & ~UF_RX_ENABLE_QUEUES) ||
	    !route->pending || (route->pending & (route->pending - 1)) ||
	    (route->pending & route->reserved))
		return -EINVAL;
	if (regmap_get_device(map) != dev || dev_get_regmap(dev, "32-bit") != map ||
	    regmap_get_val_bytes(map) != 4 || regmap_get_reg_stride(map) != 4 ||
	    regmap_might_sleep(map))
		return -ENODEV;

	probe.map = map;
	probe.lock = lock;
	probe.enable = route->enable;
	probe.pending = route->pending;
	spin_lock_irqsave(lock, flags);
	rc = uf_rx_source_masked(&probe);
	if (rc != 1)
		goto busy;
	rc = uf_rx_source_pending(&probe);
	if (rc)
		goto busy;
	rc = uf_rx_source_masked(&probe);
	if (rc != 1)
		goto busy;
	*s = probe;
	spin_unlock_irqrestore(lock, flags);
	return 0;
busy:
	spin_unlock_irqrestore(lock, flags);
	return rc < 0 ? rc : -EBUSY;
}

static inline int uf_rx_source_mask(struct uf_rx_source *s, bool masked)
{
	int rc;

	if (!s || !s->map)
		return -ENODEV;
	lockdep_assert_held(s->lock);
	lockdep_assert_irqs_disabled();
	rc = regmap_update_bits(s->map, UF_RX_IMR0, s->enable, masked ? 0 : s->enable);
	if (rc)
		return rc < 0 ? rc : -EIO;
	rc = uf_rx_source_masked(s);
	return rc < 0 ? rc : rc == masked ? 0 : -EIO;
}

static inline int uf_rx_source_ack(struct uf_rx_source *s)
{
	int rc = uf_rx_source_masked(s);

	if (rc != 1)
		return rc < 0 ? rc : -EBUSY;
	rc = uf_rx_source_pending(s);
	if (rc != 1)
		return rc < 0 ? rc : -EAGAIN;
	/* Never echo unrelated W1C causes. Flush the posted write, but do
	 * not clear a new edge. The poller samples again when rearming.
	 */
	rc = regmap_write(s->map, UF_RX_ISR1, s->pending);
	if (rc)
		return rc < 0 ? rc : -EIO;
	rc = uf_rx_source_pending(s);
	return rc < 0 ? rc : 0;
}

/* The owner reads independent, non-destructive hardware indicators under
 * the poller lock. Idle must mean that no outstanding DMA can reach RAM. */
typedef int (*uf_rx_engine_read)(void *ctx, unsigned int *open, unsigned int *idle);

static inline int uf_rx_source_stopped(struct uf_rx_source *s, struct uf_omcc_poller *p,
				       uf_rx_engine_read sample, void *ctx)
{
	unsigned int open = 2, idle = 2;
	unsigned long flags;
	int rc = -EBUSY;

	spin_lock_irqsave(&p->lock, flags);
	if (p->enabled || p->armed || p->owner || p->interrupt)
		goto out;
	rc = uf_rx_source_masked(s);
	if (rc != 1) {
		if (!rc)
			rc = -EBUSY;
		goto out;
	}
	rc = sample(ctx, &open, &idle);
	if (rc > 0 || (!rc && (open > 1 || idle > 1)))
		rc = -EIO;
	else if (!rc && (open || !idle))
		rc = -EBUSY;
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return rc;
}

/* Call in process context after NAPI teardown. RTNL pins the association.
 * The owner keeps the GMAC IRQ registered and its handlers independent
 * of RTNL. Do not disable the shared LAN line or consume a pending event.
 * The caller still checks the storage binding and issues dma_rmb(). */
static inline int uf_rx_source_fence(struct uf_rx_source *s, struct uf_omcc_poller *p,
				     unsigned int irq, uf_rx_engine_read sample, void *ctx)
{
	int rc;

	ASSERT_RTNL();
	if (!s || !s->map || !p || s->lock != &p->lock || !sample || !irq)
		return -EINVAL;
	if (irqs_disabled() || in_interrupt())
		return -EWOULDBLOCK;
	lockdep_assert_not_held(&p->lock);
	if (!irq_get_irq_data(irq))
		return -ENODEV;
	rc = uf_rx_source_stopped(s, p, sample, ctx);
	if (rc)
		return rc;
	synchronize_irq(irq);
	return uf_rx_source_stopped(s, p, sample, ctx);
}

#endif
