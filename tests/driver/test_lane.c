// SPDX-License-Identifier: GPL-2.0-only
/* Host and MIPS. Exercise the actual controller adapter and reset writer
 * using the same RAM regmap as the standalone reset tests. */
#include <assert.h>
#include <stdio.h>
#include "test_regmap.h"
#include "rtl9607c_lane.h"
#include "onu_activation.h"

typedef unsigned long long u64;
#define NSEC_PER_MSEC 1000000ULL
#define ASSERT_RTNL() ((void)0)
#define netdev_err(dev, ...) ((void)(dev), lab.reports++, (void)snprintf((char[160]){ 0 }, 160, __VA_ARGS__))
#define regmap_read fixture_read
#define regmap_update_bits_check fixture_update
#include "lane_map.h"
#undef regmap_read
#undef regmap_update_bits_check
#define UF_MAC_STARTUP
#include "rtl9607c_mac.h"
#include "rtl9607c_channel.h"

enum uf_trip { UF_TRIP_NONE, UF_TRIP_TIMEOUT, UF_TRIP_SUPPLY, UF_TRIP_INHIBIT, UF_TRIP_SIGNAL };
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
	struct { struct net_device *pon; } net;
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
	unsigned int reports;
	/* The MAC after its reset. Read back what was written, no more. */
	struct {
		unsigned int reg[64], word[64], used, ops, fail, fault, lossy, delta, open, closed;
		unsigned int message[8][6], valid;
		unsigned int slow;	/* reads before the lane reports ready */
		bool flicker;		/* ready at the first look only */
		unsigned int drop_reads, drop_change;
		unsigned int stuck;	/* configuration word that ignores one clear */
	} mac;
} lab;

static unsigned int *cell(unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < lab.mac.used; i++)
		if (lab.mac.reg[i] == reg)
			return lab.mac.word + i;
	assert(i < 64);
	lab.mac.reg[lab.mac.used++] = reg;
	/* Reset values that the driver must not depend on. */
	lab.mac.word[i] = reg == UF_DIG00 || reg == UF_FORCE_BEN || reg == UF_DIG18 ||
			  reg == UF_STATE ? 0 : 0xa5a5a5a5;
	return lab.mac.word + i;
}

static int mac_step(void)
{
	return ++lab.mac.ops == lab.mac.fail ? lab.mac.fault : 0;
}

/* Every setting, the closed key and the released clock come first. */
static void mac_ordered(unsigned int reg)
{
	unsigned int i;

	assert(lab.mac.closed && !lab.mac.open);
	for (i = 0; i < sizeof(uf_mac_protected) / sizeof(uf_mac_protected[0]); i++)
		assert((*cell(uf_mac_protected[i].reg) & uf_mac_protected[i].mask) ==
		       uf_mac_protected[i].value);
	for (i = 0; i < sizeof(uf_mac_open) / sizeof(uf_mac_open[0]); i++)
		assert((*cell(uf_mac_open[i].reg) & uf_mac_open[i].mask) == uf_mac_open[i].value);
	if (reg != UF_DIG00)
		assert(!(*cell(UF_DIG00) & 0x10));
	assert(*cell(UF_MAC_LANE) & UF_MAC_LANE_UP);
	if (reg == UF_DIG18 || reg == UF_STATE || reg == UF_UPSTREAM_ID)
		assert(!(*cell(UF_FORCE_BEN) & 3));
	if (reg == UF_STATE || reg == UF_UPSTREAM_ID)
		assert((*cell(UF_DIG18) & UF_BEN_OUTPUT) &&
		       (lab.mac.fault == 2 || (!lab.mac.lossy && !lab.mac.delta)));
}

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	int err;

	if (lab.mac.open || lab.mac.closed) {
		err = mac_step();
		if (err)
			return err == 2 ? *value = *cell(reg) ^ ~0U, 0 : err;
		if (reg == UF_MAC_LANE && lab.mac.slow && !--lab.mac.slow)
			*cell(reg) = UF_MAC_LANE_UP;
		*value = *cell(reg);
		if (reg == 0x2d4 && ++lab.mac.drop_reads == 2)
			*value ^= lab.mac.drop_change;
		if (reg == UF_MAC_LANE && lab.mac.flicker)
			*cell(reg) = 0;
		if (reg == UF_DS_STATUS)
			*value = lab.mac.lossy ? lab.mac.lossy--, UF_DS_LOSS : 0;
		if (reg == UF_DS_DELTA) {
			*value = lab.mac.delta;
			lab.mac.delta = 0;
		}
		return 0;
	}
	err = fixture_read(map, reg, value);
	if (!err && reg == UF_STATE)
		*value = lab.state;
	return err;
}

int regmap_update_bits_check(struct regmap *map, unsigned int reg, unsigned int mask,
			     unsigned int value, bool *changed)
{
	unsigned int *word;
	int err;

	if (!lab.mac.open && !lab.mac.closed)
		return fixture_update(map, reg, mask, value, changed);
	assert(!lab.feedback && !(value & ~mask));
	err = mac_step();
	if (err)
		return err == 2 ? 0 : err;
	word = cell(reg);
	if (reg == UF_MIN_DELAY || reg == 0x705014 || reg == 0x705200)
		assert(lab.mac.open);
	else
		assert(!lab.mac.open);
	if (reg == UF_DIG00 || reg == UF_FORCE_BEN || reg == UF_DIG18 || reg == UF_STATE ||
	    reg == UF_UPSTREAM_ID)
		mac_ordered(reg);
	*changed = (*word & mask) != value;
	assert(reg != 0x2d4);
	*word = (*word & ~mask) | value;
	if (reg == lab.mac.stuck)
		*word |= reg == UF_DS_CONFIG ? 0x20 : 0x800;
	return 0;
}

static int regmap_write(struct regmap *map, unsigned int reg, unsigned int value)
{
	int err;

	assert(map == &lab.map);
	/* The two messages of the MAC, after every other setting. */
	if (reg >= UF_TX_SELECT && reg <= UF_TX_WORD(5)) {
		unsigned int slot = *cell(UF_TX_SELECT) >> 8 & 7;

		assert(!lab.feedback && lab.mac.closed && lab.mac.drop_reads == 2);
		assert(reg != UF_TX_SELECT || (value & ~1U) == 0x500 || (value & ~1U) == 0x700);
		err = mac_step();
		if (err)
			return err == 2 ? 0 : err;
		if (reg != UF_TX_SELECT)
			lab.mac.message[slot][(reg - UF_TX_WORD(0)) / 4] = value;
		else if (value & 1)
			lab.mac.valid |= 1U << slot;
		*cell(reg) = value;
		return 0;
	}
	assert(reg == UF_US_PROTECT);
	if (value) {
		assert(value == UF_US_KEY && !lab.mac.open && !lab.mac.closed);
		assert(lab.tx.effect == UF_COMPLETION_SEEN);
		*cell(UF_DIG00) = lab.map.clock_word;
		*cell(UF_FORCE_BEN) = lab.map.tx_force;
		*cell(UF_STATE) = 0xff00 | lab.state;
		*cell(UF_MAC_LANE) = lab.mac.slow ? 0 : UF_MAC_LANE_UP;
		lab.mac.delta = UF_DS_LOSS;
	}
	lab.mac.open = !!value;
	lab.mac.closed = !value;
	err = mac_step();
	return err == 2 ? 0 : err;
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
	u64 expected = phase < UF_MAC_CONFIRMED ? lab.guard.phase_end[phase - UF_WAIT_MODE] : ~0ULL;

	assert(ctx == &lab);
	if (lab.guard.deadline < expected)
		expected = lab.guard.deadline;
	if (lab.c.io.start_deadline_ns < expected)
		expected = lab.c.io.start_deadline_ns;
	assert(end == expected && lab.now < end);
	if (phase == UF_WAIT_MODE)
		lab.map.lane = UF_MODE_GPON;
	if (phase == UF_MAC_CONFIRMED && lab.mac.lossy > 100)
		lab.now += 50;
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
	memset(&lab.mac, 0, sizeof(lab.mac));
	lab.mac.lossy = 2;
	lab.now = 10;
	lab.state = UF_INITIAL;
	lab.observations = lab.callbacks = lab.feedback = lab.before = 0;
	lab.at = lab.mode = 0;
	lab.fired = false;
}

static int run(void)
{
	static const struct uf_lane_ops ops = { hook, hook, hook };

	return uf_lane_prepare(&lab.c, &lab.map, &lab.tx, &lab.guard, &ops);
}

/* Feed the lane's actual configuration words into the activation checks.
 * The panel on 71fdf705 reported ds=020 us=0800 with no loss alarms. */
static void check_activation_settings(void)
{
	struct uf_lane_bus bus = { .map = &lab.map };
	struct uf_channel_sample s;
	struct uf_start_check why;
	unsigned int i;

	for (i = 0; i < 4; i++) {
		setup();
		*cell(UF_DS_CONFIG) = i & 1 ? 0x20 : 0;
		*cell(UF_US_CONFIG) = i & 2 ? 0x800 : 0;
		assert(!run());
		*cell(UF_MODEL) = lab.map.model;
		*cell(UF_VERSION) = lab.map.version;
		*cell(UF_RESET) = UF_RST_DONE;
		*cell(UF_SDS0) = UF_MODE_GPON;
		*cell(UF_DIG1D) = 0;
		assert(!uf_channel_read(&bus, uf_lane_bus_read, &s, &why));
		assert(why.state == UF_STANDBY && why.unassigned && !why.alarms);
		assert(!why.ds_config && !why.us_config && s.auto_ready && !s.tx_ready);
		/* Both checks must still veto a later change. */
		*cell(UF_DS_CONFIG) |= i & 1 ? 0x20 : 0;
		*cell(UF_US_CONFIG) |= i & 2 ? 0x800 : 0;
		assert(!uf_channel_read(&bus, uf_lane_bus_read, &s, &why));
		assert(why.ds_config == (i & 1 ? 0x20 : 0) && why.us_config == (i & 2 ? 0x800 : 0));
		assert(s.auto_ready == !i && !s.tx_ready);
	}
	for (i = 0; i < 2; i++) {
		setup();
		*cell(UF_DS_CONFIG) = 0x20;
		*cell(UF_US_CONFIG) = 0x800;
		lab.mac.stuck = i ? UF_DS_CONFIG : UF_US_CONFIG;
		assert(run() == -EIO && lab.mac.closed && !lab.mac.open && !lab.mac.valid);
		assert(*cell(UF_STATE) == 0xff01 && *cell(UF_DIG00) == lab.map.clock_word);
		assert(*cell(UF_FORCE_BEN) == lab.map.tx_force && !(*cell(UF_DIG18) & UF_BEN_OUTPUT));
	}
}

/* The exact words of the board after a start, then one fault at every access. */
static void check_settings(void)
{
	static const unsigned int final[][2] = {
		{ UF_DIG00, 0xd20 }, { UF_FORCE_BEN, 0 }, { UF_DIG18, 0x1000 },
		{ UF_STATE, 0xff02 }, { 0x705010, 0xa5a5ffa5 }, { 0x705040, 0xa5a59132 },
		{ 0x705014, 0xa5a524a4 | 8 }, { 0x705200, 0xa5a5a5a5 }, { 0x701014, 0xa5a5a600 },
		{ 0x70101c, 0xa5a5a70b }, { 0x705100, 0xa5a5a5a7 }, { 0x70504c, 0x1820 },
		{ 0x01103c, 0xa5a587ef }, { 0x02d990, 0xa5acffff },
	};
	static const int faults[] = { -EIO, 2, 1 };
	unsigned int i, j, ops, refused = 0;
	int err;

	setup();
	assert(!run());
	for (i = 0; i < sizeof(final) / sizeof(final[0]); i++)
		if (*cell(final[i][0]) != final[i][1]) {
			printf("0x%06x is 0x%08x\n", final[i][0], *cell(final[i][0]));
			assert(0);
		}
	assert(lab.mac.valid == 0xa0 && lab.mac.message[7][0] == 0xff04 && lab.mac.message[5][0] == 0xff03);
	for (i = 1; i < 6; i++)
		assert(lab.mac.message[5][i] == 0xaaaa && lab.mac.message[7][i] == 0xaaaa);
	ops = lab.mac.ops;
	for (i = 0; i < 3; i++)
		for (j = 1; j <= ops; j++) {
			setup();
			lab.mac.fail = j;
			lab.mac.fault = faults[i];
			err = run();
			/* A lost write or a wrong word is caught by its readback, or was
			 * the clear level, the discarded history or an unchanged word. */
			if (faults[i] != 2)
				assert(err < 0);
			refused += err < 0;
			assert(!lab.mac.open);
			assert(err || *cell(UF_STATE) == 0xff02);
		}
	/* Retain both LAN profiles, including the actual 503fc938 reading.
	 * A change in any bit must stop before messages or clock handoff. */
	for (i = 0; i < 2; i++) {
		setup();
		*cell(0x2d4) = 0x55555555 ^ (i << 2);
		assert(!run() && lab.mac.drop_reads == 2);
		assert(*cell(0x2d4) == (0x55555555 ^ (i << 2)));
	}
	for (i = 0; i < 32; i++) {
		setup();
		*cell(0x2d4) = 0x55555555;
		lab.mac.drop_change = 1U << i;
		assert(run() == -EIO && lab.mac.closed && !lab.mac.valid);
		assert(*cell(UF_DIG00) == lab.map.clock_word && *cell(UF_FORCE_BEN) == lab.map.tx_force);
	}
	setup();
	*cell(0x2d4) = ~0U;
	assert(run() == -EIO && lab.mac.closed && !lab.mac.valid);
	/* A lane that gets ready late, and one that never does. The second one
	 * keeps the forced clock and the silent burst signal. */
	setup();
	lab.mac.slow = 6;
	assert(!run() && *cell(UF_DIG00) == 0xd20);
	setup();
	lab.guard.deadline = 600;
	lab.mac.lossy = lab.mac.slow = ~0U;
	assert(run() == -ENOLINK && lab.c.io.reason == UF_TRIP_SIGNAL);
	assert(*cell(UF_STATE) == 0xff01 && *cell(UF_DIG00) == lab.map.clock_word &&
	       *cell(UF_FORCE_BEN) == lab.map.tx_force);
	/* Ready at one look and gone at the next: a weak light, not a fault. */
	setup();
	lab.mac.flicker = true;
	assert(run() == -ENOLINK && lab.c.io.reason == UF_TRIP_SIGNAL);
	assert(*cell(UF_STATE) == 0xff01 && *cell(UF_DIG00) == lab.map.clock_word &&
	       *cell(UF_FORCE_BEN) == lab.map.tx_force);
	/* The same before the MAC reset: no fiber yet, so another attempt may follow. */
	setup();
	lab.map.positive_at = ~0U;
	assert(run() == -ENOLINK && lab.c.io.reason == UF_TRIP_SIGNAL);
	assert(!lab.map.writes && !lab.map.clock_updates && lab.tx.flow.phase == UF_STOPPED);
	/* The frames never come: a lost signal, with nothing in O2. */
	setup();
	lab.guard.deadline = 600;
	lab.mac.lossy = ~0U;
	assert(run() == -ENOLINK && lab.c.io.reason == UF_TRIP_SIGNAL);
	assert(*cell(UF_STATE) == 0xff01);
	printf("MAC settings: %u accesses, %u of %u faults refused, no frames gives a signal trip\n",
	       ops, refused, 3 * ops);
}

static void check_sequence(void)
{
	static const int errors[] = {
		0, -EIO, -EIO, -ETIMEDOUT, -ESTALE, -EIO, -EIO, -EIO, -EPERM,
		-EPERM, -EPERM, -ETIMEDOUT, -EIO, -EIO, -EIO,
	};
	unsigned int observations, callbacks, i, j, rejected = 0;
	int err;

	setup();
	assert(!run() && lab.tx.effect == UF_COMPLETION_SEEN && lab.map.writes == 2);
	assert(lab.map.clock_updates == !lab.held &&
	       lab.tx.clock_effect == (lab.held ? UF_CLOCK_KEPT : UF_CLOCK_RELEASED));
	observations = lab.observations;
	callbacks = lab.callbacks;
	assert(observations > 20 && callbacks == 11);
	setup();
	lab.guard.deadline = 50;
	assert(!run());
	for (i = 1; i < sizeof(errors) / sizeof(errors[0]); i++) {
		for (j = 1; j <= (i <= 10 ? observations : callbacks); j++) {
			setup();
			lab.mode = i;
			lab.at = j;
			err = run();
			/* Time that ends while the lane is polled is a missing signal. */
			if (i == 11 && err == -ENOLINK)
				assert(lab.tx.flow.lane_attempts && lab.c.io.reason == UF_TRIP_SIGNAL &&
				       lab.tx.clock_effect == UF_CLOCK_UNCHECKED);
			else
				assert(err == errors[i]);
			assert(lab.fired && lab.tx.flow.phase == UF_STOPPED);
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
		assert(run() == (i == UF_INITIAL || i == UF_STANDBY ? 0 : -ENOLINK));
		assert(lab.tx.effect == UF_COMPLETION_SEEN);
	}
	check_activation_settings();
	check_settings();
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
