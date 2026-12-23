// SPDX-License-Identifier: GPL-2.0-only
/* Host and MIPS. Exercise the actual controller adapter and reset writer
 * using the same RAM regmap as the standalone reset tests. */
#include <assert.h>
#include <stdio.h>
#include "test_regmap.h"
#include "rtl9607c_lane.h"
#include "onu_activation.h"

typedef unsigned long long u64;
#define ASSERT_RTNL() ((void)0)
#define regmap_read fixture_read
#include "lane_map.h"
#undef regmap_read

enum uf_trip { UF_TRIP_NONE, UF_TRIP_TIMEOUT, UF_TRIP_SUPPLY, UF_TRIP_INHIBIT };
struct uf_rxtx {
	struct { int (*inhibited)(void *); void *ctx; } monitor;
	struct { int (*powered)(struct uf_controller *, bool); } line;
	u64 start_deadline_ns;
	bool watching, hold_required, trip_latched, power_fault;
	bool running, requested, routed, staged;
	enum uf_trip reason;
};
struct uf_controller {
	struct uf_rxtx io;
	struct { bool owned; } fabric;
};

static struct {
	struct uf_controller c;
	struct uf_reset_tx tx;
	struct uf_reset_guard guard;
	struct regmap map;
	u64 now;
	unsigned int state, observations, callbacks, at, mode;
	unsigned int before, feedback, held;
	bool fired;
} lab;

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	int err = fixture_read(map, reg, value);

	if (!err && reg == UF_STATE)
		*value = lab.state;
	return err;
}

static u64 ktime_get_boottime_ns(void)
{
	return lab.now;
}

static int uf_guard_trip(struct uf_controller *c, enum uf_trip why, int err)
{
	assert(c == &lab.c);
	if (!c->io.trip_latched)
		c->io.reason = why;
	c->io.trip_latched = true;
	return err < 0 ? err : -EIO;
}

#include "lane_code.h"

static int powered(struct uf_controller *c, bool on)
{
	assert(c == &lab.c && on);
	return lab.feedback == 1 ? -EIO : 0;
}

static int inhibited(void *ctx)
{
	assert(ctx == &lab);
	return lab.feedback == 2 ? 1 : 0;
}

static void inject(void)
{
	assert(!lab.fired);
	lab.fired = true;
	lab.before = lab.map.clock_updates + lab.map.writes;
}

static int observe(void *ctx, struct uf_conditions *out, u64 *now)
{
	assert(ctx == &lab);
	*out = (struct uf_conditions){
		.model = UF_9607C_A, .version = UF_GTC_V1, .tx_inhibited = 1,
		.isolated = 1, .reference_verified = 1, .lane_locked = !lab.held,
	};
	*now = ++lab.now;
	if (++lab.observations != lab.at || lab.mode > 10)
		return 0;
	inject();
	switch (lab.mode) {
	case 1: case 2: lab.feedback = lab.mode; break;
	case 3: lab.now = lab.c.io.start_deadline_ns; break;
	case 4: lab.c.io.start_deadline_ns++; break;
	case 5: *now = lab.now - 2; break;
	case 6: *now = lab.now + 1; break;
	case 7: return 1;
	case 8: out->reference_verified = 0; break;
	case 9: lab.c.fabric.owned = true; break;
	case 10: lab.c.io.hold_required = false; break;
	default: assert(0);
	}
	return 0;
}

static int hook(void *ctx, u64 end)
{
	enum uf_phase phase = lab.tx.flow.phase;
	u64 expected = lab.guard.phase_end[phase - UF_WAIT_MODE];

	assert(ctx == &lab);
	if (lab.guard.deadline < expected)
		expected = lab.guard.deadline;
	if (lab.c.io.start_deadline_ns < expected)
		expected = lab.c.io.start_deadline_ns;
	assert(end == expected && lab.now < end);
	if (phase == UF_WAIT_MODE)
		lab.map.lane = UF_MODE_GPON;
	if (++lab.callbacks != lab.at || lab.mode < 11)
		return 0;
	inject();
	switch (lab.mode) {
	case 11: lab.now = end; break;
	case 12: lab.feedback = 1; break;
	case 13: lab.feedback = 2; break;
	case 14: return 1;
	default: assert(0);
	}
	return 0;
}

static void setup(void)
{
	lab.c = (struct uf_controller){ .io = {
		.monitor = { inhibited, &lab }, .line = { powered },
		.start_deadline_ns = 700, .watching = true, .hold_required = true,
	} };
	lab.tx = (struct uf_reset_tx){ 0 };
	lab.guard = (struct uf_reset_guard){
		.ctx = &lab, .observe = observe, .wait = hook,
		.deadline = 800, .phase_end = { 100, 200, 300, 400, 900 },
	};
	lab.map = (struct regmap){
		.model = UF_9607C_A, .version = UF_GTC_V1,
		.lane = UF_MODE_OFF, .clock_word = 0xd30, .positive_at = 2, .complete_at = 3,
		.tx_force = lab.held ? UF_BEN_MODE : 0,
	};
	lab.now = 10;
	lab.state = UF_STANDBY;
	lab.observations = lab.callbacks = lab.feedback = lab.before = 0;
	lab.at = lab.mode = 0;
	lab.fired = false;
}

static int run(void)
{
	static const struct uf_lane_ops ops = { hook, hook, hook };

	return uf_lane_prepare(&lab.c, &lab.map, &lab.tx, &lab.guard, &ops);
}

static void check_sequence(void)
{
	static const int errors[] = {
		0, -EIO, -EIO, -ETIMEDOUT, -ESTALE, -EIO, -EIO, -EIO, -EPERM,
		-EPERM, -EPERM, -ETIMEDOUT, -EIO, -EIO, -EIO,
	};
	unsigned int observations, callbacks, i, j, rejected = 0;

	setup();
	assert(!run() && lab.tx.effect == UF_COMPLETION_SEEN && lab.map.writes == 2);
	assert(lab.map.clock_updates == !lab.held &&
	       lab.tx.clock_effect == (lab.held ? UF_CLOCK_KEPT : UF_CLOCK_RELEASED));
	observations = lab.observations;
	callbacks = lab.callbacks;
	assert(observations > 20 && callbacks == 6);
	setup();
	lab.guard.deadline = 50;
	assert(!run());
	for (i = 1; i < sizeof(errors) / sizeof(errors[0]); i++) {
		for (j = 1; j <= (i <= 10 ? observations : callbacks); j++) {
			setup();
			lab.mode = i;
			lab.at = j;
			assert(run() == errors[i] && lab.fired && lab.tx.flow.phase == UF_STOPPED);
			assert(lab.before == lab.map.clock_updates + lab.map.writes);
			if (i == 1 || i == 12)
				assert(lab.c.io.reason == UF_TRIP_SUPPLY);
			if (i == 2 || i == 13)
				assert(lab.c.io.reason == UF_TRIP_INHIBIT);
			if (i == 3)
				assert(lab.c.io.reason == UF_TRIP_TIMEOUT);
			assert(run() == errors[i] && lab.before == lab.map.clock_updates + lab.map.writes);
			rejected++;
		}
	}
	for (i = 0; i < 16; i++) {
		setup();
		lab.state = i;
		assert(run() == (i == UF_STANDBY ? 0 : -ENOLINK));
		assert(lab.tx.effect == UF_COMPLETION_SEEN);
	}
	printf("Lane reset%s: %u refusals at %u observations and %u callbacks, 16 MAC states\n",
	       lab.held ? " with bursts held" : "", rejected, observations, callbacks);
}

int main(void)
{
	check_sequence();
	/* The board state: gate held, clock override kept, no lock evidence. */
	lab.held = 1;
	check_sequence();
	return 0;
}
