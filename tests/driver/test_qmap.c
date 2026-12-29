// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
#include "rtl9607c_qmap.h"
#define KEEP(name) static typeof(uf_qmap_##name) * const __used keep_uf_qmap_##name = uf_qmap_##name
KEEP(reserve);
KEEP(read);
KEEP(publish);
KEEP(stop);
KEEP(release);
#else
#include "test_qmap_bus.h"

static int run(void)
{
	struct uf_queue_sample out;
	int rc = uf_qmap_reserve(&scheduler, &ctl, &svc, &lease);

	if (rc)
		return rc;
	assert(lease.map == &bus && lease.tcont_slot == svc.queues.tcont_slot && lease.traffic == 2);
	rc = uf_qmap_publish(&scheduler, &ctl, &svc);
	if (rc)
		return rc;
	rc = uf_qmap_read(&scheduler, &ctl, &out);
	if (rc)
		return rc;
	assert(out.rx_enabled && out.tx_enabled && out.generation == 77);
	sim.online = false;
	rc = uf_qmap_stop(&scheduler, &ctl, &svc);
	return rc ? rc : uf_qmap_release(&scheduler, &ctl, &svc, false);
}

static struct {
	int take, give;
	unsigned int claims, drops, checks, stale;
} owner;

static int claim_data(void *ctx, const struct uf_pon_service *s)
{
	assert(ctx == &ctl && s == &svc && scheduler.pinned && !sim.writes);
	owner.claims++;
	return owner.take;
}

static int drop_data(void *ctx, const struct uf_pon_service *s)
{
	assert(ctx == &ctl && s == &svc && scheduler.pinned && !scheduler.held.generation);
	assert(!memcmp(&initial, &bus, sizeof(bus)));
	owner.drops++;
	return owner.give;
}

static bool valid_data(struct uf_qmap *q, const struct uf_pon_service *s)
{
	assert(q == &scheduler && s == &svc);
	return ++owner.checks != owner.stale;
}

static int acquire(void)
{
	return uf_qmap_acquire(&scheduler, &ctl, &svc, &lease, valid_data);
}

static void begin_claim(void)
{
	setup(17, 87, 2);
	memset(&owner, 0, sizeof(owner));
	scheduler.claim = claim_data;
	scheduler.drop = drop_data;
}

static void check_pinned(void)
{
	unsigned int calls = sim.calls, claims = owner.claims, drops = owner.drops;

	assert(scheduler.pinned && scheduler.blocked && ctl.net.bank.blocked);
	assert(acquire() == -EBUSY);
	assert(uf_qmap_return(&scheduler, &ctl, &svc, false) == -ESTALE);
	assert(calls == sim.calls && claims == owner.claims && drops == owner.drops);
}

static void check_arbitration(void)
{
	static const int errors[] = { -EINVAL, -EAGAIN, 1 };
	unsigned int i;

	begin_claim();
	owner.stale = 1;
	assert(acquire() == -ESTALE && !owner.claims && !scheduler.pinned);
	owner.take = -EAGAIN;
	assert(acquire() == -EAGAIN && !scheduler.pinned && !owner.drops && !sim.calls);
	owner.take = 0;
	assert(!acquire() && scheduler.pinned && owner.claims == 2);
	assert(acquire() == -EBUSY && owner.claims == 2 && !owner.drops);
	sim.online = false;
	assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
	assert(!uf_qmap_return(&scheduler, &ctl, &svc, false));
	assert(!scheduler.pinned && owner.drops == 1 && !ctl.net.bank.blocked);
	assert(uf_qmap_return(&scheduler, &ctl, &svc, false) == -ESTALE && owner.drops == 1);

	begin_claim();
	owner.stale = 2;
	assert(acquire() == -ESTALE && owner.claims == 1 && owner.drops == 1);
	assert(!scheduler.pinned && !sim.calls && !lease.map && !ctl.net.bank.blocked);

	for (i = 0; i < 3; i++) {
		int expected = i ? -EIO : -EINVAL;

		if (errors[i] != -EAGAIN) {
			begin_claim();
			owner.take = errors[i];
			assert(acquire() == expected && !sim.calls && !owner.drops);
			check_pinned();
		}
		begin_claim();
		owner.give = errors[i];
		sim.fail = 1;
		sim.error = -ENXIO;
		assert(acquire() == expected && !sim.writes && !lease.map && owner.drops == 1);
		check_pinned();

		begin_claim();
		owner.give = errors[i];
		assert(!acquire());
		sim.online = false;
		assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
		assert(uf_qmap_return(&scheduler, &ctl, &svc, false) == expected);
		assert(owner.drops == 1 && !scheduler.held.generation);
		check_pinned();
	}
	begin_claim();
	sim.drop = 1;
	assert(acquire() == -ESTALE && !owner.drops && !lease.map);
	check_pinned();
	begin_claim();
	assert(!acquire());
	sim.online = false;
	assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
	assert(uf_qmap_return(&scheduler, &ctl, &svc, true) == -EBUSY && !owner.drops);
	check_pinned();
	puts("GPON scheduler owner: contention, two stale offers and ten retained reservations");
}

static void check_profiles(void)
{
	struct uf_queue_route routes[2];
	struct uf_qmap_pair pairs[2];

	setup(17, 87, 2);
	routes[0] = routes[1] = route;
	pairs[0] = pairs[1] = pair;
	routes[1].vlans.vid[0] = 601;
#define VALID() uf_qmap_profile_valid(routes, pairs, 2, route.layout.tcont, 1, 64)
	assert(VALID());
	assert(!uf_qmap_profile_valid(routes, NULL, 2, route.layout.tcont, 1, 64));
	assert(!uf_qmap_profile_valid(routes, pairs, 2, route.layout.tcont, 1, 87));
	pairs[1].parked_us--;
	assert(!VALID());
	pairs[1] = pair;
	pairs[1].parked_ds--;
	assert(!VALID());
	pairs[1] = pair;
	routes[1].layout.tcont_slot = 16;
	assert(!VALID());
	pairs[1].local_us++;
	assert(VALID());
	pairs[1] = pair;
	routes[1].layout.tcont_slot = 24;
	assert(VALID());
	pairs[1].local_us = 31;
	assert(!VALID());
	pairs[1] = pair;
	pairs[1].selector_ds = 3;
	assert(!VALID());
	pairs[1] = pair;
	pairs[0].parked_ds = pairs[1].parked_ds = 3;
	assert(!VALID());
	pairs[0] = pair;
	pairs[1] = pair;
	pairs[1].parked_us = 128;
	assert(!VALID());
	assert(!sim.calls);
#undef VALID
}

static void check_fields(void)
{
	unsigned int i, j, k, n = 0, excluded = 0;

	for (i = 0; i < 32; i++)
		for (j = 0; j < 128; j++)
			for (k = 0; k < 3; k++) {
				setup(i, j, k);
				if (i >= 24 && pair.local_us == 31) {
					assert(run() == -EACCES && !sim.calls);
					excluded++;
					continue;
				}
				assert(!run() && !memcmp(&bus, &initial, sizeof(bus)));
				assert(!scheduler.held.generation && !scheduler.blocked && !ctl.net.bank.blocked);
				assert(sim.opens == 1 && sim.closes == 1 && sim.writes == 6);
				n++;
			}
	assert(n == 12192 && excluded == 96);
	puts("GPON scheduler: 12192 full cycles, 96 reserved-queue refusals");
}

static void check_failures(void)
{
	unsigned int calls, i, j, faults = 0;
	static const int errors[] = { -ENXIO, 1, -EAGAIN };

	setup(17, 87, 2);
	assert(!run());
	calls = sim.calls;
	for (i = 1; i <= calls; i++)
		for (j = 0; j < 3; j++) {
			setup(17, 87, 2);
			sim.fail = i;
			sim.error = errors[j];
			assert(run() == (j ? -EIO : -ENXIO));
			if (scheduler.blocked) {
				unsigned int before = sim.calls;

				assert(ctl.net.bank.blocked && scheduler.held.generation == 77);
				assert(uf_qmap_reserve(&scheduler, &ctl, &svc, &lease) == -EBUSY);
				assert(before == sim.calls);
			}
			faults++;
		}
	for (i = 1; i <= 6; i++) {
		setup(17, 87, 2);
		sim.drop = i;
		assert(run() == -ESTALE);
		if (i == 3)
			assert(!sim.feedback.rx_enabled && !sim.feedback.tx_enabled && scheduler.stopped);
		else
			assert(scheduler.blocked && ctl.net.bank.blocked);
		if (i == 4)
			assert(sim.closes && !sim.feedback.rx_enabled);
	}
	printf("GPON scheduler: %u access failures and six lost writes\n", faults);
}

static void check_refusals(void)
{
	unsigned int i;

	for (i = 0; i < 25; i++) {
		setup(17, 87, 2);
		switch (i) {
		case 0: scheduler.policy = UF_QMAP_UNQUALIFIED; break;
		case 1: scheduler.lower = &other; break;
		case 2: ctl.net.conduit = &other; break;
		case 3: ctl.map = NULL; break;
		case 4: ctl.net.bank.map = NULL; break;
		case 5: svc.lower = &other; break;
		case 6: ctl.queues_bound.us_descriptor++; break;
		case 7: scheduler.count = 0; break;
		case 8: svc.vlans.vid[0]++; break;
		case 9: svc.tx_sid--; break;
		case 10: pair.selector_ds = 3; break;
		case 11: pair.local_us = 32; break;
		case 12: bus.enable = 0; break;
		case 13: bus.slots[17] = 0; break;
		case 14: bus.slots[19] = bus.slots[17]; break;
		case 15: bus.valid[2] |= 1U << 23; break;
		case 16: bus.us[21] ^= 1U << 21; break;
		case 17: bus.ds[2] ^= 1U << 16; break;
		case 18: sim.feedback.tx_idle = 0; break;
		case 19: sim.feedback.rx_idle = 0; break;
		case 20: sim.short_at = 1; break;
		case 21: sim.feedback.epoch--; break;
		case 22: sim.expire = 3; break;
		case 23: ctl.gtc.automatic = true; ctl.omcc.ops.sid = svc.rx_sid; break;
		case 24: ctl.gtc.automatic = true; ctl.omcc.ops.tcont_slot = 17; break;
		}
		assert(run() < 0 && !sim.writes && !sim.opens && !scheduler.held.generation);
	}
	puts("GPON scheduler: 25 refusals before any write");
}

static void check_retirement(void)
{
	struct uf_pon_service stale;
	struct uf_queue_sample out, before;
	unsigned int i, calls;

	for (i = 0; i < 9; i++) {
		setup(17, 87, 2);
		assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease));
		assert(!uf_qmap_publish(&scheduler, &ctl, &svc));
		stale = svc;
		stale.generation++;
		calls = sim.calls;
		assert(uf_qmap_stop(&scheduler, &ctl, &stale) == -ESTALE);
		assert(uf_qmap_release(&scheduler, &ctl, &stale, false) == -ESTALE);
		assert(uf_qmap_publish(&scheduler, &ctl, &svc) == -ESTALE);
		assert(calls == sim.calls);
		sim.online = false;
		switch (i) {
		case 0: sim.feedback.rx_idle = 0; break;
		case 1: sim.feedback.tx_idle = 0; break;
		case 2: sim.feedback.revision--; break;
		case 3: sim.error = -ENXIO; sim.fail = sim.calls + 1; break;
		case 4: sim.error = 1; sim.fail = sim.calls + 3; break;
		}
		if (i < 5) {
			assert(uf_qmap_stop(&scheduler, &ctl, &svc) < 0);
			assert(scheduler.blocked && ctl.net.bank.blocked);
			assert(!sim.feedback.rx_enabled && !sim.feedback.tx_enabled);
			calls = sim.calls;
			assert(uf_qmap_stop(&scheduler, &ctl, &svc) < 0 && sim.calls == calls);
		} else {
			assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
			assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
			if (i == 5)
				ctl.net.bank.generation = 77;
			if (i == 6)
				sim.online = true;
			if (i == 7)
				bus.ds[2] ^= 1U << 16;
		}
		assert(uf_qmap_release(&scheduler, &ctl, &svc, i == 8) < 0);
		assert(scheduler.blocked && ctl.net.bank.blocked && scheduler.held.generation == 77);
		assert(sim.writes == 4 && sim.closes == 1);
	}
	setup(17, 87, 2);
	assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease));
	memset(&out, 0x55, sizeof(out));
	memcpy(&before, &out, sizeof(out));
	for (i = 1; i <= 13; i++) {
		sim.error = -ENXIO;
		sim.fail = sim.calls + i;
		assert(uf_qmap_read(&scheduler, &ctl, &out) == -ENXIO);
		assert(!memcmp(&out, &before, sizeof(out)));
	}
	setup(0, 0, 0);
	assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease));
	for (i = 1; i <= 13; i++) {
		sim.short_at = sim.calls + i;
		assert(uf_qmap_read(&scheduler, &ctl, &out) == -ESTALE);
		assert(!memcmp(&out, &before, sizeof(out)) && sim.writes == 2);
	}
	puts("GPON scheduler: nine quarantines, 13 errors and 13 missing values with untouched output");
}

static struct {
	unsigned int calls, queue;
	int error;
} flush;

/* Both directions are closed by now. The routes and the reservation are
 * still in place. */
static int flush_queue(void *ctx, unsigned int queue)
{
	assert(ctx == &ctl && !sim.feedback.rx_enabled && !sim.feedback.tx_enabled);
	assert(sim.closes == 1 && sim.writes == 4 && scheduler.held.generation == 77);
	assert(!scheduler.stopped && !scheduler.live);
	flush.calls++;
	flush.queue = queue;
	return flush.error;
}

static void begin_flush(unsigned int slot, int error)
{
	setup(slot, 87, 2);
	scheduler.flush = flush_queue;
	memset(&flush, 0, sizeof(flush));
	flush.error = error;
	assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease));
	assert(!uf_qmap_publish(&scheduler, &ctl, &svc) && !flush.calls);
	sim.online = false;
}

static void check_flush(void)
{
	static const int errors[] = { -ENXIO, -EBUSY, -ETIMEDOUT, 1 };
	unsigned int i, calls;

	for (i = 0; i < 32; i++) {
		begin_flush(i, 0);
		assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
		assert(flush.calls == 1 && flush.queue == (i / 8) * 32 + pair.local_us);
		assert(!uf_qmap_stop(&scheduler, &ctl, &svc) && flush.calls == 1);
		assert(!uf_qmap_release(&scheduler, &ctl, &svc, false));
		assert(flush.calls == 1 && !memcmp(&bus, &initial, sizeof(bus)));
	}

	/* An uncertain drain keeps the reservation, and is never repeated. */
	for (i = 0; i < 4; i++) {
		begin_flush(17, errors[i]);
		assert(uf_qmap_stop(&scheduler, &ctl, &svc) == (i == 3 ? -EIO : errors[i]));
		assert(flush.calls == 1 && scheduler.blocked && ctl.net.bank.blocked && !scheduler.stopped);
		calls = sim.calls;
		assert(uf_qmap_stop(&scheduler, &ctl, &svc) == -EIO);
		assert(flush.calls == 1 && sim.calls == calls);
		assert(uf_qmap_release(&scheduler, &ctl, &svc, false) < 0);
		assert(scheduler.held.generation == 77 && sim.writes == 4);
	}
	/* Do not drain a queue that may still be fed. */
	for (i = 0; i < 2; i++) {
		begin_flush(17, 0);
		if (i) {
			sim.drop = sim.writes + 1;
		} else {
			sim.error = -ENXIO;
			sim.fail = sim.calls + 1;
		}
		assert(uf_qmap_stop(&scheduler, &ctl, &svc) == (i ? -ESTALE : -ENXIO));
		assert(!flush.calls && scheduler.blocked && scheduler.held.generation == 77);
	}
	puts("GPON scheduler: one drain per stop, four failed drains and two unconfirmed closes");
}

/* Exercise the qualified management bit independently from the data
 * scheduler. Derive the expected register values without its helpers. */
static struct uf_omcc_sid setup_omcc(unsigned int slot, unsigned int sid)
{
	unsigned int queue, shift = 7 * (sid % 4);

	setup(slot, sid, 0);
	ctl.gtc.automatic = true;
	ctl.omcc.ops.sid = sid;
	ctl.omcc.ops.tcont_slot = slot;
	queue = (slot / 8) * 32 + pair.local_us;
	bus.us[sid / 4] = (bus.us[sid / 4] & ~(127U << shift)) | (queue << shift);
	initial = bus;
	sim.feedback.rx_enabled = 1;
	return (struct uf_omcc_sid){ UF_OMCC_SID_EXCLUSIVE, &bus, sid, slot, pair.local_us };
}

static void check_omcc_sid(void)
{
	unsigned int i, j, active = 0, special = 0;
	struct uf_omcc_sid p;

	for (i = 0; i < 32; i++) {
		for (j = 0; j < 128; j++) {
			struct regmap expected;
			p = setup_omcc(i, j);
			if (i >= 24 && p.local_us == 31) {
				assert(uf_omcc_sid_command(&p, &ctl, true) == -ESTALE && !sim.calls);
				special++;
				continue;
			}
			expected = initial;
			expected.valid[j / 32] |= 1U << (j % 32);
			assert(!uf_omcc_sid_command(&p, &ctl, true));
			assert(sim.writes == 1 && !memcmp(&bus, &expected, sizeof(bus)));
			assert(uf_omcc_sid_command(&p, &ctl, true) == -ESTALE && sim.writes == 1);
			/* A change cannot retarget the closing operation. */
			ctl.omcc.ops.sid ^= 1;
			assert(uf_omcc_sid_path(&p, &ctl, true, true) == -ESTALE);
			assert(!uf_omcc_sid_command(&p, &ctl, false));
			assert(sim.writes == 2 && !memcmp(&bus, &initial, sizeof(bus)));
			active++;
		}
	}
	assert(active == 4064 && special == 32);
	for (i = 0; i < 12; i++) {
		p = setup_omcc(17, 87);
		switch (i) {
		case 0: p.policy = UF_OMCC_SID_UNVERIFIED; break;
		case 1: p.map = &initial; break;
		case 2: ctl.net.bank.map = &initial; break;
		case 3: p.sid = 128; break;
		case 4: p.tcont_slot = 32; break;
		case 5: p.local_us = 32; break;
		case 6: ctl.gtc.automatic = false; break;
		case 7: ctl.omcc.ops.tcont_slot++; break;
		case 8: bus.enable = 0; break;
		case 9: bus.slots[16] = bus.slots[17]; break;
		case 10: bus.slots[17] = 0; break;
		case 11: bus.us[21] ^= 1U << 21; break;
		}
		assert(uf_omcc_sid_command(&p, &ctl, true) == -ESTALE && !sim.writes);
		if (i < 6)
			assert(!sim.calls && uf_omcc_sid_command(&p, &ctl, false) == -ESTALE);
		else
			assert(!uf_omcc_sid_command(&p, &ctl, false));
	}
	/* Eleven register reads on either side of the masked command. */
	for (i = 1; i <= 23; i++) {
		for (j = 0; j < 2; j++) {
			int expected = -ENXIO;

			p = setup_omcc(17, 87);
			if (j && i != 12) {
				sim.short_at = i;
				expected = -ESTALE;
			} else {
				sim.fail = i;
				sim.error = j ? 1 : -ENXIO;
				if (j)
					expected = -EIO;
			}
			assert(uf_omcc_sid_command(&p, &ctl, true) == expected);
			assert(sim.writes == (i >= 12));
			assert(!uf_omcc_sid_command(&p, &ctl, false));
			assert(!memcmp(&bus, &initial, sizeof(bus)));
		}
	}
	p = setup_omcc(0, 0);
	sim.drop = 1;
	assert(uf_omcc_sid_command(&p, &ctl, true) == -ESTALE && sim.writes == 1);
	assert(!uf_omcc_sid_command(&p, &ctl, true));
	sim.drop = 3;
	assert(uf_omcc_sid_command(&p, &ctl, false) == -ESTALE && sim.writes == 3);
	assert(uf_omcc_sid_path(&p, &ctl, false, false) == -ESTALE && sim.writes == 3);
	puts("OMCC SID: 4064 routes, 32 special queues, 12 conflicts, 46 I/O faults, two dropped writes");
}

static void begin_drain(bool running)
{
	begin_claim();
	scheduler.drain = (struct uf_qmap_drain){ .poll_us = 10, .timeout_us = 80 };
	assert(!acquire() && !uf_qmap_publish(&scheduler, &ctl, &svc));
	ctl.io.running = ctl.gtc.automatic = ctl.gtc.operational = running;
	ctl.state.phase = running ? UF_OPERATION : UF_STANDBY;
	ctl.io.supervision_end_ns = running ? now + 80001 : 0;
	sim.online = false;
	sim.rx_busy = 1;
}

static void blocked_drain(int expected)
{
	unsigned int calls, sleeps;
	int rc = uf_qmap_stop(&scheduler, &ctl, &svc);

	assert(rc == expected && sim.closes == 1 && sim.writes == 4 && !owner.drops);
	calls = sim.calls;
	sleeps = sim.sleeps;
	assert(uf_qmap_stop(&scheduler, &ctl, &svc) < 0 && calls == sim.calls && sleeps == sim.sleeps);
	check_pinned();
}

static void check_drain(void)
{
	static const struct uf_qmap_drain invalid[] = {
		{ 0, 10 }, { 1, 0 }, { 10, 20 }, { 11, 20 }, { ~0U, ~0U },
	};
	unsigned int i, j, n, a, b, start;

	for (i = 0; i < sizeof(invalid) / sizeof(*invalid); i++) {
		begin_claim();
		scheduler.drain = invalid[i];
		assert(acquire() == -EINVAL && !owner.claims && !sim.calls && !scheduler.pinned);
	}
	/* Every possible five-sample busy trace in each direction, both
	 * during service withdrawal and after confirmed optical cutoff. */
	for (i = 0; i < 2; i++) {
		for (a = 0; a < 32; a++) {
			for (b = 0; b < 32; b++) {
				unsigned int busy = a | b;
				u64 first;

				begin_drain(i);
				first = now;
				sim.rx_busy = a;
				sim.tx_busy = b;
				n = 1;
				if (busy & 1) {
					n = 2;
					while (busy & (3U << (n - 2)))
						n++;
				}
				start = sim.calls;
				assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
				assert(sim.samples == n && sim.sleeps == n - 1 && sim.closes == 1);
				assert(sim.calls == start + 3 + n * 13 && sim.writes == 4);
				assert(now == first + (n - 1) * 10000ULL);
				assert(ctl.io.supervision_end_ns == (i ? (s64)first + 80001 : 0));
				sim.rx_busy = sim.tx_busy = 0;
				assert(!uf_qmap_stop(&scheduler, &ctl, &svc) && sim.closes == 1);
				assert(!uf_qmap_return(&scheduler, &ctl, &svc, false));
				assert(!scheduler.pinned && owner.drops == 1 && !memcmp(&initial, &bus, sizeof(bus)));
			}
		}
	}
	for (i = 1; i <= 42; i++) {
		begin_drain(false);
		sim.fail = sim.calls + i;
		sim.error = -EBUSY;
		blocked_drain(-EBUSY);
		if (i <= 3)
			continue;
		begin_drain(false);
		sim.short_at = sim.calls + i;
		blocked_drain(-ESTALE);
	}
	for (i = 2; i <= 3; i++) {
		for (j = 1; j <= 13; j++) {
			begin_drain(false);
			sim.change_at = i;
			sim.change = j;
			blocked_drain(j == 10 ? -EBUSY : j == 11 ? -ECANCELED :
				      j == 13 ? -ETIMEDOUT : -ESTALE);
			assert(sim.sleeps == i - 1);
		}
	}
	for (i = 1; i <= 6; i++) {
		begin_drain(true);
		sim.sleep_fault = i;
		blocked_drain(i <= 3 ? -ETIMEDOUT : i <= 5 ? -ECANCELED : -ESTALE);
		assert(sim.sleeps == 1 && sim.samples == 1);
	}
	for (i = 0; i < 10; i++) {
		begin_drain(i >= 4);
		switch (i) {
		case 0: ctl.io.hold_required = true; break;
		case 1: ctl.io.monitor.inhibited = true; break;
		case 2: ctl.io.power_fault = true; break;
		case 3: ctl.net.bank.blocked = true; break;
		case 4: ctl.gtc.fault = true; break;
		case 5: ctl.gtc.automatic = false; break;
		case 6: ctl.state.phase = UF_STANDBY; break;
		case 7: ctl.io.supervision_end_ns--; break;
		case 8: ctl.io.supervision_end_ns = -1; break;
		case 9: ctl.io.supervision_end_ns = 0; break;
		}
		blocked_drain(-ECANCELED);
		assert(!sim.sleeps);
	}
	/* A new revision in O5 clears operational before the owner closes the
	 * service. That drain may wait like any other withdrawal. */
	begin_drain(true);
	ctl.gtc.operational = false;
	assert(!uf_qmap_stop(&scheduler, &ctl, &svc) && sim.sleeps == 2 && sim.closes == 1);
	/* In O6 a pending TX needs two spaced idle samples. Give it less
	 * than the full drain limit, then lose each permission in turn. */
	for (i = 0; i < 7; i++) {
		begin_drain(true);
		ctl.state.phase = UF_POPUP;
		ctl.gtc.operational = false;
		ctl.io.hold_required = ctl.io.monitor.inhibited = true;
		ctl.io.popup_end = now + 20001;
		sim.rx_busy = 0;
		sim.tx_busy = 1;
		switch (i) {
		case 0:
			assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
			assert(sim.sleeps == 2 && sim.samples == 3 && sim.closes == 1);
			assert(now + 1 == ctl.io.popup_end);
			assert(!uf_qmap_return(&scheduler, &ctl, &svc, false));
			assert(!scheduler.pinned && owner.drops == 1);
			continue;
		case 1: ctl.io.hold_required = false; break;
		case 2: ctl.io.popup_end = now + 10000; break;
		case 3: ctl.io.supervision_end_ns--; break;
		case 4: ctl.io.popup_end--; break;
		case 5: sim.sleep_fault = 7; break;
		case 6: ctl.io.popup_end = now + 100000; ctl.io.check_ns = 70000; break;
		}
		blocked_drain(-ECANCELED);
		assert(sim.sleeps == (i == 4 || i == 5));
	}
	/* Charges to either gate and to the very last read all count. */
	for (i = 1; i <= 42; i++) {
		begin_drain(false);
		sim.elapsed_at = sim.calls + i;
		sim.elapsed_ns = 60000;
		blocked_drain(-ETIMEDOUT);
		begin_drain(false);
		sim.elapsed_at = sim.calls + i;
		sim.elapsed_ns = 59999;
		assert(!uf_qmap_stop(&scheduler, &ctl, &svc) && sim.sleeps == 2);
	}
	begin_drain(false);
	sim.tx_busy = ~0U;
	blocked_drain(-ETIMEDOUT);
	assert(sim.samples == 8 && sim.sleeps == 7);
	begin_drain(false);
	assert(!uf_qmap_stop(&scheduler, &ctl, &svc));
	sim.feedback.tx_idle = 0;
	blocked_drain(-EBUSY);
	puts("Queue drain: 2048 paired traces, 84 deadline boundaries, 42 I/O faults, 39 missing reads");
	puts("Queue drain: 5 invalid profiles, 26 changed observations, 6 interrupted waits, 10 guard vetoes and 2 late busy states");
}

/* The OLT may turn decryption on or off for a provisioned port. Only the
 * controller's bound layout can carry that, and no other type may differ. */
static void check_decoder(void)
{
	struct uf_qmap_pair p;
	unsigned int bit;

	for (bit = 0; bit < 32; bit += 16) {
		setup(17, 87, 2);
		route.layout.traffic = 2 | (bit ^ 16);
		svc.queues.traffic = ctl.queues_bound.traffic = 2 | bit;
		sim.feedback.layout.traffic = 2 | bit;
		assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease) && lease.traffic == (2 | bit));
	}
	setup(17, 87, 2);
	svc.queues.traffic = 0x12;
	assert(uf_qmap_select(&scheduler, &svc, &p) == -ESTALE);
	ctl.queues_bound.traffic = svc.queues.traffic = 0x13;
	assert(uf_qmap_select(&scheduler, &svc, &p) == -EACCES);
	ctl.queues_bound.traffic = svc.queues.traffic = 0x14;
	assert(uf_qmap_select(&scheduler, &svc, &p) == -EACCES && !sim.writes);
	puts("Queue decoder: both directions of an OLT encryption order, 3 refusals");
}

static void check_service_equal(void)
{
	static const struct uf_pon_service base = {
		.lower = (struct net_device *)8, .epoch = 1ULL << 32, .revision = 2, .alloc = 300, .gem = 1200,
		.onu_id = 4, .rx_sid = 5, .tx_sid = 6, .generation = 7,
		.queues = { .tcont = 0x8001, .ctp = 1, .upstream = 0x8002, .downstream = 3,
			    .us_descriptor = 4, .ds_descriptor = 5, .tcont_slot = 6, .traffic = 7 },
		.encryption = UF_ENCRYPTION_CLEAR,
		.vlans = { .count = 2, .vid = { 303, 600 } },
	};
	struct uf_pon_service a = base, b;
	unsigned int i;

	assert(uf_service_equal(&a, &base) && !uf_service_equal(&a, NULL));
	a.vlans.vid[2] = 9; /* Beyond the count. */
	assert(uf_service_equal(&a, &base));
	for (i = 0; ; i++) {
		b = base;
		switch (i) {
		case 0: b.lower = NULL; break;
		case 1: b.epoch = 0; break;
		case 2: b.revision++; break;
		case 3: b.alloc++; break;
		case 4: b.gem++; break;
		case 5: b.onu_id++; break;
		case 6: b.rx_sid++; break;
		case 7: b.tx_sid++; break;
		case 8: b.generation++; break;
		case 9: b.queues.tcont++; break;
		case 10: b.queues.ctp++; break;
		case 11: b.queues.upstream++; break;
		case 12: b.queues.downstream++; break;
		case 13: b.queues.us_descriptor++; break;
		case 14: b.queues.ds_descriptor++; break;
		case 15: b.queues.tcont_slot++; break;
		case 16: b.queues.traffic++; break;
		case 17: b.encryption = UF_ENCRYPTION_ACTIVE; break;
		case 18: b.vlans.count = 1; break;
		case 19: b.vlans.vid[1]++; break;
		case 20: b.vlans.native ^= 1; break;
		case 21: b.queues.rx_sid++; break;
		case 22: b.queues.tx_sid++; break;
		default:
			/* No service at all is never the same service. */
			a.generation = b.generation = 0;
			assert(!uf_service_equal(&a, &b));
			printf("Service identity: %u single changes told apart\n", i);
			return;
		}
		assert(!uf_service_equal(&a, &b) && !uf_service_equal(&b, &a));
	}
}

int main(void)
{
	check_service_equal();
	check_omcc_sid();
	check_decoder();
	check_profiles();
	check_arbitration();
	check_fields();
	check_failures();
	check_refusals();
	check_retirement();
	check_drain();
	check_flush();
	return 0;
}
#endif
