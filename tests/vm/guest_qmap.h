/* SPDX-License-Identifier: GPL-2.0-only */
/* Isolated switch. The expected words here do not use the adapter's
 * address or packing helpers. Only two pairs of SIDs belong to us. */
#include "rtl9607c_qmap.h"

#define GUEST_US_A 0xa0004567U
#define GUEST_US_B 0xc4321080U
/* Data SIDs 53 and 57 rest on downstream queue 0. There is no queue 3. */
#define GUEST_DS (BIT(31) | 0x85U)
#define GUEST_VALID BIT(20)

/* SID 64 shares its word with the data SIDs 87 and 88. Its valid bit is
 * the admission of the management stream, as in the chip. */
static struct {
	bool enabled;
	unsigned int opens, closes, shared, inactive, dropped, bad, refused, collisions;
} sid_bus;
static int guest_sid_write(bool enable);

static struct {
	u32 a, b, ds, valid;
	unsigned int reads, writes, opens, closes, releases, bad;
	unsigned int fail_at, drift, refused, fault, injected, rx_stops;
	unsigned int invalid, claims, drops, aborted, busy, stale, observed;
	bool direct;
} qhw = { .a = GUEST_US_A, .b = GUEST_US_B, .ds = GUEST_DS, .valid = GUEST_VALID };
#include "guest_pon.h"

static bool guest_qmap_clean(void)
{
	return qhw.a == GUEST_US_A && qhw.b == GUEST_US_B &&
	       qhw.ds == GUEST_DS && qhw.valid == GUEST_VALID;
}

static int guest_qmap_read(unsigned int reg, unsigned int *value)
{
	if (reg == 0xf02148) {
		*value = 0xe1234507U; /* SID 64, queue 7, unrelated packed fields. */
		if (guest_pon_faulty(PON_SELECTOR, false))
			*value ^= BIT(5);
		return 0;
	}
	if (reg >= 0xf025e4 && reg <= 0xf02600 && !(reg & 3)) {
		*value = reg == 0xf025e4 ? BIT(7) | BIT(11) : BIT(2);
		if (reg == 0xf025e4 && guest_pon_faulty(PON_MEMBER, false))
			*value ^= BIT(7);
		return 0;
	}
	if (!hw.reserved && reg == 0xf02190)
		return guest_pon_valid_read(value);
	if (!hw.reserved && reg == 0xf02664) {
		*value = BIT(17) | BIT(0);
		return 0;
	}
	if (!hw.reserved)
		return -EPROTO;
	if (++qhw.reads == qhw.fail_at)
		return -ENXIO;
	switch (reg) {
	case 0xf0215c: *value = qhw.a; break;
	case 0xf02160: *value = qhw.b; break;
	case 0xf02190:
		if (guest_pon_valid_read(value))
			return -ENXIO;
		break;
	case 0xf02664: *value = BIT(17) | BIT(0); break;
	case 0xf0a0f0: *value = qhw.ds; break;
	default:
		if (reg < 0xf02624 || reg > 0xf02640 || reg % 4)
			return -EINVAL;
		*value = reg == 0xf02628 ? BIT(11) | BIT(29) : BIT(9);
		break;
	}
	/* Corrupt only one returned word during live supervision. */
	switch (qhw.drift) {
	case 1: if (reg == 0xf0215c) *value ^= BIT(21); break;
	case 2: if (reg == 0xf0a0f0) *value ^= BIT(10); break;
	case 3: if (reg == 0xf02190) *value ^= BIT(23); break;
	case 4: if (reg == 0xf02664) *value ^= BIT(17); break;
	case 5: if (reg == 0xf02628) *value ^= BIT(11); break;
	case 6: if (reg == 0xf02640) *value |= BIT(11); break;
	}
	return 0;
}

static int guest_qmap_write(unsigned int reg, unsigned int value)
{
	bool first = hw.queues.layout.tx_sid == 87;
	u32 bit = first ? BIT(23) : BIT(24);
	u32 a = GUEST_US_A | (75U << 21), b = GUEST_US_B | 93U;
	u32 ds = GUEST_DS | (first ? BIT(11) : BIT(18));

	if (reg == 0xf02190) {
		if ((value & ~BIT(0)) == qhw.valid)
			return guest_sid_write(value & BIT(0));
		if ((value & BIT(0)) != sid_bus.enabled) {
			sid_bus.bad++;
			goto bad;
		}
		if (sid_bus.enabled)
			sid_bus.shared++;
		else
			sid_bus.inactive++;
		value &= ~BIT(0);
	}
	if (!hw.reserved || (hw.published && !(qhw.direct && reg == 0xf02190 && value == GUEST_VALID)) ||
	    (!first && hw.queues.layout.tx_sid != 88))
		goto bad;
	if (reg == 0xf02190) {
		if (value == (GUEST_VALID | bit) && qhw.valid == GUEST_VALID &&
		    guest_data_open() && qhw.ds == ds && (first ? qhw.a == a : qhw.b == b)) {
			if (qhw.fault == 4) {
				qhw.fault = 0;
				qhw.injected++;
				sid_bus.dropped++;
				return 0; /* Accepted command, unchanged gate. */
			}
			qhw.opens++;
			if (qhw.direct)
				pon.pages[hw.queues.layout.tx_sid] = 3;
		} else if (value == GUEST_VALID && qhw.valid == (GUEST_VALID | bit)) {
			qhw.closes++;
		} else {
			goto bad;
		}
		qhw.valid = value;
		hw.queues.tx_enabled = !!(value & bit);
		/* With the integrated scheduler, only a TX register transition
		 * can make a service visible on the synthetic Ethernet peer. */
		if (qhw.direct) {
			if (hw.queues.tx_enabled) {
				hw.installs++;
				hw.rx_sid = hw.queues.layout.rx_sid;
				hw.tx_sid = hw.queues.layout.tx_sid;
			}
			WRITE_ONCE(hw.published, hw.queues.tx_enabled ? hw.reserved : 0);
		}
	} else if (guest_data_open() || hw.queues.tx_enabled || pon.draining ||
		   pon.pages[hw.queues.layout.tx_sid] ||
		   !hw.queues.rx_idle || !hw.queues.tx_idle) {
		goto bad;
	} else if (reg == 0xf0215c && first && qhw.ds == GUEST_DS &&
		   (value == GUEST_US_A || value == a)) {
		qhw.a = value;
	} else if (reg == 0xf02160 && !first && qhw.ds == GUEST_DS &&
		   (value == GUEST_US_B || value == b)) {
		qhw.b = value;
	} else if (reg == 0xf0a0f0 && (value == GUEST_DS || value == ds) &&
		   (first ? qhw.a == a : qhw.b == b)) {
		qhw.ds = value;
	} else {
		goto bad;
	}
	qhw.writes++;
	if (reg == 0xf02190 && (value & bit) && qhw.fault == 3) {
		qhw.fault = 0;
		qhw.injected++;
		return -ENXIO; /* TX admission changed before the bus error. */
	}
	return 0;
bad:
	qhw.bad++;
	return -EPROTO;
}

static int guest_qmap_observe(void *ctx, struct uf_queue_sample *out)
{
	ASSERT_RTNL();
	if (!hw.reserved || hw.reserved != hw.queues.generation)
		return -ENOLINK;
	*out = hw.queues;
	return 0;
}

static int guest_qmap_receive(void *ctx, bool open)
{
	struct uf_controller *c = ctx;

	ASSERT_RTNL();
	if (!hw.reserved || hw.queues.tx_enabled || hw.published)
		return -EPROTO;
	hw.queues.rx_enabled = open;
	if (!open) {
		qhw.rx_stops++;
		hw.queues.rx_idle = hw.queues.tx_idle = 1;
	} else if (qhw.fault == 1 || qhw.fault == 2) {
		unsigned int fault = qhw.fault;

		qhw.fault = 0;
		qhw.injected++;
		if (fault == 1)
			return -ENXIO;
		c->expire(c, hw.reserved);
	}
	return 0;
}

static struct uf_qmap guest_qmap;
static const struct uf_qmap_pair guest_pairs[] = {
	{ 11, 2, 0, 0 }, { 11, 2, 0, 0 }, { 29, 1, 0, 0 },
};

/* Exercise the other packed selector and valid bit independently.
 * Model a live sample under RTNL without publishing a new grant. */
static int guest_qmap_alternate(void)
{
	struct uf_qmap q = guest_qmap;
	struct uf_queue_sample saved = hw.queues;
	u32 b = qhw.b, ds = qhw.ds, valid = qhw.valid;
	int rc = -EPROTO;

	q.pair = guest_pairs[2];
	q.held.epoch = saved.epoch;
	q.held.revision = saved.revision;
	q.held.generation = saved.generation;
	q.held.tx_sid = hw.queues.layout.tx_sid = 88;
	q.held.rx_sid = hw.queues.layout.rx_sid = 57;
	q.held.queues = hw.queues.layout;
	hw.queues.rx_enabled = hw.queues.tx_enabled = 1;
	qhw.b = GUEST_US_B | 93;
	qhw.ds = GUEST_DS | BIT(18);
	qhw.valid = GUEST_VALID | BIT(24);
	if (uf_qmap_sample(&q, UF_QMAP_LIVE, NULL))
		goto out;
	qhw.b ^= BIT(0);
	if (uf_qmap_sample(&q, UF_QMAP_LIVE, NULL) != -ESTALE)
		goto out;
	qhw.b ^= BIT(0);
	qhw.ds ^= BIT(18);
	if (uf_qmap_sample(&q, UF_QMAP_LIVE, NULL) != -ESTALE)
		goto out;
	qhw.ds ^= BIT(18);
	qhw.valid ^= BIT(24);
	if (uf_qmap_sample(&q, UF_QMAP_LIVE, NULL) == -ESTALE)
		rc = 0;
out:
	qhw.b = b;
	qhw.ds = ds;
	qhw.valid = valid;
	hw.queues = saved;
	return rc;
}

static int guest_qmap_faults(struct uf_controller *c)
{
	unsigned int i, before = qhw.writes;

	if (!hw.published || hw.tx_sid != 87 || hw.rx_sid != 53 || guest_qmap_alternate())
		return -EPROTO;
	for (i = 1; i <= 12; i++) {
		int rc;

		qhw.fail_at = qhw.reads + i;
		rc = uf_onu_check_service(c->net.pon);
		qhw.fail_at = 0;
		if (rc != -ENXIO || qhw.writes != before)
			return -EPROTO;
		qhw.refused++;
	}
	for (i = 1; i <= 6; i++) {
		int rc;

		qhw.drift = i;
		rc = uf_onu_check_service(c->net.pon);
		qhw.drift = 0;
		if (rc != -ESTALE || qhw.writes != before)
			return -EPROTO;
		qhw.refused++;
	}
	return uf_onu_check_service(c->net.pon);
}

/* Five explicit publications, one withdrawn reservation, four grants
 * through the first recovery, then the GEM, queue and cutover matrices.
 * The last three publications follow supply, isolation and timer loss. */
static bool guest_qmap_complete(void)
{
	return hw.installs == 5 + 4 + 32 + 46 + 5 + 5 + 3 &&
	       hw.removals == 5 + 1 + 4 + 63 + 124 + 39 + 4 + 6 + 5 + 3;
}

static int guest_qmap_progress(char *buf, const struct kernel_param *kp)
{
	int n;

	rtnl_lock();
	n = sysfs_emit(buf, "scheduler=v1 generation=%u installed=%u restored=%u\n",
		       hw.published, hw.installs, qhw.releases);
	rtnl_unlock();
	return n;
}

static const struct kernel_param_ops guest_qmap_progress_ops = { .get = guest_qmap_progress };
module_param_cb(queue_progress, &guest_qmap_progress_ops, NULL, 0400);

static int guest_qmap_summary(char *buf, const struct kernel_param *kp)
{
	if (qhw.bad || qhw.drift || qhw.fail_at || qhw.refused != 18 || qhw.fault ||
	    !guest_qmap_complete() ||
	    qhw.injected != 4 || qhw.rx_stops != qhw.releases ||
	    qhw.opens != qhw.closes || qhw.opens != hw.installs + 1 ||
	    qhw.releases != hw.removals || qhw.writes != 4 * qhw.releases + 2 * qhw.opens ||
	    !guest_qmap_clean() || guest_qmap.held.generation || guest_qmap.blocked)
		return -EPROTO;
	return sysfs_emit(buf, "qmap=v1 refused=18 aborted=4 writes=%u opened=%u closed=%u restored=%u\n",
			  qhw.writes, qhw.opens, qhw.closes, qhw.releases);
}

static const struct kernel_param_ops guest_qmap_ops = { .get = guest_qmap_summary };
module_param_cb(queue_map, &guest_qmap_ops, NULL, 0400);
