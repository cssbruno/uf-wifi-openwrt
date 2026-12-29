/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. One order, and the production owner takes the line
 * from the resting pins to O5 and back. The pads, the RTL8290, the lane and
 * the MAC are models in memory. Every write that the board would not survive
 * is refused by them. */
#include "rtl9607c_uplink.h"
#include "guest_ponip.h"

static struct uf_uplink guest_uplink, *up_line = &guest_uplink;
static struct {
	struct gpio_chip chip;
	unsigned int out, latch, lifts, ons, bad, resets, starts, used, dark;
	u32 route, reg[128], word[128], ready;
	bool active, frames, closing;
	struct regmap *lane;
} up_lab;

static bool chip_ready(void);
static bool chip_on(void);

static u32 *up_cell(unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < up_lab.used; i++)
		if (up_lab.reg[i] == reg)
			return up_lab.word + i;
	if (WARN_ON(i == ARRAY_SIZE(up_lab.reg)))
		return up_lab.word;
	up_lab.reg[up_lab.used++] = reg;
	/* The values the board rests at, and noise everywhere else. */
	switch (reg) {
	case UF_DIG00: up_lab.word[i] = 0xd30; break;
	case UF_DIG02: up_lab.word[i] = 0xd00; break;
	case UF_FORCE_BEN: up_lab.word[i] = UF_BEN_MODE; break;
	case UF_SDS0: up_lab.word[i] = UF_MODE_OFF; break;
	case UF_DIG03: case UF_DIG18: case UF_RESET: up_lab.word[i] = 0; break;
	case UF_STATE: up_lab.word[i] = (UF_UNASSIGNED << 8) | UF_INITIAL; break;
	default: up_lab.word[i] = 0xa5a5a5a5;
	}
	return up_lab.word + i;
}

static void up_bad(unsigned int line_no)
{
	if (!up_lab.bad)
		up_lab.bad = line_no;
}
/* Light in front of the receiver, as the factory's settings show it. The
 * recovered clock has a raw bit of its own that nobody uses. */
static u32 up_los(void)
{
	return (*up_cell(UF_LOS) & 0x1f) | (chip_on() && up_lab.frames ? 0x500 : 0);
}
#define UP_CHECK(ok) do { if (!(ok)) up_bad(__LINE__); } while (0)

static int up_direction(struct gpio_chip *gc, unsigned int n)
{
	return up_lab.out & BIT(n) ? GPIO_LINE_DIRECTION_OUT : GPIO_LINE_DIRECTION_IN;
}

static int up_input(struct gpio_chip *gc, unsigned int n)
{
	UP_CHECK(n == UFW_CHIP);
	up_lab.out &= ~BIT(n);
	return 0;
}

static int up_set(struct gpio_chip *gc, unsigned int n, int raw)
{
	if (n == UFW_TXDIS && !raw) {
		/* The laser follows the MAC from here on. */
		UP_CHECK(line.held && lane.supply && ctl->io.running && ctl->io.staged && !ctl->io.trip_latched);
		UP_CHECK(line.state == ((ctl->state.id << 8) | ctl->state.phase) &&
			 line.upstream == ctl->state.id << 8 && ctl->state.phase >= UF_SERIAL);
		UP_CHECK(mac_burst.setup == 0x80c && mac_burst.delay ==
			 (ctl->state.phase == UF_OPERATION ? 0x0001b445 : 0x00009800));
		UP_CHECK(*up_cell(UF_DIG18) & BIT(12) && !(*up_cell(UF_FORCE_BEN) & 3));
		UP_CHECK(chip_ready());
		up_lab.lifts++;
	}
	if (n == UFW_TXPWR && !raw) {
		UP_CHECK(line.held && !lane.supply && up_lab.out == 7 && !ctl->io.running);
		up_lab.ons++;
	}
	UP_CHECK(n != UFW_CHIP || raw);
	up_lab.latch = raw ? up_lab.latch | BIT(n) : up_lab.latch & ~BIT(n);
	if (n == UFW_TXDIS)
		line.held = raw;
	if (n == UFW_TXPWR)
		lane.supply = !raw;
	return 0;
}

static int up_output(struct gpio_chip *gc, unsigned int n, int raw)
{
	UP_CHECK(raw && (n != UFW_CHIP || (up_lab.out & 3) == 3));
	up_set(gc, n, raw);
	up_lab.out |= BIT(n);
	return 0;
}

static int up_get(struct gpio_chip *gc, unsigned int n)
{
	return up_lab.out & BIT(n) ? !!(up_lab.latch & BIT(n)) : n != UFW_CHIP;
}

static int up_lane_read(void *ctx, unsigned int reg, unsigned int *value)
{
	*value = *up_cell(reg);
	switch (reg) {
	case UF_MODEL: *value = UF_9607C_A; break;
	case UF_VERSION: *value = UF_GTC_V1; break;
	case 0x040e54: *value = lane.locked ? BIT(13) : 0; break;
	case UF_SUPERFRAME: *value = 1234; break;
	case UF_LOS: *value = up_los(); break;
	case UF_DS_STATUS: *value = up_lab.frames ? 0 : UF_DS_LOSS; break;
	case UF_DS_DELTA:		/* One latch, cleared by reading it. */
		*value = UF_DS_LOSS;
		line.ds = 0;
		break;
	}
	return 0;
}

static int up_lane_write(void *ctx, unsigned int reg, unsigned int value)
{
	/* The board survives none of these with the laser unblocked. */
	UP_CHECK(line.held && lane.supply != up_lab.closing && !line.gate && !ctl->io.running && !(up_lab.out & ~7U));
	*up_cell(reg) = value;
	switch (reg) {
	case 0x000108:
		/* Only the lane. The other bits would cut Ethernet. The reset
		 * takes the override of the burst with it. */
		UP_CHECK((value ^ 0xa5a5a5a5) < 8);
		*up_cell(UF_FORCE_BEN) = 0;
		*up_cell(UF_DIG00) = 0xd00;
		break;
	case UF_SDS0:
		lane.locked = (value & UF_MODE_MASK) == UF_MODE_GPON;
		if (!lane.locked)
			*up_cell(UF_RESET) = 0;
		break;
	case UF_RESET:
		UP_CHECK(lane.locked && *up_cell(UF_FORCE_BEN) == UF_BEN_MODE);
		if (value & UF_SOFT_RST) {
			up_lab.resets++;
			break;
		}
		*up_cell(UF_RESET) = UF_RST_DONE;
		*up_cell(UF_STATE) = (UF_UNASSIGNED << 8) | UF_INITIAL;
		hw.port.present[64] = hw.alloc.present[0] = false;
		hw.rx[64] = hw.tx[64] = 0;
		rx_hw.status = 0;
		break;
	case UF_STATE:
		UP_CHECK(value == ((UF_UNASSIGNED << 8) | UF_STANDBY) && up_lab.frames &&
			 *up_cell(0x705018) == 0 && (*up_cell(0x705014) & 0xc709) == 0x408);
		UP_CHECK(*up_cell(UF_DIG02) == 0x900 && (*up_cell(0x040588) >> 7 & 0x1ff) == 0x46);
		line.active = true;
		line.state = value;
		line.upstream = UF_UNASSIGNED << 8;
		line.sn_writes = line.sn_words = 0;
		ack_bus.status = 0;
		up_lab.starts++;
		break;
	}
	return 0;
}

/* The controller's own bus sees the same transmitter. */
static int guest_uplink_read(unsigned int reg, unsigned int *value)
{
	if (!up_lab.active)
		return -ENOENT;
	switch (reg) {
	case 0x38: *value = up_lab.route; return 0;
	case UF_DIG02: case UF_DIG03: case UF_DIG18: case UF_FORCE_BEN:
		*value = *up_cell(reg);
		return 0;
	case UF_LOS:
		if (!chip_on())
			break;
		*value = up_los();
		return 0;
	}
	return -ENOENT;
}

static int guest_uplink_route(unsigned int value)
{
	if (!up_lab.active)
		return -ERANGE;
	UP_CHECK((up_lab.out & 3) == 3 && line.held && !lane.supply &&
		 (value & ~UF_WIFI_PINS) == (up_lab.route & ~UF_WIFI_PINS));
	up_lab.route = value;
	return 0;
}

static int up_sense(void *ctx, struct uf_receiver_feedback *s)
{
	*s = (struct uf_receiver_feedback){
		.reference = lane.supply, .locked = lane.locked, .signal = up_lab.frames,
		.alarm_clear = 1, .inhibited = line.held,
	};
	return ctx == &up_lab ? 0 : -EINVAL;
}

static int up_approve(void *ctx, const struct uf_europa *p)
{
	return ctx == &eu && p == &guest_profile && up_lab.ready ? 0 : -EINVAL;
}

static bool up_wait(enum uf_session_phase phase, u64 above)
{
	unsigned int i;

	for (i = 0; i < 8000; i++) {
		if (up_line->session.phase == phase && ctl->gtc.epoch > above)
			return true;
		rtnl_unlock();
		usleep_range(1000, 2000);
		rtnl_lock();
	}
	return false;
}

/* O2 to O5 through the interrupt thread, with the messages of an OLT. */
static int up_register(void)
{
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 assigned[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const u16 ranging[] = { 0x2a04, 0, 0x0123, 0x4500, 0, 0 };
	unsigned int lifts = up_lab.lifts;

	head = overhead;
	if (deliver(0x400, 0) || head || ctl->state.phase != UF_SERIAL || line.held ||
	    up_lab.lifts != lifts + 1)
		return -EPROTO;
	head = assigned;
	if (deliver(0x500, 0) || head || ctl->state.phase != UF_RANGING || line.held)
		return -EPROTO;
	head = ranging;
	if (deliver(0x600, 0) || head || ctl->state.phase != UF_OPERATION || line.held ||
	    !ctl->io.running || up_lab.lifts != lifts + 3)
		return -EPROTO;
	return 0;
}

static struct gpiod_lookup_table up_names = {
	.table = {
		GPIO_LOOKUP("uf-virtual-board", UFW_TXDIS, "txdis", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("uf-virtual-board", UFW_TXPWR, "txpwr", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP("uf-virtual-board", UFW_CHIP, "chip", GPIO_ACTIVE_HIGH),
		{ }
	},
};

#include "guest_fiber.h"

static bool chip_on(void)
{
	return chip_lab.on;
}

/* First with the separate feedback inputs of the model, then with the
 * description of the UF-WIFI and its laser chip. */
static int up_sessions(struct uf_uplink_config *cfg, bool fiber)
{
	static const struct uf_mib_profile profile = {
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "VM-TEST", .image = { { "TEST-A", 1, 1, 1 }, { "TEST-B", 0, 0, 1 } },
	};
	struct uf_uplink *u = fiber ? &guest_fiber.line : &guest_uplink;
	unsigned int step = 0, i, trips, starts;
	u64 epoch;
	int err;

	/* An unmeasured board is refused before the first pin. */
	*cfg = (struct uf_uplink_config){ .dev = root, .lane = up_lab.lane };
	if (uf_uplink_missing(cfg) != UF_UP_NO_DATA || uf_uplink_open(u, ctl, cfg) != -ENODATA ||
	    u->stage || up_lab.out)
		return -EPROTO;
	*cfg = (struct uf_uplink_config){
		.dev = root, .lane = up_lab.lane, .packet = &pbo_lab.owner,
		.measured = {
			.dark_txdis = true, .dark_txpwr = true,
			.inhibited = gpio_lab.lines[UF_GPIO_INHIBITED],
			.powered = gpio_lab.lines[UF_GPIO_POWERED],
			.inhibited_active = UF_GPIO_LOW, .powered_active = UF_GPIO_HIGH,
			.rise_us = 500000, .fall_us = 500000, .poll_us = 100,
		},
		.status = guest_status_profile(), .calibration = &lab_cal_map,
		.trx = {
			.reference = &guest_reference, .revision = 73, .settle_us = 10,
			.ctx = &eu, .approve = up_approve, .sense = cal_sense,
			.write = cal_write, .read = cal_read, .discard = cal_discard,
		},
		.line = {
			.startup_timeout_ms = 300000, .settle_us = 10, .shutdown_timeout_us = 300000000,
			.supervision_timeout_ms = 300000, .order = UF_TX_LSB_FIRST,
		},
		.receiver = {
			.qualified = 1, .interval_ns = 5ULL * NSEC_PER_SEC, .ctx = &up_lab, .sense = up_sense,
		},
		.lane_ms = { 4000, 8000, 15000, 22000, 40000 }, .frames_ms = 41000,
		.lower = gmac, .gate = &guest_gate, .route = &guest_route, .format = guest_format,
		.management = guest_management,
		.queues = {
			.policy = UF_QMAP_GPON_EXCLUSIVE,
			.drain = { .poll_us = GUEST_DRAIN_US, .timeout_us = 5000000 },
		},
		.stage_interval_ns = 5ULL * NSEC_PER_SEC,
		.scheduler = {
			.tcont = 0x8001, .data_timeout_ms = 300000, .inventory = &profile,
			.registration = { .load = guest_registration, .queue = guest_password_batch },
			.key_exchange = true, .map_path = map_path,
		},
		.plan = {
			.slot = guest_plan_slots, .slots = ARRAY_SIZE(guest_plan_slots),
			.queue = &guest_plan_queue, .queues = 1, .rx_sid = 53, .tx_sid = 87,
			.traffic = 2, .management_slot = guest_management.tcont_slot,
			.management_sid = guest_management.sid, .shared_us = ~0U, .bare = 1,
			.vlans = { .count = 1, .vid = { 600 } },
		},
		.settle_ms = 20, .retry_ms = 20, .retries = 3,
		.session = { .retry = BIT(UF_TRIP_SIGNAL), .lock_ms = 5, .first_ms = 10,
			     .max_ms = 40, .rest_first_ms = 50, .rest_max_ms = 200, .stable_ms = 50, .limit = 200 },
	};
	up_line = u;
	cal_trx = &u->trx;
	if (fiber) {
		err = guest_fiber_config(cfg);
		if (err)
			goto out;
	}
	if (uf_uplink_missing(cfg))
		return -EPROTO;
	rtnl_unlock();
	err = uf_uplink_open(u, ctl, cfg);
	rtnl_lock();
	if (err || up_lab.bad || u->stage != UF_UP_OPEN || !line.held || lane.supply || up_lab.ons)
		goto out;
	step++;
	/* The description may go away. A second owner is refused. */
	memset(cfg, 0xff, sizeof(*cfg));
	up_lab.frames = true;
	up_lab.ready = 1;
	epoch = ctl->gtc.epoch;
	if (uf_uplink_order(u, true) || !up_wait(UF_S_RUN, epoch) || ctl->state.phase != UF_STANDBY ||
	    up_lab.starts != 1 || up_lab.resets != 1 || up_lab.lifts || !line.held)
		goto out;
	step++;
	if (!pbo_ready() || up_register() || (fiber && (*chip_cell(0x54, 0x45) != 0x11 || *chip_cell(0x54, 0x44) != 0xf8 ||
					line.sn.payload.data[0] != 0xff01 || chip_lab.enables != 1)))
		goto out;
	step++;
	if (fiber) {
		/* The chip is asked about once per second while the line runs. */
		chip_lab.tracked = 0;
		for (i = 0; i < 3000 && chip_lab.tracked < 14 && ctl->io.running; i++) {
			rtnl_unlock();
			usleep_range(1000, 2000);
			rtnl_lock();
		}
		if (chip_lab.tracked < 14 || !ctl->io.running || !chip_lab.failed)
			goto out;
	}
	/* The light goes. The line is dark at once and comes back alone. */
	for (i = 0; i < 2; i++) {
		epoch = ctl->gtc.epoch;
		trips = ctl->io.trips;
		up_lab.frames = false;
		alarm_bits = 1;
		/* Prolonged loss, already beyond the O6 recovery window. */
		ctl->io.light_ns = 1;
		if (deliver(1, 0) || ctl->io.running || !line.held || lane.supply ||
		    ctl->io.last_trip != UF_TRIP_SIGNAL || ctl->io.trips != trips + 1)
			goto out;
		up_lab.dark++;
		starts = up_lab.starts;
		alarm_bits = 0;
		up_lab.frames = true;
		if (!up_wait(UF_S_RUN, epoch) || up_lab.starts != starts + 1 || up_register())
			goto out;
	}
	step++;
	/* The owner leaves with the GMAC still open. It returns the lane to
	 * rest and lets the chip sleep. The LAN keeps the ring. */
	if (uf_uplink_order(u, false) || ctl->net.conduit || !line.held || lane.supply)
		goto out;
	if (fiber) {
		/* Pads and commands agree, but the chip sees light. */
		chip_lab.glow = true;
		if (uf_gpio_idle(&u->supply.wiring) != -EPERM)
			goto out;
		chip_lab.glow = false;
		if (uf_gpio_idle(&u->supply.wiring) || *chip_cell(0x54, 0x54) != 0x81 ||
		    chip_lab.enables != up_lab.ons || uf_fiber_order(&guest_fiber, true) ||
		    uf_fiber_order(&guest_fiber, false))
			goto out;
	}
	step++;
	up_lab.closing = true;
	rtnl_unlock();
	err = fiber ? uf_fiber_close(&guest_fiber) : uf_uplink_close(u);
	rtnl_lock();
	if (err || u->stage || !pbo_resting() || up_lab.out != 3 || uf_uplink_order(u, true) != -ENODEV || up_lab.bad ||
	    !line.held || lane.supply || (*up_cell(UF_SDS0) & UF_MODE_MASK) != UF_MODE_OFF)
		goto out;
	step++;
	err = guest_rx2_free();
	if (err)
		goto out;
	if (fiber)
		pr_info("Guest laser chip: %u profiles loaded, started and stopped behind the block, %u disturbed bytes repeated, light without a command refused\n",
			chip_lab.enables, chip_lab.failed);
	else
		pr_info("Guest line owner: %u starts from the resting pins to O5, %u releases of the laser block, %u losses ended dark\n",
			up_lab.starts, up_lab.lifts, up_lab.dark);
	return 0;
out:
	pr_err("Guest line owner failed at step %u: error %d, model line %u, stage %u, session %u/%d, O%u, trip %u, held %u, supply %u\n",
	       step, err, up_lab.bad, u->stage, u->session.phase, u->session.last, ctl->state.phase,
	       ctl->io.last_trip, line.held, lane.supply);
	return -EPROTO;
}

/* The board after a power cycle, with the GMAC still running. */
static void up_reset(void)
{
	up_lab.out = up_lab.latch = up_lab.lifts = up_lab.ons = up_lab.resets = 0;
	up_lab.starts = up_lab.used = up_lab.dark = up_lab.ready = 0;
	up_lab.frames = up_lab.closing = false;
	up_lab.route = 0x80000003;
	line.active = false;
	line.held = true;
}

/* The last event. The records of the older tests have all been read. */
static int guest_uplink_run(void)
{
	static const struct regmap_config words = {
		.name = "uplink-lane", .reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.reg_read = up_lane_read, .reg_write = up_lane_write,
	};
	struct gpio_chip *gc = &up_lab.chip;
	struct uf_uplink_config *cfg;
	unsigned int released = stop_lab.released;
	bool fault_kept;
	int err;

	cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
	if (!cfg)
		return -ENOMEM;
	*gc = (struct gpio_chip){
		.parent = root, .owner = THIS_MODULE, .label = "uf-virtual-board",
		.base = -1, .ngpio = UFW_PADS, .get_direction = up_direction,
		.direction_input = up_input, .direction_output = up_output,
		.get = up_get, .set = up_set,
	};
	up_lab.route = 0x80000003;
	up_lab.lane = regmap_init(root, NULL, NULL, &words);
	if (IS_ERR(up_lab.lane)) {
		kfree(cfg);
		return PTR_ERR(up_lab.lane);
	}
	err = pbo_open();
	if (err)
		goto map;
	err = gpiochip_add_data(gc, &up_lab);
	if (err)
		goto packet;
	up_names.dev_id = dev_name(root);
	gpiod_add_lookup_table(&up_names);
	rtnl_lock();
	/* The unconfirmed shutdown of the previous event lasts until a power
	 * cycle. This one stands for it. */
	fault_kept = ctl->io.power_fault;
	ctl->io.power_fault = false;
	line.lose_clock = false;
	line.testing = true;	/* No fixed list of replies. */
	line.fail_at = line.commit_fault = 0;
	line.expire = TO1_OK;
	line.active = false;
	lane.fault = 0;
	line.held = true;
	cal_trx = &guest_uplink.trx;
	up_lab.active = true;
	err = guest_rx2_request();
	if (!err)
		err = up_sessions(cfg, false);
	if (!err)
		err = guest_rx2_request();
	if (!err) {
		up_reset();
		chip_defaults();
		chip_lab.on = wire_msb = true;
		err = up_sessions(cfg, true);
		chip_lab.on = wire_msb = false;
	}
	up_lab.active = false;
	ctl->io.power_fault = fault_kept;
	stop_lab.released = released;
	rtnl_unlock();
	gpiod_remove_lookup_table(&up_names);
	gpiochip_remove(gc);
	if (!err)
		pr_info("Guest packet buffer: %u starts from noise in the dark, %u queues emptied\n",
			pbo_lab.starts, pbo_lab.joins);
packet:
	regmap_exit(pbo_lab.map);
map:
	regmap_exit(up_lab.lane);
	kfree(cfg);
	return err;
}
