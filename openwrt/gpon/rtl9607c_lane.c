// SPDX-License-Identifier: GPL-2.0-only
/* Optional controller adapter. No device binding or board timings. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"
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
	if (err)
		return err;
	/* Raw LOS flags include polarity and enable bits. The board's
	 * qualify() and the GTC check still have to approve the signal. */
	if (tx->effect != UF_COMPLETION_SEEN || !sample.valid || !sample.ready ||
	    sample.state != UF_STANDBY)
		return uf_stop(&tx->flow, -ENOLINK);
	return 0;
}
