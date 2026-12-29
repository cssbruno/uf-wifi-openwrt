// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The owner of the whole line and the pin code are
 * real. Its neighbours are models that count calls and fail one of them.
 * GPIO 2 going low outside a complete release aborts the test. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef unsigned long long u64;
#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL
#define NSEC_PER_SEC 1000000000ULL
#define BIT(n) (1U << (n))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define DIV_ROUND_UP_ULL(n, divisor) (((n) + (divisor) - 1) / (divisor))
#define min_t(type, x, y) ((type)(x) < (type)(y) ? (type)(x) : (type)(y))
#define IS_ERR_OR_NULL(ptr) (!(ptr) || (uintptr_t)(ptr) >= (uintptr_t)-4095)
#define container_of(ptr, type, member) ((type *)((char *)(ptr) - offsetof(type, member)))

struct gpio_desc { int input, low, latch; };
enum { TXDIS, TXPWR, CHIP, INHIBITED, POWERED, PINS };
static struct gpio_desc pins[PINS];
static struct {
	u64 now;
	unsigned int calls, fail, lifts, held, reports, stuck;
	int rtnl;
	bool may_lift, deaf, rx_busy;
	char report[160];
	bool lit;	/* the laser driver still has its transmitter enabled */
	bool lost;	/* and its stop does not arrive */
} sim;
static bool chip;	/* the board whose laser driver answers for the pins */

static int step(void)
{
	return ++sim.calls == sim.fail ? -EIO : 0;
}
static int level(const struct gpio_desc *p)
{
	if (p == pins + INHIBITED)
		return sim.deaf ? 1 : level(pins + TXDIS);
	if (p == pins + POWERED)
		return !level(pins + TXPWR);
	return p->input ? p != pins + CHIP : p->latch;
}
static int gpiod_cansleep(struct gpio_desc *p) { (void)p; return 0; }
static int gpiod_is_active_low(struct gpio_desc *p) { return p->low; }
static int gpiod_get_direction(struct gpio_desc *p) { return p->input; }
static int gpiod_get_raw_value(struct gpio_desc *p) { return step() ?: level(p); }
static int gpiod_get_value(struct gpio_desc *p) { return step() ?: level(p) ^ p->low; }
static int gpiod_direction_output_raw(struct gpio_desc *p, int value)
{
	int err = step();

	assert(value == 1);
	if (err)
		return err;
	p->latch = value;
	p->input = 0;
	return 0;
}
static int gpiod_direction_input(struct gpio_desc *p)
{
	assert(p == pins + CHIP);
	if (step())
		return -EIO;
	p->input = 1;
	return 0;
}
static int gpiod_set_value(struct gpio_desc *p, int value)
{
	assert(p == pins + TXDIS);
	if (!value) {
		assert(sim.may_lift && sim.rtnl);
		sim.lifts++;
	}
	p->latch = value;
	return step();
}
static u64 ktime_get_boottime_ns(void) { return sim.now += 100; }
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo <= hi); sim.now += lo * NSEC_PER_USEC; }
static void msleep(unsigned int ms) { sim.now += ms * NSEC_PER_MSEC; }
static void rtnl_lock(void) { assert(!sim.rtnl++); }
static void rtnl_unlock(void) { assert(!--sim.rtnl); }
#define ASSERT_RTNL() assert(sim.rtnl)
#define netdev_err(dev, ...) ((void)(dev), sim.reports++, (void)snprintf(sim.report, sizeof(sim.report), __VA_ARGS__))

#include "rtl9607c_ufwifi.h"
#include "rtl9607c_gpon.h"
#include "rtl9607c_mac.h"
#include "rtl9607c_serdes.h"
#include "reset_writer.h"

struct regmap { unsigned int reg[64], word[64], used; };
struct device { int unused; };
struct net_device { int unused; };
struct uf_controller;
enum uf_trip { UF_TRIP_NONE, UF_TRIP_WATCHDOG };
enum uf_tx_order { UF_TX_UNVERIFIED, UF_TX_MSB_FIRST, UF_TX_LSB_FIRST };
struct uf_optics {
	unsigned int startup_timeout_ms, settle_us, shutdown_timeout_us, supervision_timeout_ms;
	enum uf_tx_order order;
	int (*prepare_lane)(struct uf_controller *);
	int (*qualify)(struct uf_controller *);
	int (*hold)(struct uf_controller *, const struct uf_activation *, const struct uf_activation *);
	int (*resume)(struct uf_controller *);
};
struct uf_controller {
	struct regmap *map;
	struct { struct net_device *pon; } net;
	struct { bool owned; } fabric;
	struct {
		bool running, routed, hold_required, staged, trip_latched, power_fault, olt_disabled;
	} io;
	struct uf_activation state;
	struct { uf_read_fn read; } gtc;
	bool current;
};
struct uf_status_profile { int ok; };
struct uf_status_claim { int bound; };
struct uf_cal_map { int unused; };
struct uf_eu_target { int unused; };
struct uf_trx_config { void *reference, *sense, *approve, *write, *read, *discard; };
struct uf_trx { int bound; };
struct uf_receiver_feedback { unsigned int reference, locked, signal, alarm_clear, inhibited; };
struct uf_receiver_profile {
	unsigned int qualified, los_online, los_ignored;
	struct uf_tx_settings tx;
	unsigned long long interval_ns;
	void *ctx;
	int (*sense)(void *, struct uf_receiver_feedback *);
};
struct uf_rx_gate { int unused; };
struct uf_rx_irq_route { int unused; };
struct uf_rx2_format { int unused; };
struct uf_rx2_service { int unused; };
struct uf_rx2 { int bound; };
struct uf_qmap_drain { u32 poll_us, timeout_us; };
struct uf_qmap_pair { int unused; };
struct uf_queue_route { int unused; };
struct uf_queue_stage { int unused; };
struct uf_data_feedback { int (*stage)(void *, struct uf_queue_stage *); u64 interval_ns; };
struct uf_pon_service { int unused; };
struct uf_change { int unused; };
struct uf_encryption_sample;
struct uf_rx2_profile {
	struct net_device *lower;
	struct regmap *map;
	const struct uf_qmap_pair *pairs;
	unsigned int count;
	int (*claim)(void *, const struct uf_pon_service *);
	int (*drop)(void *, const struct uf_pon_service *);
	const struct uf_data_feedback *data_feedback;
	bool planned;
	int (*gem)(void *, struct uf_encryption_sample *, u64 *);
	u64 interval_ns;
	struct uf_qmap_drain drain;
};
struct uf_mib_profile { int unused; };
struct uf_scheduler {
	unsigned int tcont, route_count;
	const struct uf_mib_profile *inventory;
	const struct uf_queue_route *routes;
	int (*apply)(void *, unsigned long long, const struct uf_change *);
	void (*revised)(void *);
};
enum { UF_PLAN_SLOTS = 8, UF_OMCC_TCONT = 31, UF_OMCC_LOCAL = 24 };
struct uf_plan_slot { unsigned int slot, local_us; };
struct uf_data_plan { int ok; const struct uf_plan_slot *slot; unsigned int slots, shared_us; };
/* The packet buffer. Its own test covers the registers. */
struct uf_ponip_queue { unsigned int tcont, local; };
struct uf_ponip { void *up, *down; };
struct uf_session_policy { u32 lock_ms; };
struct uf_board { int bound; };
struct uf_board_config {
	struct uf_trx *trx;
	struct uf_status_claim *status;
	struct uf_rx2 *rx2;
	struct uf_optics line;
};
struct uf_provision {
	struct uf_controller *c;
	struct uf_rx2 *rx2;
	const struct uf_mib_profile *inventory;
	struct uf_data_plan plan;
	bool reader;
	u32 settle_ms, retry_ms, retries;
};
struct uf_session {
	struct uf_controller *c;
	int (*attach)(struct uf_session *);
	struct uf_session_policy cfg;
	bool wanted;
};
enum { UF_QMAP_GPON_EXCLUSIVE = 1 };

static struct uf_controller ctl;
static struct uf_optics joined;
static struct regmap map, lane;
static struct { int provision, attached, lane_ready, started, settled, tracked, stopped, buffer, link, pending, late; } lab;

static unsigned int *cell(struct regmap *m, unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < m->used; i++)
		if (m->reg[i] == reg)
			return m->word + i;
	assert(i < 64);
	m->reg[m->used++] = reg;
	m->word[i] = reg == UF_DIG00 ? 0xd20 : reg == UF_DIG02 ? 0xd00 : reg == UF_DIG18 ? 0x1000 : 0;
	return m->word + i;
}
static int regmap_read(struct regmap *m, unsigned int reg, unsigned int *value)
{
	if (step())
		return -EIO;
	*value = *cell(m, reg);
	return 0;
}
static int regmap_update_bits(struct regmap *m, unsigned int reg, unsigned int mask, unsigned int value)
{
	assert(m == &lane && level(pins + TXDIS) && !(value & ~mask));
	/* Nothing changes in the lane while the burst could reach the laser. */
	assert(reg == UF_FORCE_BEN || *cell(m, UF_FORCE_BEN) == UF_BEN_MODE);
	assert(reg != UF_LOS);	/* the MAC, which owns it, is still in reset */
	if (step())
		return -EIO;
	if (reg == sim.stuck)
		return 0;
	*cell(m, reg) = (*cell(m, reg) & ~mask) | value;
	if (reg == 0x108)
		*cell(m, UF_FORCE_BEN) = 0;
	if (reg == UF_SDS0 && value == UF_MODE_OFF && sim.stuck != UF_RESET)
		*cell(m, UF_RESET) = 0;
	return 0;
}

static int route(void *ctx) { assert(ctx == &map); return step(); }
static int uf_ufwifi_claim(struct uf_ufwifi *b, struct device *dev, struct regmap *m)
{
	int err;

	assert(dev && !sim.rtnl);
	*b = (struct uf_ufwifi){ .txdis = pins + TXDIS, .txpwr = pins + TXPWR, .chip = pins + CHIP,
				 .route = route, .ctx = m };
	err = uf_ufwifi_hold(b);
	if (err)
		*b = (struct uf_ufwifi){ 0 };
	return err;
}
static int uf_ufwifi_release(struct uf_ufwifi *b)
{
	int err = uf_ufwifi_blocked(b);

	assert(!sim.rtnl);
	if (!err)
		err = uf_ufwifi_chip(b, false);
	if (!err)
		*b = (struct uf_ufwifi){ 0 };
	return err;
}

/* Pairs of calls that must balance, in the order of the owner. */
#define PAIR(up, down, type, needs, lock) \
static int up { int err = step(); assert(sim.rtnl == lock && !b->bound && (needs)); \
	if (!err) { b->bound = 1; sim.held++; } return err; } \
static int down { int err = step(); assert(sim.rtnl == lock && b->bound && level(pins + TXDIS)); \
	if (!err) { *b = (struct type){ 0 }; sim.held--; } return err; }
PAIR(uf_status_claimed(struct uf_status_claim *b), uf_status_release(struct uf_status_claim *b),
     uf_status_claim, !pins[CHIP].input, 0)
static int status_bound;
static int uf_status_timing(const struct uf_status_profile *p) { return p->ok; }
static int uf_status_reserve(struct uf_status_claim *s, struct device *d, const struct uf_status_profile *p)
{ assert(d && p->ok); return uf_status_claimed(s); }
static int uf_status_bind(struct uf_status_claim *s, struct uf_controller *c, struct uf_eu_target *t)
{ assert(s->bound && c == &ctl && t && sim.rtnl && !status_bound); return step() ?: (status_bound = 1, 0); }
static int uf_status_unbind(struct uf_status_claim *s, struct uf_controller *c)
{ assert(s->bound && c == &ctl && sim.rtnl && status_bound); return step() ?: (status_bound = 0, 0); }
static int uf_trx_bind(struct uf_trx *t, struct uf_eu_target *target, struct uf_supply_gpio *s,
		       const struct uf_cal_map *m, const struct uf_trx_config *cfg)
{ assert(t && target && s->bound && m && cfg->sense); return step(); }
PAIR(ring_up(struct uf_rx2 *b), ring_down(struct uf_rx2 *b), uf_rx2, status_bound, 1)
static int uf_rx2_acquire(struct uf_rx2 *b, struct uf_controller *c, struct net_device *n, struct uf_rx_gate *g,
			  const struct uf_rx_irq_route *r, const struct uf_rx2_format *f)
{ assert(c == &ctl && n && g && r && f); return sim.rx_busy ? -EBUSY : ring_up(b); }
static struct uf_ponip packet = { &packet, &packet };
static const struct uf_ponip_queue *wanted;
static unsigned int wanted_count;
static struct net_device *rtl9607c_gmac_data_port(struct net_device *n) { return n; }
static int uf_gmac_data_idle(struct net_device *n) { assert(n && sim.rtnl); return lab.pending ?: step(); }
/* Always before the board is powered, and never with a way to the laser. */
static int uf_ponip_start(struct uf_ponip *p, const struct uf_ponip_queue *q, unsigned int n)
{
	int err = step();

	assert(p == &packet && sim.rtnl && level(pins + TXDIS) && !level(pins + POWERED) && n == wanted_count &&
	       !memcmp(q, wanted, n * sizeof(*q)));
	lab.link = 0;
	lab.buffer = 1;
	return err;
}
static int uf_ponip_link(struct uf_ponip *p, bool up)
{
	assert(p == &packet && sim.rtnl && up && lab.lane_ready && level(pins + TXDIS));
	lab.link = 1;
	return step();
}
static int uf_ponip_stop(struct uf_ponip *p)
{
	int err = step();

	assert(p == &packet && sim.rtnl && level(pins + TXDIS));
	if (!err)
		lab.buffer = lab.link = 0;
	return err;
}
static bool uf_rx2_bound(struct uf_rx2 *b, struct uf_controller *c) { return c == &ctl && b->bound; }
static int uf_rx2_unbind(struct uf_rx2 *b, struct uf_controller *c) { assert(c == &ctl); return ring_down(b); }
PAIR(board_up(struct uf_board *b), board_down(struct uf_board *b), uf_board, status_bound, 1)
/* The real one asks the pins and the laser driver itself. */
static int uf_board_unbind(struct uf_board *b) { return sim.lit ? -EPERM : board_down(b); }
static int uf_board_bind(struct uf_board *b, struct uf_controller *c, const struct uf_board_config *cfg)
{
	assert(c == &ctl && cfg->trx && cfg->status->bound && cfg->rx2->bound);
	joined = cfg->line;
	return board_up(b);
}
static int gem_sample(void *ctx, struct uf_encryption_sample *v, u64 *stamp)
{
	(void)ctx;
	(void)v;
	(void)stamp;
	assert(0); /* There is no reservation during attachment. */
	return -ENODATA;
}
static int uf_board_attach(struct uf_board *b, const struct uf_rx2_service *s, const struct uf_scheduler *r,
			   const struct uf_rx2_profile *p)
{
	assert(b->bound && s && r->routes && r->route_count == 1 && r->apply && r->revised && p->pairs &&
	       p->count == 1 && p->map == &map && p->lower && p->claim && p->drop &&
	       p->data_feedback->stage && p->data_feedback->interval_ns == 5 && p->planned && lab.buffer);
	assert(chip ? p->gem == gem_sample && p->interval_ns == 42000 : !p->gem && !p->interval_ns);
	lab.attached++;
	return 0;
}
static int uf_provision_init(struct uf_provision *p) { assert(p->c && p->rx2->bound); return step() ?: (lab.provision = 1, 0); }
static void uf_provision_stop(struct uf_provision *p) { assert(p->c && lab.provision); lab.provision = 0; }
static void uf_provision_row(struct uf_provision *p, unsigned int tcont, struct uf_queue_route *r, struct uf_qmap_pair *q)
{ assert(p->c && tcont == 0x8001); r->unused = q->unused = 1; }
static int uf_provision_apply(struct uf_provision *p, u64 epoch, const struct uf_change *c)
{ (void)c; assert(p->c && epoch == 9); return 0; }
static void uf_provision_revised(struct uf_provision *p) { assert(p->c); }
static int uf_provision_claim(struct uf_provision *p, const struct uf_pon_service *s) { (void)s; assert(p->c); return 0; }
static int uf_provision_drop(struct uf_provision *p, const struct uf_pon_service *s) { (void)s; assert(p->c); return 0; }
static int uf_provision_stage(struct uf_provision *p, struct uf_queue_stage *s) { (void)s; assert(p->c); return 0; }
static int uf_session_init(struct uf_session *s) { assert(s->c && s->attach); return step(); }
static int uf_session_order(struct uf_session *s, bool up) { assert(sim.rtnl); s->wanted = up; return 0; }
static int uf_receiver_qualify(struct uf_controller *c, const struct uf_receiver_profile *p)
{ assert(c == &ctl); return p->tx.force || p->tx.output != 0x1000 ? -EINVAL : 0; }
static bool uf_supervision_current(struct uf_controller *c) { return c->current; }
static int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err)
{ assert(c == &ctl && sim.rtnl && reason == UF_TRIP_WATCHDOG); lab.late++; return err; }
static int uf_qmap_drain_valid(const struct uf_qmap_drain *d) { return d->poll_us && d->timeout_us; }
static int uf_plan_valid(const struct uf_data_plan *p, const struct uf_mib_profile *m) { return m && p->ok; }
static int uf_lane_prepare(struct uf_controller *c, struct regmap *m, struct uf_reset_tx *tx,
			   const struct uf_reset_guard *g, const struct uf_lane_ops *ops)
{
	struct uf_conditions seen = { 0 };
	unsigned long long now = 0;
	unsigned int i;

	assert(c == &ctl && m == &lane && g->observe && g->wait);
	/* The reset may start only from here. */
	assert(*cell(m, UF_FORCE_BEN) == UF_BEN_MODE && (*cell(m, UF_DIG00) & 0x31) == 0x30 &&
	       !(*cell(m, UF_DIG18) & 0x1000) && (*cell(m, UF_SDS0) & 0x1f) == UF_MODE_OFF &&
	       *cell(m, UF_DIG02) == 0x900 && *cell(m, UF_DIG03) == 0x20);
	for (i = 1; i < ARRAY_SIZE(g->phase_end); i++)
		assert(g->phase_end[i] >= g->phase_end[i - 1] && g->phase_end[i] < g->deadline);
	tx->flow.phase = UF_WAIT_MODE;
	if (ops->prepare(g->ctx, g->deadline) || g->wait(g->ctx, g->deadline) ||
	    ops->finish(g->ctx, g->deadline) || g->observe(g->ctx, &seen, &now))
		return -EIO;
	/* The reset writer refuses any condition that is not exactly met. */
	if (seen.isolated != 1 || seen.tx_inhibited != 1 || seen.lane_locked != 1 || !now)
		return -EPERM;
	assert((*cell(m, UF_SDS0) & 0x1f) == UF_MODE_GPON && (*cell(m, 0x040508) >> 12 & 3) == 3);
	lab.lane_ready++;
	return 0;
}

/* Kernel builds do not ask for this one. */
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "uplink_code.h"
#pragma GCC diagnostic pop

static int pon_read(void *ctx, unsigned int reg, unsigned int *value)
{
	(void)ctx;
	*value = reg == UF_DIG02 ? 0x900 : reg == UF_DIG03 ? 0x20 : reg == UF_DIG18 ? 0x1000 : 0;
	return step();
}
static int sense(void *ctx, struct uf_receiver_feedback *s)
{
	(void)ctx;
	*s = (struct uf_receiver_feedback){ 1, 1, 1, 1, 1 };
	return step();
}

static struct device dev;
static struct net_device pon, lan;
static const struct uf_cal_map cal;
static const struct uf_mib_profile mib;
static struct uf_rx_gate gate;
static const struct uf_rx_irq_route rx_route;
static struct uf_uplink u;

/* The laser driver. Its block input is the pad, and its bus needs RTNL. */
static int witness(void *ctx, enum uf_gpio_state want)
{
	assert(ctx == &sim && sim.rtnl && !pins[CHIP].input);
	if (step())
		return -EIO;
	if (sim.lit && want == UF_GPIO_IS_OFF)
		return -EPERM;
	return (sim.deaf || level(pins + TXDIS)) == (want != UF_GPIO_IS_OPEN) ? 0 : -ENOLINK;
}
static int chip_start(void *ctx)
{
	assert(ctx == &sim && sim.rtnl && level(pins + TXDIS) && *cell(&lane, UF_FORCE_BEN) == UF_BEN_MODE);
	lab.started++;
	return step();
}
static int chip_settled(void *ctx)
{
	assert(ctx == &sim && sim.rtnl && ctl.state.phase == UF_OPERATION);
	lab.settled++;
	return step();
}
static int chip_track(void *ctx)
{
	assert(ctx == &sim && sim.rtnl && ctl.io.running && !ctl.io.hold_required);
	lab.tracked++;
	return step();
}

static int chip_stop(void *ctx)
{
	assert(ctx == &sim && sim.rtnl && level(pins + TXDIS) && level(pins + TXPWR) && !pins[CHIP].input);
	lab.stopped++;
	if (step() || sim.lost)
		return -EIO;
	sim.lit = 0;
	return 0;
}

static const struct uf_plan_slot slots[] = { { 0, 0 }, { 9, 3 } };
static const struct uf_ponip_queue queues[] = { { 31, 24 }, { 31, 25 }, { 0, 0 }, { 9, 3 } };
static const struct uf_ponip_queue separate[] = { { 31, 24 }, { 0, 0 }, { 9, 3 } };

static struct uf_uplink_config common(void)
{
	return (struct uf_uplink_config){
		.dev = &dev, .lane = &lane,
		.measured = { .dark_txdis = true, .dark_txpwr = true, .inhibited = pins + INHIBITED,
			      .powered = pins + POWERED, .inhibited_active = UF_GPIO_HIGH,
			      .powered_active = UF_GPIO_HIGH, .rise_us = 50, .fall_us = 50, .poll_us = 5 },
		.status = { 1 }, .calibration = &cal, .trx = { &u, &u, &u, &u, &u, &u },
		.line = { .startup_timeout_ms = 900, .settle_us = 1, .shutdown_timeout_us = 1,
			  .supervision_timeout_ms = 1, .order = UF_TX_MSB_FIRST },
		.receiver = { .qualified = 1, .interval_ns = 1, .sense = sense },
		.lane_ms = { 100, 200, 300, 400, 500 }, .frames_ms = 600,
		.lower = &lan, .gate = &gate, .route = &rx_route,
		.queues = { .drain = { 1, 1 } }, .stage_interval_ns = 5,
		.scheduler = { .tcont = 0x8001, .inventory = &mib }, .session = { 5 },
		.plan = { 1, slots, ARRAY_SIZE(slots), 25 }, .packet = &packet,
	};
}

static struct uf_uplink_config config(void)
{
	struct uf_uplink_config cfg = common();

	if (chip) {
		cfg.measured = (struct uf_ufwifi_measured){
			.rise_us = 50, .fall_us = 50, .poll_us = 5, .witness = witness, .witness_ctx = &sim,
		};
		cfg.optics = (struct uf_uplink_optics){ &sim, chip_start, chip_settled, chip_track, chip_stop };
		cfg.queues.gem = gem_sample;
		cfg.queues.interval_ns = 42000;
	}
	return cfg;
}

static void fresh(void)
{
	assert(!uf_uplink_line);
	memset(&sim, 0, sizeof(sim));
	memset(pins, 0, sizeof(pins));
	memset(&u, 0, sizeof(u));
	memset(&lane, 0, sizeof(lane));
	memset(&lab, 0, sizeof(lab));
	memset(&joined, 0, sizeof(joined));
	wanted = queues;
	wanted_count = ARRAY_SIZE(queues);
	status_bound = 0;
	for (unsigned int i = 0; i < PINS; i++)
		pins[i].input = 1;
	pins[TXPWR].low = 1;
	ctl = (struct uf_controller){ .map = &map, .net = { &pon }, .gtc = { pon_read }, .current = true };
}

/* Dark, and with the pins driven if they were ever claimed. */
static void dark(void)
{
	assert(!sim.lifts && !sim.rtnl && level(pins + TXDIS) && level(pins + TXPWR));
}

static void gone(void)
{
	dark();
	assert(!u.stage && !uf_uplink_line && !sim.held && !lab.buffer && !lab.link && !status_bound && !lab.provision && pins[CHIP].input);
}

static void check_missing(void)
{
	static const unsigned int expected[] = {
		UF_WIFI_NO_DARK_TXDIS, UF_WIFI_NO_DARK_TXPWR, UF_WIFI_NO_INHIBITED, UF_WIFI_NO_POWERED,
		UF_WIFI_NO_TIMES, UF_UP_NO_CALIBRATION, UF_UP_NO_RECEIVER, UF_UP_NO_ORDER,
		UF_UP_NO_TIMES, UF_UP_NO_TIMES, UF_UP_NO_TIMES, UF_UP_NO_QUEUES, UF_UP_NO_QUEUES,
		UF_UP_NO_CALIBRATION, UF_UP_NO_QUEUES, UF_UP_NO_CALIBRATION, UF_UP_NO_CALIBRATION,
		UF_UP_NO_CALIBRATION, UF_UP_NO_CALIBRATION, UF_UP_NO_CALIBRATION, UF_UP_NO_QUEUES,
		UF_UP_NO_QUEUES, UF_UP_NO_QUEUES,
	};
	unsigned int i, seen = 0;

	for (i = 0; i < sizeof(expected) / sizeof(expected[0]); i++) {
		struct uf_uplink_config cfg = config();
		unsigned int bits;

		switch (i) {
		case 0: cfg.measured.dark_txdis = false; break;
		case 1: cfg.measured.dark_txpwr = false; break;
		case 2: cfg.measured.inhibited = NULL; break;
		case 3: cfg.measured.powered = NULL; break;
		case 4: cfg.measured.rise_us = 0; break;
		case 5: cfg.trx.approve = NULL; break;
		case 6: cfg.receiver.qualified = 0; break;
		case 7: cfg.line.order = UF_TX_UNVERIFIED; break;
		case 8: cfg.frames_ms = 500; break;
		case 9: cfg.lane_ms[2] = 100; break;
		case 10: cfg.line.startup_timeout_ms = 605; break;
		case 11: cfg.plan.ok = 0; break;
		case 12: cfg.queues.drain.poll_us = 0; break;
		case 13: cfg.calibration = NULL; break;
		case 14: cfg.stage_interval_ns = 0; break;
		/* A chip that answers for the pins must also be started. */
		case 15: cfg.optics.start = chip_start; break;
		case 16: cfg.optics.settled = chip_settled; break;
		case 17: cfg.optics.track = chip_track; break;
		case 18: cfg.optics.stop = chip_stop; break;
		case 19:
			cfg.optics = (struct uf_uplink_optics){ &sim, chip_start, chip_settled, chip_track, chip_stop };
			break;
		case 20: cfg.packet = NULL; break;
		case 21: cfg.queues.gem = gem_sample; break;
		case 22: cfg.queues.interval_ns = 42000; break;
		}
		fresh();
		bits = uf_uplink_missing(&cfg);
		assert(bits == expected[i]);
		seen |= bits;
		assert(uf_uplink_open(&u, &ctl, &cfg) == -ENODATA && !sim.calls && pins[TXDIS].input);
		assert(sim.reports == 1);
		gone();
	}
	assert(seen == UF_UP_NO_DATA && uf_uplink_missing(NULL) == UF_UP_NO_DATA);
}

static unsigned int check_open(void)
{
	struct uf_uplink_config cfg = config();
	struct uf_uplink other = { 0 };
	unsigned int total, close, i, kept = 0;

	fresh();
	sim.rx_busy = true;
	assert(uf_uplink_open(&u, &ctl, &cfg) == -EBUSY);
	assert(!strcmp(sim.report, "GPON startup busy at rx2\n"));
	dark();
	gone();
	fresh();
	assert(!uf_uplink_open(&u, &ctl, &cfg) && u.stage == UF_UP_OPEN);
	assert(u.provision.reader == !!cfg.queues.gem);
	total = sim.calls;
	dark();
	assert(!pins[TXDIS].input && !pins[TXPWR].input && !pins[CHIP].input);
	assert(uf_uplink_open(&u, &ctl, &cfg) == -EINVAL && uf_uplink_open(&other, &ctl, &cfg) == -EBUSY);
	assert(!strcmp(sim.report, "GPON startup busy at owner\n"));
	rtnl_lock();
	assert(uf_uplink_order(&other, true) == -ENODEV && !uf_uplink_order(&u, true) && u.session.wanted);
	/* Traffic of the last session still in the GMAC: wait, touch nothing. */
	lab.pending = -EAGAIN;
	assert(u.session.attach(&u.session) == -EBUSY && !lab.buffer && !lab.attached);
	lab.pending = 0;
	for (i = 1; i <= 2; i++) {
		sim.calls = 0;
		sim.fail = i;
		assert(u.session.attach(&u.session) == -EIO && !lab.attached);
	}
	sim.fail = 0;
	u.cfg.plan.shared_us = ~0U;
	wanted = separate;
	wanted_count = ARRAY_SIZE(separate);
	assert(!u.session.attach(&u.session) && lab.attached == 1);
	assert(!uf_uplink_apply(&ctl, 9, NULL) && !uf_uplink_stage(&ctl, NULL) &&
	       uf_uplink_apply(&u, 9, NULL) == -ENODEV);
	rtnl_unlock();
	sim.calls = 0;
	assert(!uf_uplink_close(&u) && uf_uplink_close(&u) == -ENODEV);
	close = sim.calls;
	gone();
	/* One failure at every call on the way in. A failure on the way back
	 * leaves the rest claimed and dark, until the close is repeated. */
	for (i = 1; i <= total; i++) {
		fresh();
		sim.fail = i;
		assert(uf_uplink_open(&u, &ctl, &cfg) < 0);
		dark();
		assert(!u.stage || !uf_uplink_close(&u));
		gone();
	}
	for (i = 1; i <= close; i++) {
		fresh();
		assert(!uf_uplink_open(&u, &ctl, &cfg));
		sim.calls = 0;
		sim.fail = i;
		/* Only the first look at the laser driver gets a second one. */
		if (!uf_uplink_close(&u)) {
			assert(lab.stopped == chip && i <= 4);
			gone();
			continue;
		}
		assert(u.stage && uf_uplink_line == &u);
		dark();
		kept++;
		assert(!uf_uplink_close(&u));
		gone();
	}
	/* A shutdown that nobody could confirm bars every restart. The close
	 * ends that, but only once the pins report the line dark. */
	fresh();
	assert(!uf_uplink_open(&u, &ctl, &cfg));
	ctl.io.power_fault = true;
	u.supply.inhibit_error = -EIO;
	u.reset.flow.phase = UF_WAIT_MODE;
	pins[TXPWR].latch = 0;
	assert(uf_uplink_close(&u) < 0 && ctl.io.power_fault && u.supply.inhibit_error && u.stage);
	pins[TXPWR].latch = 1;
	assert(!uf_uplink_close(&u) && !ctl.io.power_fault);
	gone();
	/* The stop never reached the laser driver. */
	if (chip) {
		fresh();
		assert(!uf_uplink_open(&u, &ctl, &cfg));
		assert(!lab.stopped);
		ctl.io.power_fault = sim.lit = true;
		u.supply.inhibit_error = -EIO;
		assert(!uf_uplink_close(&u) && lab.stopped == 1 && !ctl.io.power_fault);
		gone();
		/* The second stop is lost too, and nothing is given back. */
		fresh();
		assert(!uf_uplink_open(&u, &ctl, &cfg));
		ctl.io.power_fault = sim.lit = true;
		u.supply.inhibit_error = -EIO;
		sim.lost = true;
		assert(uf_uplink_close(&u) == -EPERM && ctl.io.power_fault && u.supply.inhibit_error);
		assert(u.stage == UF_UP_BOARD && uf_uplink_line == &u);
		dark();
		sim.lost = false;
		assert(!uf_uplink_close(&u) && lab.stopped == 2);
		gone();
		/* Never with a pin that does not read off. */
		fresh();
		assert(!uf_uplink_open(&u, &ctl, &cfg));
		sim.lit = true;
		pins[TXPWR].latch = 0;
		assert(uf_uplink_close(&u) < 0 && !lab.stopped && u.stage == UF_UP_BOARD);
		pins[TXPWR].latch = 1;
		assert(!uf_uplink_close(&u) && lab.stopped == 1);
		gone();
	}
	/* A stopped GMAC has already taken its ring back. */
	fresh();
	assert(!uf_uplink_open(&u, &ctl, &cfg));
	u.rx2.bound = 0;
	sim.held--;
	assert(!uf_uplink_close(&u));
	gone();
	return total + kept;
}

static unsigned int check_lane(void)
{
	struct uf_uplink_config cfg = config();
	unsigned int total, i;

	fresh();
	assert(!uf_uplink_open(&u, &ctl, &cfg));
	for (i = 0, total = 1; i <= total; i++) {
		int err;

		memset(&lane, 0, sizeof(lane));
		*cell(&lane, UF_RESET) = UF_RST_DONE;
		sim.calls = 0;
		sim.fail = i;
		lab.lane_ready = 0;
		rtnl_lock();
		err = joined.prepare_lane(&ctl);
		rtnl_unlock();
		if (!i)
			total = sim.calls;
		assert(i ? err < 0 : !err && lab.lane_ready == 1 && lab.link && lab.started == chip);
		dark();
		/* A lost block is remembered by nobody but the pins. */
	}
	sim.fail = 0;
	/* A receiver setting that does not stay is named once and tolerated. The
	 * burst override and the lane mode have to stay. */
	for (i = 0; i < 3; i++) {
		static const unsigned int reg[] = { 0x0405e0, UF_FORCE_BEN, UF_SDS0 };
		unsigned int reports = sim.reports;
		int err;

		memset(&lane, 0, sizeof(lane));
		*cell(&lane, UF_FORCE_BEN) = i == 1 ? 0 : UF_BEN_MODE;
		sim.stuck = reg[i];
		rtnl_lock();
		err = joined.prepare_lane(&ctl);
		rtnl_unlock();
		assert(i ? err == -EIO : !err && sim.reports == reports + 1);
		dark();
	}
	/* RAM image 503fc938: mode reads OFF, but reset completion remains
	 * set after the first attempt. Verify the independent gates before
	 * asking for a new reset. Keep the bus model warm on close too. */
	{
		int starts = lab.started, ready = lab.lane_ready;
		unsigned int checks;

		memset(&lane, 0, sizeof(lane));
		sim.stuck = UF_RESET;
		*cell(&lane, UF_SDS0) = UF_MODE_GPON;
		*cell(&lane, UF_RESET) = UF_SOFT_RST | UF_RST_DONE;
		rtnl_lock();
		assert(joined.prepare_lane(&ctl) == -ETIMEDOUT);
		*cell(&lane, UF_RESET) = ~0U;
		assert(joined.prepare_lane(&ctl) == -EIO);
		*cell(&lane, UF_RESET) = UF_RST_DONE;
		*cell(&lane, UF_DIG18) = 0x800;
		assert(joined.prepare_lane(&ctl) == -EPERM);
		*cell(&lane, UF_DIG18) = 0;
		*cell(&lane, UF_DIG00) |= 1;
		assert(joined.prepare_lane(&ctl) == -EPERM);
		*cell(&lane, UF_DIG00) &= ~1U;
		u.reset.effect = UF_RELEASE_UNCERTAIN;
		assert(joined.prepare_lane(&ctl) == -EIO);
		assert((*cell(&lane, UF_SDS0) & UF_MODE_MASK) == UF_MODE_OFF);
		assert(*cell(&lane, UF_RESET) == UF_RST_DONE);
		assert(lab.started == starts && lab.lane_ready == ready);
		u.reset.effect = UF_COMPLETION_SEEN;
		/* Fail every bus access and pin sample in the retained-DONE
		 * check, including the reset and inhibit reads at the end. */
		sim.calls = 0;
		assert(!uf_uplink_quiet(&u));
		checks = sim.calls;
		for (i = 1; i <= checks; i++) {
			sim.calls = 0;
			sim.fail = i;
			assert(uf_uplink_quiet(&u) < 0);
		}
		sim.fail = 0;
		*cell(&lane, UF_RESET) = 0;
		assert(uf_uplink_quiet(&u) == -EAGAIN);
		*cell(&lane, UF_RESET) = UF_RST_DONE;
		assert(lab.started == starts && lab.lane_ready == ready);
		assert(!joined.prepare_lane(&ctl));
		assert(lab.started == starts + chip && lab.lane_ready == ready + 1);
		u.reset.effect = UF_COMPLETION_SEEN;
		rtnl_unlock();
		dark();
	}
	assert(!uf_uplink_close(&u));
	assert(*cell(&lane, UF_RESET) == UF_RST_DONE);
	sim.stuck = 0;
	gone();
	return total;
}

/* The laser driver is asked once per second, only while the line runs, and
 * only through the checks that end the service if it fails. */
static void check_track(void)
{
	struct uf_uplink_config cfg = config();
	int i;

	fresh();
	assert(!uf_uplink_open(&u, &ctl, &cfg));
	rtnl_lock();
	pins[TXDIS].latch = pins[TXPWR].latch = 0;	/* in service */
	ctl.io.running = true;
	sim.now += 2 * NSEC_PER_SEC;
	assert(!joined.qualify(&ctl) && lab.tracked == 1 && !joined.qualify(&ctl) && lab.tracked == 1);
	sim.now += NSEC_PER_SEC;
	ctl.io.hold_required = true;
	assert(!joined.qualify(&ctl) && lab.tracked == 1);
	ctl.io.hold_required = false;
	/* Two disturbed looks are forgiven, three in a row are not. */
	for (i = 1; i <= 8; i++) {
		sim.calls = 0;
		sim.fail = i == 3 ? 0 : 2;
		assert(joined.qualify(&ctl) == (i == 6 ? -EIO : 0) && lab.tracked == 1 + i);
		sim.now += NSEC_PER_SEC;
	}
	/* The state of the laser itself gets no second look. */
	sim.calls = 0;
	sim.fail = 1;
	assert(joined.qualify(&ctl) == -EIO && lab.tracked == 9);
	sim.now += NSEC_PER_SEC;
	sim.fail = 0;
	pins[TXDIS].latch = 1;		/* blocked behind our back */
	assert(joined.qualify(&ctl) == -ENOLINK && lab.tracked == 9 && !lab.late);
	/* The same view after the cut of an expired limit names the limit. */
	sim.now += NSEC_PER_SEC;
	ctl.current = false;
	assert(joined.qualify(&ctl) == -ETIMEDOUT && lab.late == 1);
	ctl.current = true;
	pins[TXPWR].latch = 1;
	sim.fail = 0;
	rtnl_unlock();
	assert(!uf_uplink_close(&u));
	gone();
}

static void check_resume(void)
{
	struct uf_uplink_config cfg = config();
	unsigned int i, total = 0;

	for (i = 0; i <= 13 + total; i++) {
		int err;

		fresh();
		assert(!uf_uplink_open(&u, &ctl, &cfg));
		pins[TXPWR].latch = 0;		/* the supply is on */
		ctl.io.running = ctl.io.hold_required = ctl.io.staged = true;
		ctl.state.phase = chip ? UF_OPERATION : UF_SERIAL;
		rtnl_lock();
		assert(!joined.qualify(&ctl) && !joined.hold(&ctl, NULL, NULL));
		sim.may_lift = i == 0 || i == 11 || i >= 12;
		switch (i) {
		case 1: ctl.io.running = false; break;
		case 2: ctl.io.hold_required = false; break;
		case 3: ctl.io.staged = false; break;
		case 4: ctl.io.trip_latched = true; break;
		case 5: ctl.io.power_fault = true; break;
		case 6: ctl.state.phase = UF_STANDBY; break;
		case 7: ctl.state.phase = UF_STOP; break;
		case 8: ctl.fabric.owned = true; break;
		case 9: pins[TXPWR].latch = 1; break;
		case 10: u.cfg.receiver.tx.force = 2; assert(joined.qualify(&ctl) < 0); ctl.state.phase = UF_INITIAL; break;
		case 11: ctl.current = false; break;
		case 12: sim.deaf = true; break;
		case 13: ctl.io.olt_disabled = true; break;
		default: sim.fail = i - 13;
		}
		sim.calls = 0;
		err = joined.resume(&ctl);
		if (!i)
			total = sim.calls;
		assert(i ? err < 0 && level(pins + TXDIS) : !err && !level(pins + TXDIS) && u.lifted == 1);
		assert(i ? !u.lifted : lab.settled == chip);
		/* The block returns at once, and stays with the supply gone. */
		assert(!joined.hold(&ctl, NULL, NULL) || i > 10);
		assert(level(pins + TXDIS));
		pins[TXPWR].latch = 1;
		rtnl_unlock();
		sim.fail = 0;
		sim.lifts = 0;
		sim.may_lift = false;
		assert(!uf_uplink_close(&u));
		gone();
	}
	printf("Laser block%s: 1 release with every condition met, %u refusals\n",
	       chip ? " with the laser driver as witness" : "", i - 1);
}

int main(void)
{
	unsigned int calls, words;

	check_missing();
	calls = check_open();
	words = check_lane();
	check_resume();
	printf("Line owner: 10 missing groups named, %u failed calls undone, %u lane accesses each refused\n",
	       calls, words);
	chip = true;
	calls = check_open();
	words = check_lane();
	check_track();
	check_resume();
	printf("With the laser driver as witness: %u failed calls undone, %u lane accesses each refused\n",
	       calls, words);
	return 0;
}
