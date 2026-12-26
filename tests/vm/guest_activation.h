/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. Drive the real IRQ thread and delayed worker using
 * the synthetic register bus. No board operations or timing assumptions. */
static void guest_tick(void)
{
	/* Keep the counter advancing even if the worker runs immediately. */
	line.frame_override = true;
	frame = (ctl->io.last_frame + 1) & UF_FRAME_MASK;
	rtnl_unlock();
	flush_delayed_work(&ctl->io.timer);
	rtnl_lock();
	line.frame_override = false;
}

static int activation_faults(void)
{
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 assigned[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const u16 ranging[] = { 0x2a04, 0, 0x0123, 0x4500, 0, 0 };
	const u32 before = ctl->io.activations, expired = ctl->io.to1_expired;
	const unsigned int stops = line.stops;
	enum guest_to1_fault i;

	for (i = TO1_WORD3; i <= TO1_O5_RESUME; i++) {
		u64 deadline;
		unsigned int phase = UF_STANDBY;

		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		line.expire = i;
		head = overhead;
		if (deliver(0x400, 0) || head)
			return -EPROTO;
		deadline = ctl->gtc.expires;
		if (i <= TO1_WORD6) {
			if (line.sn_words != (i == TO1_WORD3 ? 3 : 6) ||
			    ack_bus.status != 0x600 || line.steps)
				return -EPROTO;
		} else {
			if (!deadline || line.steps != 1 || ctl->state.phase != UF_SERIAL)
				return -EPROTO;
			phase = UF_SERIAL;
			if (i != TO1_WAIT_O3) {
				phase = UF_RANGING;
				head = assigned;
				if (deliver(0x500, 0) || head)
					return -EPROTO;
				if (i == TO1_AFTER_ID) {
					if (line.upstream != 0x2a00 || line.state != 0xff03 || line.steps != 1)
						return -EPROTO;
				} else if (ctl->gtc.expires != deadline || line.steps != 2 ||
					   ctl->state.phase != UF_RANGING) {
					return -EPROTO;
				}
			}
			if (i == TO1_WAIT_O3 || i == TO1_WAIT_O4) {
				ctl->gtc.expires = 1;
				guest_tick();
			} else if (i >= TO1_O5_HOLD) {
				phase = UF_OPERATION;
				head = ranging;
				if (deliver(0x600, 0) || head ||
				    line.state != (i == TO1_O5_HOLD ? 0x2a04 : 0x2a05) ||
				    line.steps != (i == TO1_O5_RESUME ? 3 : 2))
					return -EPROTO;
			}
		}
		line.expire = TO1_OK;
		if (ctl->io.running || !line.held || lane.supply || !ctl->gtc.fault ||
		    ctl->io.last_trip != UF_TRIP_ACTIVATION || ctl->io.trip_phase != phase ||
		    ctl->io.activations != before || ctl->io.to1_expired != expired + i ||
		    line.stops != stops + i || ctl->gtc.expires || ctl->gtc.operational ||
		    ctl->online || line.gate || ctl->state.phase != UF_INITIAL ||
		    ctl->state.serial.present || ctl->omcc.active || !guest_rx_idle())
			return -EPROTO;
	}
	return 0;
}

static int route_faults(void)
{
	const u32 before = ctl->io.irq_faults;
	unsigned int i;

	for (i = 0; i < 5; i++) {
		unsigned int reads;

		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		reads = line.delta_reads;
		line.latched = 0x401;
		line.ds = 0x400;
		switch (i) {
		case 0: line.mask |= BIT(6); break;
		case 1: line.ds_mask &= ~BIT(10); break;
		case 2: line.us_mask |= BIT(4); break;
		case 3: line.gate = 0; break;
		case 4: line.fail_ack = true; break;
		}
		guest_tick();
		line.fail_ack = false;
		if (ctl->io.running || ctl->io.last_trip != UF_TRIP_IRQ ||
		    ctl->io.trip_phase != UF_STANDBY || ctl->io.irq_faults != before + i + 1 ||
		    line.latched != 0x401 || line.ds != 0x400 || line.delta_reads != reads ||
		    line.mask != (i == 0 ? BIT(6) : 0) || line.us_mask != (i == 2 ? BIT(4) : 0) ||
		    line.ds_mask || line.gate || lane.supply || !line.held || !ctl->gtc.fault)
			return -EPROTO;
		/* Only the synthetic owner removes the foreign bits. */
		line.latched = line.ds = line.mask = line.us_mask = 0;
	}
	return 0;
}

/* Withhold IRQ delivery while one input goes bad. Neither the foreign
 * link latch nor a pending GPON message may be consumed by qualification. */
static int receiver_faults(void)
{
	static const unsigned int changes[] = { 1, 2, 4, 8, 16, 256, 1024 };
	static const unsigned int losses[] = { 1, 2, 3 };
	unsigned int i, pass, reads, stops, trips;
	enum uf_trip reason;

	for (i = 0; i < 14 + ARRAY_SIZE(changes) + 2; i++) {
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		reads = line.delta_reads;
		stops = line.stops;
		trips = ctl->io.trips;
		line.latched = 0x401;
		line.ds = 0x400;
		receiver.senses = receiver.samples = 0;
		reason = UF_TRIP_QUALIFY;
		if (i < 14) {
			receiver.bad = 1 + i % 7;
			receiver.at = 1 + i / 7;
			/* Light that goes away during the check is a loss of light, and
			 * the recovered clock can let go before the alarm rises. */
			if (receiver.bad >= 2 && receiver.bad <= 4)
				reason = UF_TRIP_SIGNAL;
		} else if (i < 14 + ARRAY_SIZE(changes)) {
			receiver.los_flip = changes[i - 14];
			reason = UF_TRIP_SIGNAL;
		} else if (i == 14 + ARRAY_SIZE(changes)) {
			receiver.tx_flip = BIT(8);
		} else {
			line.polarity = 1;
			reason = UF_TRIP_IRQ;
		}
		guest_tick();
		if (ctl->io.running || !line.held || lane.supply || line.gate || ctl->online ||
		    !ctl->gtc.fault || ctl->io.last_trip != reason || ctl->io.trip_phase != UF_STANDBY ||
		    ctl->io.trips != trips + 1 || line.stops != stops + 1 || line.delta_reads != reads ||
		    line.latched != 0x401 || line.ds != 0x400 || eu.samples != 24 ||
		    receiver.senses != receiver.at ||
		    ((receiver.los_flip || receiver.tx_flip) && receiver.samples != 2)) {
			pr_err("receiver test %u cause %u reads %u feedback %u samples %u\n",
			       i, ctl->io.last_trip, line.delta_reads - reads,
			       receiver.senses, receiver.samples);
			return -EPROTO;
		}
		if (receiver.at)
			receiver.rejected++;
		else if (line.polarity)
			receiver.routes++;
		else
			receiver.changes++;
		line.latched = line.ds = line.polarity = 0;
		receiver.los_flip = receiver.tx_flip = receiver.at = receiver.bad = 0;
	}
	/* A transient alarm can be absent from the current status. Test
	 * only the read-to-clear history, once by thread and once by poll. */
	for (pass = 0; pass < 2; pass++) {
		for (i = 0; i < ARRAY_SIZE(losses); i++) {
			if (auto_begin(ctl->gtc.epoch + 1))
				return -EIO;
			reads = line.delta_reads;
			stops = line.stops;
			trips = ctl->io.trips;
			if (!pass) {
				cancel_delayed_work_sync(&ctl->io.timer);
				ctl->io.light_ns = 1;
				if (deliver(losses[i], 0))
					return -EPROTO;
			} else {
				line.latched = 0x401;
				line.ds = losses[i];
				ctl->io.light_ns = 1;
				guest_tick();
			}
			if (ctl->io.running || !line.held || lane.supply || line.gate || ctl->online ||
			    !ctl->gtc.fault || ctl->io.last_trip != UF_TRIP_SIGNAL ||
			    ctl->io.trip_phase != UF_STANDBY || ctl->io.trips != trips + 1 ||
			    line.stops != stops + 1 || line.delta_reads != reads + 2 ||
			    line.latched != 1 || line.ds || line.us || eu.samples != 24) {
				pr_err("receiver delta test %u/%u cause %u reads %u latch %u\n",
				       pass, i, ctl->io.last_trip, line.delta_reads - reads, line.latched);
				return -EPROTO;
			}
			if (pass)
				receiver.polled++;
			else
				receiver.threaded++;
			line.latched = 0;
		}
		/* A short alarm, over before the thread ran. A moment ago the
		 * line was in order, so it stays up. */
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		trips = ctl->io.trips;
		reads = ctl->io.glitches;
		guest_tick();
		if (pass) {
			line.latched = 0x401;
			line.ds = 3;
			guest_tick();
		} else if (deliver(3, 0)) {
			return -EPROTO;
		}
		if (!ctl->io.running || ctl->io.trips != trips || ctl->io.glitches != reads + 1 ||
		    line.latched != 1 || line.ds)
			return -EPROTO;
		line.latched = 0;
	}
	return 0;
}

static int receiver_summary(char *buf, const struct kernel_param *param)
{
	return sysfs_emit(buf, "receiver=v1 feedback=%u changed=%u polarity=%u threaded=%u polled=%u\n",
			  receiver.rejected, receiver.changes, receiver.routes,
			  receiver.threaded, receiver.polled);
}

static const struct kernel_param_ops receiver_ops = { .get = receiver_summary };
module_param_cb(receiver_status, &receiver_ops, NULL, 0400);

/* Inject one transient disagreement during an actual OMCI Set on the
 * virtual RX ring. Record MIB sync before teardown wipes the session.
 * A fault on either side must not post the reply. */
static int request_layout_fault(enum open_fault fault)
{
	u8 set[UF_OMCI_SIZE] = { 0, 7, 0x48, 10, 0, 2, 0, 0, 0x80, 0, 40 };
	unsigned int sent = management.sent, kicks = guest_kicks;
	unsigned int at = fault - REQUEST_FIRST + 1;
	u64 cookie = ctl->queues.last_cookie;
	int err;

	uf_omci_finish(set);
	if (ctl->gtc.mib.sync || guest_supply(guest_rx->head, &mgmt_rx, set) ||
	    guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_ARMED) || ctl->queues.rx_count != 1)
		return -EPROTO;
	opening.reads = 0;
	opening.read_at = at;
	err = ctl->drain_omcc(ctl);
	opening.read_at = 0;
	if (err != -EIO || opening.reads != at || opening.sync != (at > 2 ? 41 : 0) ||
	    ctl->gtc.mib.sync || ctl->queues.last_cookie != cookie ||
	    management.sent != sent || guest_kicks != kicks)
		return -EPROTO;
	return 0;
}

/* The close of the management stream failed in one of three ways. The
 * reservation must stay closing, and may only observe, until somebody
 * else has really stopped the stream. */
static int guest_close_retained(enum open_fault fault)
{
	unsigned int commands = tx_lab.commands, drains = pon.drains;
	int expected = fault == LIVE_TX_CLOSING ? -ESTALE : -ETIMEDOUT;
	struct uf_omcc_ops out;

	if (ctl->io.running || !guest_rx2.tx.closing || guest_open() ||
	    tx_lab.admitted != (fault == LIVE_TX_CLOSING) ||
	    pon.draining != (fault == LIVE_TX_DRAIN) || !pon.pages[64])
		return -EPROTO;
	ctl->detach(ctl);
	if (uf_rx2_management(&guest_rx2, ctl, &guest_management, &out) != -EBUSY ||
	    uf_rx2_unbind(&guest_rx2, ctl) != -EBUSY ||
	    uf_rx2_halt(&guest_rx2, ctl) != expected || !guest_rx2.tx.closing ||
	    tx_lab.commands != commands || pon.drains != drains)
		return -EPROTO;
	/* Only an independent stop can resolve an ambiguous close. */
	pon.fault = PON_OK;
	if (fault == LIVE_TX_CLOSING) {
		sid_bus.enabled = tx_lab.admitted = false;
		sid_bus.closes++;
		tx_lab.closes++;
	} else {
		pon.timeouts++;
		if (fault == LIVE_TX_SENSE)
			pon.pages[64] = 0;
	}
	/* The first drain of a stream that would not close comes now. */
	if (uf_rx2_halt(&guest_rx2, ctl) || tx_lab.commands != commands ||
	    pon.drains != drains + (fault == LIVE_TX_CLOSING) || pon.pages[64] ||
	    guest_rx2.tx.closing || guest_rx2.tx.open ||
	    uf_rx2_management(&guest_rx2, ctl, &guest_management, &out))
		return -EPROTO;
	tx_lab.retained++;
	return 0;
}

/* A masked RX queue must contain exactly the descriptors we armed.
 * Exercise the last slot, leaving the first one untouched. An error
 * after ACK must not trigger a second enqueue or open the stream. The
 * second pass starts on a ring that an earlier session left running. Four
 * faults only mean something on a ring that never ran, because a running
 * one may return descriptors and latch events with nobody reading. */
static int try_preopen(enum open_fault fault, bool after)
{
	static const u16 packets[][6] = {
		{ 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 },
		{ 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 },
		{ 0x2a04, 0, 0x0123, 0x4500, 0, 0 },
		{ 0x2a0e, 0x011a, 0xb01e, 0x45ab, 0x9911, 0 },
	};
	static const unsigned int events[] = { 0x400, 0x500, 0x600, 0x400 };
	unsigned int i, trips = ctl->io.trips, o5 = ctl->io.activations;
	unsigned int seen = rx_hw.acks, rx = ctl->queues.stats.rx, tx = ctl->queues.stats.tx;
	enum uf_trip reason = UF_TRIP_DMA;
	bool live = fault >= LIVE_TX;
	bool gate = fault >= GATE_CLOSED && fault <= GATE_TX_DRIFT;
	bool warm = after && fault != RX_EARLY && fault != RX_TAG2 && fault != RX_TAG3 &&
		    fault != RX_LATCH;

	if (guest_full_stop())
		return -EPROTO;
	if (warm) {
		guest_ring_arm();
		guest_ring_run(3);
	}
	if (auto_begin(ctl->gtc.epoch + 1))
		return -EIO;
	opening.fault = fault;
	opening.after = after;
	opening.injected = opening.commits = opening.gates = 0;
	for (i = 0; i < ARRAY_SIZE(packets); i++) {
		head = packets[i];
		if (deliver(events[i], 0) || head)
			return -EPROTO;
	}
	if (live) {
		if (!ctl->io.running || !ctl->omcc.active || !guest_open() ||
		    guest_wait_poll(GUEST_ARMED))
			return -EPROTO;
		if (fault >= REQUEST_FIRST) {
			if (request_layout_fault(fault))
				return -EPROTO;
			seen++;
			rx++;
		} else {
			change_route();
			guest_tick();
		}
	} else if (fault == MAP_RX || fault == MAP_TX) {
		reason = UF_TRIP_OMCC;
	} else if (fault == PORT_FILTER) {
		reason = UF_TRIP_ISOLATION;
	} else if (fault == OPEN_EXPIRED || fault == WORD_EXPIRED) {
		reason = UF_TRIP_WATCHDOG;
	}
	vsw.port_fault = rx_hw.fault = 0;
	guest_shared_init();
	if (fault >= LIVE_TX_SENSE && fault <= LIVE_TX_DRAIN && guest_close_retained(fault))
		return -EPROTO;
	if (fault == GATE_CLOSED) {
		/* Somebody reset the GMAC under an open session. The enable
		 * bit no longer says who owns the memory, so the ring stays
		 * with its session until a full stop. */
		if (guest_rx->owner != ctl || !guest_gate.uncertain || !guest_rx->running ||
		    uf_omcc_retire_rx(ctl) >= 0 || guest_full_stop() != -EBUSY ||
		    guest_rx->owner != ctl || uf_rx2_halt(&guest_rx2, ctl) ||
		    uf_omcc_retire_rx(ctl))
			return -EPROTO;
	}
	if (warm && (fault == RX_ADDRESS || fault == RX_END || fault == RX_LENGTH)) {
		/* The GMAC may be using the damaged slot. No session gets
		 * this ring again before a full stop. */
		if (guest_rx->owner || !guest_rx->running || guest_rx_idle() ||
		    uf_gmac_omcc_rx_intact(guest_rx) >= 0 || guest_full_stop())
			return -EPROTO;
	}
	if (fault >= LIVE_TX_OFF && fault <= LIVE_TX_DRAIN)
		tx_lab.live++;
	if (state_fault || opening.injected != 1 || opening.commits != (after || gate || live) ||
	    opening.gates != (gate || live) || ack_bus.words != (fault == WORD_EXPIRED ? 3 : 6) ||
	    ctl->io.trips != trips + 1 || ctl->io.last_trip != reason ||
	    ctl->io.trip_phase != UF_OPERATION || ctl->io.activations != o5 + 1 ||
	    ctl->io.running || !ctl->gtc.fault || !line.held || lane.supply || ctl->online ||
	    rx_hw.acks != seen || !rx_hw.masked || guest_poller.owner || guest_tx.omcc.owner ||
	    ctl->queues.stats.rx != rx || ctl->queues.stats.tx != tx || ctl->queues.accepting ||
	    ctl->omcc.active || guest_open() || tx_lab.admitted || tx_lab.busy ||
	    tx_lab.fail_read || tx_lab.missing || guest_rx2.tx.open || guest_rx2.tx.closing ||
	    !guest_rx_idle() || !guest_empty() ||
	    ctl->fabric.owned || uf_switch_check(table_map, false))
		return -EPROTO;
	if ((fault >= GATE_PRIORITY && fault <= GATE_DRIFT) || fault == LIVE_ROUTE)
		gate_lab.rejected++;
	opening.fault = OPEN_OK;
	return 0;
}

static int preopen_faults(void)
{
	enum open_fault fault;

	ack_bus.full = false;
	for (fault = RX_ADDRESS; fault <= REPLY_SECOND; fault++) {
		if (try_preopen(fault, false) ||
		    (fault <= OPEN_EXPIRED && try_preopen(fault, true))) {
			pr_crit("OMCC fault %u after %u, injected %u ACK %u gate %u, O%u cause %u words %u\n",
				fault, opening.after, opening.injected, opening.commits, opening.gates,
				ctl->state.phase, ctl->io.last_trip, ack_bus.words);
			return -EPROTO;
		}
	}
	return 0;
}

/* Withhold the IRQ through O2 -> O5. Let each latch wake the periodic
 * path, then deliver a delayed IRQ carrying only the foreign source. */
static int polled_activation(unsigned int ds)
{
	unsigned int reads = line.delta_reads, rx = dequeues, polled = ctl->io.polled;
	int err;

	line.ds = ds;
	line.latched = 0x401;
	guest_tick();
	if (!ctl->io.running || head || line.latched != 1 || ctl->io.polled != polled + 1)
		return -EPROTO;
	err = generic_handle_irq_safe(line.irq);
	rtnl_unlock();
	synchronize_irq(line.irq);
	rtnl_lock();
	if (err || !ctl->io.running || line.latched != 1 || line.delta_reads != reads + 4 ||
	    dequeues != rx + 1 || ctl->io.polled != polled + 1)
		return -EPROTO;
	return 0;
}
