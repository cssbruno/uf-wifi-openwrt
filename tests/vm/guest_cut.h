/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. Orders of the OLT, burst alarms and a limit that
 * expires while somebody else holds RTNL. The inhibit is a virtual pin,
 * so this proves the order of the driver and never a dark fiber. */
static struct {
	unsigned int cuts, orders, silences;
} cut_lab;

static void guest_cut(void *ctx)
{
	cut_lab.cuts++;
	uf_gpio_cut(ctx);
}

static bool cut_stopped(enum uf_trip reason, enum uf_onu_phase phase)
{
	return !ctl->io.running && ctl->gtc.fault && line.held && !lane.supply && !head &&
	       ctl->io.last_trip == reason && ctl->io.trip_phase == phase &&
	       !ctl->io.power_fault && !ctl->online && ctl->state.phase == UF_INITIAL;
}

static int cut_operational(void)
{
	int err = key_registered();

	key_bus.active = false;
	return err;
}

/* A worker that cannot get RTNL cuts the light once the limit is over, and
 * only then. The supply and the record wait for the holder of RTNL. */
static int cut_expired(void)
{
	unsigned int i, trips;

	if (cut_operational() || line.held)
		return -EPROTO;
	ctl->io.line.cut = guest_cut;
	ctl->io.line.cut_ctx = &guest_gpio_supply;
	trips = ctl->io.trips;
	for (i = 0; i < 2; i++)
		flush_delayed_work(&ctl->io.timer);
	if (cut_lab.cuts || line.held || !ctl->io.running)
		return -EPROTO;
	atomic64_set(&ctl->io.supervision_end_ns, 1);
	mod_delayed_work(system_wq, &ctl->io.timer, 0);
	for (i = 0; i < 2000 && !READ_ONCE(line.held); i++)
		usleep_range(1000, 2000);
	if (!line.held || !cut_lab.cuts || !ctl->io.running || !lane.supply ||
	    ctl->io.trips != trips || ctl->io.power_fault)
		return -EPROTO;
	for (i = 0; i < 8 && ctl->io.running; i++) {
		rtnl_unlock();
		flush_delayed_work(&ctl->io.timer);
		rtnl_lock();
	}
	return cut_stopped(UF_TRIP_WATCHDOG, UF_OPERATION) ? 0 : -EPROTO;
}

/* The OLT silenced this serial number. The next start only listens, no
 * request may end that, and the permission of the OLT brings the line up. */
static int cut_silent(void)
{
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 disable[] = { 0xff06, 0xff4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const u16 foreign[] = { 0xff06, 0x004c, 0x6162, 0x5301, 0xab00, 0xfe00 };
	static const u16 enable[] = { 0xff06, 0x004c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const u16 *const ignored[] = { overhead, disable, foreign };
	unsigned int i;

	key_bus.active = false;
	if (!ctl->io.olt_disabled || auto_begin(ctl->gtc.epoch + 1))
		return -EPROTO;
	for (i = 0; i <= ARRAY_SIZE(ignored); i++) {
		if (!ctl->io.running || ctl->gtc.fault || ctl->io.staged || ctl->gtc.expires ||
		    !ctl->io.olt_disabled || ctl->state.phase != UF_STOP || line.state != 0xff07 || !line.held)
			return -EPROTO;
		if (i < ARRAY_SIZE(ignored) && key_deliver(ignored[i], 0x400))
			return -EPROTO;
	}
	if (key_deliver(enable, 0x400) || ctl->io.olt_disabled || !ctl->io.running ||
	    ctl->state.phase != UF_STANDBY || line.state != 0xff02 || !line.held || key_answered())
		return -EPROTO;
	key_bus.active = false;
	cut_lab.silences++;
	return line.held ? -EPROTO : 0;
}

/* The fiber warms up and the OLT corrects the delay. The laser stays
 * unblocked, and no other register of the burst changes. */
static int cut_retimed(void)
{
	static const u16 later[] = { 0x2a04, 0, 0x0123, 0x4600, 0, 0 };
	unsigned int delay;

	if (cut_operational())
		return -EPROTO;
	delay = mac_burst.delay;
	if (key_deliver(later, 0x400) || mac_burst.delay == delay ||
	    mac_burst.setup != 0x80c || line.held || !ctl->io.running || !ctl->gtc.operational ||
	    ctl->state.phase != UF_OPERATION || line.state != 0x2a05 || line.steps != 3)
		return -EPROTO;
	pr_info("Guest delay correction in O5 without a pause of the laser\n");
	return 0;
}

static int olt_orders(void)
{
	static const u16 deactivate[] = { 0x2a05, 0, 0, 0, 0, 0 };
	static const u16 foreign[] = { 0xff06, 0xff4c, 0x6162, 0x5301, 0xab00, 0xfe00 };
	static const u16 disable[] = { 0xff06, 0xff4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 extended[] = { 0xff14, 0x1010, 0, 0, 0, 0 };
	static const u32 burst[] = { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0, 0xaa, 0xaa, 0xaa, 0xb6, 0xab, 0x31 };
	const u32 activations = ctl->io.activations;
	unsigned int i = 0, step = 0;

	/* The message behind a phase change raises no event of its own. */
	if (auto_begin(ctl->gtc.epoch + 1))
		return -EIO;
	head = overhead;
	head_next = extended;
	if (deliver(0x400, 0) || head || head_next || !ctl->io.running ||
	    ctl->state.phase != UF_SERIAL || !ctl->state.extended || ctl->io.backlog ||
	    mac_burst.setup != 0x819 || memcmp(mac_burst.byte, burst, sizeof(burst)))
		goto out;
	step++;
	if (cut_retimed())
		goto out;
	step++;
	for (i = 0; i < 2; i++) {
		if (cut_operational())
			goto out;
		if (!i && (key_deliver(foreign, 0x400) || !ctl->io.running || ctl->io.olt_disabled))
			goto out;
		if (key_deliver(i ? disable : deactivate, 0x400) || ctl->io.olt_disabled != i ||
		    !cut_stopped(i ? UF_TRIP_DISABLED : UF_TRIP_DEACTIVATED, UF_OPERATION))
			goto out;
		cut_lab.orders++;
	}
	step++;
	if (cut_silent())
		goto out;
	/* The order can also arrive before the ONU has ever transmitted. */
	step++;
	if (auto_begin(ctl->gtc.epoch + 1) || key_deliver(disable, 0x400) ||
	    !ctl->io.olt_disabled || !cut_stopped(UF_TRIP_DISABLED, UF_STANDBY))
		goto out;
	cut_lab.orders++;
	if (cut_silent())
		goto out;
	for (i = 0; i < 3; i++) {
		step++;
		if (auto_begin(ctl->gtc.epoch + 1))
			goto out;
		/* An alarm that is over counts as a loss if nobody looked lately. */
		if (i == 2)
			ctl->io.light_ns = 1;
		if (deliver(i == 2 ? 1 : 0x400, i == 2 ? 0 : 0x100 << i) ||
		    !cut_stopped(i == 2 ? UF_TRIP_SIGNAL : UF_TRIP_BURST, UF_STANDBY))
			goto out;
	}
	step++;
	if (cut_expired() || ctl->io.activations != activations + 6)
		goto out;
	/* Recorded captures count the O5 entries of the older tests only. */
	ctl->io.activations = activations;
	return 0;
out:
	head = head_next = NULL;
	pr_err("Guest cutoff check failed at step %u/%u: O%u, trip %u in O%u, running %u, held %u, cuts %u, O5 %u\n",
	       step, i, ctl->state.phase, ctl->io.last_trip, ctl->io.trip_phase,
	       ctl->io.running, line.held, cut_lab.cuts, ctl->io.activations - activations);
	return -EPROTO;
}

/* pon0 closes, and its queues drain, only after the inhibit. The service
 * outages of the older tests supply the closures with customer traffic. */
static int guest_cut_done(void)
{
	pr_info("Guest cutoff: %u orders, %u closures in the dark, %u in the light, %u cuts\n",
		cut_lab.orders, dark_order.stops, dark_order.late, cut_lab.cuts);
	pr_info("Guest silence: %u starts only listened until the OLT allowed the serial number again\n",
		cut_lab.silences);
	return cut_lab.orders != 3 || cut_lab.silences != 2 || !cut_lab.cuts || dark_order.stops < 5 || dark_order.late ? -EPROTO : 0;
}
