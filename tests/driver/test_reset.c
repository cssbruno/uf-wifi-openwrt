// SPDX-License-Identifier: GPL-2.0-only
/* RAM-only synthetic input. This executable takes no arguments or paths. */
#include <errno.h>
#include <stdio.h>
#include "test_regmap.h"
#include "reset_writer.h"

#define CHECK(x) do { if (!(x)) return 1; } while (0)

static const struct uf_conditions simulated = {
	.model = UF_9607C_A, .version = UF_GTC_V1, .isolated = 1,
	.tx_inhibited = 1, .reference_verified = 1, .lane_locked = 1
};
static const enum uf_event steps[] = {
	UF_START, UF_MODE_OK, UF_LANE_SAMPLE, UF_ASSERT_ACK, UF_RELEASE_ACK, UF_SAMPLE
};

static int advance(struct uf_flow *f, unsigned int n)
{
	unsigned int i;
	unsigned int words[] = { 0, 0, 1, UF_SOFT_RST, 0, UF_RST_DONE };

	*f = (struct uf_flow){ 0 };
	for (i = 0; i < n; i++)
		CHECK(!uf_step(f, &simulated, steps[i], words[i]));
	return 0;
}

/* RAM-only implementation of the two regmap calls. A write can take
 * effect and then return an error to model a lost acknowledgement.
 */
int regmap_read(struct regmap *m, unsigned int reg, unsigned int *value)
{
	m->reads++;
	if (m->reads == m->fail_read)
		return -EIO;
	if (m->reads == m->missing_read)
		return 0;
	if (m->reads == m->positive_read)
		return 1;
	if (m->reads == m->bad_read) {
		*value = ~0U;
		return 0;
	}
	switch (reg) {
	case UF_MODEL:
		*value = m->model;
		return 0;
	case UF_VERSION:
		*value = m->version;
		return 0;
	case UF_SDS0:
		if (++m->lane_reads == m->lane_change_at)
			m->lane = UF_MODE_OFF;
		*value = m->lane;
		return 0;
	case UF_FORCE_BEN:
	case UF_DIG02:
	case UF_DIG03:
	case UF_DIG18:
		m->tx_reads++;
		*value = reg == UF_FORCE_BEN ? m->tx_force : 0;
		if (m->tx_change_at && m->tx_reads >= m->tx_change_at && reg == m->tx_change_reg)
			*value ^= m->tx_change_mask;
		return 0;
	case UF_DIG00:
		if (!m->positive_at || m->lane_polls != m->positive_at)
			return -EPROTO;
		if (++m->clock_reads == m->clock_change_at)
			m->clock_word ^= m->clock_change_mask;
		*value = m->clock_word;
		return 0;
	case 0x040e54:
		if ((m->lane & UF_MODE_MASK) != UF_MODE_GPON || m->writes)
			return -EPROTO;
		*value = ++m->lane_polls == m->positive_at ? 0x2000U : 0x1000U;
		return 0;
	case UF_RESET:
		if (++m->reset_reads == m->reset_change_at)
			m->reset ^= m->reset_change_mask;
		if (m->writes == 2 && !(m->reset & UF_SOFT_RST) &&
		    ++m->polls == m->complete_at)
			m->reset |= UF_RST_DONE;
		*value = m->reset;
		return 0;
	default:
		if (!m->downstream)
			m->clock_at_downstream = m->clock_reads;
		m->downstream++;
		if ((m->reset & (UF_RST_DONE | UF_SOFT_RST)) != UF_RST_DONE)
			return -EPERM;
		switch (reg) {
		case UF_STATE: *value = 1; return 0;
		case UF_LOS: *value = 0x103; return 0;
		case UF_SUPERFRAME: *value = 1234; return 0;
		default: return -EINVAL;
		}
	}
}

int regmap_update_bits_check(struct regmap *m, unsigned int reg,
			     unsigned int mask, unsigned int value, bool *changed)
{
	unsigned int slot;

	/* A concurrent change at the RMW boundary can yield success with
	 * the desired readback but no update attributable to this attempt. */
	if (!changed || *changed)
		return -EPROTO;
	if (reg == UF_DIG00) {
		if (m->clock_updates++ || m->writes || m->downstream ||
		    m->clock_reads != 4 || (m->lane & 31) != 8 ||
		    !m->positive_at || m->lane_polls != m->positive_at ||
		    m->lane_polls >= 1000 || mask != 0x10 || value ||
		    (m->clock_word & 0x31) != 0x30)
			return -EPROTO;
		if (m->clock_failure == 1)
			return -EIO;
		if (m->clock_failure != 2)
			m->clock_word &= ~mask;
		*changed = m->skipped_change != 1;
		return m->clock_failure == 3 ? -EIO : 0;
	}
	/* A direct reset starts with a confirmed clock. A cold start also
	 * needs the handoff, readback and finish checks before assertion. */
#ifndef UF_PACKAGED_TEST
	/* With the burst gate held, the 125 MHz override must be untouched. */
	if (m->tx_force == UF_BEN_MODE) {
		if (m->clock_updates || (m->clock_word & 0x31) != 0x30)
			return -EPROTO;
	} else
#endif
	if (m->clock_reads < (m->prequalified ? 4U : 14U) || (m->clock_word & 0x11))
		return -EPROTO;
	slot = m->writes++;

	if (slot >= 2 || reg != UF_RESET || mask != UF_SOFT_RST ||
	    value != (slot ? 0 : UF_SOFT_RST))
		return -EINVAL;
	m->targets[slot] = reg;
	m->reads_at_write[slot] = m->reads;
	m->checks_at_write[slot] = m->checks;
	m->reset_at_write[slot] = m->reset_reads;
	m->lane_at_write[slot] = m->lane_reads;
	m->clock_at_write[slot] = m->clock_reads;
	m->tx_at_write[slot] = m->tx_reads;
	m->masks[slot] = mask;
	m->attempted[slot] = value;
	if (m->writes != m->ignored_write)
		m->reset = (m->reset & ~mask) | value;
	*changed = m->skipped_change != slot + 2;
	return m->writes == m->fail_write ? -EIO : 0;
}

static int downstream_read(void *ctx, unsigned int reg, unsigned int *value)
{
	return regmap_read(ctx, reg, value);
}

struct rig {
	struct uf_reset_tx tx;
	struct regmap map;
	struct uf_reset_guard guard;
	unsigned int checks, revoke, backward, waits, wait_error;
	unsigned int prepared, finished, lane_waits, lane_error;
	unsigned int lose_reference, lose_lock, first_lock_check;
	unsigned int first[UF_MAC_CONFIRMED + 1], last[UF_MAC_CONFIRMED + 1];
	unsigned int expire_phase, expire_at;
};

static int observe(void *ctx, struct uf_conditions *c, unsigned long long *now)
{
	struct rig *r = ctx;
	enum uf_phase phase = r->tx.flow.phase;

	r->checks++;
	r->map.checks = r->checks;
	if (!r->first[phase])
		r->first[phase] = r->checks;
	r->last[phase] = r->checks;
	*c = simulated;
	if (r->checks == r->revoke)
		c->tx_inhibited = 0;
	if (r->checks == r->lose_reference)
		c->reference_verified = 0;
	if (r->tx.flow.phase < UF_WAIT_ASSERT) {
		c->lane_locked = 0;
	} else {
		if (!r->first_lock_check)
			r->first_lock_check = r->checks;
		if (r->checks == r->lose_lock)
			c->lane_locked = 0;
	}
	*now = r->checks == r->backward ? 0 : r->checks;
	if (r->checks == r->expire_at && r->expire_phase == (unsigned int)phase)
		*now = r->guard.phase_end[phase - UF_WAIT_MODE];
	return 0;
}

/* Fixed synthetic cutoffs for CPU tests only. */
#define TEST_TIMES .deadline = 200000, .phase_end = { 100, 4096, 8200, 12000, 180000 }

static int valid_wait(const struct rig *r, enum uf_phase phase, unsigned long long deadline)
{
	unsigned long long end = r->guard.phase_end[phase - UF_WAIT_MODE];

	if (end > r->guard.deadline)
		end = r->guard.deadline;
	return r->tx.flow.phase == phase && deadline == end && r->tx.last_time < end;
}

static int wait_tick(void *ctx, unsigned long long deadline)
{
	struct rig *r = ctx;

	r->waits++;
	if (!valid_wait(r, UF_WAIT_DONE, deadline))
		return -EINVAL;
	return r->wait_error ? -EIO : 0;
}

#define OTHER_BITS 0xa5000080U

static int prepare(struct rig *r)
{
	*r = (struct rig){
		.tx = { .clock_effect = UF_CLOCK_ALREADY_CLEAR, .tx_captured = 1,
			.clock_expected = 0xd20 },
		.map = { .model = UF_9607C_A, .version = UF_GTC_V1,
			 .prequalified = true, .positive_at = 1, .lane_polls = 1,
			 .lane = UF_MODE_GPON, .clock_word = 0xd20,
			 .reset = OTHER_BITS, .complete_at = 3 },
		.guard = { .ctx = r, .observe = observe, .wait = wait_tick,
			   TEST_TIMES }
	};
	return advance(&r->tx.flow, 3);
}

static int run_writer(struct rig *r)
{
	return uf_reset_mac(&r->tx, &r->map, &r->guard);
}

static int stopped(struct rig *r, int error, unsigned int writes)
{
	unsigned int reads;

	CHECK(run_writer(r) == error);
	CHECK(r->tx.flow.phase == UF_STOPPED);
	CHECK(r->map.writes == writes && !r->map.downstream);
	reads = r->map.reads;
	CHECK(run_writer(r) == error);
	CHECK(r->map.reads == reads && r->map.writes == writes);
	return 0;
}

static int test_writer(void)
{
	struct rig r;
	struct regmap completed;
	struct uf_gtc snapshot;
	unsigned int i, checks;

	CHECK(!prepare(&r));
	CHECK(!uf_read_gtc(&r.map, downstream_read, &snapshot));
	CHECK(!snapshot.ready && !snapshot.valid && !r.map.downstream);
	r.map.reads = 0;
	CHECK(!run_writer(&r));
	completed = r.map;
	CHECK(r.map.writes == 2 && r.map.polls == 3 && r.waits == 2);
	CHECK(r.tx.effect == UF_COMPLETION_SEEN && r.tx.flow.phase == UF_MAC_CONFIRMED);
	CHECK(r.map.reset == (OTHER_BITS | UF_RST_DONE));
	for (i = 0; i < 2; i++) {
		CHECK(r.map.targets[i] == UF_RESET && r.map.masks[i] == UF_SOFT_RST);
		CHECK(r.map.attempted[i] == (i ? 0U : UF_SOFT_RST));
	}
	CHECK(!uf_read_gtc(&r.map, downstream_read, &snapshot));
	CHECK(snapshot.ready && snapshot.valid && snapshot.state == 1);
	CHECK(snapshot.optical == 7 && !snapshot.cdr && snapshot.superframe == 1234);
	CHECK(r.map.downstream == 5);
	checks = r.checks;
#ifndef UF_PACKAGED_TEST
	unsigned int reads = r.map.reads;
#endif
	CHECK(run_writer(&r) == -EPROTO && r.map.writes == 2);
#ifndef UF_PACKAGED_TEST
	CHECK(r.map.reads == reads);
#endif

	for (i = 0; i < 3; i++) {
		CHECK(!prepare(&r));
		CHECK(!advance(&r.tx.flow, i));
		CHECK(!stopped(&r, -EPROTO, 0));
	}
	CHECK(!prepare(&r));
	r.tx.tx_captured = 0;
	CHECK(!stopped(&r, -EPROTO, 0));
	CHECK(!prepare(&r));
	r.guard.observe = NULL;
	CHECK(!stopped(&r, -EINVAL, 0));
	CHECK(!prepare(&r));
	r.map.model ^= 1;
	CHECK(!stopped(&r, -ENODEV, 0));
	CHECK(!prepare(&r));
	r.map.version ^= 1;
	CHECK(!stopped(&r, -ENODEV, 0));
	CHECK(!prepare(&r));
	r.map.reset |= UF_SOFT_RST;
	CHECK(!stopped(&r, -EBUSY, 0));
	CHECK(!prepare(&r));
	r.map.reset |= UF_RST_DONE;
	CHECK(!stopped(&r, -EALREADY, 0));

	/* Drop an interlock or expire before every operation, including
	 * between the last read and accepting completion. Never retry.
	 */
	for (i = 1; i <= checks; i++) {
		unsigned int writes = (i > completed.checks_at_write[0]) + (i > completed.checks_at_write[1]);

		CHECK(!prepare(&r));
		r.revoke = i;
		CHECK(!stopped(&r, -EPERM, writes));
		CHECK(!prepare(&r));
		r.guard.deadline = i;
		CHECK(!stopped(&r, -ETIMEDOUT, writes));
	}
	CHECK(!prepare(&r));
	r.backward = completed.checks_at_write[1];
	CHECK(!stopped(&r, -EIO, 1));
	CHECK(r.tx.effect == UF_ASSERT_SEEN);
	for (i = 1; i <= completed.reads; i++) {
		unsigned int writes = (i > completed.reads_at_write[0]) + (i > completed.reads_at_write[1]);

		CHECK(!prepare(&r));
		r.map.fail_read = i;
		CHECK(!stopped(&r, -EIO, writes));
		CHECK(!prepare(&r));
		r.map.bad_read = i;
		CHECK(!stopped(&r, -EIO, writes));
	}
	for (i = 1; i <= 2; i++) {
		CHECK(!prepare(&r));
		r.map.fail_write = i;
		CHECK(!stopped(&r, -EIO, i));
		CHECK(r.tx.effect == (i == 1 ? UF_ASSERT_UNCERTAIN : UF_RELEASE_UNCERTAIN));
		CHECK(!prepare(&r));
		r.map.ignored_write = i;
		CHECK(!stopped(&r, -EAGAIN, i));
		CHECK(r.tx.effect == (i == 1 ? UF_ASSERT_UNCERTAIN : UF_RELEASE_UNCERTAIN));
	}
	CHECK(!prepare(&r));
	r.wait_error = 1;
	CHECK(!stopped(&r, -EIO, 2));
	CHECK(r.tx.effect == UF_RELEASE_SEEN);
	CHECK(!prepare(&r));
	r.map.complete_at = 0;
	CHECK(!stopped(&r, -ETIMEDOUT, 2));
	CHECK(r.map.polls == UF_MAX_POLLS && r.waits == UF_MAX_POLLS - 1);
	CHECK(!prepare(&r));
	r.map.complete_at = UF_MAX_POLLS;
	CHECK(!run_writer(&r) && r.map.polls == UF_MAX_POLLS);
	return 0;
}

/* Synthetic board hooks. No claim about hardware timing or laser state. */
static int select_lane(void *ctx, unsigned long long deadline)
{
	struct rig *r = ctx;

	if (!valid_wait(r, UF_WAIT_MODE, deadline) || r->prepared++)
		return -EINVAL;
	if (r->lane_error == 1)
		return -EIO;
	if (r->lane_error != 2)
		r->map.lane = (r->map.lane & ~UF_MODE_MASK) | UF_MODE_GPON;
	return 0;
}

static int wait_lane(void *ctx, unsigned long long deadline)
{
	struct rig *r = ctx;

	if (!valid_wait(r, UF_WAIT_LANE, deadline) || r->prepared != 1 || r->finished)
		return -EINVAL;
	r->lane_waits++;
	if (r->lane_error == 3)
		return -EIO;
	if (r->lane_error == 4)
		r->map.lane = UF_MODE_OFF;
	return 0;
}

static int finish_lane(void *ctx, unsigned long long deadline)
{
	struct rig *r = ctx;

	if (!valid_wait(r, UF_WAIT_ASSERT, deadline) || r->finished++ ||
	    r->map.lane_polls != r->map.positive_at || r->map.writes ||
	    r->map.clock_reads != 8 || (r->map.clock_word & 0x11))
		return -EINVAL;
	if (r->lane_error == 5)
		return -EIO;
	if (r->lane_error == 6)
		r->map.lane = UF_MODE_OFF;
	return 0;
}

static void cold_start(struct rig *r)
{
	*r = (struct rig){
		.map = { .model = UF_9607C_A, .version = UF_GTC_V1,
			 .reset = OTHER_BITS, .complete_at = 3,
			 .lane = 0x40 | UF_MODE_OFF, .positive_at = 2,
			 .clock_word = 0xd30 },
		.guard = { .ctx = r, .observe = observe, .wait = wait_tick,
			   TEST_TIMES }
	};
}

static int initialize(struct rig *r, struct uf_gtc *out)
{
	static const struct uf_lane_ops lane = { select_lane, wait_lane, finish_lane };

	return uf_init_mac(&r->tx, &r->map, &r->guard, &lane, out);
}

static int test_phase_deadlines(void)
{
	struct uf_gtc out = { 0 };
	struct rig r, baseline;
	unsigned int phase, i;

	cold_start(&baseline);
	CHECK(!initialize(&baseline, &out));
	out = (struct uf_gtc){ .state = 77 };
	for (phase = UF_WAIT_MODE; phase <= UF_WAIT_DONE; phase++) {
		unsigned int n = phase - UF_WAIT_MODE;

		cold_start(&r);
		r.guard.phase_end[n] = 0;
		CHECK(initialize(&r, &out) == -EINVAL && !r.map.reads && !r.prepared);
		if (n) {
			cold_start(&r);
			r.guard.phase_end[n] = r.guard.phase_end[n - 1] - 1;
			CHECK(initialize(&r, &out) == -EINVAL && !r.checks && !r.map.reads);
		}
		CHECK(baseline.first[phase] && baseline.last[phase] >= baseline.first[phase]);
		for (i = baseline.first[phase]; i <= baseline.last[phase]; i++) {
			unsigned int writes = (i > baseline.map.checks_at_write[0]) +
					      (i > baseline.map.checks_at_write[1]);

			cold_start(&r);
			r.expire_phase = phase;
			r.expire_at = i;
			CHECK(initialize(&r, &out) == -ETIMEDOUT && r.checks == i);
			CHECK(r.map.writes == writes && !r.map.downstream && !out.valid && out.state == 77);
			CHECK(initialize(&r, &out) == -ETIMEDOUT && r.checks == i && r.map.writes == writes);
		}
	}
	return 0;
}

static int test_reset_boundaries(void)
{
	struct uf_gtc out = { 0 };
	struct rig r;
	struct regmap completed;
	unsigned int i, j;

	cold_start(&r);
	r.map.complete_at = 1;
	CHECK(!initialize(&r, &out) && out.valid && r.tx.flow.attempts == 1 && !r.waits);
	cold_start(&r);
	CHECK(!initialize(&r, &out));
	completed = r.map;
	out = (struct uf_gtc){ .state = 77 };
	/* Either bit changing in any of the three assertion observations
	 * must leave the release operation untouched. */
	CHECK(completed.reset_at_write[1] - completed.reset_at_write[0] == 3);
	for (i = completed.reset_at_write[0] + 1; i <= completed.reset_at_write[1]; i++) {
		for (j = 0; j < 2; j++) {
			cold_start(&r);
			r.map.reset_change_at = i;
			r.map.reset_change_mask = j ? UF_SOFT_RST : UF_RST_DONE;
			CHECK(initialize(&r, &out) == -EAGAIN && r.map.writes == 1);
			CHECK(r.tx.effect == (i == completed.reset_at_write[0] + 1 ?
					       UF_ASSERT_UNCERTAIN : UF_ASSERT_SEEN));
			CHECK(!r.map.downstream && !out.valid && out.state == 77);
			CHECK(initialize(&r, &out) == -EAGAIN && r.map.writes == 1);
		}
	}
	for (i = 1; i <= 3; i++) {
		unsigned int reads;

		cold_start(&r);
		r.map.skipped_change = i;
		CHECK(initialize(&r, &out) == -EAGAIN && r.map.writes == i - 1);
		CHECK(r.map.clock_updates == 1 && !r.map.downstream && !out.valid && out.state == 77);
		CHECK(i != 1 || (!r.finished && r.tx.clock_effect == UF_CLOCK_UNCERTAIN));
		CHECK(i != 2 || r.tx.effect == UF_ASSERT_UNCERTAIN);
		CHECK(i != 3 || r.tx.effect == UF_RELEASE_UNCERTAIN);
		reads = r.map.reads;
		CHECK(initialize(&r, &out) == -EAGAIN && r.map.reads == reads);
	}
	/* First two reads establish the off-lane baseline. Keep independent
	 * lock evidence positive while the mode field itself drifts. */
	for (i = 3; i <= completed.lane_reads; i++) {
		unsigned int writes = (i > completed.lane_at_write[0]) + (i > completed.lane_at_write[1]);

		cold_start(&r);
		r.map.lane_change_at = i;
		CHECK(initialize(&r, &out) == -EAGAIN && r.map.writes == writes);
		CHECK(!out.valid && out.state == 77);
		CHECK(initialize(&r, &out) == -EAGAIN && r.map.writes == writes);
	}
	return 0;
}

static int test_clock(void)
{
	struct rig r;
	struct uf_gtc out = { .state = 77 };
	struct regmap completed;
	unsigned int i, bit, saved_reads;

	cold_start(&r);
	CHECK(!initialize(&r, &out) && out.valid);
	completed = r.map;
	CHECK(completed.clock_at_write[1] > completed.clock_at_write[0]);
	CHECK(completed.clock_reads > completed.clock_at_downstream);
	out = (struct uf_gtc){ .state = 77 };
	/* No polling success, no clock action, including on a late positive. */
	for (i = 0; i <= 1; i++) {
		cold_start(&r);
		r.map.positive_at = i ? UF_LANE_POLLS : 0;
		CHECK(initialize(&r, &out) == -ETIMEDOUT);
		CHECK(!r.map.clock_reads && !r.map.clock_updates && !r.map.writes);
	}
	for (i = 1; i <= 3; i++) {
		int expected = i == 2 ? -EAGAIN : -EIO;

		cold_start(&r);
		r.map.clock_failure = i;
		CHECK(initialize(&r, &out) == expected);
		CHECK(r.tx.clock_effect == UF_CLOCK_UNCERTAIN && !r.finished);
		CHECK(r.map.clock_word == (i == 3 ? 0xd20U : 0xd30U));
		saved_reads = r.map.reads;
		CHECK(initialize(&r, &out) == expected && r.map.reads == saved_reads);
		CHECK(r.map.clock_updates == 1 && !r.map.writes && !r.map.downstream);
	}
	for (i = 0; i < 2; i++) {
		cold_start(&r);
		r.map.clock_word = i ? 0xd31 : 0xd10;
		CHECK(initialize(&r, &out) == -EAGAIN);
		CHECK(!r.map.clock_updates && !r.map.writes && !r.finished);
	}
	/* Reject a changed bit even outside the selector mask. A change in
	 * either final pair must withhold the downstream result as well.
	 */
	for (i = 2; i <= completed.clock_reads; i++) {
		for (bit = 0; bit < 32; bit++) {
			cold_start(&r);
			r.map.clock_change_at = i;
			r.map.clock_change_mask = 1U << bit;
			CHECK(initialize(&r, &out) == -EAGAIN);
			CHECK(!out.valid && out.state == 77);
			CHECK(r.map.clock_updates == (i <= 4 ? 0U : 1U));
			CHECK(r.finished == (i > 8));
			CHECK(r.map.writes == (unsigned int)((i > completed.clock_at_write[0]) +
							     (i > completed.clock_at_write[1])));
			CHECK(!r.map.downstream || i > completed.clock_at_downstream);
		}
	}
	cold_start(&r);
	r.map.clock_word = 0xd20;
	CHECK(!initialize(&r, &out) && out.valid);
	CHECK(r.tx.clock_effect == UF_CLOCK_ALREADY_CLEAR && !r.map.clock_updates);
	CHECK(r.map.clock_reads == completed.clock_reads && r.map.writes == 2);
	CHECK(!prepare(&r));
	r.tx.clock_effect = UF_CLOCK_UNCERTAIN;
	CHECK(!stopped(&r, -EPROTO, 0));
	return 0;
}

static int test_transmitter(void)
{
	const unsigned int regs[] = { UF_FORCE_BEN, UF_DIG02, UF_DIG03, UF_DIG18 };
	const unsigned int masks[] = { 3, 0xf00, 0x70, 0x7ffc };
	struct uf_gtc out = { .state = 77 };
	struct regmap completed;
	struct rig r;
	unsigned int i, offset, bit;

	/* test_held.c covers the held gate, value 0, that the writer now accepts. */
#ifdef UF_PACKAGED_TEST
	i = 1;
#else
	i = 3;
#endif
	for (; i <= 3; i += 2) {
		cold_start(&r);
		r.map.tx_force = i;
		CHECK(initialize(&r, &out) == -EPERM);
		CHECK(!r.prepared && !r.map.clock_updates && !r.map.writes && !out.valid);
	}
	cold_start(&r);
	CHECK(!initialize(&r, &out) && out.valid);
	completed = r.map;
	CHECK(completed.tx_at_write[0] > 8 && completed.tx_at_write[1] > completed.tx_at_write[0]);
	CHECK(completed.tx_reads > completed.tx_at_write[1] && !(completed.tx_reads % 8));
	out = (struct uf_gtc){ .state = 77 };
	/* Each group contains four forward and four reverse reads. Inject a
	 * persistent change between groups and mid-pair through final delivery.
	 */
	for (i = 1; i <= completed.tx_reads; i++) {
		offset = (i - 1) % 8;
		if (offset < 4 && i <= 4)
			continue; /* The initial sample establishes the baseline. */
		if (offset >= 4)
			offset = 7 - offset;
		for (bit = 1; bit <= masks[offset]; bit <<= 1) {
			unsigned int writes;
			int err;

			if (!(bit & masks[offset]))
				continue;
			cold_start(&r);
			r.map.tx_change_reg = regs[offset];
			r.map.tx_change_at = i;
			r.map.tx_change_mask = bit;
			err = initialize(&r, &out);
			CHECK(err == -EAGAIN || (offset == 0 && bit == 1 && err == -EPERM));
			writes = (i > completed.tx_at_write[0]) + (i > completed.tx_at_write[1]);
			CHECK(r.map.writes == writes && out.state == 77 && !out.valid);
			CHECK(r.tx.flow.phase == UF_STOPPED);
			CHECK(initialize(&r, &out) == err && r.map.writes == writes);
		}
	}
	return 0;
}

static int test_init(void)
{
	struct rig r;
	struct uf_gtc out = { 0 };
	unsigned int i, reads, checks, first_lock;

	cold_start(&r);
	CHECK(!initialize(&r, &out));
	CHECK(out.valid && out.ready && out.state == 1 && out.superframe == 1234);
	CHECK(r.map.lane == (0x40 | UF_MODE_GPON) && r.map.lane_polls == 2);
	CHECK(r.prepared == 1 && r.finished == 1 && r.lane_waits == 2);
	CHECK(r.map.writes == 2 && r.map.downstream == 5 && r.waits == 2);
	CHECK(r.map.clock_word == 0xd20 && r.map.clock_updates == 1);
	CHECK(r.map.clock_reads > 10 && r.tx.clock_effect == UF_CLOCK_RELEASED);
	reads = r.map.reads;
	checks = r.checks;
	first_lock = r.first_lock_check;
	CHECK(first_lock > 1 && first_lock < checks);
	CHECK(initialize(&r, &out) == -EPROTO && r.map.reads == reads);
	out = (struct uf_gtc){ .state = 77 };
	for (i = 1; i <= reads; i++) {
		cold_start(&r);
		r.map.fail_read = i;
		CHECK(initialize(&r, &out) == -EIO && r.map.reads == i);
		CHECK(initialize(&r, &out) == -EIO && r.map.reads == i);
		CHECK(!out.valid && out.state == 77);
		cold_start(&r);
		r.map.bad_read = i;
		CHECK(initialize(&r, &out) < 0 && r.map.reads == i);
		CHECK(!out.valid && out.state == 77);
		cold_start(&r);
		r.map.missing_read = i;
		CHECK(initialize(&r, &out) == -EIO && r.map.reads == i);
		CHECK(!out.valid && out.state == 77);
		cold_start(&r);
		r.map.positive_read = i;
		CHECK(initialize(&r, &out) == -EIO && r.map.reads == i);
		CHECK(!out.valid && out.state == 77);
	}
	for (i = 1; i <= checks; i++) {
		cold_start(&r);
		r.revoke = i;
		CHECK(initialize(&r, &out) == -EPERM && r.checks == i);
		cold_start(&r);
		r.lose_reference = i;
		CHECK(initialize(&r, &out) == -EPERM && r.checks == i);
		if (i >= first_lock) {
			cold_start(&r);
			r.lose_lock = i;
			CHECK(initialize(&r, &out) == -EPERM && r.checks == i);
			CHECK(!out.valid && out.state == 77);
			if (i == first_lock)
				CHECK(r.map.lane_polls == 2 && !r.finished && !r.map.writes &&
				      !r.map.clock_updates);
			CHECK(initialize(&r, &out) == -EPERM && r.checks == i);
		}
		cold_start(&r);
		r.guard.deadline = i;
		CHECK(initialize(&r, &out) == -ETIMEDOUT && r.checks == i);
		CHECK(!out.valid && out.state == 77);
	}
	for (i = 1; i <= 6; i++) {
		cold_start(&r);
		r.lane_error = i;
		CHECK(initialize(&r, &out) == (i % 2 ? -EIO : -EAGAIN));
		CHECK(!r.map.writes && !r.map.downstream);
	}
	for (i = 0; i <= UF_MODE_MASK; i++) {
		if (i == UF_MODE_OFF || i == UF_MODE_GPON)
			continue;
		cold_start(&r);
		r.map.lane = i;
		CHECK(initialize(&r, &out) == -EBUSY && !r.prepared && !r.map.writes);
	}
	cold_start(&r);
	r.map.reset |= UF_RST_DONE;
	CHECK(initialize(&r, &out) == -EALREADY && !r.prepared);
	cold_start(&r);
	r.map.reset |= UF_SOFT_RST;
	CHECK(initialize(&r, &out) == -EBUSY && !r.prepared);
	cold_start(&r);
	r.map.positive_at = UF_LANE_POLLS;
	CHECK(initialize(&r, &out) == -ETIMEDOUT && !r.finished && !r.map.writes);
	CHECK(r.lane_waits == UF_LANE_POLLS && !out.valid && out.state == 77);
	cold_start(&r);
	r.map.lane = UF_MODE_GPON;
	r.map.positive_at = UF_LANE_POLLS - 1;
	CHECK(!initialize(&r, &out) && r.map.writes == 2 && out.valid);
	return 0;
}

int main(void)
{
	struct uf_flow f;
	unsigned int i, j;
	struct uf_conditions c;
	volatile unsigned int stalled = 0;

	/* Five continuous conditions, plus independent lock after lane polling. */
	for (i = 0; i <= 6; i++) {
		for (j = 0; j < (i < 3 ? 5U : 6U); j++) {
			c = simulated;
			if (j == 0) c.model ^= 1;
			if (j == 1) c.version ^= 1;
			if (j == 2) c.isolated = 0;
			if (j == 3) c.tx_inhibited = 0;
			if (j == 4) c.reference_verified = 0;
			if (j == 5) c.lane_locked = 0;
			CHECK(!advance(&f, i));
			CHECK(uf_step(&f, &c, UF_SAMPLE, UF_RST_DONE) ==
			      (j < 2 ? -ENODEV : -EPERM));
			CHECK(f.phase == UF_STOPPED);
			CHECK(uf_step(&f, &simulated, UF_START, 0) < 0);
		}
		for (j = 0; j < 6; j++) {
			if (j == (i < 6 ? i : 5))
				continue;
			CHECK(!advance(&f, i));
			CHECK(uf_step(&f, &simulated, steps[j], UF_RST_DONE) == -EPROTO);
		}
		CHECK(!advance(&f, i));
		CHECK(uf_step(&f, &simulated, UF_DEADLINE, 0) == -ETIMEDOUT);
		CHECK(!advance(&f, i));
		CHECK(uf_step(&f, &simulated, UF_BUS_ERROR, 0) == -EIO);
	}
	CHECK(!advance(&f, 2));
	CHECK(uf_step(&f, &simulated, UF_LANE_SAMPLE, 2) == -EIO);
	for (j = 0; j < 3; j++) {
		CHECK(!advance(&f, 2));
		for (i = 1; i < UF_LANE_POLLS - 1; i++)
			CHECK(!uf_step(&f, &simulated, UF_LANE_SAMPLE, stalled));
		CHECK(f.phase == UF_WAIT_LANE && f.lane_attempts == 998);
		CHECK(!uf_step(&f, &simulated, UF_LANE_SAMPLE, j == 2));
		if (j == 2) {
			CHECK(f.phase == UF_WAIT_ASSERT && f.lane_attempts == 999);
			continue;
		}
		CHECK(uf_step(&f, &simulated, UF_LANE_SAMPLE, j) == -ETIMEDOUT);
		CHECK(f.phase == UF_STOPPED && f.lane_attempts == UF_LANE_POLLS);
		CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, UF_SOFT_RST) == -ETIMEDOUT);
	}
	CHECK(!advance(&f, 3));
	CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, UF_SOFT_RST | UF_RST_DONE) == -EAGAIN);
	CHECK(!advance(&f, 3));
	CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, 0) == -EAGAIN);
	CHECK(!advance(&f, 5));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, ~0U) == -EIO);
	CHECK(!advance(&f, 5));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, UF_SOFT_RST) == -EAGAIN);
	CHECK(!advance(&f, 6));
	CHECK(f.phase == UF_MAC_CONFIRMED && f.attempts == 1);
	CHECK(!uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, 0) == -EAGAIN);

	for (j = 0; j < 2; j++) {
		CHECK(!advance(&f, 5));
		for (i = 1; i < UF_MAX_POLLS; i++)
			CHECK(!uf_step(&f, &simulated, UF_SAMPLE, stalled));
		CHECK(f.phase == UF_WAIT_DONE && f.attempts == UF_MAX_POLLS-1);
		if (j == 0) {
			CHECK(uf_step(&f, &simulated, UF_SAMPLE, 0) == -ETIMEDOUT);
			CHECK(uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE) == -ETIMEDOUT);
		} else {
			CHECK(!uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE));
			CHECK(f.phase == UF_MAC_CONFIRMED);
		}
		CHECK(f.attempts == UF_MAX_POLLS);
	}
	CHECK(UF_MAX_POLLS == 65535);
	CHECK(!test_writer());
	CHECK(!test_phase_deadlines());
	CHECK(!test_reset_boundaries());
	CHECK(!test_clock());
	CHECK(!test_transmitter());
	CHECK(!test_init());
	puts("Simulated MAC reset and downstream read passed. No hardware writes.");
	puts("UF RESET SIM ONLY: phase-deadlines=5 unchanged-updates=3 unstable-assertions=6 OK");
	puts("UF INIT SIM ONLY: mode=8 lane=2 clock=verified-in-ram reset=done downstream=verified");
	puts("UF SIM ONLY: clock-updates=1 mac-updates=2 guards=39 order=35 lane-limit=1000 poll-limit=65535 OK");
	return 0;
}
