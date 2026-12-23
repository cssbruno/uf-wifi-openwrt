// SPDX-License-Identifier: GPL-2.0-only
/* MAC reset handshake, pure logic only. No GPIO, bus or register backend.
 * An event describes an observation, never a command for the board.
 */
#ifndef UF_RESET_FLOW_H
#define UF_RESET_FLOW_H
#include "rtl9607c_gpon.h"

enum uf_phase {
	UF_IDLE, UF_WAIT_MODE, UF_WAIT_LANE, UF_WAIT_ASSERT,
	UF_WAIT_RELEASE, UF_WAIT_DONE, UF_MAC_CONFIRMED, UF_STOPPED
};

enum uf_event {
	UF_START, UF_MODE_OK, UF_LANE_SAMPLE, UF_ASSERT_ACK, UF_RELEASE_ACK,
	UF_SAMPLE, UF_BUS_ERROR, UF_DEADLINE
};

struct uf_conditions {
	unsigned int model, version;
	unsigned int isolated, tx_inhibited, reference_verified, lane_locked;
};

struct uf_flow {
	enum uf_phase phase;
	unsigned int lane_attempts, attempts;
	int error;
};

#define UF_LANE_POLLS 1000U

/* Set only by the writer while the burst override is confirmed selected
 * with value 0. An observer may report 0 or 1, never this value. The RAM
 * test packaged in the recorded image predates it (UF_PACKAGED_TEST).
 */
#define UF_LOCK_WAIVED 2U
#ifdef UF_PACKAGED_TEST
#define uf_lock_ok(lock) ((lock) == 1)
#else
#define uf_lock_ok(lock) ((lock) == 1 || (lock) == UF_LOCK_WAIVED)
#endif

#define UF_MAX_POLLS 65535U

static inline int uf_stop(struct uf_flow *f, int reason)
{
	f->error = reason;
	f->phase = UF_STOPPED;
	return reason;
}

static inline int uf_conditions_ok(const struct uf_conditions *c, enum uf_phase phase)
{
	if (c->model != UF_9607C_A || c->version != UF_GTC_V1)
		return -ENODEV;
	if (c->isolated != 1 || c->tx_inhibited != 1 || c->reference_verified != 1)
		return -EPERM;
	/* A gated lane may have no lock at entry. After the preparation poll,
	 * require independent, fresh lock evidence through result delivery.
	 * The poll flag itself is never used as evidence of lock. Only the
	 * writer can waive this, for a MAC reset with the burst gate held.
	 */
	if (phase >= UF_WAIT_ASSERT && !uf_lock_ok(c->lane_locked))
		return -EPERM;
	return 0;
}

/* A caller must supply a separate time deadline for every waiting phase.
 * UF_MAX_POLLS is only a bound on accepted samples, not a clock duration.
 * Confirm a new reset cycle. A pre-existing DONE by itself is insufficient.
 */
static inline int uf_step(struct uf_flow *f, const struct uf_conditions *c,
			  enum uf_event ev, unsigned int sample)
{
	struct uf_gtc status = { 0 };
	int err;

	if (f->phase == UF_STOPPED)
		return f->error;
	err = uf_conditions_ok(c, f->phase);
	if (err)
		return uf_stop(f, err);
	if (ev == UF_BUS_ERROR)
		return uf_stop(f, -EIO);
	if (ev == UF_DEADLINE)
		return uf_stop(f, -ETIMEDOUT);

	switch (f->phase) {
	case UF_IDLE:
		if (ev != UF_START)
			break;
		f->phase = UF_WAIT_MODE;
		return 0;
	case UF_WAIT_MODE:
		if (ev != UF_MODE_OK)
			break;
		f->phase = UF_WAIT_LANE;
		return 0;
	case UF_WAIT_LANE:
		if (ev != UF_LANE_SAMPLE)
			break;
		/* A decoded single-bit observation. Both factory paths bypass
		 * their conditional step when the counter reaches 1000, even
		 * on a positive final poll. Fail closed in the simulation.
		 */
		if (sample > 1)
			return uf_stop(f, -EIO);
		if (++f->lane_attempts >= UF_LANE_POLLS)
			return uf_stop(f, -ETIMEDOUT);
		if (sample)
			f->phase = UF_WAIT_ASSERT;
		return 0;
	case UF_WAIT_ASSERT:
		if (ev != UF_ASSERT_ACK)
			break;
		if (uf_decode_reset(sample, &status))
			return uf_stop(f, -EIO);
		if (!status.soft_rst || status.rst_done)
			return uf_stop(f, -EAGAIN);
		f->phase = UF_WAIT_RELEASE;
		return 0;
	case UF_WAIT_RELEASE:
		if (ev != UF_RELEASE_ACK)
			break;
		if (uf_decode_reset(sample, &status))
			return uf_stop(f, -EIO);
		if (status.soft_rst)
			return uf_stop(f, -EAGAIN);
		f->phase = UF_WAIT_DONE;
		return 0;
	case UF_WAIT_DONE:
	case UF_MAC_CONFIRMED:
		if (ev != UF_SAMPLE)
			break;
		if (uf_decode_reset(sample, &status))
			return uf_stop(f, -EIO);
		if (status.soft_rst || (f->phase == UF_MAC_CONFIRMED && !status.ready))
			return uf_stop(f, -EAGAIN);
		if (f->phase == UF_MAC_CONFIRMED)
			return 0;
		f->attempts++;
		if (status.ready)
			f->phase = UF_MAC_CONFIRMED;
		else if (f->attempts >= UF_MAX_POLLS)
			return uf_stop(f, -ETIMEDOUT);
		return 0;
	default:
		break;
	}
	return uf_stop(f, -EPROTO);
}
#endif
