/* SPDX-License-Identifier: GPL-2.0-only */
/* The guest owns RX2 exclusively. Synthetic priorities 3 and 7 have the
 * same selector. The other six selectors and the reserved bits stay put. */
#define LAB_PRI_MAP 0x50125012U
#define LAB_GATE_IO (UF_GMAC_IO1_REQUIRED | UF_GATE_MULTI | BIT(19) | BIT(8) | BIT(2))
static struct uf_rx_gate guest_gate = {
	.ring = &guest_ring, .policy = UF_GATE_ISOLATED_RX2, .selector = 5,
	.priorities = BIT(3) | BIT(7), .route = LAB_PRI_MAP,
};
static struct {
	enum open_fault fault;
	unsigned int io, opens, closes, failed, rejected, bad, synthetic;
	bool changed;
} gate_lab = { .io = LAB_GATE_IO };

static int guest_gate_read(unsigned int reg, unsigned int *value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (reg == UF_GATE_ROUTE) {
		*value = LAB_PRI_MAP | BIT(31) | BIT(3);
		if (gate_lab.changed || gate_lab.fault == GATE_PRIORITY)
			*value ^= BIT(12);
		if (gate_lab.fault == GATE_PRIORITY)
			gate_lab.fault = OPEN_OK;
		return 0;
	}
	if (reg != UF_GATE_IO1)
		return -EINVAL;
	*value = gate_lab.io;
	if (fence_lab.checking && fence_lab.reads == 1 && fence_lab.mode == 1)
		*value |= UF_GATE_RX2;
	if (gate_lab.fault == GATE_MULTI) {
		*value &= ~UF_GATE_MULTI;
		gate_lab.fault = OPEN_OK;
	}
	return 0;
}

static int guest_gate_write(unsigned int reg, unsigned int value)
{
	bool open = value & UF_GATE_RX2;

	lockdep_assert_held(&guest_poller.lock);
	if (reg != UF_GATE_IO1 || (value & ~UF_GATE_RX2) != LAB_GATE_IO ||
	    (open && (guest_rx->owner != ctl || guest_poller.owner != ctl ||
		      !guest_poller.enabled || guest_poller.armed || !rx_hw.masked ||
		      !hw.managing || hw.published || hw.reserved || line.dma_busy ||
		      ack_bus.status != 0x101 || ctl->queues.accepting || management.open))) {
		gate_lab.bad++;
		return -EPROTO;
	}
	if (open && gate_lab.fault == GATE_DROP) {
		gate_lab.fault = OPEN_OK;
		return 0;
	}
	gate_lab.io = value;
	management.open = open;
	if (!open) {
		gate_lab.closes++;
		gate_lab.changed = false;
		return 0;
	}
	gate_lab.opens++;
	if (gate_lab.fault == GATE_WRITE) {
		gate_lab.fault = OPEN_OK;
		return -ENXIO;
	}
	if (gate_lab.fault == GATE_DRIFT) {
		gate_lab.changed = true;
		gate_lab.fault = OPEN_OK;
	}
	return 0;
}

static int guest_gate_summary(char *buf, const struct kernel_param *param)
{
	if (gate_lab.io != LAB_GATE_IO || gate_lab.changed || gate_lab.bad ||
	    gate_lab.fault || gate_lab.failed != 5 || gate_lab.rejected != 6 ||
	    guest_gate.uncertain || management.open || !gate_lab.opens ||
	    gate_lab.closes != gate_lab.opens + gate_lab.synthetic)
		return -EPROTO;
	return sysfs_emit(buf, "rxgate=v1 refused=%u stopped=%u opens=%u injected=%u closes=%u\n",
			  gate_lab.failed, gate_lab.rejected, gate_lab.opens, gate_lab.synthetic,
			  gate_lab.closes);
}

static const struct kernel_param_ops guest_gate_ops = { .get = guest_gate_summary };
module_param_cb(rx_gate, &guest_gate_ops, NULL, 0400);
