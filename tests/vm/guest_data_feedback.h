/* SPDX-License-Identifier: GPL-2.0-only */
/* The two data directions as the driver observes them: the valid bit, the
 * drain and the page count of guest_pon.h, and admission in the LAN path.
 * Read the staged route independently of the current controller offer. */
static struct {
	unsigned int fault, stages, phases, cycles;
	unsigned int bad_profiles, queue_faults, gem_faults;
	unsigned int stopped, idle, live, lost;
} data_status;

/* Only this synthetic profile uses these timings. Keep the switch
 * reservation and both CAM entries until the final idle observation. */
#define GUEST_DRAIN_US 1000U
static struct {
	bool active;
	u64 previous;
	unsigned int cycle, index, writes, stops;
	unsigned int rejected, busy, idle, intervals, rebound;
} drain_lab;

/* Called for every page count of the drained stream. Each trace gives the
 * pages in use at one observation. The last one empties, then fills again
 * before it settles. */
static int guest_drain_pages(unsigned int sid, unsigned int *value)
{
	static const u8 traces[][6] = {
		{ 3, 0, 0 }, { 2, 1, 0, 0 }, { 2, 0, 1, 1, 0, 0 },
	};
	u64 now = ktime_get_boottime_ns();
	unsigned int n = drain_lab.index, cycle = drain_lab.cycle, pages;

	if (!drain_lab.active)
		return 0;
	if (cycle >= ARRAY_SIZE(traces) || n >= ARRAY_SIZE(traces[0]) ||
	    sid != hw.queues.layout.tx_sid || hw.published || guest_data_open() ||
	    ctl->net.bank.generation != hw.reserved || !hw.alloc.present[17] ||
	    !hw.port.present[hw.queues.layout.rx_sid] || qhw.writes != drain_lab.writes + 1 ||
	    qhw.rx_stops != drain_lab.stops + 1)
		return -EPROTO;
	if (n) {
		if (now < drain_lab.previous || now - drain_lab.previous < GUEST_DRAIN_US * NSEC_PER_USEC)
			return -ETIMEDOUT;
		drain_lab.intervals++;
	}
	drain_lab.previous = now;
	pages = traces[cycle][n];
	*value = (*value & ~8191U) | pages;
	if (pages) {
		drain_lab.busy++;
		if (n && !traces[cycle][n - 1])
			drain_lab.rebound++;
	} else {
		drain_lab.idle++;
	}
	drain_lab.index++;
	return 0;
}

static int guest_data_stage(void *ctx, struct uf_queue_stage *out)
{
	bool second;

	ASSERT_RTNL();
	lockdep_assert_not_held(&guest_poller.lock);
	lockdep_assert_not_held(&guest_tx_lock);
	if (ctx != ctl || !qhw.direct || !hw.reserved || hw.reserved != hw.queues.generation)
		return -ENOLINK;
	second = ++data_status.stages == 2;
	if ((!second && data_status.fault == 8) || (second && data_status.fault == 9))
		return -ENXIO;
	if (second && data_status.fault == 10)
		return 0;
	*out = (struct uf_queue_stage){
		.epoch = hw.queues.epoch, .revision = hw.queues.revision,
		.generation = hw.queues.generation, .layout = hw.queues.layout,
	};
	if (second) {
		switch (data_status.fault) {
		case 11: out->epoch++; break;
		case 12: out->revision++; break;
		case 13: out->generation++; break;
		case 14: out->layout.upstream ^= 1; break;
		case 15: out->layout.tcont_slot ^= 1; break;
		case 16:
			/* Exercise both selectors across repeated queue and GEM trials. */
			if (data_status.queue_faults >= 16 && data_status.queue_faults < 32)
				out->layout.tx_sid ^= 1;
			else
				out->layout.rx_sid ^= 1;
			break;
		}
	} else if (!data_status.fault) {
		bool rx = guest_data_open(), tx = guest_pon_valid(hw.queues.layout.tx_sid);

		/* Transmission starts last and stops first. */
		if (!rx && tx)
			return -EPROTO;
		data_status.phases |= BIT(rx + tx);
	}
	return 0;
}

static const struct uf_data_feedback guest_data_feedback = {
	.stage = guest_data_stage, .interval_ns = 5ULL * NSEC_PER_SEC,
};

/* Vary the four facts one by one: LAN admission, the valid bit, a busy
 * drain and one page in use. The reservation stays as it is. */
static int guest_data_states(bool live)
{
	struct uf_queue_sample out, prior;
	unsigned int i, writes = qhw.writes, drains = pon.drains;
	u32 valid = BIT(hw.queues.layout.tx_sid - 64);

	ASSERT_RTNL();
	if (!qhw.direct || !hw.reserved || !!hw.published != live)
		return -EPROTO;
	memset(&prior, 0x5a, sizeof(prior));
	for (i = 0; i < 16; i++) {
		bool rx = !(i & 8), tx = !!(i & 2), busy = i & 1, pages = !(i & 4);
		bool idle = !tx && !busy && !pages;
		int rc, expected = rx != live || tx != live ? -ESTALE : !live && !idle ? -EBUSY : 0;

		memcpy(&out, &prior, sizeof(out));
		WRITE_ONCE(guest_port.ingress.closed, !rx);
		pon.flip = !!(qhw.valid & valid) != tx ? valid : 0;
		pon.foreign = busy;
		pon.extra = pages;
		data_status.fault = 32;
		data_status.stages = 0;
		rc = ctl->net.read_queues(ctl, &out);
		data_status.fault = 0;
		pon.flip = 0;
		pon.foreign = pon.extra = false;
		WRITE_ONCE(guest_port.ingress.closed, !live);
		if (rc != expected || data_status.stages != 2 || pon.drains != drains ||
		    qhw.writes != writes || !!hw.published != live ||
		    (rc && memcmp(&out, &prior, sizeof(out))) ||
		    (!rc && (out.rx_enabled != rx || out.tx_enabled != tx ||
			     out.rx_idle != !rx || out.tx_idle != idle || out.generation != hw.reserved))) {
			pr_err("Guest data state live=%u bits=%u rc=%d expected=%d\n", live, i, rc, expected);
			return -EPROTO;
		}
		if (live) {
			if (rc)
				data_status.lost++;
			else
				data_status.live++;
		} else if (rc) {
			data_status.stopped++;
		} else {
			data_status.idle++;
		}
	}
	return 0;
}

static typeof(ctl->net.quiesce) guest_board_quiesce;

static int guest_observe_stopped(void *ctx, const struct uf_pon_service *s)
{
	static const unsigned int observations[] = { 3, 4, 6 };
	struct uf_gem_measurement retired = { .end_ns = 17 };
	int rc;

	/* The stale-IRQ and foreign-generation probes must fail before
	 * sampling hardware, even while the real service is running. */
	if (irqs_disabled() || !s || s->generation != hw.reserved)
		return guest_board_quiesce(ctx, s);
	guest_dark_order();
	if (drain_lab.active || drain_lab.cycle >= ARRAY_SIZE(observations))
		return -EPROTO;
	drain_lab.writes = qhw.writes;
	drain_lab.stops = qhw.rx_stops;
	drain_lab.index = 0;
	drain_lab.active = true;
	rc = guest_board_quiesce(ctx, s);
	drain_lab.active = false;
	if (rc || drain_lab.index != observations[drain_lab.cycle] ||
	    qhw.writes != drain_lab.writes + 1 || qhw.rx_stops != drain_lab.stops + 1) {
		pr_err("Guest drain cycle=%u samples=%u rc=%d\n", drain_lab.cycle, drain_lab.index, rc);
		return rc ?: -EPROTO;
	}
	drain_lab.cycle++;

	/* The old generation is still pinned until table retirement. */
	if (uf_rx2_measure_gem(&guest_rx2, ctl, &retired) != -ESTALE || retired.end_ns != 17)
		return -EPROTO;
	return guest_data_states(false);
}

/* The error of each engine fault, and how many stage reads it takes. */
static const struct {
	int error;
	unsigned int stages;
} data_faults[] = {
	[1] = { -ENXIO, 1 },		/* valid bit unreadable */
	[2] = { -ESTALE, 2 },		/* valid bit lost */
	[3] = { -ESTALE, 2 },		/* LAN receive closed */
	[4] = { -ESTALE, 2 },		/* both */
	[5] = { -ENXIO, 1 },		/* bit lost, drain status unreadable */
	[6] = { -ENXIO, 1 },		/* bit lost, page command failed */
	[7] = { -ETIMEDOUT, 1 },	/* bit lost, page command never ends */
	[8] = { -ENXIO, 1 },		/* the stage itself */
	[9] = { -ENXIO, 2 },
	[10 ... 16] = { -ESTALE, 2 },
};

static void guest_data_inject(unsigned int i)
{
	data_status.fault = i;
	data_status.stages = 0;
	if (i == 2 || (i >= 4 && i <= 7))
		pon.flip = BIT(hw.queues.layout.tx_sid - 64);
	if (i == 3 || i == 4)
		WRITE_ONCE(guest_port.ingress.closed, true);
	switch (i) {
	case 1: pon.fault = PON_VALID_READ; break;
	case 5: pon.fault = PON_DRAIN_READ; break;
	case 6: pon.fault = PON_PAGES_WRITE; break;
	case 7: pon.fault = PON_PAGES_STUCK; break;
	}
}

static int guest_data_sense_checks(void)
{
	unsigned int pass, i, writes = qhw.writes, observations = hw.observations, drains = pon.drains;

	if (data_status.phases != 7 || !hw.published || !qhw.direct)
		return -EPROTO;
	for (pass = 0; pass < 2; pass++) {
		for (i = 1; i <= 16; i++) {
			struct uf_queue_sample queues, previous;
			struct uf_encryption_sample gem, prior;
			bool struck;
			int rc;

			memset(&previous, 0x5a, sizeof(previous));
			memcpy(&queues, &previous, sizeof(previous));
			memset(&prior, 0xa5, sizeof(prior));
			memcpy(&gem, &prior, sizeof(prior));
			guest_data_inject(i);
			rc = pass ? ctl->net.read_encryption(ctl, &gem) : ctl->net.read_queues(ctl, &queues);
			data_status.fault = 0;
			struck = guest_pon_struck();
			WRITE_ONCE(guest_port.ingress.closed, false);
			if (!struck || rc != data_faults[i].error || data_status.stages != data_faults[i].stages ||
			    memcmp(&queues, &previous, sizeof(queues)) || memcmp(&gem, &prior, sizeof(gem)) ||
			    qhw.writes != writes || pon.drains != drains ||
			    hw.observations != observations || !hw.published) {
				pr_err("Guest data feedback pass=%u fault=%u rc=%d stages=%u\n",
				       pass, i, rc, data_status.stages);
				return -EPROTO;
			}
			if (pass)
				data_status.gem_faults++;
			else
				data_status.queue_faults++;
		}
	}
	return guest_data_states(true);
}
