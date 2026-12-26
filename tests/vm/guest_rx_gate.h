/* SPDX-License-Identifier: GPL-2.0-only */
/* What ring 2 needs from the rest of the GMAC, and its one enable bit. The
 * chip clears that bit only in a full stop, so a write that clears it is
 * an error here. */
#define LAB_GATE_IO (UF_GMAC_IO1_REQUIRED | UF_GATE_MULTI | BIT(19) | BIT(8) | BIT(2))
#define LAB_GATE_CONFIG (UF_GMAC_CONFIG_SPLIT | BIT(1))
static struct uf_rx_gate guest_gate = {
	.ring = &guest_ring, .policy = UF_GATE_ISOLATED_RX2, .selector = UF_OMCI_RING,
	.priorities = UF_OMCI_PRIORITIES, .route = UF_OMCI_ROUTE,
};
static struct {
	enum open_fault fault;
	unsigned int io, config, opens, closes, failed, rejected, bad, synthetic;
	bool changed;
} gate_lab = { .io = LAB_GATE_IO, .config = LAB_GATE_CONFIG };

/* Frames reach the controller. The enable bit alone does not say so. */
static bool guest_open(void)
{
	return guest_gate.admitted && (gate_lab.io & UF_GATE_RX2);
}

static int guest_gate_read(unsigned int reg, unsigned int *value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (reg == UF_GMAC_CONFIG) {
		guest_storage_sample();
		*value = gate_lab.config;
		return 0;
	}
	if (reg != UF_GATE_IO1) {
		*value = UF_OMCI_ROUTE | BIT(31) | BIT(3);
		/* One wrong word of the seven is enough. */
		if (reg == UF_GATE_ROUTE + 4 * (UF_GATE_ROUTES - 1) &&
		    (gate_lab.changed || gate_lab.fault == GATE_PRIORITY)) {
			*value ^= BIT(12);
			if (gate_lab.fault == GATE_PRIORITY)
				gate_lab.fault = OPEN_OK;
		}
		return 0;
	}
	*value = gate_lab.io;
	/* Lasts until the refusal, because other checks read this word too. */
	if (gate_lab.fault == GATE_MULTI)
		*value &= ~UF_GATE_MULTI;
	return 0;
}

static int guest_gate_write(unsigned int reg, unsigned int value)
{
	lockdep_assert_held(&guest_poller.lock);
	/* The driver must record a running ring before it asks for one. */
	if (reg != UF_GATE_IO1 || value != (LAB_GATE_IO | UF_GATE_RX2) || gate_lab.io != LAB_GATE_IO ||
	    !guest_rx->running || ring_lab.base != guest_rx->base ||
	    guest_rx->owner != ctl || guest_poller.owner != ctl ||
	    !guest_poller.enabled || guest_poller.armed || !rx_hw.masked ||
	    !hw.managing || hw.published || hw.reserved ||
	    ack_bus.status != 0x101 || ctl->queues.accepting) {
		gate_lab.bad++;
		return -EPROTO;
	}
	if (gate_lab.fault == GATE_DROP) {
		gate_lab.fault = OPEN_OK;
		return 0;
	}
	gate_lab.io = value;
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

/* The stock order: both engine words, the masks, the latches, then the
 * memory. The real ndo_stop also waits for its handlers in between. The
 * GMAC owner restores the shared IO1 bits at its next start. */
static void guest_stop_hw(void)
{
	unsigned long flags;

	ASSERT_RTNL();
	spin_lock_irqsave(&guest_poller.lock, flags);
	if (gate_lab.io & UF_GATE_RX2)
		gate_lab.closes++;
	gate_lab.io = LAB_GATE_IO;
	rx_hw.masked = true;
	rx_hw.status &= ~GUEST_MGMT;
	guest_ring_reset();
	spin_unlock_irqrestore(&guest_poller.lock, flags);
}

static int guest_full_stop(void)
{
	guest_stop_hw();
	return uf_gmac_omcc_rx_stopped(guest_rx);
}

static void guest_ring_arm(void)
{
	struct uf_gmac_omcc_rx *r = guest_rx;
	unsigned int i;

	for (i = 0; i < r->count; i++)
		uf_gmac_rx_arm(&r->desc[i], r->buffers + i * r->stride, r->stride, i == r->count - 1);
}

/* An armed ring in the state that an earlier session leaves: programmed,
 * enabled and some way round. */
static void guest_ring_run(u32 head)
{
	unsigned long flags;

	spin_lock_irqsave(&guest_poller.lock, flags);
	guest_rx->head = head;
	ring_lab.base = guest_rx->base;
	ring_lab.size |= LAB_COUNT;
	ring_lab.cpu |= LAB_COUNT;
	ring_lab.threshold |= UF_RING2_THRESHOLDS;
	gate_lab.io |= UF_GATE_RX2;
	gate_lab.synthetic++;
	guest_rx->running = true;
	spin_unlock_irqrestore(&guest_poller.lock, flags);
}

static int guest_gate_summary(char *buf, const struct kernel_param *param)
{
	if (gate_lab.io != LAB_GATE_IO || gate_lab.config != LAB_GATE_CONFIG || gate_lab.changed ||
	    gate_lab.bad || gate_lab.fault || gate_lab.failed != 5 || gate_lab.rejected != 6 ||
	    guest_gate.uncertain || guest_gate.admitted || guest_rx->running || !gate_lab.opens ||
	    gate_lab.closes != gate_lab.opens + gate_lab.synthetic) {
		pr_err("Guest gate io=%#x bad=%u failed=%u rejected=%u opens=%u closes=%u injected=%u\n",
		       gate_lab.io, gate_lab.bad, gate_lab.failed, gate_lab.rejected,
		       gate_lab.opens, gate_lab.closes, gate_lab.synthetic);
		return -EPROTO;
	}
	return sysfs_emit(buf, "rxgate=v2 refused=%u stopped=%u opens=%u injected=%u closes=%u\n",
			  gate_lab.failed, gate_lab.rejected, gate_lab.opens, gate_lab.synthetic,
			  gate_lab.closes);
}

static const struct kernel_param_ops guest_gate_ops = { .get = guest_gate_summary };
module_param_cb(rx_gate, &guest_gate_ops, NULL, 0400);
