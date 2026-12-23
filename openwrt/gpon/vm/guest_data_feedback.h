/* SPDX-License-Identifier: GPL-2.0-only */
/* Synthetic data engines. Only this fixture assigns a register offset.
 * Read the staged route independently of the current controller offer. */
static struct {
	unsigned int fault, stages, words, phases, cycles;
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

static int guest_drain_word(unsigned int *value)
{
	/* 1 = RX busy, 2 = TX busy. The last case briefly reports idle. */
	static const u8 traces[][6] = {
		{ 1, 0, 0 }, { 2, 2, 0, 0 }, { 3, 0, 1, 2, 0, 0 },
	};
	u64 now = ktime_get_boottime_ns();
	unsigned int n = drain_lab.index, cycle = drain_lab.cycle, busy;

	if (cycle >= ARRAY_SIZE(traces) || n >= ARRAY_SIZE(traces[0]) ||
	    hw.published || hw.queues.rx_enabled || hw.queues.tx_enabled ||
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
	busy = traces[cycle][n];
	if (busy & 1)
		*value &= ~BIT(2);
	if (busy & 2)
		*value |= BIT(0);
	if (busy) {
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
		case 16: out->layout.rx_sid ^= 1; break;
		}
	}
	return 0;
}

static int guest_data_word(unsigned int *value)
{
	const struct uf_queue_sample *s = &hw.queues;

	ASSERT_RTNL();
	lockdep_assert_not_held(&guest_poller.lock);
	lockdep_assert_not_held(&guest_tx_lock);
	if (!qhw.direct || !hw.reserved || hw.reserved != s->generation ||
	    s->rx_enabled > 1 || s->tx_enabled > 1 || s->rx_idle > 1 || s->tx_idle > 1)
		return -EPROTO;
	data_status.words++;
	*value = BIT(31) | (s->layout.rx_sid << 16) | (s->layout.tx_sid << 8) |
		 (!s->rx_enabled << 3) | (s->rx_idle << 2) | (s->tx_enabled << 1) | !s->tx_idle;
	if (drain_lab.active)
		return guest_drain_word(value);
	if (data_status.fault >= 32 && data_status.fault < 48) {
		*value = (*value & ~15U) | (data_status.fault & 15);
		return 0;
	}
	switch (data_status.fault) {
	case 1: return -ENXIO;
	case 2: *value &= ~BIT(31); break;
	case 3: *value = ~0U; break;
	case 4: *value ^= BIT(16); break;
	case 5: *value ^= BIT(8); break;
	case 6: *value ^= BIT(3); break;
	case 7: *value ^= BIT(1); break;
	case 0:
		if (!s->rx_enabled && s->tx_enabled)
			return -EPROTO;
		data_status.phases |= BIT(s->rx_enabled + s->tx_enabled);
		break;
	}
	return 0;
}

static const struct uf_data_feedback guest_data_feedback = {
	.policy = UF_DATA_FEEDBACK_DUPLEX, .status_reg = 0x110c, .status_valid = BIT(31),
	.rx_sid_mask = GENMASK(22, 16), .tx_sid_mask = GENMASK(14, 8),
	.rx_enabled = BIT(3), .rx_idle = BIT(2), .tx_enabled = BIT(1), .tx_idle = BIT(0),
	.inverted = BIT(3) | BIT(0), .stage = guest_data_stage, .interval_ns = 5ULL * NSEC_PER_SEC,
};

/* Vary all four raw signal bits without changing the switch, the
 * staged reservation, or the physical state of either virtual engine. */
static int guest_data_states(bool live)
{
	struct uf_queue_sample out, prior;
	unsigned int i, writes = qhw.writes;

	ASSERT_RTNL();
	if (!qhw.direct || !hw.reserved || !!hw.published != live)
		return -EPROTO;
	memset(&prior, 0x5a, sizeof(prior));
	for (i = 0; i < 16; i++) {
		bool rx = !(i & 8), tx = !!(i & 2), ri = !!(i & 4), ti = !(i & 1);
		int rc, expected = rx != live || tx != live ? -ESTALE :
				   !live && (!ri || !ti) ? -EBUSY : 0;

		memcpy(&out, &prior, sizeof(out));
		data_status.fault = 32 + i;
		data_status.words = data_status.stages = 0;
		rc = ctl->net.read_queues(ctl, &out);
		data_status.fault = 0;
		if (rc != expected || data_status.words != 1 || data_status.stages != 2 ||
		    qhw.writes != writes || !!hw.published != live ||
		    (rc && memcmp(&out, &prior, sizeof(out))) ||
		    (!rc && (out.rx_enabled != rx || out.tx_enabled != tx ||
			     out.rx_idle != ri || out.tx_idle != ti || out.generation != hw.reserved))) {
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

static int guest_data_sense_checks(void)
{
	unsigned int pass, i, writes = qhw.writes, observations = hw.observations;

	if (data_status.phases != 7 || !hw.published || !qhw.direct)
		return -EPROTO;
	for (pass = 0; pass < 2; pass++) {
		for (i = 1; i <= 16; i++) {
			struct uf_queue_sample queues, previous;
			struct uf_encryption_sample gem, prior;
			int rc, expected = i == 1 || i == 8 || i == 9 ? -ENXIO :
					   i == 2 || i == 3 ? -EIO : -ESTALE;

			memset(&previous, 0x5a, sizeof(previous));
			memcpy(&queues, &previous, sizeof(previous));
			memset(&prior, 0xa5, sizeof(prior));
			memcpy(&gem, &prior, sizeof(prior));
			data_status.fault = i;
			data_status.words = data_status.stages = 0;
			rc = pass ? ctl->net.read_encryption(ctl, &gem) : ctl->net.read_queues(ctl, &queues);
			data_status.fault = 0;
			if (rc != expected || data_status.words != (i != 8) ||
			    data_status.stages != (i <= 5 || i == 8 ? 1 : 2) ||
			    memcmp(&queues, &previous, sizeof(queues)) || memcmp(&gem, &prior, sizeof(gem)) ||
			    qhw.writes != writes || hw.observations != observations || !hw.published) {
				pr_err("Guest data feedback pass=%u fault=%u rc=%d stages=%u words=%u\n",
				       pass, i, rc, data_status.stages, data_status.words);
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
