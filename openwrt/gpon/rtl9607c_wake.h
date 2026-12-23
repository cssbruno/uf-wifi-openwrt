/* SPDX-License-Identifier: GPL-2.0-only */
/* Minimal GPON MAC wake test. Two fields only: the lane 0 mode and SOFT_RST.
 * It never writes the burst override, optical pins, clock override, analog
 * page, SerDes reset or switch reset. The same code runs on the host against
 * a register model and in the separate RAM-only wake image.
 */
#ifndef UF_RTL9607C_WAKE_H
#define UF_RTL9607C_WAKE_H
#include "rtl9607c_gpon.h"

#define UF_WAKE_IRQ_MASK   0x01d00c
#define UF_WAKE_LANE_FLAG  0x040e54	/* FEP_V2ANALOG, bit 13. Observed only. */
#define UF_WAKE_BIST       0x700280
#define UF_WAKE_SILENT     0xca0eca0fU	/* Fixed word from a MAC held in reset */
#define UF_WAKE_CLOCK_BITS 0xfffU
#define UF_WAKE_OVERRIDE   0x31U	/* force125, its value and stop */
#define UF_WAKE_BURST      0xd00U	/* Sync, power-down and silent start */
#define UF_WAKE_DELAY      0x40U

enum uf_wake_step {
	UF_WAKE_CHECK, UF_WAKE_LANE, UF_WAKE_ASSERT, UF_WAKE_RELEASE,
	UF_WAKE_POLL, UF_WAKE_READ, UF_WAKE_COMPLETE
};

struct uf_wake_ops {
	uf_read_fn read;
	int (*update)(void *ctx, unsigned int reg, unsigned int mask, unsigned int value);
	void (*settle)(void *ctx);
	/* Sleep between polls. Return -ETIMEDOUT once the deadline has passed. */
	int (*wait)(void *ctx);
};

struct uf_wake_report {
	enum uf_wake_step step;		/* Last step entered */
	int error, restore_error;	/* Test result and lane shutdown result */
	unsigned int touched;		/* A write was attempted */
	unsigned int assert_seen, polls, done;
	/* Raw reset words after the lane change, the request and the release. */
	unsigned int lane_reset, assert_reset, release_reset;
	unsigned int early_state;	/* ONU state before the reset request */
	unsigned int flag_before, flag_after;
	unsigned int link_before, link_after;
	unsigned int bist, state_word;
	struct uf_gtc gtc;
};

struct uf_wake_base {
	struct uf_tx_settings tx;
	unsigned int clock;
};

/* The burst override must stay selected with value 0. Any drift in the
 * transmitter fields, clock word or switch interrupt mask ends the test.
 */
static inline int uf_wake_guard(void *ctx, const struct uf_wake_ops *ops,
				const struct uf_wake_base *base, unsigned int mode,
				struct uf_startup *s)
{
	struct uf_tx_settings tx;
	unsigned int word;
	int err = uf_startup_read(ctx, ops->read, s);

	if (err)
		return err;
	if (s->mode != mode)
		return -EPROTO;
	err = uf_tx_pair(ctx, ops->read, &tx);
	if (err)
		return err;
	if (tx.force != base->tx.force || tx.burst != base->tx.burst ||
	    tx.delay != base->tx.delay || tx.output != base->tx.output)
		return -EPERM;
	err = uf_word(ctx, ops->read, UF_DIG00, &word);
	if (err)
		return err;
	if ((word & UF_WAKE_CLOCK_BITS) != base->clock)
		return -EPERM;
	err = uf_word(ctx, ops->read, UF_WAKE_IRQ_MASK, &word);
	if (err)
		return err;
	return word ? -EBUSY : 0;
}

/* Accept only the idle state recorded on the bench. */
static inline int uf_wake_baseline(void *ctx, const struct uf_wake_ops *ops,
				   struct uf_wake_base *base, struct uf_wake_report *r)
{
	struct uf_startup s;
	struct uf_switch ports;
	int err = uf_tx_pair(ctx, ops->read, &base->tx);

	if (err)
		return err;
	if (base->tx.force != UF_BEN_MODE || base->tx.burst != UF_WAKE_BURST ||
	    base->tx.delay != UF_WAKE_DELAY || base->tx.output)
		return -EPERM;
	err = uf_word(ctx, ops->read, UF_DIG00, &base->clock);
	if (err)
		return err;
	base->clock &= UF_WAKE_CLOCK_BITS;
	if ((base->clock & UF_WAKE_OVERRIDE) != 0x30)
		return -EPERM;
	err = uf_wake_guard(ctx, ops, base, UF_MODE_OFF, &s);
	if (err)
		return err;
	if (s.soft_rst || s.rst_done)
		return -EALREADY;
	err = uf_read_switch(ctx, ops->read, &ports);
	if (!err)
		r->link_before = ports.link;
	return err;
}

static inline int uf_wake_flag(void *ctx, const struct uf_wake_ops *ops, unsigned int *out)
{
	unsigned int word;
	int err = uf_word(ctx, ops->read, UF_WAKE_LANE_FLAG, &word);

	if (!err)
		*out = (word >> 13) & 1;
	return err;
}

static inline int uf_wake_steps(void *ctx, const struct uf_wake_ops *ops,
				const struct uf_wake_base *base, struct uf_wake_report *r)
{
	struct uf_startup s;
	unsigned int word;
	int err;

	r->step = UF_WAKE_LANE;
	r->touched = 1;
	err = ops->update(ctx, UF_SDS0, UF_MODE_MASK, UF_MODE_GPON);
	if (err)
		return err;
	ops->settle(ctx);
	err = uf_wake_guard(ctx, ops, base, UF_MODE_GPON, &s);
	if (!err)
		err = uf_wake_flag(ctx, ops, &r->flag_before);
	if (!err)
		err = uf_word(ctx, ops->read, UF_RESET, &r->lane_reset);
	if (err)
		return err;
	if (r->lane_reset & UF_SOFT_RST)
		return -EALREADY;
	/* RST_DONE may already follow the lane. Record the MAC state, then
	 * continue with the reset request.
	 */
	if (r->lane_reset & UF_RST_DONE) {
		err = uf_word(ctx, ops->read, UF_STATE, &r->early_state);
		if (err)
			return err;
	}

	/* A self-clearing request may already read back as zero. */
	r->step = UF_WAKE_ASSERT;
	err = ops->update(ctx, UF_RESET, UF_SOFT_RST, UF_SOFT_RST);
	if (!err)
		err = uf_word(ctx, ops->read, UF_RESET, &word);
	if (err)
		return err;
	r->assert_reset = word;
	r->assert_seen = word & UF_SOFT_RST;

	r->step = UF_WAKE_RELEASE;
	err = ops->update(ctx, UF_RESET, UF_SOFT_RST, 0);
	if (!err)
		err = uf_word(ctx, ops->read, UF_RESET, &word);
	if (err)
		return err;
	r->release_reset = word;
	if (word & UF_SOFT_RST)
		return -EIO;

	r->step = UF_WAKE_POLL;
	for (;;) {
		r->polls++;
		if (word & UF_RST_DONE)
			break;
		err = ops->wait(ctx);
		if (!err)
			err = uf_word(ctx, ops->read, UF_RESET, &word);
		if (err)
			return err;
	}
	r->done = 1;

	r->step = UF_WAKE_READ;
	err = uf_wake_guard(ctx, ops, base, UF_MODE_GPON, &s);
	if (!err)
		err = uf_wake_flag(ctx, ops, &r->flag_after);
	if (!err)
		err = uf_word(ctx, ops->read, UF_WAKE_BIST, &r->bist);
	if (!err)
		err = uf_word(ctx, ops->read, UF_STATE, &r->state_word);
	if (err)
		return err;
	if (r->state_word == UF_WAKE_SILENT)
		return -ENXIO;
	err = uf_read_gtc(ctx, ops->read, &r->gtc);
	if (err)
		return err;
	if (!r->gtc.valid)
		return -EAGAIN;
	r->step = UF_WAKE_COMPLETE;
	return 0;
}

/* Runs after every attempted write. One update per field, no retries. */
static inline int uf_wake_restore(void *ctx, const struct uf_wake_ops *ops,
				  const struct uf_wake_base *base, struct uf_wake_report *r)
{
	struct uf_startup s;
	struct uf_switch ports;
	int reset = 0, lane, err;

	/* Release a reset that was requested but never cleared. */
	if (r->step == UF_WAKE_ASSERT)
		reset = ops->update(ctx, UF_RESET, UF_SOFT_RST, 0);
	lane = ops->update(ctx, UF_SDS0, UF_MODE_MASK, UF_MODE_OFF);
	ops->settle(ctx);
	err = uf_wake_guard(ctx, ops, base, UF_MODE_OFF, &s);
	if (!err && s.soft_rst)
		err = -EIO;
	if (!err)
		err = uf_read_switch(ctx, ops->read, &ports);
	if (!err)
		r->link_after = ports.link;
	return lane ? lane : reset ? reset : err;
}

static inline int uf_wake_run(void *ctx, const struct uf_wake_ops *ops,
			      struct uf_wake_report *r)
{
	struct uf_wake_base base;

	*r = (struct uf_wake_report){ .step = UF_WAKE_CHECK };
	r->error = uf_wake_baseline(ctx, ops, &base, r);
	if (r->error)
		return r->error;
	r->error = uf_wake_steps(ctx, ops, &base, r);
	r->restore_error = uf_wake_restore(ctx, ops, &base, r);
	return r->error ? r->error : r->restore_error;
}
#endif
