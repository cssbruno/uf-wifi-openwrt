/* SPDX-License-Identifier: GPL-2.0-only */
/* Test-only register bus for two independent CAMs. Invalid accesses and
 * writes to live entries are errors. No platform device or MMIO mapping.
 */
#include <linux/regmap.h>
#include "rtl9607c_gem.h"

static struct {
	unsigned int pass, bad_pass, stamp, direct_at;
	unsigned int pairs, queues, words, timestamps;
	bool drift;
} gem_lab;

struct guest_cam {
	unsigned int status, input, output, armed;
	unsigned int values[128];
	bool present[128];
};

static struct {
	struct guest_cam alloc, port;
	struct uf_queue_sample staged, queues;
	unsigned int queue_fault, queue_at, queue_reads, lease_fault;
	unsigned int gated_fault, gated_reads, publish_calls;
	struct uf_encryption_sample protection;
	unsigned int read_fault, fault_at, observations;
	unsigned int rx[128], tx[128];
	unsigned int calls, fail, reserved, published, installs, removals;
	unsigned int rx_sid, tx_sid, drift, samples;
	bool stall, stale, corrupt, managing;
	bool planned; /* the plan owns the entry of the data T-CONT */
} hw;
static struct regmap *table_map;
static u32 isolation[11] = { 0x20e, 0x20d, 0x20b, 0x207, [9] = 0x8000000f };
static unsigned int iso_calls, iso_fail;
/* Inject only between the two checks of the closed reservation.
 * Quiesce and unwind must observe the actual, untouched contents. */
static unsigned int gated_fault(void)
{
	return hw.reserved && !hw.published && hw.queue_reads == 2 ? hw.gated_fault : 0;
}
#include "guest_vlan.h"
#include "guest_qmap.h"

static bool guest_line_on(void);

static int bus_access(unsigned int reg, unsigned int *value, bool write)
{
	struct guest_cam *c;
	unsigned int *word, base, cmd, slot, op;

	/* A start empties both tables, and an assignment fills one entry. */
	if ((!hw.reserved && !hw.managing && !guest_line_on()) || hw.published || (reg & 3) || ++hw.calls == hw.fail)
		return -EIO;
	if (reg >= 0x701400 && reg < 0x701600)
		word = &hw.rx[(reg - 0x701400) / 4];
	else if (reg >= 0x706400 && reg < 0x706600)
		word = &hw.tx[(reg - 0x706400) / 4];
	else {
		base = reg & ~15U;
		if (base != 0x7010c0 && base != 0x701100)
			return -ERANGE;
		c = base == 0x7010c0 ? &hw.alloc : &hw.port;
		if (reg == base + 4)
			word = &c->input;
		else if (reg == base + 12 && !write)
			word = &c->output;
		else if (reg != base)
			return -EIO;
		else if (!write) {
			*value = hw.stale ? ~0U : c->status;
			return 0;
		} else {
			cmd = *value & ~0x8000U;
			slot = cmd & 127;
			op = cmd >> 8;
			if (!op || op > 3 || (cmd & 128) || (c == &hw.alloc && slot >= 32))
				return -EINVAL;
			if (*value == cmd) {
				c->armed = cmd;
				c->status = cmd;
				return 0;
			}
			if (cmd != c->armed)
				return -EPROTO;
			c->armed = 0;
			c->status = cmd | (hw.stall ? 0 : 0x4000);
			if (op == 1) {
				if (c->present[slot])
					return -EEXIST;
				c->values[slot] = c->input & 4095;
				c->present[slot] = true;
			} else if (op == 2 && c->present[slot]) {
				c->status |= 0x2000;
				c->output = c->values[slot] ^ hw.corrupt;
			} else if (op == 3) {
				if (!c->present[slot])
					return -ENOENT;
				c->present[slot] = false;
			}
			return 0;
		}
	}
	if (write)
		*word = *value;
	else
		*value = *word;
	return 0;
}

static int bus_read(void *ctx, unsigned int reg, unsigned int *value)
{
	unsigned int fault = gated_fault();
	int err;

	if (reg == 0xf020f4 || reg == 0xf02930 || reg == 0xf02938)
		return guest_pon_read(reg, value);
	if ((reg >= 0xf02108 && reg < 0xf02198) || (reg >= 0xf025e4 && reg <= 0xf02664) ||
	    (reg >= 0xf0a0e4 && reg < 0xf0a104))
		return guest_qmap_read(reg, value);
	switch (reg) {
	case 0x13008: *value = vsw.port_fault == 1 ? 0 : 1; return 0;
	case 0x13004: *value = vsw.port_fault == 2 ? 15 : 47; return 0;
	case 0x13014: *value = vsw.port_fault == 3 ? 0x1444 : 0x444; return 0;
	case 0x2a014: *value = vsw.port_fault == 4 ? 0 : 1; return 0;
	case 0x2a024: *value = vsw.port_fault == 5 ? ~0U : 1; return 0;
	}
	if (reg >= 0x27000 && reg <= 0x27028) {
		*value = isolation[(reg - 0x27000) / 4];
		return ++iso_calls == iso_fail ? -EIO : 0;
	}
	if (reg == 0xf021a0)
		return fake_read(ctx, reg, value);
	if (hw.published && (reg == 0x701400 + 4 * hw.rx_sid ||
			     reg == 0x706400 + 4 * hw.tx_sid)) {
		bool rx = reg < 0x706400;

		hw.samples++;
		*value = rx ? hw.rx[hw.rx_sid] : hw.tx[hw.tx_sid];
		if (hw.samples == gem_lab.direct_at) {
			if (!gem_lab.drift)
				return -ENXIO;
			*value ^= 1;
		}
		if (hw.drift == (rx ? 1 : 2))
			*value ^= 1;
		if (hw.drift == 3)
			*value = ~0U;
		return hw.drift == 4 ? -EIO : 0;
	}
	if (!hw.managing && (reg == 0x701400 + 4 * 64 || reg == 0x706400 + 4 * 64)) {
		*value = reg < 0x706400 ? hw.rx[64] : hw.tx[64];
		return 0;
	}
	if (guest_key_owns(reg))
		return guest_key_read(reg, value);
	if (reg < 0x7010c0 || (reg >= 0x701600 && reg < 0x706400))
		return fake_read(ctx, reg, value);
	err = bus_access(reg, value, false);
	if (!err && ((fault == 1 && reg == 0x7010cc) ||
		     (fault == 2 && reg == 0x70110c) ||
		     (fault == 3 && reg == 0x701400 + 4 * hw.queues.layout.rx_sid) ||
		     (fault == 4 && reg == 0x706400 + 4 * hw.queues.layout.tx_sid)))
		*value ^= 1;
	return err;
}

static int bus_write(void *ctx, unsigned int reg, unsigned int value)
{
	if (reg == 0xf020f4 || reg == 0xf02930 || reg == 0xf02938)
		return guest_pon_write(reg, value);
	if ((reg >= 0xf02108 && reg < 0xf02198) || (reg >= 0xf025e4 && reg <= 0xf02664) ||
	    (reg >= 0xf0a0e4 && reg < 0xf0a104))
		return guest_qmap_write(reg, value);
	if (reg >= 0x27000 && reg <= 0x27028) {
		unsigned int port = (reg - 0x27000) / 4;

		if ((port != 5 && port != 9) ||
		    (isolation[port] ^ value) != BIT(port == 5 ? 9 : 5))
			return -EINVAL;
		isolation[port] = value; /* The write may precede a lost ACK. */
		return ++iso_calls == iso_fail ? -EIO : 0;
	}
	if (reg == 0x1d00c || reg == 0x1d010 || reg == 0x700040 || reg == 0x701004 || reg == 0x705004 ||
	    reg == UF_UPSTREAM_ID || reg == UF_STATE || reg == 0x38 ||
	    reg == 0x705044 || reg == 0x705054 || (reg >= 0x705080 && reg < 0x7050b0))
		return irq_write(reg, value);
	if (reg == UF_RX_HEAD)
		return fake_strobe(value);
	if (guest_key_owns(reg))
		return guest_key_write(reg, value);
	if (reg == 0x7050c0 || (reg >= 0x7050e0 && reg < 0x705100))
		return ack_write(reg, value);
	return bus_access(reg, &value, true);
}

static const struct regmap_config bus_config = {
	.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 0xf0a100,
	/* The driver reads the rest state under the GMAC's transmit lock. */
	.reg_read = bus_read, .reg_write = bus_write, .cache_type = REGCACHE_NONE, .fast_io = true,
};

static unsigned int busy_reservations;

static int test_switch(void)
{
	struct uf_switch_path path = {};
	u32 saved[11];
	unsigned int count, i;

	memcpy(saved, isolation, sizeof(saved));
	for (i = 0; i < ARRAY_SIZE(isolation); i++) {
		isolation[i] |= BIT(5);
		if (uf_switch_open(table_map, &path) != -EACCES || path.owned)
			return -EPROTO;
		isolation[i] = saved[i];
	}
	iso_calls = 0;
	if (uf_switch_open(table_map, &path) || !path.owned ||
	    isolation[5] != BIT(9) || isolation[9] != 0x8000002f ||
	    uf_switch_open(table_map, &path) != -EBUSY ||
	    uf_switch_close(table_map, &path) || path.owned ||
	    memcmp(saved, isolation, sizeof(saved)))
		return -EPROTO;
	count = iso_calls;
	for (i = 1; i <= count; i++) {
		int err;

		iso_calls = 0;
		iso_fail = i;
		err = uf_switch_open(table_map, &path);
		if (!err)
			err = uf_switch_close(table_map, &path);
		iso_fail = 0;
		if (err != -EIO || (path.owned && uf_switch_open(table_map, &path) != -EBUSY) ||
		    uf_switch_close(table_map, &path) || path.owned ||
		    memcmp(saved, isolation, sizeof(saved)))
			return -EPROTO;
	}
	return 0;
}

/* Only these combinations have been provisioned in the virtual OLT.
 * They are deliberately absent from the board's driver. */
#define GUEST_ROUTE(rx, tx) { .tcont = 0x8001, .ctp = 0x145, .upstream = 0x8002, \
	.downstream = 0x23, .rx_sid = rx, .tx_sid = tx, .tcont_slot = 17, .traffic = 2 }
static const struct uf_queue_route guest_routes[] = {
	{ .layout = GUEST_ROUTE(53, 87), .vlans = { .count = 1, .vid = { 600 } } },
	{ .layout = GUEST_ROUTE(53, 87),
	  .vlans = { .native = 1, .count = 4, .vid = { 202, 303, 600, 4083 } } },
	{ .layout = GUEST_ROUTE(57, 88),
	  .vlans = { .native = 1, .count = 4, .vid = { 202, 303, 600, 4083 } } },
};
#undef GUEST_ROUTE

/* The first service shown by verify.sh. Keep its request separate from
 * actual queue device samples. Do not retain any netdev or map pointer. */
static struct {
	u64 epoch, ns[6];
	u32 revision, generation, onu_id, alloc, gem;
	struct uf_queue_layout requested;
	struct uf_queue_sample seen[6];
	bool stopped, released;
} queue_trace;

static int show_queue_trace(char *buf, const struct kernel_param *kp)
{
	const struct uf_queue_layout *q = &queue_trace.requested;
	int n;
	unsigned int i;

	rtnl_lock();
	if (!queue_trace.released) {
		rtnl_unlock();
		return -ENODATA;
	}
	n = sysfs_emit(buf, "Guest queue offer %llu %u %u %u %u %u %u %u %u %u %u\n",
		       queue_trace.epoch, queue_trace.revision, queue_trace.generation,
		       queue_trace.onu_id, queue_trace.alloc, queue_trace.gem, q->ctp,
		       q->us_descriptor, q->ds_descriptor, q->rx_sid, q->tx_sid);
	for (i = 0; i < ARRAY_SIZE(queue_trace.seen); i++) {
		const struct uf_queue_sample *v = &queue_trace.seen[i];

		q = &v->layout;
		n += sysfs_emit_at(buf, n,
			"Guest queue %u %llu %llu %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
			i, queue_trace.ns[i], v->epoch, v->revision, v->generation,
			v->rx_enabled, v->tx_enabled, v->rx_idle, v->tx_idle,
			q->tcont, q->ctp, q->upstream, q->downstream,
			q->us_descriptor, q->ds_descriptor, q->rx_sid, q->tx_sid,
			q->tcont_slot, q->traffic);
	}
	rtnl_unlock();
	return n;
}

static const struct kernel_param_ops queue_trace_ops = { .get = show_queue_trace };
module_param_cb(queue_trace, &queue_trace_ops, NULL, 0400);

static int guest_pin_data(void *ctx, const struct uf_pon_service *s)
{
	ASSERT_RTNL();
	if (hw.reserved || hw.published || s->gem != 0x6bc || s->alloc != 0x5ab)
		return -EBUSY;
	if (busy_reservations) {
		busy_reservations--;
		return -EAGAIN;
	}
	hw.reserved = s->generation;
	if (s->epoch == 2 && s->generation == 9) {
		queue_trace.epoch = s->epoch;
		queue_trace.revision = s->revision;
		queue_trace.generation = s->generation;
		queue_trace.onu_id = s->onu_id;
		queue_trace.alloc = s->alloc;
		queue_trace.gem = s->gem;
		queue_trace.requested = s->queues;
	}
	/* Model the queue device independently of the supplied layout. Its
	 * OMCI mapping was staged earlier, before the generation was known. */
	hw.queues = hw.staged;
	hw.queues.generation = hw.reserved;
	hw.queues.rx_idle = hw.queues.tx_idle = 1;
	hw.queues.layout.rx_sid = s->tx_sid == 88 ? 57 : 53;
	hw.queues.layout.tx_sid = s->tx_sid;
	hw.queue_reads = 0;
	hw.observations = 0;
	hw.protection.generation = hw.reserved;
	hw.protection.rx_sid = hw.queues.layout.rx_sid;
	hw.protection.tx_sid = hw.queues.layout.tx_sid;
	return 0;
}

static int reserve_entries(void *ctx, const struct uf_pon_service *s, struct uf_table_lease *l)
{
	int rc = guest_pin_data(ctx, s);

	if (rc)
		return rc;
	rc = uf_qmap_reserve(&guest_qmap, ctx, s, l);
	if (rc) {
		if (!guest_qmap.blocked)
			hw.reserved = hw.queues.generation = hw.protection.generation = 0;
		return rc;
	}
	hw.planned = l->planned;
	switch (hw.lease_fault) {
	case 1: l->map = NULL; break;
	case 2: l->tcont_slot = 0; break;
	case 3: l->traffic = 3; break;
	}
	return 0;
}

static int read_guest_queues(void *ctx, struct uf_queue_sample *v)
{
	struct uf_controller *c = ctx;
	struct uf_queue_sample observed;
	int rc;

	ASSERT_RTNL();
	rc = uf_qmap_read(&guest_qmap, c, &observed);
	if (rc)
		return rc;
	hw.queue_reads++;
	if (gated_fault() >= 5 && gated_fault() <= 14)
		hw.fail = hw.calls + gated_fault() - 4;
	if (gated_fault() >= 15 && gated_fault() <= 19)
		vsw.port_fault = gated_fault() - 14;
	if (hw.queue_reads != hw.queue_at) {
		*v = observed;
		if (v->generation == 9 && v->epoch == 2 && !queue_trace.released) {
			unsigned int i = queue_trace.stopped ? 5 : min(hw.queue_reads - 1, 4U);

			queue_trace.ns[i] = ktime_get_ns();
			queue_trace.seen[i] = *v;
		}
		return 0;
	}
	if (hw.queue_fault == 16 || hw.queue_fault == 20 || hw.queue_fault == 21) {
		/* Return success but leave exactly one field untouched. */
		u32 *omitted = hw.queue_fault == 16 ? &v->tx_enabled :
			       hw.queue_fault == 20 ? &v->rx_idle : &v->tx_idle;
		u32 saved = *omitted;

		*v = observed;
		*omitted = saved;
		return 0;
	}
	*v = observed;
	switch (hw.queue_fault) {
	case 1: v->epoch--; break;
	case 2: v->revision--; break;
	case 3: v->generation--; break;
	case 4: v->rx_enabled ^= 1; break;
	case 5: v->tx_enabled ^= 1; break;
	case 6: v->layout.tcont ^= 1; break;
	case 7: v->layout.ctp ^= 1; break;
	case 8: v->layout.upstream ^= 1; break;
	case 9: v->layout.downstream ^= 1; break;
	case 10: v->layout.us_descriptor ^= 1; break;
	case 11: v->layout.ds_descriptor ^= 1; break;
	case 12: v->layout.rx_sid ^= 1; break;
	case 13: v->layout.tx_sid ^= 1; break;
	case 14: v->layout.tcont_slot ^= 1; break;
	case 15: v->layout.traffic ^= 1; break;
	case 17: return -EIO;
	case 18: return 1;
	case 19: c->expire(c, hw.reserved); break;
	case 22: v->rx_idle = 2; break;
	case 23: v->tx_idle = 2; break;
	case 24: v->rx_idle = 0; break;
	case 25: v->tx_idle = 0; break;
	default: return -EINVAL;
	}
	return 0;
}

/* This virtual GEM status is created on the OMCI mapping event. It never
 * reads the encryption claim in the scheduler's offer, or an OLT JSON. */
static int guest_gem_sense(void *ctx, struct uf_encryption_sample *v, u64 *stamp)
{
	struct uf_controller *c = ctx;

	if (!hw.reserved || hw.protection.rx_sid > UF_MAX_SID ||
	    !hw.port.present[hw.protection.rx_sid] || !hw.alloc.present[17] ||
	    (hw.published && hw.published != hw.reserved))
		return -ENOLINK;
	*stamp = ktime_get_boottime_ns();
	if (++gem_lab.pass == gem_lab.bad_pass)
		*stamp = gem_lab.stamp == 1 ? 0 : gem_lab.stamp == 2 ? 1 : U64_MAX;
	if (gem_lab.pass == 2 && hw.observations == hw.fault_at && hw.read_fault == 14) {
		/* A short success that failed to copy the state. */
		memcpy(v, &hw.protection, offsetof(struct uf_encryption_sample, state));
		v->gem = hw.port.values[v->rx_sid];
		v->alloc = hw.alloc.values[17];
		return 0;
	}
	*v = hw.protection;
	v->gem = hw.port.values[v->rx_sid];
	v->alloc = hw.alloc.values[17];
	if (gem_lab.pass != 2 || hw.observations != hw.fault_at)
		return 0;
	switch (hw.read_fault) {
	case 1: v->epoch--; break;
	case 2: v->revision--; break;
	case 3: v->generation--; break;
	case 4: v->onu_id ^= 1; break;
	case 5: v->alloc ^= 1; break;
	case 6: v->gem ^= 1; break;
	case 7: v->rx_sid ^= 1; break;
	case 8: v->tx_sid ^= 1; break;
	case 9: v->state = UF_ENCRYPTION_UNKNOWN; break;
	case 10: v->state = UF_ENCRYPTION_ACTIVE; break;
	case 11: v->state = UF_ENCRYPTION_ACTIVE + 1; break;
	case 12: return -EIO;
	case 13: c->expire(c, hw.reserved); break;
	case 15: return 1;
	default: return -EINVAL;
	}
	return 0;
}

static int read_guest_encryption(void *ctx, struct uf_encryption_sample *v)
{
	const struct uf_gem_source source = {
		.scheduler = &guest_qmap, .ctx = ctx, .observe = guest_gem_sense,
		.interval_ns = 5ULL * NSEC_PER_SEC, /* Guest allowance only. */
	};

	hw.observations++;
	gem_lab.pass = 0;
	return uf_gem_read(&source, ctx, v);
}

/* While the service is running, exercise each half of one observation
 * without changing the lease, reprogramming CAM, or publishing a result
 * from a single pass. The normal provider failure tests retire the lease. */
static int guest_gem_checks(struct uf_controller *c)
{
	struct uf_encryption_sample v, saved;
	unsigned int i, pass, calls = hw.calls, writes = qhw.writes, gen = hw.published;
	int err;

	if (!gen || hw.reserved != gen || !c->net.live(c, gen))
		return -EPROTO;
	memset(&v, 0xa5, sizeof(v));
	memcpy(&saved, &v, sizeof(saved));
	for (i = 1; i <= 24; i++) {
		qhw.fail_at = qhw.reads + i;
		err = read_guest_encryption(c, &v);
		qhw.fail_at = 0;
		if (err != -ENXIO || gem_lab.pass != (i <= 12 ? 0 : 2) ||
		    memcmp(&saved, &v, sizeof(v)))
			return -EPROTO;
		gem_lab.queues++;
	}
	for (pass = 0; pass < 2; pass++) {
		for (i = 1; i <= 4; i++) {
			gem_lab.direct_at = hw.samples + i;
			gem_lab.drift = pass;
			err = read_guest_encryption(c, &v);
			gem_lab.direct_at = gem_lab.drift = 0;
			if (err != (pass ? -ESTALE : -ENXIO) || gem_lab.pass != 1 ||
			    memcmp(&saved, &v, sizeof(v)))
				return -EPROTO;
			gem_lab.words++;
		}
	}
	for (pass = 1; pass <= 2; pass++) {
		for (i = 1; i <= 3; i++) {
			gem_lab.bad_pass = pass;
			gem_lab.stamp = i;
			err = read_guest_encryption(c, &v);
			gem_lab.bad_pass = gem_lab.stamp = 0;
			if (err != -EIO || gem_lab.pass != pass || memcmp(&saved, &v, sizeof(v)))
				return -EPROTO;
			gem_lab.timestamps++;
		}
	}
	if (read_guest_encryption(c, &v) || gem_lab.pass != 2 || v.generation != gen ||
	    v.state != UF_ENCRYPTION_CLEAR || hw.calls != calls || qhw.writes != writes ||
	    hw.published != gen || !c->net.live(c, gen))
		return -EPROTO;
	return 0;
}

static int guest_gem_summary(char *buf, const struct kernel_param *param)
{
	return sysfs_emit(buf, "gemstatus=v1 pairs=%u queues=%u words=%u timestamps=%u\n",
			  gem_lab.pairs, gem_lab.queues, gem_lab.words, gem_lab.timestamps);
}

static const struct kernel_param_ops guest_gem_ops = { .get = guest_gem_summary };
module_param_cb(gem_status, &guest_gem_ops, NULL, 0400);

static int start_entries(void *ctx, const struct uf_pon_service *s)
{
	struct uf_controller *c = ctx;
	int rc;

	hw.publish_calls++;
	if (uf_vlan_verify(&c->net.bank, s) || hw.reserved != s->generation || hw.published ||
	    !hw.alloc.present[17] || hw.alloc.values[17] != 0x5ab ||
	    !hw.port.present[s->rx_sid] || hw.port.values[s->rx_sid] != 0x6bc ||
	    hw.rx[s->rx_sid] != (oam_remap ? 0x12 : 2) || hw.tx[s->tx_sid] != 0x6bc)
		return -EINVAL;
	rc = uf_qmap_publish(&guest_qmap, c, s);
	if (rc)
		return rc;
	hw.installs++;
	hw.rx_sid = s->rx_sid;
	hw.tx_sid = s->tx_sid;
	WRITE_ONCE(hw.published, s->generation);
	return 0;
}

static int stop_entries(void *ctx, const struct uf_pon_service *s)
{
	guest_dark_order();
	if (s->epoch == 2 && s->generation == 9)
		queue_trace.stopped = true;
	if (hw.gated_fault) {
		hw.fail = 0;
		vsw.port_fault = 0;
		hw.gated_fault = 0;
	}
	WRITE_ONCE(hw.published, 0);
	return uf_qmap_stop(&guest_qmap, ctx, s);
}

static int guest_unpin_data(const struct uf_pon_service *s)
{
	if (!guest_qmap_clean() || hw.published || hw.reserved != s->generation ||
	    vsw.rows[600] != vsw.lan[600] || vsw.rows[303] != vsw.lan[303] ||
	    vsw.rows[0] != vsw.lan[0] || vsw.rows[4083] != vsw.lan[4083] ||
	    hw.alloc.present[17] != hw.planned || hw.port.present[s->rx_sid])
		return -EPROTO;
	hw.planned = false;
	hw.reserved = 0;
	hw.queues.generation = 0;
	hw.protection.generation = 0;
	return 0;
}

static void release_entries(void *ctx, const struct uf_pon_service *s, bool quarantine)
{
	if (WARN_ON(uf_qmap_release(&guest_qmap, ctx, s, quarantine) || guest_unpin_data(s)))
		return;
	qhw.releases++;
	if (s->epoch == 2 && s->generation == 9)
		queue_trace.released = !quarantine;
	hw.removals++;
}

static int guest_allowed(void *ctx)
{
	unsigned int *left = ctx;

	return (*left)-- ? 0 : -EPERM;
}

/* The entry of an assignment outlives every service that uses it, and a
 * start finds whatever the last owner of the chip left behind. */
static int planned_entries(struct uf_table_lease *l, struct uf_pon_service *s)
{
	unsigned int i, count, left;
	int err;

	memset(&hw, 0, sizeof(hw));
	hw.reserved = 1;
	l->tcont_slot = 31;
	l->traffic = 2;
	l->planned = true;
	s->alloc = 0x5ab;
	/* Without the entry there is no service. */
	if (uf_tables_install(l, s) != -ENOENT || hw.port.present[s->rx_sid])
		return -EPROTO;
	hw.alloc.present[31] = true;
	hw.alloc.values[31] = 0x123;
	if (uf_tables_install(l, s) != -ESTALE || uf_tables_alloc(l->map, 31, s->alloc) ||
	    hw.alloc.values[31] != s->alloc || uf_tables_install(l, s) ||
	    uf_tables_remove(l, s) || !hw.alloc.present[31] || hw.port.present[s->rx_sid])
		return -EPROTO;
	/* The same Alloc-ID again changes nothing. */
	count = hw.calls;
	if (uf_tables_alloc(l->map, 31, s->alloc) || hw.calls - count > 4 ||
	    uf_tables_unalloc(l->map, 31) || hw.alloc.present[31] || uf_tables_unalloc(l->map, 31) ||
	    uf_tables_alloc(l->map, 32, 1) != -EINVAL || uf_tables_alloc(l->map, 31, 0xfff) != -EINVAL ||
	    uf_tables_unalloc(l->map, 32) != -EINVAL)
		return -EPROTO;
	hw.calls = 0;
	if (uf_tables_alloc(l->map, 31, 0x700) || uf_tables_alloc(l->map, 31, 0x701))
		return -EPROTO;
	count = hw.calls;
	for (i = 1; i <= count; i++) {
		memset(&hw, 0, sizeof(hw));
		hw.reserved = 1;
		hw.fail = i;
		err = uf_tables_alloc(l->map, 31, 0x700) ?: uf_tables_alloc(l->map, 31, 0x701);
		if (err != -EIO || hw.calls != i)
			return -EPROTO;
	}
	memset(&hw, 0, sizeof(hw));
	hw.reserved = 1;
	memset(hw.port.present, 1, sizeof(hw.port.present));
	memset(hw.alloc.present, 1, 32);
	left = 3;
	if (uf_tables_clear(l->map, guest_allowed, &left) != -EPERM || !hw.port.present[127])
		return -EPROTO;
	left = 9;
	if (uf_tables_clear(l->map, guest_allowed, &left) || left ||
	    memchr_inv(hw.port.present, 0, sizeof(hw.port.present)) ||
	    memchr_inv(hw.alloc.present, 0, sizeof(hw.alloc.present)))
		return -EPROTO;
	memset(&hw, 0, sizeof(hw));
	return 0;
}

static int test_planned(struct uf_table_lease *l, struct uf_pon_service *s)
{
	int err;

	rtnl_lock();
	err = planned_entries(l, s);
	rtnl_unlock();
	return err;
}

static int test_tables(struct device *dev)
{
	struct uf_pon_service s = { .onu_id = 42, .epoch = 1, .revision = 4, .generation = 1,
		.rx_sid = 127, .tx_sid = 103, .alloc = 4095, .gem = 0x789 };
	struct uf_table_lease l = { .tcont_slot = 31, .traffic = 0x13 };
	unsigned int i, count, before_remove;
	int err;

	table_map = devm_regmap_init(dev, NULL, &hw, &bus_config);
	if (IS_ERR(table_map))
		return PTR_ERR(table_map);
	l.map = table_map;
	hw.reserved = 1;
	hw.rx[127] = 0x80000000;
	hw.tx[103] = 0x40000000;
	if (uf_tables_install(&l, &s) || hw.rx[127] != 0x80000013 ||
	    hw.tx[103] != 0x40000789)
		return -EIO;
	count = hw.calls;
	hw.rx_sid = s.rx_sid;
	hw.tx_sid = s.tx_sid;
	hw.published = s.generation;
	if (uf_tables_data(&l, &s) || hw.samples != 2)
		return -EIO;
	for (hw.drift = 1; hw.drift <= 4; hw.drift++)
		if (uf_tables_data(&l, &s) != (hw.drift == 4 ? -EIO : -ESTALE))
			return -EPROTO;
	hw.drift = hw.published = 0;
	if (hw.calls != count)
		return -EIO;
	/* A persistent change survives quiesce. Never remove another
	 * owner's CAM entries or overwrite its new direct mapping. */
	hw.tx[103] ^= 1;
	if (uf_tables_remove(&l, &s) != -ESTALE || !hw.port.present[127] ||
	    !hw.alloc.present[31] || hw.tx[103] != 0x40000788)
		return -EPROTO;
	hw.tx[103] ^= 1;
	before_remove = hw.calls;
	if (uf_tables_remove(&l, &s))
		return -EIO;
	count += hw.calls - before_remove;
	for (i = 1; i <= count; i++) {
		memset(&hw, 0, sizeof(hw));
		hw.reserved = 1;
		hw.fail = i;
		err = uf_tables_install(&l, &s);
		if (!err)
			err = uf_tables_remove(&l, &s);
		if (err != -EIO || hw.calls != i)
			return -EPROTO;
	}
	memset(&hw, 0, sizeof(hw));
	hw.reserved = 1;
	hw.stale = true;
	if (uf_tables_install(&l, &s) != -EIO)
		return -EIO;
	hw.stale = false;
	hw.stall = true;
	if (uf_tables_install(&l, &s) != -ETIMEDOUT)
		return -EIO;
	hw.stall = false;
	hw.alloc.present[31] = true;
	hw.alloc.values[31] = 42;
	if (uf_tables_install(&l, &s) != -EBUSY)
		return -EIO;
	s.alloc = 42;
	if (uf_tables_install(&l, &s) || uf_tables_remove(&l, &s) ||
	    !hw.alloc.present[31] || hw.alloc.values[31] != 42)
		return -EIO;
	hw.corrupt = true;
	if (uf_tables_install(&l, &s) != -ESTALE)
		return -EIO;
	hw.corrupt = false;
	l.tcont_slot = 32;
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	l.tcont_slot = 31;
	l.traffic = 0x17; /* Mixed OMCI and Ethernet decoders. */
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	l.traffic = 4;
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	s.tx_sid = s.rx_sid;
	hw.rx[127] = 0x80000000;
	if (uf_tables_install(&l, &s) || hw.rx[127] != 0x80000004 ||
	    uf_tables_remove(&l, &s) || !hw.alloc.present[31])
		return -EIO;
	/* A valid CAM entry elsewhere cannot replace the reserved SID.
	 * Both direct fields must match, including during Ethernet use.
	 */
	hw.rx[64] = 4;
	hw.tx[64] = 0x1ab;
	hw.published = 1;
	if (uf_tables_data(&l, &s) != -EINVAL ||
	    uf_tables_management(table_map, 64, 0x1ab, 4) ||
	    uf_tables_management(table_map, 64, 0x1ab, 0x14) != -ESTALE ||
	    uf_tables_management(table_map, 64, 0x1ab, 2) != -EINVAL ||
	    uf_tables_management(table_map, 127, s.gem, 4) != -ESTALE ||
	    uf_tables_management(table_map, 64, 0x1ac, 4) != -ESTALE ||
	    uf_tables_management(table_map, 128, 0x1ab, 4) != -EINVAL)
		return -EIO;
	hw.rx[64] = 2;
	if (uf_tables_management(table_map, 64, 0x1ab, 4) != -ESTALE)
		return -EIO;
	s.tx_sid = 103;
	return test_planned(&l, &s);
}
