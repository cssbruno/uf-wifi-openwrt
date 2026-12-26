// SPDX-License-Identifier: GPL-2.0-only
/* Optional session owner. It never touches a register. Light, supply and
 * isolation stay with the controller, which stops the line on its own. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/workqueue.h>
#include "rtl9607c_session.h"

#define UF_SESSION_POLL_MS 200U

static bool uf_session_barred(const struct uf_controller *c)
{
	return c->io.power_fault || c->net.bank.blocked || c->fabric.owned;
}

static u32 uf_session_end(struct uf_session *s, int err)
{
	WRITE_ONCE(s->wanted, false);
	s->phase = UF_S_IDLE;
	s->last = err;
	netdev_err(s->c->net.pon, "Optical session ended (%d), a new order is required\n", err);
	return 0;
}

/* An everyday interruption, which may start again soon. Judge the cause of
 * this attempt only. A trip kept from an earlier one says nothing about it.
 * A line that ran and stopped without a cause of its own met a disturbed
 * message or queue. A receive ring or reply still draining is refused before
 * the supply is touched, so it may wait like a lost signal. */
static bool uf_session_brief(const struct uf_session *s, int err)
{
	const struct uf_controller *c = s->c;

	if (c->io.trips != s->trips)
		return s->cfg.retry & BIT(c->io.last_trip);
	if (s->phase == UF_S_RUN)
		return true;
	/* The light went away between two checks of a start. */
	if (s->phase == UF_S_ATTACHED && (err == -ENOLINK || err == -EAGAIN))
		return true;
	return s->phase == UF_S_WAIT && !c->net.conduit && (err == -EBUSY || err == -EINPROGRESS);
}

static u32 uf_session_failed(struct uf_session *s, int err)
{
	const struct uf_session_policy *p = &s->cfg;
	bool brief = uf_session_brief(s, err);
	u64 wait;

	/* Before the detach, which can add a trip of its own. */
	WRITE_ONCE(s->cause, s->c->io.trips != s->trips ? s->c->io.last_trip : UF_TRIP_NONE);
	if (s->c->net.conduit)
		s->c->detach(s->c);
	/* Only now is the result of the shutdown known. The line is confirmed
	 * dark, so any cause may start again, but a fault only after a rest. */
	if (s->attempts >= p->limit || uf_session_barred(s->c))
		return uf_session_end(s, err);
	if (brief)
		wait = min_t(u64, (u64)p->first_ms << min(s->attempts, 16U), p->max_ms);
	else	/* A day without light does not make the first fault worse. */
		wait = min_t(u64, (u64)p->rest_first_ms << min(s->faults, 16U), p->rest_max_ms);
	s->faults += !brief;
	s->attempts++;
	s->phase = UF_S_WAIT;
	return wait;
}

/* One step under RTNL. Returns the time to the next one, zero for none. */
static u32 uf_session_step(struct uf_session *s)
{
	struct uf_controller *c = s->c;
	u64 now = ktime_get_boottime_ns();
	int err;

	switch (s->phase) {
	case UF_S_WAIT:
		if (c->net.conduit || uf_session_barred(c))
			return uf_session_end(s, -EBUSY);
		s->trips = c->io.trips;
		err = s->attach(s);
		if (!err && !c->net.conduit)
			err = -ENODEV;
		/* start() has to come before the startup limit expires. */
		if (!err && s->cfg.lock_ms >= c->io.line.startup_timeout_ms)
			err = -EINVAL;
		if (err)
			return uf_session_failed(s, err);
		s->phase = UF_S_ATTACHED;
		return s->cfg.lock_ms;
	case UF_S_ATTACHED:
		if (!c->net.conduit)
			return uf_session_end(s, -ENODEV);
		s->epoch = max(s->epoch, (u64)c->gtc.epoch) + 1;
		err = c->start(c, s->epoch);
		if (err)
			return uf_session_failed(s, err);
		s->phase = UF_S_RUN;
		s->since_ns = 0;
		break;
	case UF_S_RUN:
		/* Someone detached the line. That was a decision, not a loss. */
		if (!c->net.conduit || c->gtc.epoch != s->epoch)
			return uf_session_end(s, -ENODEV);
		if (!c->io.running)
			return uf_session_failed(s, -ENOLINK);
		/* A late poll says nothing about time in operation before it.
		 * Count stability from the first observation in O5. */
		if (c->state.phase != UF_OPERATION)
			s->since_ns = 0;
		else if (!s->since_ns)
			s->since_ns = now;
		else if (now - s->since_ns >= (u64)s->cfg.stable_ms * NSEC_PER_MSEC)
			s->attempts = s->faults = 0;
		break;
	default:
		return uf_session_end(s, -EINVAL);
	}
	return min(s->cfg.stable_ms, UF_SESSION_POLL_MS);
}

/* The order is withdrawn under RTNL with a synchronous cancel, so never
 * block on RTNL here. */
static void uf_session_work(struct work_struct *work)
{
	struct uf_session *s = container_of(to_delayed_work(work), struct uf_session, work);
	u32 wait = 0;

	if (!uf_rtnl_poll(s->c, &s->wanted)) {
		if (READ_ONCE(s->wanted))
			schedule_delayed_work(&s->work, 1);
		return;
	}
	if (s->wanted)
		wait = uf_session_step(s);
	if (wait)
		schedule_delayed_work(&s->work, msecs_to_jiffies(wait));
	rtnl_unlock();
}

int uf_session_init(struct uf_session *s)
{
	const struct uf_session_policy *p = &s->cfg;

	if (!s->c || !s->attach || !p->retry || (p->retry & ~UF_SESSION_CAUSES) || !p->lock_ms ||
	    !p->first_ms || p->max_ms < p->first_ms || p->rest_first_ms < p->first_ms ||
	    p->rest_max_ms < p->rest_first_ms || !p->stable_ms || !p->limit)
		return -EINVAL;
	INIT_DELAYED_WORK(&s->work, uf_session_work);
	s->phase = UF_S_IDLE;
	s->epoch = 0;
	s->last = 0;
	s->cause = UF_TRIP_NONE;
	s->wanted = false;
	return 0;
}

int uf_session_order(struct uf_session *s, bool up)
{
	struct uf_controller *c = s->c;

	ASSERT_RTNL();
	if (!up) {
		WRITE_ONCE(s->wanted, false);
		cancel_delayed_work_sync(&s->work);
		if (s->phase != UF_S_IDLE && c->net.conduit)
			c->detach(c);
		s->phase = UF_S_IDLE;
		s->last = 0;
		return 0;
	}
	if (s->wanted)
		return -EALREADY;
	if (uf_session_barred(c))
		return -EIO;
	if (c->net.conduit)
		return -EBUSY;
	s->attempts = s->faults = 0;
	s->last = 0;
	s->cause = UF_TRIP_NONE;
	s->phase = UF_S_WAIT;
	WRITE_ONCE(s->wanted, true);
	schedule_delayed_work(&s->work, 0);
	return 0;
}
