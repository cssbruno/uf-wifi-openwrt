// SPDX-License-Identifier: GPL-2.0-only
/* Optional line.qualify() backend. Only non-destructive reads. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"
#include "rtl9607c_receiver.h"

#define UF_RECEIVER_LOS_MASK 0x51fU
#define UF_RECEIVER_CTRL     0x1d000

static int uf_receiver_feedback_ok(const struct uf_receiver_profile *p, bool held)
{
	struct uf_receiver_feedback s = { .inhibited = ~0U };
	int err = p->sense(p->ctx, &s);

	if (err)
		return err < 0 ? err : -EIO;
	if (s.reference != 1 || s.locked != 1 || s.signal != 1 || s.alarm_clear != 1 ||
	    s.inhibited != (unsigned int)held)
		return -ENOLINK;
	return 0;
}

/* uf_irq_idle checks the gate before startup. Verify the live polarity
 * during qualification without touching either latch or delta history. */
static int uf_receiver_route(struct uf_controller *c)
{
	unsigned int ctrl;
	int err;

	if (!c->io.routed)
		return 0;
	err = uf_word(c, c->gtc.read, UF_RECEIVER_CTRL, &ctrl);
	if (err || (ctrl & 1))
		return uf_guard_trip(c, UF_TRIP_IRQ, err ? err : -EINVAL);
	return 0;
}

static int uf_receiver_ready(struct uf_controller *c)
{
	struct uf_startup s;
	int err = uf_startup_read(c, c->gtc.read, &s);

	if (err)
		return err;
	return s.mode == UF_MODE_GPON && s.rst_done && !s.soft_rst ? 0 : -ENOLINK;
}

static int uf_receiver_signal(struct uf_controller *c, const struct uf_receiver_profile *p,
			      bool reverse)
{
	unsigned int los, ds;
	int err;

	if (reverse) {
		err = uf_word(c, c->gtc.read, UF_DS_STATUS, &ds);
		if (!err)
			err = uf_word(c, c->gtc.read, UF_LOS, &los);
	} else {
		err = uf_word(c, c->gtc.read, UF_LOS, &los);
		if (!err)
			err = uf_word(c, c->gtc.read, UF_DS_STATUS, &ds);
	}
	if (err)
		return err;
	if ((ds & UF_DS_LOSS) || (los & UF_RECEIVER_LOS_MASK) != p->los_online)
		return uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	return 0;
}

static int uf_receiver_tx(struct uf_controller *c, const struct uf_tx_settings *expected)
{
	struct uf_tx_settings seen;
	int err = uf_tx_pair(c, c->gtc.read, &seen);

	if (err)
		return err;
	if (seen.force != expected->force || seen.burst != expected->burst ||
	    seen.delay != expected->delay || seen.output != expected->output)
		return -EAGAIN;
	return 0;
}

/* Never continue on a different hold state, route or activation window
 * after an owner callback, even if the returned values looked good. */
struct uf_receiver_window {
	u64 start, limit, startup;
	unsigned int irq;
	bool held, routed, running;
};

static int uf_receiver_current(struct uf_controller *c, const struct uf_receiver_window *w)
{
	u64 now = ktime_get_boottime_ns();

	if (now < w->start || now - w->start >= w->limit)
		return -ETIMEDOUT;
	if (w->startup && now >= w->startup)
		return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	if (c->io.start_deadline_ns != w->startup || c->io.hold_required != w->held ||
	    c->io.routed != w->routed || c->io.running != w->running ||
	    !c->io.watching || c->io.power_fault || c->io.trip_latched)
		return -ESTALE;
	/* Until the switch route is armed the transmitter stays inhibited.
	 * A session outside the startup window must retain its live route. */
	if (w->startup && !w->held)
		return -EPERM;
	if ((!w->startup && !w->routed) ||
	    (w->routed && (!w->running || !c->io.requested || !c->io.owns_masks ||
			   !w->irq || c->switch_irq != w->irq || c->io.line.irq != w->irq)))
		return uf_guard_trip(c, UF_TRIP_IRQ, -ENOLINK);
	return 0;
}

int uf_receiver_qualify(struct uf_controller *c, const struct uf_receiver_profile *profile)
{
	struct uf_receiver_profile p;
	struct uf_receiver_window w;
	int err;

	ASSERT_RTNL();
	if (!c || !c->gtc.read || !profile || !profile->sense || !profile->interval_ns ||
	    profile->qualified != 1 || (profile->los_online & ~UF_RECEIVER_LOS_MASK) ||
	    (profile->tx.force & ~2U) || (profile->tx.burst & ~0xf00U) ||
	    (profile->tx.delay & ~0x70U) || (profile->tx.output & (~0x7ffcU | UF_OPT_FORCED)))
		return -EINVAL;
	if ((!c->io.running && !c->io.start_deadline_ns) || !c->io.watching ||
	    c->io.power_fault || c->io.trip_latched)
		return -ENODEV;
	p = *profile;
	w = (struct uf_receiver_window){
		.start = ktime_get_boottime_ns(), .limit = p.interval_ns,
		.startup = c->io.start_deadline_ns, .held = c->io.hold_required,
		.irq = c->switch_irq, .routed = c->io.routed, .running = c->io.running,
	};
	err = uf_receiver_current(c, &w);
	if (!err)
		err = uf_receiver_feedback_ok(&p, w.held);
	if (!err)
		err = uf_receiver_current(c, &w);
	if (!err)
		err = uf_receiver_route(c);
	if (!err)
		err = uf_receiver_ready(c);
	if (!err)
		err = uf_receiver_signal(c, &p, false);
	if (!err)
		err = uf_receiver_tx(c, &p.tx);
	if (!err)
		err = uf_receiver_signal(c, &p, true);
	if (!err)
		err = uf_receiver_ready(c);
	if (!err)
		err = uf_receiver_route(c);
	if (!err)
		err = uf_receiver_current(c, &w);
	if (!err)
		err = uf_receiver_feedback_ok(&p, w.held);
	return err ? err : uf_receiver_current(c, &w);
}
