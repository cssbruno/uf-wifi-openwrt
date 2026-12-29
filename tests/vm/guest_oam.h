/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. Port encryption and error reports through the real
 * controller, its tables and its delayed worker. guest_keys.h records the
 * replies. The error counter is a variable, never a real fiber. */
static void oam_bus_open(void)
{
	memset(&key_bus, 0, sizeof(key_bus));
	key_bus.room = UINT_MAX;
	key_bus.active = true;
}

/* One message with exactly one reply that repeats its first octets. */
static bool oam_answered(const u16 *message)
{
	const unsigned int *m = key_bus.msg[0].data, extras = line.extras;
	int err;

	key_bus.sent = 0;
	err = key_deliver(message, 0x400);
	line.extras = extras; /* Counts the messages of the older tests. */
	return !err && key_bus.sent == 1 && ctl->io.running &&
	       !ctl->gtc.fault && ctl->gtc.operational && m[0] == 0x2a09 &&
	       m[1] == ((message[0] & 255) << 8 | message[0] >> 8) &&
	       m[2] == ((message[0] & 255) << 8 | message[1] >> 8) &&
	       m[3] == ((message[1] & 255) << 8 | message[2] >> 8);
}

/* Bring the deadline forward. Do not depend on the guest's clock. */
static void oam_tick(void)
{
	key_bus.sent = 0;
	hrtimer_cancel(&ctl->errors.timer);
	ctl->errors.next_ns = 0;
	mod_delayed_work(system_wq, &ctl->errors.work, 0);
	rtnl_unlock();
	flush_delayed_work(&ctl->errors.work);
	rtnl_lock();
}

static bool oam_reported(u32 errors, unsigned int sequence)
{
	const unsigned int *m = key_bus.msg[0].data;

	return key_bus.sent == 1 && m[0] == 0x2a08 && m[1] == errors >> 16 &&
	       m[2] == (errors & 0xffff) && m[3] == sequence << 8 && !m[4] && !m[5] &&
	       !key_bus.errors && ctl->io.running && hrtimer_active(&ctl->errors.timer);
}

static bool oam_quiet(void)
{
	return !ctl->errors.period_ns && !ctl->errors.carried && !ctl->errors.ack_pending &&
	       !hrtimer_active(&ctl->errors.timer) && !delayed_work_pending(&ctl->errors.work);
}

/* Half an hour between reports, so only oam_tick() can trigger one. */
static int oam_reports(void)
{
	static const u16 start[] = { 0xff12, 0x00ff, 0xff00, 0, 0, 0 }, stop[] = { 0x2a12, 0, 0, 0, 0, 0 };
	static const u16 longer[] = { 0x2a12, 0xffff, 0xffff, 0, 0, 0 };
	static const u16 power[] = { 0x2a10, 0x0200, 0, 0, 0, 0 };
	const u32 activations = ctl->io.activations;
	unsigned int i, step = 0;
	u64 next;
	int err = -EPROTO;

	if (key_registered())
		goto out;
	/* No reply to a power change, and nothing reaches the laser owner. */
	step++;
	if (key_deliver(power, 0x400) || key_bus.sent || !ctl->io.running || !oam_quiet())
		goto out;
	key_bus.errors = 77; /* From before the request. */
	step++;
	if (!oam_answered(start) || key_bus.errors ||
	    ctl->errors.period_ns != 0xffff00ULL * UF_FRAME_NS)
		goto out;
	next = ctl->errors.next_ns;
	step++;
	key_bus.errors = 19;
	if (!oam_answered(start) || ctl->errors.next_ns != next || key_bus.errors != 19)
		goto out;
	for (i = 0; i < 17; i++) {
		key_bus.errors = !i ? 19 : i == 1 ? 0x00010002 : i;
		oam_tick();
		if (!oam_reported(!i ? 19 : i == 1 ? 0x00010002 : i, i & 15) ||
		    !ctl->errors.next_ns ||
		    ktime_to_ns(hrtimer_get_expires(&ctl->errors.timer)) != ctl->errors.next_ns)
			goto out;
	}
	/* A full queue loses no count and does not skip a sequence number. */
	key_bus.room = 0;
	key_bus.errors = 3;
	oam_tick();
	step++;
	if (key_bus.sent || ctl->errors.carried != 3 || !ctl->io.running)
		goto out;
	key_bus.room = UINT_MAX;
	key_bus.errors = 4;
	oam_tick();
	step++;
	if (!oam_reported(7, 1) || ctl->errors.carried)
		goto out;
	/* Each copy gets a distinct ACK, even if the queue only accepts
	 * one at a time. Retiming does not restart the REI sequence. */
	step++;
	key_bus.room = 0;
	key_bus.errors = 3;
	oam_tick();
	key_bus.errors = 2;
	for (i = 0; i < 3; i++) {
		unsigned int extras = line.extras;
		int rc = key_deliver(longer, 0x400);

		line.extras = extras;
		if (rc || key_bus.sent || !ctl->errors.ack_pending || ctl->errors.carried != 5)
			goto out;
	}
	step++;
	key_bus.room = 1;
	key_bus.errors = 4;
	for (i = 0; i < 3; i++) {
		oam_tick();
		if (key_bus.sent != 1 || key_bus.msg[0].data[0] != 0x2a09 ||
		    key_bus.msg[0].data[1] != 0x122a || key_bus.msg[0].data[2] != 0x12ff ||
		    ctl->errors.ack_pending != 2 - i || ctl->errors.carried != 9)
			goto out;
	}
	key_bus.room = UINT_MAX;
	oam_tick();
	if (!oam_reported(9, 2))
		goto out;
	step++;
	key_bus.errors = U32_MAX;
	oam_tick();
	if (!oam_reported(U32_MAX, 3) || ctl->errors.carried || !oam_answered(stop) || !oam_quiet())
		goto out;
	/* A counter that cannot be read ends the session and the reports. */
	step++;
	if (!oam_answered(start))
		goto out;
	key_bus.unread = true;
	oam_tick();
	step++;
	if (key_bus.sent || ctl->io.running || !ctl->gtc.fault || !line.held || lane.supply ||
	    !oam_quiet() || ctl->gtc.oam.interval)
		goto out;
	/* Detach waits for the worker. */
	step++;
	if (key_registered() || !oam_answered(start))
		goto out;
	ctl->detach(ctl);
	step++;
	if (!oam_quiet() || ctl->gtc.oam_ops.send || ctl->io.activations != activations + 2)
		goto out;
	/* Recorded captures count the O5 entries of the older tests only. */
	ctl->io.activations = activations;
	err = 0;
out:
	key_bus.active = false;
	if (err)
		pr_err("Guest error report check failed at step %u, sent %u, running %u, fault %d\n",
		       step, key_bus.sent, ctl->io.running, ctl->gtc.fault);
	return err;
}

/* The management stream changes decoder without closing or a revision.
 * The watchdog must expect the new value at once. */
static int oam_management(void)
{
	static const u16 on[] = { 0x2a08, 0x031a, 0xb000, 0, 0, 0 }, off[] = { 0x2a08, 0x021a, 0xb000, 0, 0, 0 };
	const unsigned int revision = ctl->gtc.revision;
	unsigned int i;
	int err = -EPROTO;

	oam_bus_open();
	for (i = 0; i < 4; i++) {
		if (!oam_answered(i & 1 ? off : on) || hw.rx[64] != (i & 1 ? 4 : 0x14) ||
		    ctl->omcc.traffic != hw.rx[64] || ctl->gtc.revision != revision ||
		    !ctl->omcc.active || !guest_open())
			goto out;
		guest_tick();
		if (!ctl->io.running)
			goto out;
	}
	err = 0;
out:
	key_bus.active = false;
	return err;
}

/* An order for the port in use closes the service. The owner can only
 * bring it back with the other decoder and a matching claim. */
static int oam_service(void)
{
	static const u16 on[] = { 0x2a08, 0x036b, 0xc000, 0, 0, 0 }, off[] = { 0x2a08, 0x026b, 0xc000, 0, 0, 0 };
	const unsigned int revision = ctl->gtc.revision;
	const unsigned int installs = hw.installs, removals = hw.removals;
	const unsigned int observations = hw.observations, shared = sid_bus.shared;
	const unsigned int inactive = sid_bus.inactive, cycles = data_status.cycles;
	const typeof(qhw) counts = qhw;
	struct uf_stream stream = ctl->stream;
	unsigned int step = 1;
	int err = -EPROTO;

	/* The drain observer expects one stop per recovery. Neither of the
	 * two stops below belongs to one. */
	if (ctl->net.quiesce != guest_observe_stopped)
		return -EPROTO;
	ctl->net.quiesce = guest_board_quiesce;
	oam_bus_open();
	oam_remap = true;
	if (!hw.published || !oam_answered(on) || ctl->gtc.revision != revision + 1 ||
	    bound_revision != revision + 1 || ctl->online || hw.reserved || !binding_retired())
		goto out;
	step++;
	stream.generation++;
	stream.revision = bound_revision;
	stream.encryption = UF_ENCRYPTION_CLEAR;
	if (ctl->offer(ctl, &stream) != -ESTALE || hw.reserved || ctl->online)
		goto out;
	step++;
	stream.encryption = UF_ENCRYPTION_ACTIVE;
	err = ctl->offer(ctl, &stream);
	if (err || !netif_running(ctl->net.pon) || !hw.published ||
	    hw.rx[hw.rx_sid] != 0x12 || ctl->queues_bound.traffic != 0x12 ||
	    uf_onu_check_service(ctl->net.pon))
		goto out;
	step++;
	/* A copy leaves the live service alone. */
	if (!oam_answered(on) || ctl->gtc.revision != revision + 1 || !netif_running(ctl->net.pon) ||
	    !hw.published)
		goto out;
	step++;
	if (!oam_answered(off) || ctl->gtc.revision != revision + 2 || netif_running(ctl->net.pon) ||
	    hw.published || hw.reserved || ctl->online || !binding_retired())
		goto out;
	step++;
	oam_remap = false;
	stream.generation++;
	stream.revision = bound_revision;
	stream.encryption = UF_ENCRYPTION_CLEAR;
	err = ctl->offer(ctl, &stream);
	if (err || !hw.published || hw.rx[hw.rx_sid] != 2)
		goto out;
	/* The summaries count the older tests only. */
	hw.installs = installs;
	hw.removals = removals;
	hw.observations = observations;
	sid_bus.shared = shared;
	sid_bus.inactive = inactive;
	data_status.cycles = cycles;
	qhw.opens = counts.opens;
	qhw.closes = counts.closes;
	qhw.releases = counts.releases;
	qhw.rx_stops = counts.rx_stops;
	qhw.writes = counts.writes;
	qhw.claims = counts.claims;
	qhw.drops = counts.drops;
	qhw.observed = counts.observed;
	step = 0;
out:
	ctl->net.quiesce = guest_observe_stopped;
	oam_remap = false;
	key_bus.active = false;
	if (step)
		pr_err("Guest decoder change failed %d at step %u, revision %u to %u, generation %u, reserved %u, published %u, sent %u, running %u, fault %d, open %u, traffic %x, trip %u\n",
		       err, step, revision, ctl->gtc.revision, ctl->stream.generation,
		       hw.reserved, hw.published, key_bus.sent, ctl->io.running, ctl->gtc.fault,
		       netif_running(ctl->net.pon), hw.rx[hw.rx_sid], ctl->io.last_trip);
	return step ? -EPROTO : 0;
}
