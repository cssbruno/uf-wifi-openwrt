// SPDX-License-Identifier: GPL-2.0-only
/* Clock handoff and MAC reset. The kernel build checks this object without
 * linking it into the switch driver. The executable uses a RAM regmap only.
 */
#ifdef __KERNEL__
#define UF_REGS_LOCAL
#include <linux/errno.h>
#include <linux/regmap.h>
#else
#include <errno.h>
#include "test_regmap.h"
#endif
#include "reset_writer.h"

static int uf_map_read(void *ctx, unsigned int reg, unsigned int *value)
{
	return regmap_read(ctx, reg, value);
}

static int uf_deadlines_valid(const struct uf_reset_guard *guard)
{
	unsigned long long previous = 0;
	unsigned int i;

	if (!guard || !guard->observe || !guard->wait || !guard->deadline)
		return 0;
	for (i = 0; i < UF_MAC_CONFIRMED - UF_WAIT_MODE; i++) {
		if (!guard->phase_end[i] || guard->phase_end[i] < previous)
			return 0;
		previous = guard->phase_end[i];
	}
	return 1;
}

static unsigned long long uf_cutoff(const struct uf_reset_guard *guard, enum uf_phase phase)
{
	unsigned long long end = guard->deadline;

	if (phase == UF_IDLE)
		phase = UF_WAIT_MODE;
	if (phase >= UF_WAIT_MODE && phase < UF_MAC_CONFIRMED &&
	    guard->phase_end[phase - UF_WAIT_MODE] < end)
		end = guard->phase_end[phase - UF_WAIT_MODE];
	return end;
}

static int uf_clock_confirm(const struct uf_reset_tx *tx, struct regmap *map);

/* The bench state: override selected, value 0, output enables clear. The
 * recorded image packages a RAM test without this sequence. Drop the define
 * from build_reset.sh when recording the next image.
 */
static inline bool uf_burst_held(const struct uf_reset_tx *tx)
{
#ifdef UF_PACKAGED_TEST
	(void)tx;
	return false;
#else
	return tx->tx_expected.force == UF_BEN_MODE && !(tx->tx_expected.output & UF_TX_ENABLES);
#endif
}

/* This is an additional veto, never a substitute for the external interlock.
 * No operation in this transaction owns a burst, TXDIS or LOS override.
 */
static int uf_tx_confirm(const struct uf_reset_tx *tx, struct regmap *map)
{
	const struct uf_tx_settings *expected = &tx->tx_expected;
	struct uf_tx_settings seen;
	int err = uf_tx_pair(map, uf_map_read, &seen);

	if (err)
		return err;
	if ((seen.force & UF_BEN_MODE) && !uf_burst_held(tx))
		return -EPERM;
	if (uf_burst_held(tx) && seen.force != UF_BEN_MODE)
		return -EPERM;
	if (seen.force != expected->force || seen.burst != expected->burst ||
	    seen.delay != expected->delay || seen.output != expected->output)
		return -EAGAIN;
	return 0;
}

static int uf_refresh(struct uf_reset_tx *tx, struct regmap *map,
		      const struct uf_reset_guard *guard,
		      struct uf_conditions *c)
{
	unsigned long long now = ~0ULL;
	unsigned int mode;
	int err;

	if (tx->flow.phase >= UF_WAIT_LANE) {
		err = uf_word(map, uf_map_read, UF_SDS0, &mode);
		if (err || (mode & UF_MODE_MASK) != UF_MODE_GPON)
			return err ? err : -EAGAIN;
	}
	if (tx->tx_captured) {
		err = uf_tx_confirm(tx, map);
		if (err)
			return err;
	}
	if (tx->clock_effect == UF_CLOCK_RELEASED || tx->clock_effect == UF_CLOCK_ALREADY_CLEAR ||
	    (uf_burst_held(tx) && tx->clock_effect == UF_CLOCK_KEPT)) {
		err = uf_clock_confirm(tx, map);
		if (err)
			return err;
	}
	*c = (struct uf_conditions){ 0 };
	err = guard->observe(guard->ctx, c, &now);
	if (err)
		return err;
	if (now < tx->last_time)
		return -EIO;
	if (now >= uf_cutoff(guard, tx->flow.phase))
		return -ETIMEDOUT;
	tx->last_time = now;
#ifndef UF_PACKAGED_TEST
	/* The waiver is never the observer's to give, in either sequence. */
	if (c->lane_locked > 1)
		return -EPERM;
	if (!c->lane_locked && uf_burst_held(tx))
		c->lane_locked = UF_LOCK_WAIVED;
#endif
	return uf_conditions_ok(c, tx->flow.phase);
}

static int uf_reset_read(struct uf_reset_tx *tx, const struct uf_reset_guard *guard,
			 struct uf_conditions *c, struct regmap *map,
			 unsigned int *word)
{
	int err = uf_refresh(tx, map, guard, c);

	if (err)
		return err;
	return uf_word(map, uf_map_read, UF_RESET, word);
}

/* Never retry a write or toggle reset as cleanup after a lost interlock.
 * No address, mask, timing or write value is supplied by userspace.
 */
int uf_reset_mac(struct uf_reset_tx *tx, struct regmap *map,
		 const struct uf_reset_guard *guard)
{
	struct uf_conditions c;
	struct uf_flow *f;
	struct uf_startup state;
	unsigned int word;
	bool changed = false;
	int err;

	if (!tx)
		return -EINVAL;
	f = &tx->flow;
	if (f->phase == UF_STOPPED)
		return f->error ? f->error : -EPROTO;
	if (!map || !uf_deadlines_valid(guard))
		return uf_stop(f, -EINVAL);
	if (tx->effect != UF_UNTOUCHED || f->phase != UF_WAIT_ASSERT || tx->tx_captured != 1 ||
	    (tx->clock_effect != UF_CLOCK_RELEASED && tx->clock_effect != UF_CLOCK_ALREADY_CLEAR &&
	     !(uf_burst_held(tx) && tx->clock_effect == UF_CLOCK_KEPT)) ||
	    !f->lane_attempts || f->lane_attempts >= UF_LANE_POLLS || f->attempts)
		return uf_stop(f, -EPROTO);

	err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = uf_startup_read(map, uf_map_read, &state);
	if (err || state.mode != UF_MODE_GPON)
		return uf_stop(f, err ? err : -EAGAIN);
	if (state.soft_rst)
		return uf_stop(f, -EBUSY);
	/* DONE may still reflect the previous start. The assertion readback
	 * below must show it cleared, so the later DONE is a new one. */
	if (state.rst_done && !uf_burst_held(tx))
		return uf_stop(f, -EALREADY);

	err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	tx->effect = UF_ASSERT_UNCERTAIN;
	err = regmap_update_bits_check(map, UF_RESET, UF_SOFT_RST, UF_SOFT_RST, &changed);
	if (err || !changed)
		return uf_stop(f, err ? err : -EAGAIN);
	err = uf_reset_read(tx, guard, &c, map, &word);
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_ASSERT_ACK, word);
	if (err)
		return err;
	tx->effect = UF_ASSERT_SEEN;

	/* Require a fresh, stable assertion. Do not clear a reset that has
	 * already ended, even if the first assertion read looked correct. */
	err = uf_startup_read(map, uf_map_read, &state);
	if (err || state.mode != UF_MODE_GPON || !state.soft_rst || state.rst_done)
		return uf_stop(f, err ? err : -EAGAIN);
	err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	changed = false;
	tx->effect = UF_RELEASE_UNCERTAIN;
	err = regmap_update_bits_check(map, UF_RESET, UF_SOFT_RST, 0, &changed);
	if (err || !changed)
		return uf_stop(f, err ? err : -EAGAIN);
	err = uf_reset_read(tx, guard, &c, map, &word);
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_RELEASE_ACK, word);
	if (err)
		return err;
	tx->effect = UF_RELEASE_SEEN;

	/* The release sample can already contain DONE. Count it once. */
	for (;;) {
		err = uf_step(f, &c, UF_SAMPLE, word);
		if (err)
			return err;
		if (f->phase == UF_MAC_CONFIRMED) {
			tx->effect = UF_COMPLETION_SEEN;
			return 0;
		}
		err = guard->wait(guard->ctx, uf_cutoff(guard, f->phase));
		if (!err)
			err = uf_reset_read(tx, guard, &c, map, &word);
		if (!err)
			err = uf_refresh(tx, map, guard, &c);
		if (err)
			return uf_stop(f, err);
	}
}

/* Only reachable in the isolated RAM test. The factory poll precedes
 * another conditional lane operation. It cannot establish clock safety.
 */
#define UF_LANE_STATUS 0x040e54
#define UF_LANE_FLAG   (1U << 13)

static int uf_prepared(const struct uf_reset_tx *tx, struct regmap *map)
{
	struct uf_startup s;
	int err = uf_startup_read(map, uf_map_read, &s);

	if (err)
		return err;
	if (s.mode != UF_MODE_GPON || s.soft_rst || (s.rst_done && !uf_burst_held(tx)))
		return -EAGAIN;
	return 0;
}

/* The observed off-lane baseline has the 125 MHz override selected. The
 * two factory paths clear only its selector after an early positive poll.
 * No board binding exists. The test map is the sole caller's backend.
 */
#define UF_FORCE_125    (1U << 4)
#define UF_VALUE_125    (1U << 5)
#define UF_STOP_CLOCK   (1U << 0)

static int uf_clock_word(struct regmap *map, unsigned int *out)
{
	unsigned int a, b;
	int err = uf_word(map, uf_map_read, UF_DIG00, &a);

	if (!err)
		err = uf_word(map, uf_map_read, UF_DIG00, &b);
	if (err)
		return err;
	if (a != b || (a & UF_STOP_CLOCK))
		return -EAGAIN;
	*out = a;
	return 0;
}

static int uf_clock_confirm(const struct uf_reset_tx *tx, struct regmap *map)
{
	unsigned int word;
	int err = uf_clock_word(map, &word);

	if (err)
		return err;
	return word == tx->clock_expected ? 0 : -EAGAIN;
}

static int uf_clock_handoff(struct uf_reset_tx *tx, struct regmap *map,
			    const struct uf_reset_guard *guard)
{
	struct uf_conditions c;
	unsigned int before, latest;
	bool changed = false;
	int err;

	if (tx->clock_effect != UF_CLOCK_UNCHECKED || tx->flow.phase != UF_WAIT_ASSERT ||
	    !tx->flow.lane_attempts || tx->flow.lane_attempts >= UF_LANE_POLLS)
		return -EPROTO;
	err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = uf_prepared(tx, map);
	if (!err)
		err = uf_clock_word(map, &before);
	if (err)
		return err;
	if ((before & UF_FORCE_125) && !(before & UF_VALUE_125))
		return -EAGAIN;
	if (uf_burst_held(tx)) {
		/* Only the recorded override state is known to work. */
		if (!(before & UF_FORCE_125))
			return -EAGAIN;
		tx->clock_expected = before;
		tx->clock_effect = UF_CLOCK_KEPT;
		return uf_refresh(tx, map, guard, &c);
	}
	tx->clock_expected = before & ~UF_FORCE_125;
	err = uf_prepared(tx, map);
	if (!err)
		err = uf_clock_word(map, &latest);
	if (err || latest != before)
		return err ? err : -EAGAIN;
	err = uf_refresh(tx, map, guard, &c);
	if (err)
		return err;
	if (before & UF_FORCE_125) {
		tx->clock_effect = UF_CLOCK_UNCERTAIN;
		err = regmap_update_bits_check(map, UF_DIG00, UF_FORCE_125, 0, &changed);
		if (err || !changed)
			return err ? err : -EAGAIN;
	}
	err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = uf_clock_confirm(tx, map);
	if (!err)
		err = uf_prepared(tx, map);
	if (err)
		return err;
	tx->clock_effect = (before & UF_FORCE_125) ? UF_CLOCK_RELEASED : UF_CLOCK_ALREADY_CLEAR;
	/* Include the confirmed clock in the final guard before finish(). */
	return uf_refresh(tx, map, guard, &c);
}

int uf_init_mac(struct uf_reset_tx *tx, struct regmap *map,
		const struct uf_reset_guard *guard, const struct uf_lane_ops *lane,
		struct uf_gtc *result)
{
	struct uf_conditions c;
	struct uf_startup s;
	struct uf_gtc sample;
	struct uf_flow *f;
	unsigned int value;
	int err;

	if (!tx)
		return -EINVAL;
	f = &tx->flow;
	if (f->phase == UF_STOPPED)
		return f->error ? f->error : -EPROTO;
	if (!map || !result || !uf_deadlines_valid(guard) ||
	    !lane || !lane->prepare || !lane->wait_sample ||
	    !lane->finish)
		return uf_stop(f, -EINVAL);
	if (f->phase != UF_IDLE || f->attempts || f->lane_attempts || f->error ||
	    tx->effect != UF_UNTOUCHED || tx->clock_effect != UF_CLOCK_UNCHECKED ||
	    tx->clock_expected || tx->tx_captured || tx->last_time)
		return uf_stop(f, -EPROTO);
	err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_START, 0);
	if (err)
		return err;
	err = uf_startup_read(map, uf_map_read, &s);
	if (err)
		return uf_stop(f, err);
#ifdef UF_PACKAGED_TEST
	if (s.soft_rst || s.rst_done)
		return uf_stop(f, s.soft_rst ? -EBUSY : -EALREADY);
#else
	if (s.soft_rst)
		return uf_stop(f, -EBUSY);
#endif
	/* Never take over a lane already assigned to another protocol. */
	if (s.mode != UF_MODE_GPON && s.mode != UF_MODE_OFF)
		return uf_stop(f, -EBUSY);
	err = uf_tx_pair(map, uf_map_read, &tx->tx_expected);
	if (err)
		return uf_stop(f, err);
	/* In mode OFF a completed reset can remain latched across attempts.
	 * Only the isolated, gated sequence may start there. Never use this
	 * bit as completion: uf_reset_mac still requires DONE low with the
	 * request asserted, followed by a new DONE after release. */
#ifndef UF_PACKAGED_TEST
	if (s.rst_done && (s.mode != UF_MODE_OFF || !uf_burst_held(tx)))
		return uf_stop(f, -EALREADY);
#endif
	if ((tx->tx_expected.force & UF_BEN_MODE) && !uf_burst_held(tx))
		return uf_stop(f, -EPERM);
	tx->tx_captured = 1;
	err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = lane->prepare(guard->ctx, uf_cutoff(guard, f->phase));
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = uf_prepared(tx, map);
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_MODE_OK, 0);
	if (err)
		return err;
	do {
		err = uf_refresh(tx, map, guard, &c);
		if (!err)
			err = lane->wait_sample(guard->ctx, uf_cutoff(guard, f->phase));
		if (!err)
			err = uf_refresh(tx, map, guard, &c);
		if (!err)
			err = uf_word(map, uf_map_read, UF_LANE_STATUS, &value);
		if (!err)
			err = uf_refresh(tx, map, guard, &c);
		if (err)
			return uf_stop(f, err);
		err = uf_step(f, &c, UF_LANE_SAMPLE, !!(value & UF_LANE_FLAG));
		if (err)
			return err;
	} while (f->phase == UF_WAIT_LANE);
	err = uf_clock_handoff(tx, map, guard);
	if (!err)
		err = lane->finish(guard->ctx, uf_cutoff(guard, f->phase));
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = uf_prepared(tx, map);
	if (err)
		return uf_stop(f, err);
	err = uf_reset_mac(tx, map, guard);
	if (err)
		return err;
	/* Keep the result private until mode, reset and guards agree again. */
	err = uf_refresh(tx, map, guard, &c);
	if (!err)
		err = uf_read_gtc(map, uf_map_read, &sample);
	if (!err && !sample.valid)
		err = -EAGAIN;
	if (!err)
		err = uf_startup_read(map, uf_map_read, &s);
	if (!err && (s.mode != UF_MODE_GPON || s.soft_rst || !s.rst_done))
		err = -EAGAIN;
	if (!err)
		err = uf_refresh(tx, map, guard, &c);
	if (err)
		return uf_stop(f, err);
	*result = sample;
	return 0;
}
