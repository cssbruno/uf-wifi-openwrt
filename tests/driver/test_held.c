// SPDX-License-Identifier: GPL-2.0-only
/* Host and MIPS. The real reset writer against a RAM model of the state
 * recorded on the UF-WIFI: burst override selected with value 0, 125 MHz
 * override selected, no lane lock evidence. No device access.
 */
#include <errno.h>
#include <stdio.h>
#include "test_regmap.h"
#include "reset_writer.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define OTHER 0xa5000080U	/* Unrelated bits that every update must keep */

static struct lab {
	struct regmap map;	/* First, so the callbacks can recover the lab */
	struct uf_reset_tx tx;
	struct uf_reset_guard guard;
	unsigned int dig02, dig03, dig18, state;
	unsigned int early;	/* DONE after the mode: 0 absent, 1 cleared by reset, 2 stuck */
	unsigned int lock, tick, revoke, late, drift_at, drift_reg, drift_mask;
	unsigned int prepared, finished, writes_at_drift, baseline_reads;
	bool violation;
} lab;

int regmap_read(struct regmap *m, unsigned int reg, unsigned int *v)
{
	m->reads++;
	if (m->reads == m->fail_read)
		return -EIO;
	if (m->reads == m->missing_read)
		return 0;
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = m->lane; break;
	case UF_FORCE_BEN: *v = m->tx_force; break;
	case UF_DIG00: *v = m->clock_word; break;
	case UF_DIG02: *v = lab.dig02; break;
	case UF_DIG03: *v = lab.dig03; break;
	case UF_DIG18: *v = lab.dig18; break;
	case 0x040e54: *v = 0x2000; break;
	case UF_RESET:
		if (m->writes == 2 && ++m->polls == m->complete_at)
			m->reset |= UF_RST_DONE;
		*v = m->reset;
		break;
	case UF_STATE: case UF_LOS: case UF_SUPERFRAME:
		if (m->writes != 2 || (m->reset & (UF_RST_DONE | UF_SOFT_RST)) != UF_RST_DONE)
			lab.violation = true;
		m->downstream++;
		*v = reg == UF_STATE ? lab.state : reg == UF_LOS ? 0x100 : 0;
		break;
	default: lab.violation = true; return -EINVAL;
	}
	if (lab.drift_at && m->reads < lab.drift_at && reg == lab.drift_reg)
		lab.baseline_reads++;
	if (lab.drift_at && m->reads >= lab.drift_at && reg == lab.drift_reg) {
		if (!lab.writes_at_drift)
			lab.writes_at_drift = 1 + m->writes;
		*v ^= lab.drift_mask;
	}
	return 0;
}

/* Two masked updates of SOFT_RST are the only writes this sequence owns. */
int regmap_update_bits_check(struct regmap *m, unsigned int reg, unsigned int mask,
			     unsigned int value, bool *changed)
{
	unsigned int n = ++m->writes;

	if (n > 2 || reg != UF_RESET || mask != UF_SOFT_RST || value != (n == 1) ||
	    m->lane != UF_MODE_GPON || m->tx_force != UF_BEN_MODE || !lab.finished) {
		lab.violation = true;
		return -EPROTO;
	}
	if (n != m->ignored_write) {
		m->reset = (m->reset & ~UF_SOFT_RST) | value;
		if (value && lab.early != 2)
			m->reset &= ~UF_RST_DONE;
	}
	*changed = n != m->skipped_change;
	return n == m->fail_write ? -EIO : 0;
}

static int observe(void *ctx, struct uf_conditions *c, unsigned long long *now)
{
	*c = (struct uf_conditions){ .model = UF_9607C_A, .version = UF_GTC_V1, .isolated = 1,
		.tx_inhibited = 1, .reference_verified = 1, .lane_locked = lab.lock };
	*now = ++lab.tick;
	if (lab.tick == lab.revoke)
		c->tx_inhibited = 0;
	if (lab.tick == lab.late)
		*now = 1000000;
	return ctx == &lab ? 0 : -EINVAL;
}

static int tick(void *ctx, unsigned long long end)
{
	return ctx == &lab && lab.tick < end ? 0 : -EINVAL;
}

static int prepare(void *ctx, unsigned long long end)
{
	lab.prepared++;
	lab.map.lane = UF_MODE_GPON;
	if (lab.early)
		lab.map.reset |= UF_RST_DONE;
	return tick(ctx, end);
}

static int finish(void *ctx, unsigned long long end)
{
	lab.finished++;
	return tick(ctx, end);
}

static void board(unsigned int early)
{
	lab = (struct lab){
		.map = { .lane = UF_MODE_OFF, .clock_word = 0xf30, .tx_force = UF_BEN_MODE,
			 .reset = OTHER, .complete_at = 3 },
		.guard = { .ctx = &lab, .observe = observe, .wait = tick, .deadline = 200000,
			   .phase_end = { 1000, 2000, 3000, 4000, 180000 } },
		.dig02 = 0xd00, .dig03 = 0x40, .state = 0xff01, .early = early,
	};
}

static int start(struct uf_gtc *out)
{
	static const struct uf_lane_ops ops = { prepare, tick, finish };

	return uf_init_mac(&lab.tx, &lab.map, &lab.guard, &ops, out);
}

/* A failed attempt withholds the result and never touches the bus again. */
static int stops(int expected)
{
	struct uf_gtc out = { .state = 77 };
	unsigned int reads, writes;
	int err = start(&out);

	CHECK(err < 0 && (!expected || err == expected));
	CHECK(lab.tx.flow.phase == UF_STOPPED && !out.valid && out.state == 77 && !lab.violation);
	CHECK(lab.map.clock_word == 0xf30 || !lab.map.writes);
	reads = lab.map.reads;
	writes = lab.map.writes;
	CHECK(start(&out) == err && lab.map.reads == reads && lab.map.writes == writes);
	return 0;
}

static int test_board(unsigned int early)
{
	struct uf_gtc out = { 0 };

	board(early);
	CHECK(!start(&out) && out.valid && out.ready && out.state == 1);
	CHECK(lab.map.writes == 2 && lab.map.reset == (OTHER | UF_RST_DONE) && !lab.violation);
	CHECK(lab.map.clock_word == 0xf30 && lab.map.tx_force == UF_BEN_MODE);
	CHECK(lab.tx.clock_effect == UF_CLOCK_KEPT && lab.tx.effect == UF_COMPLETION_SEEN);
	CHECK(lab.prepared == 1 && lab.finished == 1);
	/* Positive lock evidence is accepted too, but an observer cannot waive it. */
	board(early);
	lab.lock = 1;
	CHECK(!start(&out) && lab.map.writes == 2);
	board(early);
	lab.lock = UF_LOCK_WAIVED;
	CHECK(!stops(-EPERM) && !lab.map.writes && !lab.prepared);
	return 0;
}

static int test_refusals(void)
{
	board(1); lab.map.tx_force = 3; CHECK(!stops(-EPERM) && !lab.prepared);
	board(1); lab.map.tx_force = 2; CHECK(!stops(0) && !lab.map.writes);
	/* Ungated bursts: no lock, a waiver from the observer, then an early DONE. */
	board(0); lab.map.tx_force = 0; CHECK(!stops(-EPERM) && !lab.map.writes);
	board(0); lab.map.tx_force = 0; lab.lock = UF_LOCK_WAIVED; CHECK(!stops(-EPERM) && !lab.map.writes);
	board(1); lab.map.tx_force = 0; lab.lock = 1; CHECK(!stops(-EAGAIN) && !lab.map.writes);
	board(1); lab.dig18 = 0x1000; CHECK(!stops(-EPERM) && !lab.prepared);
	board(1); lab.dig18 = 0x0800; CHECK(!stops(-EPERM) && !lab.prepared);
	board(1); lab.map.clock_word = 0xf20; CHECK(!stops(-EAGAIN) && !lab.map.writes);
	board(1); lab.map.clock_word = 0xf10; CHECK(!stops(-EAGAIN) && !lab.map.writes);
	board(1); lab.map.clock_word = 0xf31; CHECK(!stops(-EAGAIN) && !lab.map.writes);
	board(1); lab.map.lane = 12; CHECK(!stops(-EBUSY) && !lab.prepared);
	board(1); lab.map.reset |= UF_RST_DONE; lab.map.lane = UF_MODE_GPON;
	CHECK(!stops(-EALREADY) && !lab.prepared);
	board(1); lab.map.reset |= UF_SOFT_RST; CHECK(!stops(-EBUSY) && !lab.prepared);
	/* DONE that the request does not clear is not a new completion. */
	board(2); CHECK(!stops(-EAGAIN) && lab.map.writes == 1);
	board(1); lab.map.complete_at = 0; CHECK(!stops(-ETIMEDOUT) && lab.map.writes == 2);
	return 0;
}

static int test_faults(unsigned int early, unsigned int *cases)
{
	static const unsigned int regs[] = { UF_FORCE_BEN, UF_FORCE_BEN, UF_DIG02, UF_DIG03,
					     UF_DIG18, UF_DIG00, UF_DIG00, UF_SDS0 };
	static const unsigned int bits[] = { 1, 2, 0x400, 0x20, 0x1000, 0x10, 0x100, 1 };
	struct uf_gtc out;
	unsigned int reads, ticks, i, k;

	board(early);
	CHECK(!start(&out));
	reads = lab.map.reads;
	ticks = lab.tick;
	for (i = 1; i <= reads; i++, *cases += 2) {
		board(early); lab.map.fail_read = i; CHECK(!stops(-EIO));
		board(early); lab.map.missing_read = i; CHECK(!stops(-EIO));
	}
	for (i = 1; i <= ticks; i++, *cases += 2) {
		board(early); lab.revoke = i; CHECK(!stops(-EPERM) && lab.tick == i);
		board(early); lab.late = i; CHECK(!stops(-ETIMEDOUT) && lab.tick == i);
	}
	for (i = 1; i <= 2; i++, *cases += 3) {
		board(early); lab.map.fail_write = i; CHECK(!stops(-EIO) && lab.map.writes == i);
		board(early); lab.map.ignored_write = i; CHECK(!stops(-EAGAIN) && lab.map.writes == i);
		board(early); lab.map.skipped_change = i; CHECK(!stops(-EAGAIN) && lab.map.writes == i);
	}
	/* Once a field drifts, no write may follow the first changed read. */
	for (k = 0; k < sizeof(regs) / sizeof(regs[0]); k++)
		for (i = 1; i <= reads; i++, (*cases)++) {
			board(early);
			lab.drift_at = i; lab.drift_reg = regs[k]; lab.drift_mask = bits[k];
			if (!start(&out)) {
				/* Burst timing and unrelated clock bits have no required
				 * value. A change before their baseline is the baseline. */
				CHECK(!lab.writes_at_drift ||
				      (lab.writes_at_drift == 1 && !lab.baseline_reads && (k == 2 || k == 3 || k == 6)));
				continue;
			}
			CHECK(lab.writes_at_drift && lab.map.writes == lab.writes_at_drift - 1);
			CHECK(!lab.violation);
		}
	return 0;
}

static int test_restart(void)
{
	struct uf_gtc out = { 0 };

	board(0);
	lab.map.reset = UF_RST_DONE;
	CHECK(!start(&out) && out.valid && lab.map.writes == 2 && lab.map.polls >= 3);
	CHECK(lab.tx.effect == UF_COMPLETION_SEEN && !lab.violation);
	board(2); lab.map.reset = UF_RST_DONE;
	CHECK(!stops(-EAGAIN) && lab.map.writes == 1);
	board(0); lab.map.reset = UF_RST_DONE; lab.map.tx_force = 0;
	CHECK(!stops(-EALREADY) && !lab.prepared);
	board(0); lab.map.reset = UF_RST_DONE; lab.dig18 = 0x800;
	CHECK(!stops(-EALREADY) && !lab.prepared);
	board(0); lab.map.reset = UF_RST_DONE | UF_SOFT_RST;
	CHECK(!stops(-EBUSY) && !lab.prepared);
	board(0); lab.map.reset = UF_RST_DONE; lab.map.complete_at = 0;
	CHECK(!stops(-ETIMEDOUT) && lab.map.writes == 2);
	return 0;
}

int main(void)
{
	unsigned int cases = 0, early;

	for (early = 0; early < 2; early++)
		if (test_board(early) || test_faults(early, &cases))
			return 1;
	if (test_refusals() || test_restart())
		return 1;
	printf("UF HELD SIM ONLY: writes=2 clock-updates=0 refusals=15 restart-refusals=5 faults=%u OK\n", cases);
	return 0;
}
