// SPDX-License-Identifier: GPL-2.0-only
/* Optional owner of the whole line. Only the fiber image links it. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"
#include "rtl9607c_uplink.h"
#include "rtl9607c_mac.h"
#include "rtl9607c_serdes.h"

#define UF_SDS_RESET	0x000108
#define UF_CLOCK_125	0x30U	/* UF_DIG00: override selected, clock on */
#define UF_BEN_FIELDS	3U	/* UF_FORCE_BEN: selector and value */
#define UF_TRACK_NS	NSEC_PER_SEC
#define UF_TRACK_TRIES	3U

/* The chip has one PON port. The callbacks receive only the controller.
 * RTNL serializes every use. */
static struct uf_uplink *uf_uplink_line;

static struct uf_uplink *uf_uplink_of(const void *c)
{
	struct uf_uplink *u = uf_uplink_line;

	ASSERT_RTNL();
	return u && c && u->c == c ? u : NULL;
}

/* What the lane tables leave behind, once the MAC owns the burst. */
static const struct uf_tx_settings uf_uplink_tx = {
	.force = 0, .burst = 0x900, .delay = 0x20, .output = UF_BEN_OUTPUT,
};

static int uf_uplink_field(struct uf_uplink *u, unsigned int reg, unsigned int mask,
			   unsigned int value)
{
	unsigned int seen;
	int err = uf_gpio_inhibited(&u->supply);

	if (!err)
		err = regmap_update_bits(u->cfg.lane, reg, mask, value);
	if (!err)
		err = regmap_read(u->cfg.lane, reg, &seen);
	return err ?: seen != ~0U && (seen & mask) == value ? 0 : -EIO;
}

/* Receiver settings only. The factory never reads them back, so a bit that
 * reads otherwise is reported and does not end the line. */
static int uf_uplink_fields(struct uf_uplink *u, const struct uf_rx_field *f, unsigned int count)
{
	unsigned int mask, value, seen;
	int err = 0;

	for (; !err && count--; f++) {
		mask = ((1U << f->width) - 1) << f->low;
		value = (unsigned int)f->value << f->low;
		err = uf_gpio_inhibited(&u->supply);
		if (!err)
			err = regmap_update_bits(u->cfg.lane, f->reg, mask, value);
		if (!err)
			err = regmap_read(u->cfg.lane, f->reg, &seen);
		if (!err && (seen & mask) != value && !u->odd++)
			netdev_err(u->c->net.pon, "Receiver setting %06x reads %08x, expected %08x in %08x\n",
				   f->reg, seen, value, mask);
	}
	return err ?: uf_gpio_inhibited(&u->supply);
}

static int uf_uplink_read(void *ctx, unsigned int reg, unsigned int *word)
{
	return regmap_read(ctx, reg, word);
}

/* The UF-WIFI can keep the previous RST_DONE after SDS0 reads OFF.
 * Confirm the quiet lane independently, bracketed by reset samples.
 * A reset whose last write was never acknowledged cannot be reused. */
static int uf_uplink_quiet(struct uf_uplink *u)
{
	struct regmap *map = u->cfg.lane;
	struct uf_tx_settings tx;
	unsigned int clock, mode, last;
	int err;

	if (u->reset.effect != UF_UNTOUCHED && u->reset.effect != UF_COMPLETION_SEEN)
		return -EIO;
	err = uf_gpio_inhibited(&u->supply);
	if (!err)
		err = uf_word(map, uf_uplink_read, UF_SDS0, &mode);
	if (!err)
		err = uf_word(map, uf_uplink_read, UF_DIG00, &clock);
	if (!err)
		err = uf_tx_pair(map, uf_uplink_read, &tx);
	if (err)
		return err;
	if ((mode & UF_MODE_MASK) != UF_MODE_OFF || (clock & (UF_CLOCK_125 | 1)) != UF_CLOCK_125 ||
	    tx.force != UF_BEN_MODE || (tx.output & UF_TX_ENABLES))
		return -EPERM;
	err = uf_word(map, uf_uplink_read, UF_RESET, &last);
	if (err || last != UF_RST_DONE)
		return err ?: -EAGAIN;
	return uf_gpio_inhibited(&u->supply);
}

/* Keep bursts silent before switching the lane off, including on close. */
static int uf_uplink_lane_off(struct uf_uplink *u)
{
	unsigned int word, tries;
	int err = uf_uplink_field(u, UF_FORCE_BEN, UF_BEN_FIELDS, UF_BEN_MODE);

	if (!err)
		err = uf_uplink_field(u, UF_DIG18, UF_BEN_OUTPUT, 0);
	if (!err)
		err = uf_uplink_field(u, UF_DIG00, UF_CLOCK_125, UF_CLOCK_125);
	if (!err)
		err = uf_uplink_field(u, UF_SDS0, UF_MODE_MASK, UF_MODE_OFF);
	for (tries = 0; !err && tries < 20; tries++) {
		err = uf_word(u->cfg.lane, uf_uplink_read, UF_RESET, &word);
		if (err || !(word & (UF_RST_DONE | UF_SOFT_RST)))
			return err;
		if (word == UF_RST_DONE)
			return uf_uplink_quiet(u);
		if (tries + 1 < 20)
			usleep_range(1000, 1100);
	}
	return err ?: -ETIMEDOUT;
}

/* The reset of the lane can drop the overrides of the burst and the clock,
 * so repeat them at once. The factory also resets the whole switch here.
 * That would cut Ethernet. */
static int uf_uplink_restart(struct uf_uplink *u)
{
	int err = uf_gpio_inhibited(&u->supply);

	if (!err)
		err = regmap_update_bits(u->cfg.lane, UF_SDS_RESET, 7, 1);
	if (!err)
		err = uf_uplink_field(u, UF_FORCE_BEN, UF_BEN_FIELDS, UF_BEN_MODE);
	if (err)
		return err;
	usleep_range(10000, 11000);
	err = uf_uplink_field(u, UF_FORCE_BEN, UF_BEN_FIELDS, UF_BEN_MODE);
	return err ?: uf_uplink_field(u, UF_DIG00, UF_CLOCK_125, UF_CLOCK_125);
}

static int uf_uplink_analog(struct uf_uplink *u)
{
	int err = uf_uplink_restart(u);

	if (!err)
		err = uf_uplink_fields(u, uf_rx_analog, ARRAY_SIZE(uf_rx_analog));
	return err ?: uf_uplink_field(u, UF_FORCE_BEN, UF_BEN_FIELDS, UF_BEN_MODE);
}

static int uf_uplink_observe(void *ctx, struct uf_conditions *out, unsigned long long *now)
{
	const struct uf_uplink *u = ctx;
	const struct uf_receiver_profile *p = &u->cfg.receiver;
	struct uf_receiver_feedback s = {};
	int err = regmap_read(u->cfg.lane, UF_MODEL, &out->model);

	if (!err)
		err = regmap_read(u->cfg.lane, UF_VERSION, &out->version);
	if (!err)
		err = p->sense(p->ctx, &s);
	if (err)
		return err;
	*now = ktime_get_boottime_ns();
	out->isolated = !u->c->fabric.owned && !u->c->io.routed;
	out->tx_inhibited = !uf_gpio_inhibited(&u->supply) && s.inhibited == 1;
	out->reference_verified = s.reference;
	out->lane_locked = s.locked;
	return 0;
}

/* The factory resets the lane once more in its final mode, so that the
 * clock recovery leaves the reset with the settings it has to keep. */
static int uf_uplink_select(void *ctx, u64 end)
{
	struct uf_uplink *u = ctx;
	int err = uf_uplink_field(u, UF_SDS0, UF_MODE_MASK, UF_MODE_GPON);

	return err ?: uf_uplink_restart(u);
}

static int uf_uplink_wait(void *ctx, u64 end)
{
	usleep_range(200, 250);
	return ktime_get_boottime_ns() < end ? 0 : -ETIMEDOUT;
}

/* All but the last row, the loss alarm. That one belongs to the MAC, which
 * may still be in reset here. uf_mac_setup() writes the same value later. */
static int uf_uplink_finish(void *ctx, u64 end)
{
	return uf_uplink_fields(ctx, uf_rx_final, ARRAY_SIZE(uf_rx_final) - 1);
}

static int uf_uplink_prepare(struct uf_controller *c)
{
	static const struct uf_lane_ops ops = {
		.prepare = uf_uplink_select, .wait_sample = uf_uplink_wait, .finish = uf_uplink_finish,
	};
	struct uf_uplink *u = uf_uplink_of(c);
	struct uf_reset_guard guard;
	unsigned int i;
	u64 start;
	int err;

	if (!u)
		return -ENODEV;
	err = uf_uplink_lane_off(u);
	/* The burst signal is silent from here on, so the laser driver sees a
	 * defined input while it measures its own offsets. */
	if (!err && u->cfg.optics.start)
		err = u->cfg.optics.start(u->cfg.optics.ctx);
	if (!err)
		err = uf_uplink_analog(u);
	if (err)
		return err < 0 ? err : -EIO;
	u->tracked_ns = ktime_get_boottime_ns();
	start = ktime_get_boottime_ns();
	guard = (struct uf_reset_guard){
		.ctx = u, .observe = uf_uplink_observe, .wait = uf_uplink_wait,
		.deadline = start + (u64)u->cfg.frames_ms * NSEC_PER_MSEC,
	};
	for (i = 0; i < UF_UPLINK_PHASES; i++)
		guard.phase_end[i] = start + (u64)u->cfg.lane_ms[i] * NSEC_PER_MSEC;
	u->reset = (struct uf_reset_tx){};
	err = uf_lane_prepare(c, u->cfg.lane, &u->reset, &guard, &ops);
	/* The MAC is in O2. The port stays isolated until OMCI needs it. */
	return err ?: uf_ponip_link(u->cfg.packet, true);
}

/* The laser driver reports a burst that never ended, too much current and
 * its temperature only over its bus. Ask at most once per second, and never
 * while a state change is in progress. */
static int uf_uplink_track(struct uf_uplink *u)
{
	const struct uf_uplink_optics *o = &u->cfg.optics;
	struct uf_controller *c = u->c;
	u64 now = ktime_get_boottime_ns();
	int err;

	if (!o->track || !c->io.running || c->io.hold_required || now - u->tracked_ns < UF_TRACK_NS)
		return 0;
	u->tracked_ns = now;
	err = uf_gpio_witness(&u->supply.wiring, UF_GPIO_IS_OPEN);
	if (err)
		return err;
	/* A failed correction leaves the last good settings in the chip. Only
	 * the state of the laser, asked above, allows no second look. */
	err = uf_gpio_result(o->track(o->ctx));
	if (!err || ++u->missed >= UF_TRACK_TRIES) {
		u->missed = 0;
		return err;
	}
	return 0;
}

static int uf_uplink_qualify(struct uf_controller *c)
{
	struct uf_uplink *u = uf_uplink_of(c);
	int err = u ? uf_uplink_track(u) : -ENODEV;

	if (!err)
		err = uf_receiver_qualify(c, &u->cfg.receiver);
	/* The cut of an expired limit looks like a wrong state of the laser.
	 * Name the limit, so that the session may start again. */
	if (err && c->io.running && !uf_supervision_current(c))
		err = uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
	return err;
}

static int uf_uplink_hold(struct uf_controller *c, const struct uf_activation *prev,
			  const struct uf_activation *next)
{
	struct uf_uplink *u = uf_uplink_of(c);
	int err = u ? uf_gpio_assert_inhibit(&u->supply) : -ENODEV;

	return err ?: uf_gpio_witness(&u->supply.wiring, UF_GPIO_IS_BLOCKED);
}

/* The only place where the laser may start to follow the MAC. The caller
 * has just confirmed the state, the ONU-ID, the header and the delay. */
static int uf_uplink_resume(struct uf_controller *c)
{
	struct uf_uplink *u = uf_uplink_of(c);
	const struct uf_supply_config *w;
	struct uf_tx_settings tx;
	u64 end;
	int err;

	if (!u)
		return -ENODEV;
	if (!c->io.running || !c->io.hold_required || !c->io.staged || c->io.trip_latched ||
	    c->io.power_fault || c->io.olt_disabled || c->state.phase < UF_SERIAL || c->state.phase > UF_OPERATION ||
	    c->fabric.owned)
		return -EPERM;
	w = &u->supply.wiring;
	err = uf_gpio_inhibited(&u->supply);
	if (!err)
		err = uf_gpio_powered(&u->supply, true);
	if (!err)
		err = uf_tx_pair(c, c->gtc.read, &tx);
	if (!err && memcmp(&tx, &uf_uplink_tx, sizeof(tx)))
		err = -EPERM;
	if (err)
		return err;
	end = ktime_get_boottime_ns() + (u64)w->rise_us * NSEC_PER_USEC;
	err = uf_gpio_result(gpiod_set_value(w->pin[UF_GPIO_INHIBIT], 0));
	while (!err) {
		err = uf_gpio_sample(w, UF_GPIO_INHIBITED, false);
		if (err != -ENOLINK)
			break;
		err = ktime_get_boottime_ns() < end ? 0 : -ETIMEDOUT;
		if (!err)
			usleep_range(w->poll_us, w->poll_us + 1);
	}
	if (!err)
		err = uf_gpio_witness(w, UF_GPIO_IS_OPEN);
	if (!err && c->state.phase == UF_OPERATION && u->cfg.optics.settled)
		err = uf_gpio_result(u->cfg.optics.settled(u->cfg.optics.ctx));
	/* A supervision cut may have come in between. It wins. */
	if (!err && !uf_supervision_current(c))
		err = -ETIMEDOUT;
	if (err)
		uf_gpio_assert_inhibit(&u->supply);
	else
		u->lifted++;
	return err;
}

static int uf_uplink_apply(void *ctx, unsigned long long epoch, const struct uf_change *ch)
{
	struct uf_uplink *u = uf_uplink_of(ctx);

	return u ? uf_provision_apply(&u->provision, epoch, ch) : -ENODEV;
}

static void uf_uplink_revised(void *ctx)
{
	struct uf_uplink *u = uf_uplink_of(ctx);

	if (u)
		uf_provision_revised(&u->provision);
}

static int uf_uplink_claim(void *ctx, const struct uf_pon_service *s)
{
	struct uf_uplink *u = uf_uplink_of(ctx);

	return u ? uf_provision_claim(&u->provision, s) : -ENODEV;
}

static int uf_uplink_drop(void *ctx, const struct uf_pon_service *s)
{
	struct uf_uplink *u = uf_uplink_of(ctx);

	return u ? uf_provision_drop(&u->provision, s) : -ENODEV;
}

static int uf_uplink_stage(void *ctx, struct uf_queue_stage *out)
{
	struct uf_uplink *u = uf_uplink_of(ctx);

	return u ? uf_provision_stage(&u->provision, out) : -ENODEV;
}

/* Before every power-up, from the beginning. The scheduler gets a queue for
 * OMCI, one for data that the OLT puts on the same T-CONT, and one for each
 * T-CONT of the plan. The checks of the other owners expect exactly that. */
static int uf_uplink_packet(struct uf_uplink *u)
{
	const struct uf_data_plan *plan = &u->cfg.plan;
	struct uf_ponip_queue queue[UF_PLAN_SLOTS + 2] = {
		{ UF_OMCC_TCONT, UF_OMCC_LOCAL }, { UF_OMCC_TCONT, plan->shared_us },
	};
	unsigned int i, count = plan->shared_us == ~0U ? 1 : 2;
	int err = uf_gmac_data_idle(rtl9607c_gmac_data_port(u->cfg.lower));

	/* The session waits for a queue that is still draining. */
	if (err)
		return err == -EAGAIN ? -EBUSY : err;
	for (i = 0; i < plan->slots; i++)
		queue[count++] = (struct uf_ponip_queue){ plan->slot[i].slot, plan->slot[i].local_us };
	return uf_ponip_start(u->cfg.packet, queue, count);
}

/* Called by the session for every power-up. RX2 copies the row. */
static int uf_uplink_attach(struct uf_session *s)
{
	struct uf_uplink *u = container_of(s, struct uf_uplink, session);
	struct uf_scheduler request = u->cfg.scheduler;
	struct uf_rx2_profile profile = u->cfg.queues;
	struct uf_queue_route route;
	struct uf_qmap_pair pair;
	int err = uf_uplink_packet(u);

	if (err)
		return err;
	u->missed = 0;
	uf_provision_row(&u->provision, request.tcont, &route, &pair);
	request.routes = &route;
	request.route_count = 1;
	request.apply = uf_uplink_apply;
	request.revised = uf_uplink_revised;
	profile.lower = u->cfg.lower;
	profile.map = u->c->map;
	profile.pairs = &pair;
	profile.count = 1;
	profile.claim = uf_uplink_claim;
	profile.drop = uf_uplink_drop;
	profile.planned = true;
	profile.data_feedback = &u->feedback;
	return uf_board_attach(&u->board, &u->cfg.management, &request, &profile);
}

/* A witness belongs to a driver that also has to be started. */
static bool uf_uplink_started(const struct uf_uplink_config *p)
{
	const struct uf_uplink_optics *o = &p->optics;

	return !!p->measured.witness == !!o->start && !o->start == !o->settled &&
	       !o->start == !o->track && !o->start == !o->stop;
}

static bool uf_uplink_timed(const struct uf_uplink_config *p)
{
	u32 last = 1;
	unsigned int i;

	for (i = 0; i < UF_UPLINK_PHASES; i++) {
		if (p->lane_ms[i] < last)
			return false;
		last = p->lane_ms[i];
	}
	return p->frames_ms > last && p->line.startup_timeout_ms > p->session.lock_ms &&
	       p->line.startup_timeout_ms - p->session.lock_ms > p->frames_ms &&
	       p->line.settle_us && p->line.shutdown_timeout_us && p->line.supervision_timeout_ms;
}

unsigned int uf_uplink_missing(const struct uf_uplink_config *p)
{
	unsigned int bits;

	if (!p)
		return UF_UP_NO_DATA;
	bits = uf_ufwifi_missing(&p->measured);
	if (!p->calibration || !p->trx.reference || !p->trx.sense || !p->trx.approve ||
	    !p->trx.write || !p->trx.read || !p->trx.discard || !uf_uplink_started(p) ||
	    !uf_status_timing(&p->status))
		bits |= UF_UP_NO_CALIBRATION;
	if (p->receiver.qualified != 1 || !p->receiver.sense || !p->receiver.interval_ns)
		bits |= UF_UP_NO_RECEIVER;
	if (p->line.order != UF_TX_MSB_FIRST && p->line.order != UF_TX_LSB_FIRST)
		bits |= UF_UP_NO_ORDER;
	if (!uf_uplink_timed(p))
		bits |= UF_UP_NO_TIMES;
	if (!p->lower || !p->gate || !p->route || !p->scheduler.inventory || !p->stage_interval_ns ||
	    !!p->queues.gem != !!p->queues.interval_ns ||
	    !uf_qmap_drain_valid(&p->queues.drain) || !uf_plan_valid(&p->plan, p->scheduler.inventory) ||
	    !p->packet || !p->packet->up || !p->packet->down)
		bits |= UF_UP_NO_QUEUES;
	return bits;
}

static void uf_uplink_report(const struct uf_controller *c, unsigned int bits)
{
	static const char * const what[] = {
		"darkness with TXDIS alone", "darkness with TXPWR alone", "feedback of the block",
		"feedback of the supply", "supply times", "calibration of the RTL8290",
		"receiver levels", "bit order", "start-up times", "queue plan",
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(what); i++)
		if (bits & BIT(i))
			netdev_err(c->net.pon, "Fiber line not opened, missing: %s\n", what[i]);
}

/* The bus of the laser driver can be silent for longer than all tries of a
 * stop. Its transmitter then stays enabled behind the two pins, and no later
 * reading can find it off. So ask once more, but only while both pins read
 * off. Success here means nothing: the owners below read the chip again. */
static void uf_uplink_dark(struct uf_uplink *u)
{
	const struct uf_supply_config *w = &u->supply.wiring;
	int err = uf_gpio_idle(w);

	if (err && u->cfg.optics.stop && !uf_gpio_sample(w, UF_GPIO_INHIBITED, true) &&
	    !uf_gpio_sample(w, UF_GPIO_POWERED, false)) {
		u->cfg.optics.stop(u->cfg.optics.ctx);
		err = uf_gpio_idle(w);
	}
	/* A block that was once not confirmed counts again as soon as the pins
	 * and the laser driver all report the line dark. */
	if (!err)
		u->supply.inhibit_error = 0;
}

/* The exact reverse of open. Each step either completes or leaves the rest
 * as it is. The block stays asserted throughout. */
static int uf_uplink_undo(struct uf_uplink *u)
{
	int err = 0;

	rtnl_lock();
	if (u->stage == UF_UP_OPEN) {
		uf_session_order(&u->session, false);
		u->stage = UF_UP_PLAN;
	}
	if (u->stage == UF_UP_PLAN) {
		uf_provision_stop(&u->provision);
		u->stage = UF_UP_BOARD;
	}
	if (u->stage == UF_UP_BOARD) {
		uf_uplink_dark(u);
		if (u->reset.flow.phase != UF_IDLE)
			err = uf_uplink_lane_off(u);
		if (!err)
			err = uf_ponip_stop(u->cfg.packet);
		if (!err)
			err = uf_board_unbind(&u->board);
		if (err)
			goto out;
		u->stage = UF_UP_RING;
	}
	if (u->stage == UF_UP_RING) {
		/* A stopped GMAC has already dropped its side. */
		if (uf_rx2_bound(&u->rx2, u->c))
			err = uf_rx2_unbind(&u->rx2, u->c);
		if (err)
			goto out;
		u->stage = UF_UP_CLIENT;
	}
	if (u->stage == UF_UP_CLIENT) {
		err = uf_status_unbind(&u->status, u->c);
		if (err)
			goto out;
		u->stage = UF_UP_SUPPLY;
	}
	if (u->stage == UF_UP_SUPPLY) {
		err = uf_gpio_idle(&u->supply.wiring);
		if (err)
			goto out;
		/* The same reading confirms a shutdown that came too late or
		 * could not be read. Without it nothing opens this line again. */
		u->c->io.power_fault = false;
		u->trx = (struct uf_trx){};
		u->target = (struct uf_eu_target){};
		u->supply = (struct uf_supply_gpio){};
		u->stage = UF_UP_STATUS;
	}
out:
	rtnl_unlock();
	if (err)
		return err;
	if (u->stage == UF_UP_STATUS) {
		err = uf_status_release(&u->status);
		if (err && err != -ENODEV)
			return err;
		u->stage = UF_UP_CHIP;
	}
	/* Lets the chip sleep, and leaves both laser pins at their off level. */
	if (u->stage == UF_UP_CHIP || u->stage == UF_UP_PINS) {
		err = uf_ufwifi_release(&u->pins);
		if (err)
			return err;
		u->stage = UF_UP_CLAIMED;
	}
	rtnl_lock();
	if (uf_uplink_line == u)
		uf_uplink_line = NULL;
	u->c = NULL;
	u->stage = UF_UP_CLOSED;
	rtnl_unlock();
	return 0;
}

static int uf_uplink_bind(struct uf_uplink *u, const struct uf_supply_config *wiring)
{
	const struct uf_uplink_config *p = &u->cfg;
	struct uf_controller *c = u->c;
	struct uf_board_config join = {
		.trx = &u->trx, .status = &u->status, .rx2 = &u->rx2, .line = p->line,
	};
	int err;

	ASSERT_RTNL();
	err = uf_gpio_bind(&u->supply, wiring);
	if (!err)
		err = uf_trx_bind(&u->trx, &u->target, &u->supply, p->calibration, &p->trx);
	if (err) {
		u->supply = (struct uf_supply_gpio){};
		return err;
	}
	u->stage = UF_UP_SUPPLY;
	err = uf_status_bind(&u->status, c, &u->target);
	if (err)
		return err;
	u->stage = UF_UP_CLIENT;
	err = uf_rx2_acquire(&u->rx2, c, p->lower, p->gate, p->route, &p->format);
	if (err)
		return err;
	u->stage = UF_UP_RING;
	join.line.prepare_lane = uf_uplink_prepare;
	join.line.qualify = uf_uplink_qualify;
	join.line.hold = uf_uplink_hold;
	join.line.resume = uf_uplink_resume;
	err = uf_board_bind(&u->board, c, &join);
	if (err)
		return err;
	u->stage = UF_UP_BOARD;
	u->feedback = (struct uf_data_feedback){
		.stage = uf_uplink_stage, .interval_ns = p->stage_interval_ns,
	};
	u->provision = (struct uf_provision){
		.c = c, .rx2 = &u->rx2, .inventory = p->scheduler.inventory, .plan = p->plan,
		.reader = !!p->queues.gem, .settle_ms = p->settle_ms, .retry_ms = p->retry_ms,
		.retries = p->retries,
	};
	err = uf_provision_init(&u->provision);
	if (err)
		return err;
	u->stage = UF_UP_PLAN;
	u->session = (struct uf_session){ .c = c, .attach = uf_uplink_attach, .cfg = p->session };
	err = uf_session_init(&u->session);
	if (err)
		return err;
	u->stage = UF_UP_OPEN;
	return 0;
}

int uf_uplink_open(struct uf_uplink *u, struct uf_controller *c,
		   const struct uf_uplink_config *cfg)
{
	/* The stage is the last completed step. Report the operation that
	 * followed it, before undo discards the evidence. */
	static const char * const opening[] = {
		[UF_UP_CLAIMED] = "pins", [UF_UP_PINS] = "chip", [UF_UP_CHIP] = "i2c",
		[UF_UP_STATUS] = "transceiver", [UF_UP_SUPPLY] = "status",
		[UF_UP_CLIENT] = "rx2", [UF_UP_RING] = "board", [UF_UP_BOARD] = "plan",
		[UF_UP_PLAN] = "session",
	};
	struct uf_supply_config wiring;
	unsigned int missing;
	int err = 0;

	if (!u || !c || !c->map || !c->net.pon || !cfg || !cfg->dev || !cfg->lane || u->stage)
		return -EINVAL;
	missing = uf_uplink_missing(cfg);
	if (missing) {
		uf_uplink_report(c, missing);
		return -ENODATA;
	}
	rtnl_lock();
	if (uf_uplink_line) {
		err = -EBUSY;
	} else {
		*u = (struct uf_uplink){ .c = c, .cfg = *cfg, .stage = UF_UP_CLAIMED };
		u->cfg.receiver.tx = uf_uplink_tx;
		uf_uplink_line = u;
	}
	rtnl_unlock();
	if (err) {
		netdev_err(c->net.pon, "GPON startup busy at owner\n");
		return err;
	}
	/* From here on both laser pins are driven to their off level. */
	err = uf_ufwifi_claim(&u->pins, cfg->dev, c->map);
	if (!err) {
		u->stage = UF_UP_PINS;
		err = uf_ufwifi_supply(&u->pins, &cfg->measured, &wiring);
	}
	if (!err)
		err = uf_ufwifi_chip(&u->pins, true);
	if (!err) {
		u->stage = UF_UP_CHIP;
		err = uf_status_reserve(&u->status, cfg->dev, &cfg->status);
	}
	if (!err) {
		u->stage = UF_UP_STATUS;
		rtnl_lock();
		err = uf_uplink_bind(u, &wiring);
		rtnl_unlock();
	}
	if (err == -EBUSY && u->stage >= UF_UP_CLAIMED && u->stage <= UF_UP_PLAN)
		netdev_err(c->net.pon, "GPON startup busy at %s\n", opening[u->stage]);
	if (err && uf_uplink_undo(u))
		netdev_err(c->net.pon, "Fiber line stays blocked at step %u\n", u->stage);
	return err;
}

int uf_uplink_order(struct uf_uplink *u, bool up)
{
	ASSERT_RTNL();
	if (!u || uf_uplink_line != u || u->stage != UF_UP_OPEN)
		return -ENODEV;
	return uf_session_order(&u->session, up);
}

int uf_uplink_close(struct uf_uplink *u)
{
	if (!u || !u->stage)
		return -ENODEV;
	return uf_uplink_undo(u);
}
