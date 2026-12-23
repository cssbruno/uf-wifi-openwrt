/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest register model. The synthetic field positions deliberately
 * differ from the copper ring. Never use them as a board profile. */
#define LAB_SIZE GENMASK(15, 5)
#define LAB_OFFSET GENMASK(26, 16)
#define LAB_CPU GENMASK(23, 13)
#define LAB_KEEP (BIT(30) | BIT(2))
static struct {
	unsigned int base, size, cpu, stride, shift;
	unsigned int calls, fail, probes, retained, writes, bases, bad;
	unsigned int cursor_at, checks, rejected;
} ring_lab = { .size = LAB_KEEP, .cpu = LAB_KEEP, .stride = 2048, .shift = 2 };

static int guest_ring_read(unsigned int reg, unsigned int *value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (++ring_lab.calls == ring_lab.fail)
		return -ENXIO;
	switch (reg) {
	case UF_RING2_BASE: *value = ring_lab.base; break;
	case UF_RING2_SIZE:
		*value = ring_lab.size;
		if (management.open)
			*value |= (READ_ONCE(guest_rx->head) & 7) << 16;
		break;
	case UF_RING2_CPU: *value = ring_lab.cpu; break;
	case UF_RING2_THRESHOLD: *value = 0x500a; break;
	default: ring_lab.bad++; return -EINVAL;
	}
	return 0;
}

static int guest_ring_write(unsigned int reg, unsigned int value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (management.open || guest_poller.enabled || guest_poller.owner ||
	    line.dma_busy || !rx_hw.masked || (rx_hw.status & GUEST_MGMT) ||
	    guest_rx->owner != ctl || uf_gmac_omcc_rx_pristine(guest_rx))
		goto bad;
	if (reg == UF_RING2_SIZE && value == (LAB_KEEP | (7U << 5))) {
		ring_lab.size = value;
	} else if (reg == UF_RING2_CPU && value == (LAB_KEEP | (7U << 13)) &&
		   ring_lab.size == (LAB_KEEP | (7U << 5))) {
		ring_lab.cpu = value;
	} else if (reg == UF_RING2_BASE && value == guest_rx->base &&
		   ring_lab.size == (LAB_KEEP | (7U << 5)) &&
		   ring_lab.cpu == (LAB_KEEP | (7U << 13))) {
		ring_lab.base = value;
		ring_lab.bases++;
	} else {
		goto bad;
	}
	ring_lab.writes++;
	/* Device received the write even when its completion is lost. */
	if (++ring_lab.calls == ring_lab.fail)
		return -ENXIO;
	return reg == UF_RING2_BASE && layout_fault == 1 ? -ETIMEDOUT : 0;
bad:
	ring_lab.bad++;
	return -EPROTO;
}

/* A replacement payload has the same geometry, but belongs to a
 * different allocation. Never dereference it during a binding probe. */
static struct {
	unsigned int at, calls, refused, retained;
} storage_lab;

static void guest_storage_sample(void)
{
	if (storage_lab.at && ++storage_lab.calls == storage_lab.at)
		guest_rx->data++;
}

static int guest_ring_shape(void *ctx, unsigned int *stride, unsigned int *shift)
{
	lockdep_assert_held(&guest_poller.lock);
	guest_storage_sample();
	*stride = ring_lab.stride;
	*shift = ring_lab.shift;
	return 0;
}

static struct {
	unsigned int mode, reads, retained;
	bool checking;
} fence_lab;

static int guest_ring_engine(void *ctx, unsigned int *open, unsigned int *idle)
{
	lockdep_assert_held(&guest_poller.lock);
	guest_storage_sample();
	*open = management.open;
	if (fence_lab.checking && ++fence_lab.reads == 2) {
		/* The second sample is taken after synchronize_irq(). */
		switch (fence_lab.mode) {
		case 1: *open = 1; break;
		case 2: *idle = 0; return 0;
		case 3: return -ENXIO;
		case 4: return 1;
		case 5: return 0;
		case 6: *open = 2; break;
		case 7: guest_rx2.irq_data = NULL; break;
		}
	}
	*idle = !line.dma_busy;
	return 0;
}

static const struct uf_ring2 guest_ring = {
	.source = &guest_source, .port = &guest_port, .encoding = UF_RING2_COUNT_MINUS_ONE,
	.size_mask = LAB_SIZE, .offset_mask = LAB_OFFSET, .cpu_mask = LAB_CPU,
	.threshold_mask = 0xff, .threshold = 10,
	.engine = guest_ring_engine, .shape = guest_ring_shape,
};

/* Fictional read-only GMAC words. Status carries an active-high BUSY
 * bit. The independent format word uses direct byte counts. */
static struct uf_rx_feedback guest_feedback = {
	.policy = UF_RX_FEEDBACK_PACKED_BYTES,
	.status_reg = 0x1100, .status_valid = BIT(31), .admitted = BIT(6),
	.idle = BIT(14), .inverted = BIT(14),
	.format_reg = 0x1104, .format_valid = BIT(0),
	.stride_mask = GENMASK(30, 19), .shift_mask = GENMASK(15, 4),
};
static struct uf_ring2 feedback_ring;
static unsigned int closed_readbacks;
static struct {
	unsigned int status, format, open, busy, failed_at, step, refused, retained;
	bool invalid;
} feedback_lab;

static int guest_feedback_read(unsigned int reg, unsigned int *value)
{
	unsigned int open = 2, idle = 2;
	int rc;

	lockdep_assert_held(&guest_poller.lock);
	if (feedback_lab.failed_at && ++feedback_lab.step == feedback_lab.failed_at) {
		*value = 0;
		return feedback_lab.invalid ? 0 : -ENXIO;
	}
	if (reg == 0x1104) {
		guest_storage_sample();
		feedback_lab.format++;
		*value = BIT(17) | BIT(0) | (ring_lab.stride << 19) | (ring_lab.shift << 4);
		return 0;
	}
	rc = guest_ring_engine(NULL, &open, &idle);
	if (rc)
		return rc;
	feedback_lab.status++;
	if (open > 1 || idle > 1) {
		*value = open > 1 ? ~0U : 0;
		return 0;
	}
	feedback_lab.open += open;
	feedback_lab.busy += !idle;
	*value = BIT(31) | BIT(19) | (open << 6) | (!idle << 14);
	return 0;
}

/* First measure a cold publication and both complete samples. Fail each
 * access once, including errors after a successful device-side write. */
static int guest_ring_faults(void)
{
	unsigned int i, acks = rx_hw.acks, masks = rx_hw.masks;

	ASSERT_RTNL();
	for (i = 0; !i || i <= ring_lab.probes; i++) {
		int rc;

		if (!guest_rx_idle() || guest_poller.owner || rx_hw.status || !rx_hw.masked)
			return -EPROTO;
		ring_lab.base = ~lower_32_bits(guest_rx->base);
		ring_lab.size = ring_lab.cpu = LAB_KEEP;
		ring_lab.calls = 0;
		ring_lab.fail = i;
		rc = uf_omcc_arm_rx(ctl);
		ring_lab.fail = 0;
		if (rc != (i ? -ENXIO : 0) || guest_rx->owner != ctl ||
		    guest_poller.owner || guest_poller.enabled || management.open ||
		    rx_hw.acks != acks || rx_hw.masks != masks || ring_lab.bad ||
		    uf_gmac_omcc_rx_pristine(guest_rx))
			return -EPROTO;
		if (!i) {
			ring_lab.probes = ring_lab.calls;
			if (ring_lab.probes != 26)
				return -EPROTO;
		} else {
			if (ring_lab.calls != i || uf_omcc_arm_rx(ctl) != -EBUSY)
				return -EPROTO;
			line.dma_busy = true;
			rc = uf_omcc_retire_rx(ctl);
			line.dma_busy = false;
			if (rc != -EBUSY || guest_rx->owner != ctl ||
			    uf_gmac_omcc_rx_pristine(guest_rx))
				return -EPROTO;
			ring_lab.retained++;
		}
		if (uf_omcc_retire_rx(ctl) || !guest_rx_idle())
			return -EPROTO;
	}
	for (i = 1; i <= 2; i++) {
		int rc;

		ring_lab.cursor_at = i;
		ring_lab.checks = 0;
		rc = uf_omcc_arm_rx(ctl);
		ring_lab.cursor_at = 0;
		if (rc != -ESTALE || ring_lab.checks != i || guest_rx->owner != ctl ||
		    guest_poller.owner || guest_poller.enabled || management.open ||
		    rx_hw.acks != acks || rx_hw.masks != masks || !rx_hw.masked ||
		    !(ring_lab.size & LAB_OFFSET) || uf_gmac_omcc_rx_pristine(guest_rx) ||
		    uf_omcc_arm_rx(ctl) != -EBUSY || uf_omcc_retire_rx(ctl) || !guest_rx_idle())
			return -EPROTO;
		/* Only the isolated fake engine resets the cursor. */
		ring_lab.size &= ~LAB_OFFSET;
		ring_lab.rejected++;
	}
	return 0;
}

static int guest_ring_summary(char *buf, const struct kernel_param *param)
{
	if (ring_lab.bad || ring_lab.fail || ring_lab.probes != 26 || ring_lab.rejected != 2 ||
	    ring_lab.retained != ring_lab.probes || ring_lab.writes <= ring_lab.bases ||
	    !ring_lab.bases || closed_readbacks <= ring_lab.bases)
		return -EPROTO;
	return sysfs_emit(buf, "rxring=v2 probes=%u retained=%u cursor=%u writes=%u bases=%u samples=%u\n",
			  ring_lab.probes, ring_lab.retained, ring_lab.rejected, ring_lab.writes,
			  ring_lab.bases, closed_readbacks);
}

static const struct kernel_param_ops guest_ring_ops = { .get = guest_ring_summary };
module_param_cb(rx_ring, &guest_ring_ops, NULL, 0400);
