// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
#include "rtl9607c_gem.h"
static typeof(uf_gem_read) * const __used keep_uf_gem_read = uf_gem_read;
#else
#include "test_qmap_bus.h"
#include "rtl9607c_gem.h"

/* 13 queue events, status, RX/TX/TX/RX, status, 13 queue events. */
enum { FIRST = 14, LAST = 19, EVENTS = 32 };
static struct uf_gem_source source;
static struct uf_encryption_sample observed;
static unsigned int fault, at;

static int sense(void *ctx, struct uf_encryption_sample *v, u64 *stamp)
{
	int err = operation();

	assert(ctx == &observed && (sim.calls == FIRST || sim.calls == LAST));
	if (err || sim.calls == sim.short_at)
		return err;
	*stamp = now;
	*v = observed;
	if (sim.calls != at)
		return 0;
	switch (fault) {
	case 0: v->epoch--; break;
	case 1: v->revision--; break;
	case 2: v->generation--; break;
	case 3: v->onu_id++; break;
	case 4: v->alloc++; break;
	case 5: v->gem++; break;
	case 6: v->rx_sid++; break;
	case 7: v->tx_sid++; break;
	case 8: v->state = UF_ENCRYPTION_UNKNOWN; break;
	case 9: v->state = UF_ENCRYPTION_ACTIVE + 1; break;
	case 10: v->state = UF_ENCRYPTION_ACTIVE; break;
	case 11: *stamp = 0; break;
	case 12: (*stamp)--; break;
	case 13: (*stamp)++; break;
	case 14: now += source.interval_ns; break;
	case 15: scheduler.stopped = true; break;
	case 16: scheduler.blocked = true; break;
	case 17: scheduler.live = !scheduler.live; break;
	case 18: scheduler.held.revision++; break;
	case 19: scheduler.lower = &other; break;
	case 20: ctl.net.bank.blocked = true; break;
	case 21: ctl.net.bank.generation++; break;
	case 22: ctl.net.bank.grant.vid[0]++; break;
	case 23: pair.selector_ds ^= 1; break;
	case 24: scheduler.pair.local_us ^= 1; break;
	case 25: ctl.routes = NULL; break;
	case 26: ctl.net.bank.map = NULL; break;
	case 27: scheduler.observe = NULL; break;
	case 28: scheduler.held.generation = 0; break;
	case 29: ctl.queues_bound.traffic ^= 1; break;
	default: assert(false);
	}
	return 0;
}

static void prepare(unsigned int sid, bool published)
{
	setup(0, sid, sid % 3);
	now = 1000;
	at = 0;
	if (!sid)
		svc.onu_id = svc.alloc = svc.gem = 0;
	else if (sid == 127)
		svc.gem = 4095;
	svc.encryption = UF_ENCRYPTION_ACTIVE;
	bus.decoder = 0x80000000U | svc.queues.traffic;
	bus.gem = 0x40000000U | svc.gem;
	assert(!uf_qmap_reserve(&scheduler, &ctl, &svc, &lease));
	ctl.net.bank.generation = svc.generation;
	ctl.net.bank.grant = svc.vlans;
	if (published)
		assert(!uf_qmap_publish(&scheduler, &ctl, &svc));
	sim.calls = sim.opens = sim.closes = sim.writes = 0;
	source = (struct uf_gem_source){ &scheduler, &observed, sense, 50 };
	observed = (struct uf_encryption_sample){
		.epoch = svc.epoch, .revision = svc.revision, .generation = svc.generation,
		.onu_id = svc.onu_id, .alloc = svc.alloc, .gem = svc.gem,
		.rx_sid = svc.rx_sid, .tx_sid = svc.tx_sid, .state = UF_ENCRYPTION_CLEAR,
	};
}

static void check_sample(const struct uf_encryption_sample *out)
{
	assert(out->state == observed.state && out->epoch == svc.epoch && out->revision == svc.revision &&
	       out->generation == svc.generation && out->onu_id == svc.onu_id &&
	       out->alloc == svc.alloc && out->gem == svc.gem &&
	       out->rx_sid == svc.rx_sid && out->tx_sid == svc.tx_sid);
}

static void check(int expected)
{
	struct uf_encryption_sample out, saved;
	struct regmap previous = bus;
	int rc;

	memset(&out, 0xa5, sizeof(out));
	memcpy(&saved, &out, sizeof(saved));
	rc = uf_gem_read(&source, &ctl, &out);
	assert(rc == expected);
	if (rc) {
		assert(!memcmp(&saved, &out, sizeof(out)));
	} else {
		assert(sim.calls == EVENTS);
		check_sample(&out);
	}
	assert(!sim.writes && !sim.opens && !sim.closes && !memcmp(&bus, &previous, sizeof(bus)));
}

static void failures(bool published)
{
	static const int errors[] = { -ENXIO, -EAGAIN, 1 };
	unsigned int i, j;

	for (i = 1; i <= EVENTS; i++) {
		for (j = 0; j < sizeof(errors)/sizeof(errors[0]); j++) {
			prepare(0, published);
			sim.fail = i;
			sim.error = errors[j];
			check(j ? -EIO : -ENXIO);
			assert(sim.calls == i);
		}
		prepare(0, published);
		sim.expire = i;
		check(-ENOLINK);
		prepare(0, published);
		sim.short_at = i;
		check(i == FIRST || i == LAST ? -EIO : -ESTALE);
	}
	for (i = FIRST; i <= LAST; i += LAST - FIRST) {
		for (fault = 0; fault < 30; fault++) {
			int rc = -ESTALE;

			prepare(87, published);
			at = i;
			if (fault == 8)
				rc = -ENODATA;
			if (fault >= 11 && fault <= 13)
				rc = -EIO;
			if (fault == 14)
				rc = -ETIMEDOUT;
			if (fault == 19 || fault == 26 || fault == 27)
				rc = -ENODEV;
			check(rc);
		}
	}
	for (i = 0; i < 17; i++) {
		prepare(87, published);
		if (i < 5)
			bus.decoder ^= 1U << i;
		else
			bus.gem ^= 1U << (i - 5);
		check(-ESTALE);
	}
	prepare(127, published);
	bus.gem = ~0U;
	check(-ESTALE);
}

static void timed_measurements(void)
{
	struct uf_gem_measurement m, empty;
	unsigned int i;

	memset(&empty, 0xa5, sizeof(empty));
	for (i = 1; i <= EVENTS; i++) {
		prepare(87, true);
		sim.elapsed_at = i;
		sim.elapsed_ns = 49;
		assert(!uf_gem_measure(&source, &ctl, &m));
		assert(m.start_ns == 1000 && m.end_ns == 1049 &&
		       m.first_ns == (i <= FIRST ? 1049 : 1000) &&
		       m.last_ns == (i <= LAST ? 1049 : 1000));
		check_sample(&m.sample);
		assert(sim.calls == EVENTS && !sim.writes && !sim.opens && !sim.closes);
		prepare(87, true);
		sim.elapsed_at = i;
		sim.elapsed_ns = 50;
		memcpy(&m, &empty, sizeof(m));
		assert(uf_gem_measure(&source, &ctl, &m) == -ETIMEDOUT);
		assert(!memcmp(&m, &empty, sizeof(m)) && !sim.writes && !sim.opens && !sim.closes);
	}
	prepare(87, true);
	sim.fail = EVENTS;
	sim.error = -ENXIO;
	assert(uf_gem_measure(&source, &ctl, &m) == -ENXIO);
	assert(!memcmp(&m, &empty, sizeof(m)));
	assert(uf_gem_measure(&source, &ctl, NULL) == -EINVAL);
}

int main(void)
{
	unsigned int sid, phase;
	struct uf_encryption_sample out;

	timed_measurements();
	prepare(0, false);
	assert(uf_gem_read(NULL, &ctl, &out) == -EINVAL);
	assert(uf_gem_read(&source, NULL, &out) == -EINVAL);
	assert(uf_gem_read(&source, &ctl, NULL) == -EINVAL);
	source.interval_ns = 0;
	check(-EINVAL);
	source.interval_ns = 50;
	source.observe = NULL;
	check(-EINVAL);
	source.observe = sense;
	source.scheduler = NULL;
	check(-EINVAL);
	assert(!sim.calls);
	for (phase = 0; phase < 2; phase++) {
		for (sid = 0; sid < 128; sid++) {
			prepare(sid, phase);
			check(0);
			sim.calls = 0;
			observed.state = UF_ENCRYPTION_ACTIVE;
			check(0);
		}
		failures(phase);
	}
	puts("GEM status: 512 snapshots, 476 refused reads, 6 invalid inputs, no writes");
	return 0;
}
#endif
