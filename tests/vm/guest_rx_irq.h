/* SPDX-License-Identifier: GPL-2.0-only */
/* The GMAC registers of ring 2 behind Linux regmap, at the addresses and
 * with the bits in rtl9607c_queues.h. Every other bit in these words is
 * noise that the driver must leave alone. */
#include "rtl9607c_rx_irq.h"
#include "rtl9607c_rx_ring.h"
#include "rtl9607c_rx_gate.h"
#include "rtl9607c_rx2.h"

static int guest_gate_read(unsigned int reg, unsigned int *value);
static int guest_gate_write(unsigned int reg, unsigned int value);
static int guest_ring_read(unsigned int reg, unsigned int *value);
static int guest_ring_write(unsigned int reg, unsigned int value);
static int guest_fence_sample(unsigned int *value);
static void guest_storage_sample(void);
static bool guest_open(void);

#define GUEST_ENABLE UF_RING2_ENABLE
#define GUEST_SIBLINGS (BIT(0) | BIT(5) | BIT(25))
static struct uf_rx_source guest_source;
static struct uf_rx2 guest_rx2;
static const struct uf_rx_irq_route guest_route = {
	.policy = UF_RX_ACTIVE_HIGH_W1C, .enable = GUEST_ENABLE,
	.pending = GUEST_MGMT, .reserved = UF_RX_ISR1_OTHERS,
};
static struct {
	unsigned int enabled, disabled, samples, shared, bad;
} irq_lab;

static int guest_irq_read(void *ctx, unsigned int reg, unsigned int *value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (reg == UF_GMAC_CONFIG || reg == UF_GATE_IO1 ||
	    (reg >= UF_GATE_ROUTE && reg < UF_GATE_ROUTE + 4 * UF_GATE_ROUTES))
		return guest_gate_read(reg, value);
	if (reg >= UF_RING2_BASE)
		return guest_ring_read(reg, value);
	if (reg == UF_RX_IMR0) {
		*value = GUEST_SIBLINGS | (rx_hw.masked ? 0 : GUEST_ENABLE);
		return guest_fence_sample(value);
	}
	if (reg == UF_RX_ISR1) {
		guest_storage_sample();
		*value = rx_hw.status;
		irq_lab.samples++;
		return 0;
	}
	irq_lab.bad++;
	return -EINVAL;
}

static int guest_irq_write(void *ctx, unsigned int reg, unsigned int value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (reg == UF_GATE_IO1)
		return guest_gate_write(reg, value);
	if (reg >= UF_RING2_BASE)
		return guest_ring_write(reg, value);
	if (reg == UF_RX_IMR0 && (value & ~GUEST_ENABLE) == GUEST_SIBLINGS) {
		rx_hw.masked = !(value & GUEST_ENABLE);
		if (rx_hw.masked)
			irq_lab.disabled++;
		else
			irq_lab.enabled++;
		return 0;
	}
	if (reg == UF_RX_ISR1 && rx_hw.masked && value == GUEST_MGMT &&
	    (rx_hw.status & GUEST_MGMT)) {
		if (rx_hw.status & GUEST_LAN)
			irq_lab.shared++;
		rx_hw.status &= ~value;
		rx_hw.acks++;
		return 0;
	}
	irq_lab.bad++;
	return -EPROTO;
}

static int guest_source_init(struct device *dev)
{
	static const struct regmap_config cfg = {
		.name = "32-bit", .reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.max_register = UF_GATE_IO1, .fast_io = true,
		.reg_read = guest_irq_read, .reg_write = guest_irq_write,
	};
	struct regmap *map = devm_regmap_init(dev, NULL, NULL, &cfg);
	spinlock_t *lock = &guest_poller.lock;
	struct uf_rx_source kept = {};

	if (IS_ERR(map))
		return PTR_ERR(map);
	rx_hw.masked = false;
	if (uf_rx_source_bind(&guest_source, dev, map, lock, &guest_route, false) != -EBUSY)
		return -EPROTO;
	rx_hw.masked = true;
	rx_hw.status = GUEST_MGMT | GUEST_LAN;
	/* A ring that never ran cannot have an event. One that runs can. */
	if (uf_rx_source_bind(&guest_source, dev, map, lock, &guest_route, false) != -EBUSY ||
	    uf_rx_source_bind(&kept, dev, map, lock, &guest_route, true) || kept.map != map ||
	    guest_source.map || rx_hw.status != (GUEST_MGMT | GUEST_LAN) ||
	    rx_hw.acks || irq_lab.enabled || irq_lab.disabled || irq_lab.bad)
		return -EPROTO;
	rx_hw.status = 0;
	return 0; /* Bind through the platform owner after request_irq. */
}

static int guest_irq_summary(char *buf, const struct kernel_param *param)
{
	unsigned long flags;
	int rc = -EPROTO;

	spin_lock_irqsave(&guest_poller.lock, flags);
	if (!guest_poller.owner && !guest_poller.enabled && !irq_lab.bad &&
	    irq_lab.enabled && irq_lab.enabled == irq_lab.disabled && irq_lab.shared &&
	    rx_hw.lan >= irq_lab.shared && rx_hw.acks >= irq_lab.shared &&
	    uf_rx_source_masked(&guest_source) == 1 && !uf_rx_source_pending(&guest_source) &&
	    !rx_hw.status)
		rc = sysfs_emit(buf, "rxirq=v1 refused=2 enabled=%u disabled=%u samples=%u ack=%u shared=%u lan=%u\n",
				irq_lab.enabled, irq_lab.disabled, irq_lab.samples, rx_hw.acks,
				irq_lab.shared, rx_hw.lan);
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	return rc;
}

static const struct kernel_param_ops guest_irq_ops = { .get = guest_irq_summary };
module_param_cb(rx_irq, &guest_irq_ops, NULL, 0400);
