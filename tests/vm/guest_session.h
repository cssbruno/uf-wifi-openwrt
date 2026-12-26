/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. The optional session owner with the real worker,
 * controller and stop path. The light and the supply are virtual. */
#include "rtl9607c_session.h"

static struct uf_session guest_session;

static int guest_session_attach(struct uf_session *s)
{
	int err;

	guest_attach_only = true;
	err = auto_begin(0);
	guest_attach_only = false;
	return err;
}

/* The worker needs RTNL, which the caller holds. */
static bool session_wait(enum uf_session_phase phase, u64 above)
{
	unsigned int i;

	for (i = 0; i < 4000; i++) {
		if (guest_session.phase == phase && ctl->gtc.epoch > above)
			return true;
		rtnl_unlock();
		usleep_range(1000, 2000);
		rtnl_lock();
	}
	return false;
}

static int session_restarts(void)
{
	struct uf_session *s = &guest_session;
	unsigned int step = 0, enables, trips = ctl->io.trips, i;
	u64 epoch;

	ctl->detach(ctl);
	*s = (struct uf_session){
		.c = ctl, .attach = guest_session_attach,
		.cfg = { .retry = BIT(UF_TRIP_SIGNAL), .lock_ms = 5, .first_ms = 10,
			 .max_ms = 40, .rest_first_ms = 50, .rest_max_ms = 200, .stable_ms = 50, .limit = 200 },
	};
	enables = lane.enables;
	epoch = ctl->gtc.epoch;
	/* Nothing before the order, and one session after it. */
	if (uf_session_init(s))
		return -EINVAL;
	if (session_wait(UF_S_IDLE, epoch) || lane.enables != enables || uf_session_order(s, true) ||
	    uf_session_order(s, true) != -EALREADY || !session_wait(UF_S_RUN, epoch) ||
	    !ctl->io.running || ctl->state.phase != UF_STANDBY || lane.enables != enables + 1 ||
	    ctl->io.trips != trips)
		goto out;
	step++;
	/* The light goes and stays away. Every attempt ends dark. */
	epoch = ctl->gtc.epoch;
	enables = lane.enables;
	alarm_bits = 1;
	if (deliver(1, 0) || ctl->io.running || !line.held || lane.supply ||
	    ctl->io.last_trip != UF_TRIP_SIGNAL)
		goto out;
	step++;
	for (i = 0; i < 4000 && lane.enables < enables + 3; i++) {
		rtnl_unlock();
		usleep_range(1000, 2000);
		rtnl_lock();
		if (ctl->io.running || (!line.held && lane.supply))
			goto out;
	}
	if (lane.enables < enables + 3 || !s->wanted || ctl->gtc.epoch != epoch || ctl->io.last_trip != UF_TRIP_SIGNAL)
		goto out;
	step++;
	alarm_bits = 0;
	if (!session_wait(UF_S_RUN, epoch) || !ctl->io.running || ctl->state.phase != UF_STANDBY)
		goto out;
	/* After light outside its burst the line goes dark, rests and starts
	 * again by itself. */
	step++;
	enables = lane.enables;
	epoch = ctl->gtc.epoch;
	if (deliver(0x400, 0x100) || ctl->io.last_trip != UF_TRIP_BURST || !session_wait(UF_S_WAIT, 0) ||
	    !s->wanted || ctl->net.conduit || lane.supply || !line.held || lane.enables != enables)
		goto out;
	step++;
	if (!session_wait(UF_S_RUN, epoch) || lane.enables != enables + 1 || uf_session_order(s, false))
		goto out;
	enables++;
	/* Withdrawing detaches a running line and leaves no work behind. */
	step++;
	epoch = ctl->gtc.epoch;
	if (uf_session_order(s, true) || !session_wait(UF_S_RUN, epoch) || lane.enables != enables + 1 ||
	    uf_session_order(s, false) || ctl->net.conduit || ctl->io.running || lane.supply ||
	    !line.held || delayed_work_pending(&s->work) || ctl->io.power_fault)
		goto out;
	pr_info("Guest session owner: one start per order, dark restarts without light and after a burst alarm\n");
	return 0;
out:
	alarm_bits = 0;
	uf_session_order(s, false);
	pr_err("Guest session owner failed at step %u: phase %u, last %d, trip %u, enables %u\n",
	       step, s->phase, s->last, ctl->io.last_trip, lane.enables);
	return -EPROTO;
}
