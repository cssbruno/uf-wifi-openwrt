/* SPDX-License-Identifier: GPL-2.0-only */
/* Shared memory-only scheduler and service status bus. */
#ifndef UF_TEST_QMAP_BUS_H
#define UF_TEST_QMAP_BUS_H
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "rtl9607c_data.h"

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
struct uf_activation;
struct uf_channel;
struct uf_grant_window;
struct uf_onu_serial;
#include "release_types.h"

#define ASSERT_RTNL() ((void)0)
#define NSEC_PER_USEC 1000ULL
#define atomic64_read(ptr) (*(ptr))
static u64 now;
static inline u64 ktime_get_boottime_ns(void) { return now; }
static inline void usleep_range(unsigned int min, unsigned int max);
enum { UF_STANDBY = 2, UF_OPERATION = 5, UF_POPUP = 6 };
struct net_device { int id; };
struct regmap { u32 us[32], ds[8], valid[4], slots[32], enable, decoder, gem; };
struct uf_controller {
	struct uf_pon_provider net;
	struct regmap *map;
	const struct uf_queue_route *routes;
	unsigned int route_count;
	struct uf_queue_layout queues_bound;
	struct { bool automatic, operational, fault; } gtc;
	struct { int phase; } state;
	struct {
		bool power_fault, running, hold_required;
		struct { bool inhibited; } monitor;
		s64 supervision_end_ns;
		u64 popup_end, check_ns;
	} io;
	struct { struct { unsigned int sid, tcont_slot; } ops; } omcc;
};
static bool uf_rxtx_popup_wait(struct uf_controller *c, u64 poll_ns)
{
	assert(c->state.phase == UF_POPUP && c->io.running);
	now += c->io.check_ns;
	return c->io.hold_required && c->io.monitor.inhibited &&
	       now < c->io.popup_end && poll_ns < c->io.popup_end - now;
}
static int regmap_read(struct regmap *, unsigned int, unsigned int *);
static int regmap_update_bits(struct regmap *, unsigned int, unsigned int, unsigned int);
#define regmap_write_bits regmap_update_bits
#include "rtl9607c_qmap.h"

static struct uf_controller ctl;
static struct uf_pon_service svc;
static struct uf_table_lease lease;
static struct uf_qmap scheduler;
static struct uf_queue_route route;
static struct uf_qmap_pair pair;
static struct regmap bus, initial;
static struct net_device lower, other;
static struct {
	struct uf_queue_sample feedback;
	unsigned int calls, fail, writes, drop, opens, closes, expire, short_at;
	int error;
	bool online, busy_sample;
	unsigned int sleeps, sleep_fault, samples, rx_busy, tx_busy;
	unsigned int change, change_at, elapsed_at;
	u64 elapsed_ns;
} sim;

static inline void usleep_range(unsigned int min, unsigned int max)
{
	assert(min && min == max && !sim.feedback.rx_enabled && !sim.feedback.tx_enabled);
	assert(scheduler.pinned && sim.closes == 1 && scheduler.held.generation == 77);
	sim.sleeps++;
	now += min * NSEC_PER_USEC;
	switch (sim.sleep_fault) {
	case 1: now += scheduler.drain.timeout_us * NSEC_PER_USEC; break;
	case 2: now--; break;
	case 3: now = 0; break;
	case 4: ctl.io.power_fault = true; break;
	case 5: ctl.io.supervision_end_ns = -1; break;
	case 6: scheduler.held.generation++; break;
	case 7: ctl.io.monitor.inhibited = false; break;
	}
}

static int operation(void)
{
	sim.calls++;
	if (sim.calls == sim.elapsed_at)
		now += sim.elapsed_ns;
	if (sim.calls == sim.expire)
		sim.online = false;
	return sim.calls == sim.fail ? sim.error : 0;
}

static u32 *word(unsigned int reg)
{
	assert(!(reg & 3));
	if (reg == 0x701400 + 4 * svc.rx_sid)
		return &bus.decoder;
	if (reg == 0x706400 + 4 * svc.tx_sid)
		return &bus.gem;
	if (reg >= 0xf02108 && reg < 0xf02188)
		return &bus.us[(reg - 0xf02108) >> 2];
	if (reg >= 0xf02188 && reg < 0xf02198)
		return &bus.valid[(reg - 0xf02188) >> 2];
	if (reg >= 0xf025e4 && reg < 0xf02664)
		return &bus.slots[(reg - 0xf025e4) >> 2];
	if (reg >= 0xf0a0e4 && reg < 0xf0a104)
		return &bus.ds[(reg - 0xf0a0e4) >> 2];
	assert(reg == 0xf02664);
	return &bus.enable;
}

static int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	assert(map == &bus);
	if (sim.calls + 1 != sim.short_at)
		*value = *word(reg);
	return operation();
}

static int regmap_update_bits(struct regmap *map, unsigned int reg, unsigned int mask, unsigned int value)
{
	u32 *addr = word(reg), tx = svc.tx_sid, rx = svc.rx_sid;
	bool gate = addr == &bus.valid[tx >> 5];

	assert(map == &bus && !(value & ~mask));
	if (gate) {
		assert(mask == (1U << (tx & 31)));
		assert(!value || sim.feedback.rx_enabled);
	} else {
		assert(!sim.feedback.rx_enabled && !sim.feedback.tx_enabled);
		assert(sim.feedback.rx_idle && sim.feedback.tx_idle && !sim.busy_sample);
		if (addr == &bus.us[tx >> 2])
			assert(mask == (127U << ((tx & 3) * 7)));
		else
			assert(addr == &bus.ds[rx >> 4] && mask == (3U << ((rx & 15) * 2)));
	}
	if (++sim.writes != sim.drop) {
		*addr = (*addr & ~mask) | value;
		if (gate)
			sim.feedback.tx_enabled = !!value;
	}
	return operation(); /* A write may have landed before an I/O error. */
}

static int sample(void *ctx, struct uf_queue_sample *out)
{
	int rc = operation();

	assert(ctx == &ctl);
	if (sim.calls != sim.short_at)
		*out = sim.feedback;
	if (sim.closes && scheduler.drain.timeout_us) {
		unsigned int n = sim.samples++;

		if (n < 32 && sim.rx_busy & (1U << n))
			out->rx_idle = 0;
		if (n < 32 && sim.tx_busy & (1U << n))
			out->tx_idle = 0;
		sim.busy_sample = !out->rx_idle || !out->tx_idle;
		if (sim.samples == sim.change_at) {
			switch (sim.change) {
			case 1: out->rx_enabled = 1; break;
			case 2: out->tx_enabled = 1; break;
			case 3: out->generation++; break;
			case 4: out->revision++; break;
			case 5: out->epoch++; break;
			case 6: out->layout.rx_sid++; break;
			case 7: out->layout.tx_sid++; break;
			case 8: out->rx_idle = 2; break;
			case 9: out->tx_idle = 2; break;
			case 10: return -EBUSY;
			case 11: ctl.io.power_fault = true; break;
			case 12: scheduler.held.revision++; break;
			case 13: now--; break;
			}
		}
	}
	return rc;
}

static bool live(void *ctx, unsigned int generation)
{
	assert(ctx == &ctl && generation == 77);
	return sim.online;
}

static int receive(void *ctx, bool open)
{
	assert(ctx == &ctl);
	if (open)
		sim.opens++;
	else
		sim.closes++;
	sim.feedback.rx_enabled = open;
	return operation();
}

static void setup(unsigned int slot, unsigned int sid, unsigned int rxq)
{
	unsigned int rx = 127 - sid, local = (slot + sid) % 32, parked = rxq == 2 ? 1 : 2;

	memset(&bus, 0, sizeof(bus));
	memset(&sim, 0, sizeof(sim));
	now = 1000000;
	memset(&lease, 0, sizeof(lease));
	memset(bus.us, 0xff, sizeof(bus.us));
	memset(bus.ds, 0xff, sizeof(bus.ds));
	memset(bus.valid, 0xff, sizeof(bus.valid));
	bus.valid[sid >> 5] &= ~(1U << (sid & 31));
	bus.ds[rx >> 4] &= ~((parked ^ 3U) << ((rx & 15) * 2));
	bus.slots[slot] = 1U << local;
	bus.enable = 1U << slot;
	initial = bus;
	route = (struct uf_queue_route){
		.layout = { 0x8001, 0x145, 0x8002, 35, 0, 0, rx, sid, slot, 2 },
		.vlans = { .native = 1, .count = 1, .vid = { 600 } },
	};
	pair = (struct uf_qmap_pair){ local, rxq, 127, parked };
	ctl = (struct uf_controller){ .net = { .bank.map = &bus, .conduit = &lower, .live = live },
		.map = &bus, .routes = &route, .route_count = 1, .queues_bound = route.layout };
	svc = (struct uf_pon_service){ .epoch = 12, .revision = 8, .generation = 77,
		.lower = &lower, .alloc = 407, .gem = 1724, .onu_id = 42, .rx_sid = rx,
		.tx_sid = sid, .queues = route.layout, .vlans = route.vlans };
	scheduler = (struct uf_qmap){ .owner = &ctl, .policy = UF_QMAP_GPON_EXCLUSIVE,
		.lower = &lower, .map = &bus, .routes = &route, .pairs = &pair, .count = 1,
		.observe = sample, .receive = receive };
	sim.feedback = (struct uf_queue_sample){ .epoch = 12, .revision = 8, .generation = 77,
		.rx_idle = 1, .tx_idle = 1, .layout = route.layout };
	sim.online = true;
}
#endif
