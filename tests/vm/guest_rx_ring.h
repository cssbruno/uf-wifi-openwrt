/* SPDX-License-Identifier: GPL-2.0-only */
/* The four words of ring 2. The fields are the ones of the chip. Only the
 * test geometry, 8 buffers of 2048 bytes, differs from stock's 256 of 1600.
 * No word reports the stride, the shift or an idle engine, because no
 * source says that the chip has one. */
#define LAB_KEEP_SIZE      BIT(13)
#define LAB_KEEP_CPU       BIT(20)
#define LAB_KEEP_THRESHOLD BIT(15)
#define LAB_COUNT          (UF_OMCC_DEPTH - 1U)
static struct {
	unsigned int base, size, cpu, threshold;
	unsigned int calls, fail, probes, retained, writes, bases, bad;
	unsigned int cursor_at, checks, rejected, next;
} ring_lab = {
	.base = ~0U, .size = LAB_KEEP_SIZE, .cpu = LAB_KEEP_CPU, .threshold = LAB_KEEP_THRESHOLD,
};

static int guest_ring_read(unsigned int reg, unsigned int *value)
{
	lockdep_assert_held(&guest_poller.lock);
	if (++ring_lab.calls == ring_lab.fail)
		return -ENXIO;
	switch (reg) {
	case UF_RING2_BASE: *value = ring_lab.base; break;
	case UF_RING2_SIZE:
		*value = ring_lab.size;
		if (guest_rx->running)
			*value |= READ_ONCE(guest_rx->head) << 16;
		break;
	case UF_RING2_CPU: *value = ring_lab.cpu; break;
	case UF_RING2_THRESHOLD: *value = ring_lab.threshold; break;
	default: ring_lab.bad++; return -EINVAL;
	}
	return 0;
}

/* The words may change only while the ring is off and nobody uses it. */
static int guest_ring_write(unsigned int reg, unsigned int value)
{
	bool sized = ring_lab.size == (LAB_KEEP_SIZE | LAB_COUNT);
	bool numbered = ring_lab.cpu == (LAB_KEEP_CPU | LAB_COUNT);
	bool paced = ring_lab.threshold == (LAB_KEEP_THRESHOLD | UF_RING2_THRESHOLDS);

	lockdep_assert_held(&guest_poller.lock);
	if (guest_rx->running || guest_poller.enabled || guest_poller.owner ||
	    !rx_hw.masked || (rx_hw.status & GUEST_MGMT) ||
	    guest_rx->owner != ctl || uf_gmac_omcc_rx_pristine(guest_rx))
		goto bad;
	if (reg == UF_RING2_SIZE && value == (LAB_KEEP_SIZE | LAB_COUNT)) {
		ring_lab.size = value;
	} else if (reg == UF_RING2_CPU && value == (LAB_KEEP_CPU | LAB_COUNT) && sized) {
		ring_lab.cpu = value;
	} else if (reg == UF_RING2_THRESHOLD && numbered &&
		   value == (LAB_KEEP_THRESHOLD | UF_RING2_THRESHOLDS)) {
		ring_lab.threshold = value;
	} else if (reg == UF_RING2_BASE && value == guest_rx->base && sized && numbered && paced) {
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

/* A full stop loses the ring words. The next start must write them all. */
static void guest_ring_reset(void)
{
	ring_lab.base = ~lower_32_bits(guest_rx->base);
	ring_lab.size = LAB_KEEP_SIZE;
	ring_lab.cpu = LAB_KEEP_CPU;
	ring_lab.threshold = LAB_KEEP_THRESHOLD;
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

static struct {
	unsigned int mode, reads, retained;
	bool checking;
} fence_lab;

static bool guest_no_dispatch(struct uf_omcc_poller *p)
{
	return false;
}

/* The mask is read before and after synchronize_irq(). A change of the
 * poller after the first read must be seen by the second check. */
static int guest_fence_sample(unsigned int *value)
{
	if (!fence_lab.checking)
		return 0;
	if (++fence_lab.reads == 1) {
		switch (fence_lab.mode) {
		case 2: guest_poller.armed = true; break;
		case 5: guest_poller.interrupt = guest_no_dispatch; break;
		case 6: guest_poller.enabled = true; break;
		}
		return 0;
	}
	switch (fence_lab.mode) {
	case 1: *value |= GUEST_ENABLE; break;
	case 3: return -ENXIO;
	case 4: return 1;
	case 7: guest_rx2.irq_data = NULL; break;
	}
	return 0;
}

static const struct uf_ring2 guest_ring = { .source = &guest_source, .port = &guest_port };
static unsigned int closed_readbacks;

/* First measure a cold publication and both complete samples. Fail each
 * access once, including errors after a successful device-side write. */
static int guest_ring_faults(void)
{
	unsigned int i, acks = rx_hw.acks, masks = rx_hw.masks;

	ASSERT_RTNL();
	if (guest_rx->running)
		return -EPROTO;
	for (i = 0; !i || i <= ring_lab.probes; i++) {
		int rc;

		if (!guest_rx_idle() || guest_poller.owner || rx_hw.status || !rx_hw.masked)
			return -EPROTO;
		guest_ring_reset();
		ring_lab.calls = 0;
		ring_lab.fail = i;
		rc = uf_omcc_arm_rx(ctl);
		ring_lab.fail = 0;
		if (rc != (i ? -ENXIO : 0) || guest_rx->owner != ctl ||
		    guest_poller.owner || guest_poller.enabled || guest_open() || guest_rx->running ||
		    rx_hw.acks != acks || rx_hw.masks != masks || ring_lab.bad ||
		    uf_gmac_omcc_rx_pristine(guest_rx))
			return -EPROTO;
		if (!i) {
			/* The v3 archive and the cold programming sequence require 22 accesses. */
			if (ring_lab.calls != 22)
				return -EPROTO;
			ring_lab.probes = ring_lab.calls;
		} else {
			if (ring_lab.calls != i || uf_omcc_arm_rx(ctl) != -EBUSY)
				return -EPROTO;
			rx_hw.masked = false;
			rc = uf_omcc_retire_rx(ctl);
			rx_hw.masked = true;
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
		    guest_poller.owner || guest_poller.enabled || guest_open() ||
		    rx_hw.acks != acks || rx_hw.masks != masks || !rx_hw.masked ||
		    !(ring_lab.size & UF_RING2_OFFSET_MASK) || uf_gmac_omcc_rx_pristine(guest_rx) ||
		    uf_omcc_arm_rx(ctl) != -EBUSY || uf_omcc_retire_rx(ctl) || !guest_rx_idle())
			return -EPROTO;
		ring_lab.size &= ~UF_RING2_OFFSET_MASK;
		ring_lab.rejected++;
	}
	return 0;
}

static int guest_ring_summary(char *buf, const struct kernel_param *param)
{
	if (ring_lab.bad || ring_lab.fail || !ring_lab.probes || ring_lab.rejected != 2 ||
	    ring_lab.retained != ring_lab.probes || ring_lab.writes <= ring_lab.bases ||
	    !ring_lab.bases || closed_readbacks <= ring_lab.bases)
		return -EPROTO;
	return sysfs_emit(buf, "rxring=v3 probes=%u retained=%u cursor=%u writes=%u bases=%u samples=%u\n",
			  ring_lab.probes, ring_lab.retained, ring_lab.rejected, ring_lab.writes,
			  ring_lab.bases, closed_readbacks);
}

static const struct kernel_param_ops guest_ring_ops = { .get = guest_ring_summary };
module_param_cb(rx_ring, &guest_ring_ops, NULL, 0400);
