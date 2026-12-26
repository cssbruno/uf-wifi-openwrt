// SPDX-License-Identifier: GPL-2.0-only
/* A deterministic PHY and register reader. No IRQ, I2C or writes. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_receiver.h"

typedef unsigned long long u64;
#define ASSERT_RTNL() ((void)0)
enum uf_trip { NONE, UF_TRIP_SIGNAL, UF_TRIP_IRQ, UF_TRIP_TIMEOUT, UF_TRIP_WATCHDOG };
struct uf_controller {
	struct { uf_read_fn read; } gtc;
	struct {
		struct { unsigned int irq; } line;
		bool running, watching, requested, routed, owns_masks, hold_required;
		bool power_fault, trip_latched;
		u64 start_deadline_ns;
	} io;
	unsigned int switch_irq;
	enum uf_trip reason;
};

static struct {
	struct uf_controller c;
	struct uf_receiver_profile p;
	u64 now;
	unsigned int los, sense_at, senses, bad, reads, fail_at, mode, fault_reg, mask;
	unsigned int order[40];
} lab;

static u64 ktime_get_boottime_ns(void)
{
	return lab.now;
}

static int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err)
{
	assert(c == &lab.c && err < 0);
	c->io.trip_latched = true;
	c->reason = reason;
	return err;
}

#include "receiver_code.h"

static int sample(void *ctx, unsigned int reg, unsigned int *out)
{
	unsigned int value;

	assert(ctx == &lab.c && lab.reads < 40);
	lab.order[lab.reads++] = reg;
	/* Reject all writes, FIFO accesses and read-to-clear deltas by
	 * exposing only the fixed, non-consuming sample registers. */
	switch (reg) {
	case UF_MODEL: value = UF_9607C_A; break;
	case UF_VERSION: value = UF_GTC_V1; break;
	case UF_RESET: value = UF_RST_DONE; break;
	case UF_SDS0: value = UF_MODE_GPON; break;
	case UF_LOS: value = lab.los; break;
	case UF_DS_STATUS: value = 4; break; /* FEC is not a loss event. */
	case UF_FORCE_BEN: value = 2; break;
	case UF_DIG02: value = 0x700; break;
	case UF_DIG03: value = 0x10; break;
	case UF_DIG18: value = 0x200; break;
	case 0x1d000: value = 0; break;
	default: assert(0); return -ERANGE;
	}
	if (lab.reads == lab.fail_at) {
		switch (lab.mode) {
		case 1: return -ENXIO;
		case 2: return 0;
		case 3: *out = value; return 1;
		case 4: value = ~0U; break;
		case 5: value ^= lab.mask; break;
		case 6: lab.now += 50; break;
		default: assert(0);
		}
	}
	if (reg == lab.fault_reg)
		value ^= lab.mask;
	*out = value;
	return 0;
}

static int sense(void *ctx, struct uf_receiver_feedback *s)
{
	assert(ctx == &lab && lab.senses < 2);
	s->reference = s->locked = s->alarm_clear = s->signal = 1;
	if (++lab.senses != lab.sense_at) {
		s->inhibited = lab.c.io.hold_required;
		return 0;
	}
	if (lab.bad != 1)
		s->inhibited = lab.c.io.hold_required;
	switch (lab.bad) {
	case 1: break; /* omitted inhibit when either zero or one was expected */
	case 2: s->inhibited ^= 1; break;
	case 3: s->reference = 0; break;
	case 4: s->locked = 2; break;
	case 5: s->signal = 0; break;
	case 6: s->alarm_clear = 2; break;
	case 7: return 1;
	case 8: return -ENXIO;
	case 9: lab.now += 50; break;
	case 10: lab.now--; break;
	case 11: lab.c.io.hold_required ^= 1; break;
	case 12: lab.c.io.routed = false; break;
	case 13: lab.c.io.running = false; break;
	case 14: lab.c.io.watching = false; break;
	case 15: lab.c.io.power_fault = true; break;
	case 16: lab.c.io.trip_latched = true; break;
	case 17: lab.c.io.start_deadline_ns = lab.now + 1; break;
	case 18: lab.c.io.owns_masks = false; break;
	case 19: lab.c.io.requested = false; break;
	case 20: lab.c.io.line.irq = ++lab.c.switch_irq; break;
	case 21: s->locked = 0; break;
	default: assert(0);
	}
	return 0;
}

static void reset(bool held)
{
	lab.c = (struct uf_controller){
		.gtc = { sample }, .switch_irq = 15,
		.io = { .line = { 15 }, .hold_required = held, .running = true, .watching = true,
			.routed = true, .requested = true, .owns_masks = true },
	};
	lab.p = (struct uf_receiver_profile){
		.qualified = 1, .interval_ns = 50, .los_online = 0x10d,
		.tx = { .force = 2, .burst = 0x700, .delay = 0x10, .output = 0x200 },
		.sense = sense, .ctx = &lab,
	};
	lab.los = lab.p.los_online;
	lab.now = 500;
	lab.senses = lab.sense_at = lab.bad = lab.reads = lab.fail_at = 0;
	lab.mode = lab.fault_reg = lab.mask = 0;
}

static int run(void)
{
	return uf_receiver_qualify(&lab.c, &lab.p);
}

static void profiles(void)
{
	unsigned int i;

	for (i = 0; i < 15; i++) {
		reset(true);
		switch (i) {
		case 0: lab.p.qualified = 0; break;
		case 1: lab.p.qualified = 2; break;
		case 2: lab.p.interval_ns = 0; break;
		case 3: lab.p.sense = NULL; break;
		case 4: lab.p.los_online |= 0x20; break;
		case 5: lab.p.tx.force |= 1; break;
		case 6: lab.p.tx.burst |= 1; break;
		case 7: lab.p.tx.delay |= 1; break;
		case 8: lab.p.tx.output |= 1; break;
		case 9: lab.p.tx.output |= UF_OPT_FORCED; break;
		case 10: lab.c.io.watching = false; break;
		case 11: lab.c.io.trip_latched = true; break;
		case 12: lab.c.io.power_fault = true; break;
		case 13: lab.p.los_ignored = 0x08; break;
		case 14: lab.p.los_ignored = 0x100; break;	/* and expected */
		}
		assert(run() < 0 && !lab.senses && !lab.reads);
	}
	for (i = 0; i < 128; i++) {
		reset(i & 1);
		lab.los = lab.p.los_online = (i & 31) | ((i & 32) << 3) | ((i & 64) << 4);
		assert(!run() && lab.senses == 2 && lab.reads == 26);
	}
	/* An unused raw input may have either level. No other bit may. */
	for (i = 1; i <= 0x400; i <<= 1) {
		if (!(i & 0x51f))
			continue;
		reset(true);
		lab.p.los_ignored = 0x400;
		lab.los ^= i;
		assert(run() == (i == 0x400 ? 0 : -ENOLINK));
	}
	reset(true);
	lab.c.io.running = lab.c.io.routed = lab.c.io.requested = lab.c.io.owns_masks = false;
	lab.c.io.start_deadline_ns = lab.now + 1;
	assert(!run() && lab.reads == 24);
	lab.now++;
	assert(run() == -ETIMEDOUT && lab.c.reason == UF_TRIP_TIMEOUT && lab.reads == 24);
	reset(true);
	lab.c.io.line.irq++;
	assert(run() == -ENOLINK && lab.c.reason == UF_TRIP_IRQ && !lab.reads && !lab.senses);
	reset(false);
	lab.c.io.start_deadline_ns = lab.now + 1;
	lab.c.io.routed = false;
	assert(run() == -EPERM && !lab.reads && !lab.senses);
	reset(true);
	lab.c.io.routed = false;
	assert(run() == -ENOLINK && lab.c.reason == UF_TRIP_IRQ && !lab.reads && !lab.senses);
}

int main(void)
{
	static const struct { unsigned int reg, bits; } protected[] = {
		{ 0x1d000, 1 }, { UF_LOS, 0x51f }, { UF_DS_STATUS, 3 },
		{ UF_FORCE_BEN, 3 }, { UF_DIG02, 0xf00 }, { UF_DIG03, 0x70 }, { UF_DIG18, 0x7ffc },
	};
	static const unsigned int order[] = {
		0x1d000, UF_MODEL, UF_VERSION, UF_RESET, UF_SDS0, UF_SDS0, UF_RESET,
		UF_LOS, UF_DS_STATUS, UF_FORCE_BEN, UF_DIG02, UF_DIG03, UF_DIG18,
		UF_DIG18, UF_DIG03, UF_DIG02, UF_FORCE_BEN, UF_DS_STATUS, UF_LOS,
		UF_MODEL, UF_VERSION, UF_RESET, UF_SDS0, UF_SDS0, UF_RESET, 0x1d000,
	};
	unsigned int i, j, k, held, changed = 0, stable = 0, ready;

	profiles();
	reset(true);
	assert(!uf_receiver_ready(&lab.c));
	ready = lab.reads;
	reset(true);
	assert(!run() && lab.reads == 26);
	for (i = 0; i < 26; i++)
		assert(order[i] == lab.order[i]);
	for (i = 1; i <= 26; i++) {
		for (j = 1; j <= 6; j++) {
			if (j == 5)
				continue;
			reset(true);
			lab.fail_at = i;
			lab.mode = j;
			assert(run() == (j == 1 ? -ENXIO : j == 6 ? -ETIMEDOUT : -EIO));
			assert(lab.senses == 1 && (j == 6 || lab.reads == i));
			/* A late reading may be repeated from the start, a wrong one not. */
			assert((lab.c.reason == UF_TRIP_WATCHDOG) == (j == 6));
		}
		for (j = 0; j < sizeof(protected) / sizeof(protected[0]); j++) {
			if (order[i - 1] != protected[j].reg)
				continue;
			for (k = 1; k; k <<= 1) {
				if (!(k & protected[j].bits))
					continue;
				reset(true);
				lab.fail_at = i;
				lab.mode = 5;
				lab.mask = k;
				assert(run() < 0 && lab.senses == 1);
				changed++;
				reset(true);
				lab.fault_reg = order[i - 1];
				lab.mask = k;
				assert(run() < 0);
				stable++;
			}
		}
	}
	for (held = 0; held < 2; held++)
		for (i = 1; i <= 2; i++)
			for (j = 1; j <= 21; j++) {
				reset(held);
				lab.sense_at = i;
				lab.bad = j;
				assert(run() < 0 && lab.senses == i);
				/* No light and no recovered clock need a look at the MAC,
				 * and are then the readings that allow a new start. */
				assert(lab.reads == (i == 1 ? 0 : 26) + (j == 5 || j == 21 ? ready : 0));
				assert((lab.c.reason == UF_TRIP_SIGNAL) == (j == 5 || j == 21));
			}
	/* A MAC in reset shows no light either. That is no loss of light. */
	reset(true);
	lab.sense_at = 1;
	lab.bad = 5;
	lab.fault_reg = UF_RESET;
	lab.mask = UF_RST_DONE;
	assert(run() == -ENOLINK && lab.c.reason == NONE);
	assert(changed == 64 && stable == 64);
	printf("Receiver: 128 LOS profiles, 26 read positions, 84 feedback faults, %u transient changes\n",
	       changed);
	return 0;
}
