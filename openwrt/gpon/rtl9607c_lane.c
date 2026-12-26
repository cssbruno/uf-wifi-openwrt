// SPDX-License-Identifier: GPL-2.0-only
/* Optional controller adapter. No device binding or board timings. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/regmap.h>
#include "rtl9607c_controller.h"
#define UF_MAC_STARTUP
#include "rtl9607c_mac.h"
#include "rtl9607c_lane.h"

struct uf_lane_window {
	struct uf_controller *ctl;
	struct uf_reset_guard owner;
	struct uf_lane_ops ops;
	u64 start_end;
};

/* The startup watchdog also takes RTNL. It cannot interrupt a reset.
 * Sample its original bound and the controller's independent feedback
 * inside the writer, including after owner callbacks. Never renew it. */
static int uf_lane_hold(struct uf_lane_window *w)
{
	struct uf_controller *c = w->ctl;
	struct uf_rxtx *io = &c->io;
	u64 now = ktime_get_boottime_ns();
	int err;

	if (!io->watching || !io->hold_required || io->trip_latched || io->power_fault ||
	    !io->monitor.inhibited || !io->line.powered || io->running || io->requested ||
	    io->routed || io->staged || c->fabric.owned)
		return -EPERM;
	if (!w->start_end || now >= w->start_end || now >= io->start_deadline_ns)
		return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	if (io->start_deadline_ns != w->start_end)
		return -ESTALE;
	err = io->monitor.inhibited(io->monitor.ctx);
	if (err)
		return uf_guard_trip(c, UF_TRIP_INHIBIT, err);
	err = uf_optics_supply(c);
	if (err)
		return err;
	if (io->start_deadline_ns != w->start_end)
		return -ESTALE;
	return 0;
}

static int uf_lane_observe(void *ctx, struct uf_conditions *out, u64 *now)
{
	struct uf_lane_window *w = ctx;
	u64 before, after, stamp = 0;
	int err = uf_lane_hold(w);

	if (err)
		return err;
	before = ktime_get_boottime_ns();
	if (before >= w->start_end)
		return -ETIMEDOUT;
	err = w->owner.observe(w->owner.ctx, out, &stamp);
	if (err)
		return err < 0 ? err : -EIO;
	after = ktime_get_boottime_ns();
	if (stamp < before || stamp > after)
		return -EIO;
	err = uf_lane_hold(w);
	if (err)
		return err;
	/* Include the last feedback latency in the writer's phase cutoff. */
	*now = ktime_get_boottime_ns();
	return 0;
}

static int uf_lane_call(struct uf_lane_window *w, u64 end, int (*fn)(void *, u64))
{
	int err = uf_lane_hold(w);

	if (err)
		return err;
	if (ktime_get_boottime_ns() >= end)
		return -ETIMEDOUT;
	err = fn(w->owner.ctx, end);
	if (err)
		return err < 0 ? err : -EIO;
	err = uf_lane_hold(w);
	if (err)
		return err;
	return ktime_get_boottime_ns() < end ? 0 : -ETIMEDOUT;
}

static int uf_lane_select(void *ctx, u64 end)
{
	struct uf_lane_window *w = ctx;

	return uf_lane_call(w, end, w->ops.prepare);
}

static int uf_lane_sample(void *ctx, u64 end)
{
	struct uf_lane_window *w = ctx;

	return uf_lane_call(w, end, w->ops.wait_sample);
}

static int uf_lane_finish(void *ctx, u64 end)
{
	struct uf_lane_window *w = ctx;

	return uf_lane_call(w, end, w->ops.finish);
}

static int uf_lane_wait(void *ctx, u64 end)
{
	struct uf_lane_window *w = ctx;

	return uf_lane_call(w, end, w->owner.wait);
}

/* The register side of the steps after the reset, under the same window. */
struct uf_lane_bus {
	struct uf_lane_window *window;
	struct regmap *map;
	unsigned int reg, seen;		/* the last reading, to name a refusal */
};

static int uf_lane_bus_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_lane_bus *b = ctx;

	int err = regmap_read(b->map, reg, value);

	b->reg = reg;
	b->seen = err ? 0 : *value;
	return err;
}

static int uf_lane_bus_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_lane_bus *b = ctx;
	bool changed = false;

	return regmap_update_bits_check(b->map, reg, mask, value, &changed);
}

static int uf_lane_bus_write(void *ctx, unsigned int reg, unsigned int value)
{
	struct uf_lane_bus *b = ctx;

	return regmap_write(b->map, reg, value);
}

static int uf_lane_bus_hold(void *ctx)
{
	struct uf_lane_bus *b = ctx;

	return uf_lane_hold(b->window);
}

/* The factory polls the ready flag of the lane for up to 200 ms before it
 * frees the clock. Without the flag it keeps the forced clock, and the
 * checks before any transmission here refuse that clock. So a lane that
 * never gets ready counts as a missing signal, and the session may retry. */
#define UF_LANE_READY_NS	(200 * NSEC_PER_MSEC)

static int uf_lane_ready(struct uf_lane_bus *b, u64 end)
{
	u64 start = ktime_get_boottime_ns();
	unsigned int word;
	int err;

	for (;;) {
		err = uf_word(b, uf_lane_bus_read, UF_MAC_LANE, &word);
		if (err)
			return err;
		if (ktime_get_boottime_ns() - start >= UF_LANE_READY_NS)
			return -ETIMEDOUT;
		if (word & UF_MAC_LANE_UP)
			return 0;
		err = uf_lane_sample(b->window, end);
		if (err)
			return err;
	}
}

/* The loss that preceded the first frame is latched. Discard it once the
 * level is clear, and then ask for the level again. */
static int uf_lane_frames(struct uf_lane_bus *b, u64 end)
{
	unsigned int good = 0, word;
	int err;

	do {
		err = uf_lane_sample(b->window, end);
		if (!err)
			err = uf_word(b, uf_lane_bus_read, UF_DS_STATUS, &word);
		if (!err && (word & (UF_DS_LOSS | UF_DS_LOM))) {
			good = 0;
		} else if (!err && !good++) {
			err = uf_word(b, uf_lane_bus_read, UF_DS_DELTA, &word);
			/* Nor may a burst alarm from the set-up count later. */
			if (!err)
				err = uf_word(b, uf_lane_bus_read, UF_US_DELTA, &word);
		}
	} while (!err && good < 3);
	return err;
}

static int uf_lane_configure(struct uf_lane_window *w, struct regmap *map, u64 end)
{
	static const struct uf_mac_ops ops = {
		.read = uf_lane_bus_read, .update = uf_lane_bus_update,
		.write = uf_lane_bus_write, .hold = uf_lane_bus_hold,
	};
	struct uf_lane_bus b = { .window = w, .map = map };
	int err = uf_mac_setup(&b, &ops);

	if (err) {
		netdev_err(w->ctl->net.pon, "PON MAC setting refused at %06x, reads %08x: %d\n",
			   b.reg, b.seen, err);
		return err;
	}
	err = uf_lane_ready(&b, end);
	if (!err)
		err = uf_mac_release(&b, &ops);
	if (!err)
		err = uf_lane_frames(&b, end);
	/* The ready flag can also go away again before the clock is freed. */
	if ((err == -ETIMEDOUT || err == -ENOLINK) && !w->ctl->io.trip_latched)
		return uf_guard_trip(w->ctl, UF_TRIP_SIGNAL, -ENOLINK);
	return err ?: uf_mac_standby(&b, &ops);
}

int uf_lane_prepare(struct uf_controller *c, struct regmap *map,
		    struct uf_reset_tx *tx, const struct uf_reset_guard *guard,
		    const struct uf_lane_ops *ops)
{
	static const struct uf_lane_ops guarded = {
		.prepare = uf_lane_select, .wait_sample = uf_lane_sample, .finish = uf_lane_finish,
	};
	struct uf_lane_window window;
	struct uf_reset_guard policy;
	struct uf_gtc sample;
	int err;

	ASSERT_RTNL();
	if (!c || !map || !tx || !guard || !guard->observe || !guard->wait ||
	    !ops || !ops->prepare || !ops->wait_sample || !ops->finish)
		return -EINVAL;
	window = (struct uf_lane_window){
		.ctl = c, .owner = *guard, .ops = *ops, .start_end = c->io.start_deadline_ns,
	};
	policy = *guard;
	policy.ctx = &window;
	policy.observe = uf_lane_observe;
	policy.wait = uf_lane_wait;
	if (window.start_end < policy.deadline)
		policy.deadline = window.start_end;
	err = uf_init_mac(tx, map, &policy, &guarded, &sample);
	/* The same missing signal, seen before the clock was handed over. */
	if (err == -ETIMEDOUT && tx->flow.lane_attempts &&
	    tx->clock_effect == UF_CLOCK_UNCHECKED && !c->io.trip_latched)
		return uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	if (err)
		return err;
	/* Raw LOS flags include polarity and enable bits. The board's
	 * qualify() and the GTC check still have to approve the signal. */
	if (tx->effect != UF_COMPLETION_SEEN || !sample.valid || !sample.ready ||
	    (sample.state != UF_INITIAL && sample.state != UF_STANDBY))
		return uf_stop(&tx->flow, -ENOLINK);
	err = uf_lane_configure(&window, map, policy.deadline);
	return err ? uf_stop(&tx->flow, err) : 0;
}
