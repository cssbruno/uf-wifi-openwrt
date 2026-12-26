// SPDX-License-Identifier: GPL-2.0-only
/* Compile the driver against a deterministic clock. No bus or real sleeps. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t u64;
typedef uint32_t u32;
#define NSEC_PER_USEC 1000U
#define NSEC_PER_MSEC 1000000U
#define DIV_ROUND_UP(x, n) (((x) + (n) - 1) / (n))
#define min_t(type, a, b) ((type)(a) < (type)(b) ? (type)(a) : (type)(b))
#define ASSERT_RTNL() ((void)0)
#define netdev_err(...) ((void)0)

enum uf_trip { NONE, UF_TRIP_SHUTDOWN, UF_TRIP_INHIBIT, UF_TRIP_SUPPLY, UF_TRIP_TIMEOUT };
struct uf_controller;
struct uf_optics {
	u32 settle_us, shutdown_timeout_us;
	void (*halt)(struct uf_controller *);
	int (*power)(struct uf_controller *, bool);
	int (*powered)(struct uf_controller *, bool);
};
struct uf_eu_target {
	void *ctx;
	int (*inhibited)(void *);
};
struct uf_controller {
	struct {
		struct uf_eu_target monitor;
		struct uf_optics line;
		u64 start_deadline_ns;
		bool running, hold_required, power_fault;
		enum uf_trip first;
	} io;
};

static struct {
	u64 now, delay;
	char trace[64];
	unsigned int count, fail_at, delay_at, sleeps;
	int rc, sleep_shift_ns;
} sim;
static unsigned int scenarios;

static int event(char name)
{
	assert(sim.count + 1 < sizeof(sim.trace));
	sim.trace[sim.count++] = name;
	if (sim.count == sim.delay_at)
		sim.now += sim.delay;
	return sim.count == sim.fail_at ? sim.rc : 0;
}

static int inhibited(void *ctx)
{
	assert(ctx == &sim);
	return event('I');
}

static void halt(struct uf_controller *c)
{
	assert(c->io.monitor.ctx == &sim);
	event('H');
}

static int power(struct uf_controller *c, bool on)
{
	assert(c->io.monitor.ctx == &sim && !on);
	return event('P');
}

static int powered(struct uf_controller *c, bool on)
{
	assert(c->io.monitor.ctx == &sim);
	return event(on ? 'T' : 'F');
}

static void uf_eu_unpin(struct uf_eu_target *target)
{
	assert(target->ctx == &sim);
	event('U');
}

static u64 ktime_get_boottime_ns(void)
{
	return sim.now;
}

static void usleep_range(u32 min, u32 max)
{
	assert(min && min <= 1000 && max == min + 1);
	assert(sim.sleeps++ < 10);
	sim.now += (u64)min * NSEC_PER_USEC + sim.sleep_shift_ns;
	sim.sleep_shift_ns = 0;
}

static int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err)
{
	if (!c->io.first)
		c->io.first = reason;
	return err < 0 ? err : -EIO;
}

static int check_deadlines(struct uf_controller *c)
{
	assert(c->io.hold_required && !c->io.running);
	return 0;
}

#include "supply_code.h"

static struct uf_controller start(u32 us)
{
	struct uf_controller c = {0};

	scenarios++;
	memset(&sim, 0, sizeof(sim));
	sim.now = 10000000;
	c.io.line = (struct uf_optics){ us, 5, halt, power, powered };
	c.io.monitor = (struct uf_eu_target){ &sim, inhibited };
	c.io.hold_required = true;
	c.io.start_deadline_ns = sim.now + (u64)us * NSEC_PER_USEC + 1;
	return c;
}

static void settling(void)
{
	static const u32 intervals[] = {1, 999, 1000, 1001, 3001};
	struct uf_controller c;
	unsigned int i, j;
	u64 base;

	for (i = 0; i < sizeof(intervals) / sizeof(intervals[0]); i++) {
		c = start(intervals[i]);
		base = sim.now;
		assert(!uf_optics_settle(&c) && c.io.first == NONE);
		assert(sim.now - base == intervals[i] * NSEC_PER_USEC);
		assert(sim.sleeps == DIV_ROUND_UP(intervals[i], 1000));
		assert(sim.count == 2 * (sim.sleeps + 1));
		for (j = 0; j < sim.count; j += 2)
			assert(!memcmp(sim.trace + j, "IT", 2));
	}
	/* Feedback latency cannot be credited against the quiet period. */
	c = start(1001);
	sim.delay_at = 2;
	sim.delay = 123456;
	c.io.start_deadline_ns += sim.delay;
	assert(!uf_optics_settle(&c) && sim.now + 1 == c.io.start_deadline_ns);
	c = start(10);
	sim.delay_at = 2;
	sim.delay = 1;
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !sim.sleeps);
	c = start(10);
	sim.sleep_shift_ns = -1;
	c.io.start_deadline_ns += 1000;
	assert(!uf_optics_settle(&c) && sim.sleeps == 2 && sim.now == 10010999);
	c = start(10);
	sim.sleep_shift_ns = 1;
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !strcmp(sim.trace, "ITI"));
	c = start(10);
	sim.delay_at = 4;
	sim.delay = 1;
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !strcmp(sim.trace, "ITIT"));
	for (i = 0; i <= 1; i++) {
		c = start(10);
		sim.sleep_shift_ns = -10000 - (int)i;
		assert(uf_optics_settle(&c) == -ETIMEDOUT && sim.sleeps == 1);
	}
	c = start(0);
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !sim.sleeps);
	c = start(UINT32_MAX);
	c.io.start_deadline_ns--;
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !sim.sleeps);
	c = start(10);
	sim.now = UINT64_MAX - 1;
	assert(uf_optics_settle(&c) == -ETIMEDOUT && !strcmp(sim.trace, "I"));
	c = start(1);
	c.io.hold_required = false;
	assert(uf_optics_settle(&c) == -ENOLINK && !sim.count);
	/* Before, between and after the two sleeps. */
	for (i = 1; i <= 6; i++)
		for (j = 0; j < 2; j++) {
			c = start(1001);
			sim.fail_at = i;
			sim.rc = j ? 1 : -ENOLINK;
			assert(uf_optics_settle(&c) == (j ? -EIO : -ENOLINK));
			assert(c.io.first == (i % 2 ? UF_TRIP_INHIBIT : UF_TRIP_SUPPLY));
			assert(sim.count == i && sim.sleeps == (i - 1) / 2);
		}
}

static void check_cut(struct uf_controller *c, u64 began, enum uf_trip reason)
{
	uf_optics_shutdown(c, began);
	assert(!strcmp(sim.trace, "HIPFIFU"));
	assert(c->io.first == reason && c->io.power_fault == (reason != NONE));
	assert(!c->io.monitor.inhibited && !c->io.monitor.ctx);
	assert(!c->io.hold_required && !c->io.start_deadline_ns);
	uf_optics_shutdown(c, began);
	assert(!strcmp(sim.trace, "HIPFIFU"));
	assert(c->io.first == reason && c->io.power_fault == (reason != NONE));
}

static void shutdown_tests(void)
{
	unsigned int i, j;
	struct uf_controller c;

	/* Include admission closure, halt, both interlocks and both off reads. */
	for (i = 0; i <= 6; i++)
		for (j = 0; j <= 1; j++) {
			c = start(1);
			sim.delay_at = i;
			sim.delay = 5000 + j;
			check_cut(&c, sim.now - (i ? 0 : sim.delay), j ? UF_TRIP_SHUTDOWN : NONE);
		}
	for (i = 2; i <= 6; i++)
		for (j = 0; j <= 1; j++) {
			c = start(1);
			sim.fail_at = i;
			sim.rc = j ? 1 : -ENOLINK;
			check_cut(&c, sim.now, UF_TRIP_SHUTDOWN);
		}
	c = start(1);
	c.io.first = UF_TRIP_SUPPLY;
	check_cut(&c, sim.now - 5001, UF_TRIP_SUPPLY);
	c = start(1);
	check_cut(&c, sim.now + 1, UF_TRIP_SHUTDOWN);
	c = start(1);
	c.io.line.shutdown_timeout_us = 0;
	check_cut(&c, sim.now, UF_TRIP_SHUTDOWN);
	c = start(1);
	c.io.line.shutdown_timeout_us = UINT32_MAX;
	sim.delay_at = 6;
	sim.delay = (u64)UINT32_MAX * NSEC_PER_USEC;
	check_cut(&c, sim.now, NONE);
}

int main(void)
{
	unsigned int before;

	settling();
	before = scenarios;
	shutdown_tests();
	printf("Optical supply: %u settling and %u cutoff scenarios passed\n",
	       before, scenarios - before);
	return 0;
}
