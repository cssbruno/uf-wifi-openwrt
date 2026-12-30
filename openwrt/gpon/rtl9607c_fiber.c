// SPDX-License-Identifier: GPL-2.0-only
/* Board description and laser driver of the UF-WIFI rev. A. Only the fiber
 * image links it. */
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/netdevice.h>
#include <linux/of.h>
#include <linux/of_platform.h>
#include <linux/pinctrl/consumer.h>
#include <linux/platform_device.h>
#include <linux/rtnetlink.h>
#include <linux/slab.h>
#include "rtl9607c_controller.h"
#include "rtl9607c_fiber.h"

#define UF_FIBER_LANE	0x040e54	/* bit 13: the lane reports ready */
#define UF_FIBER_READY	(1U << 13)
#define UF_FIBER_CLOCK	0x30U		/* UF_DIG00: clock forced on */
/* UF_LOS: the bare inputs. Nobody has read them on this board with light, so
 * only the alarm decides, as in the factory driver. */
#define UF_FIBER_RAW	0x500U
#define UF_FIBER_LOS	0x003U		/* UF_LOS: light alarm on, active high */
#define UF_FIBER_RESET	0x99U
#define UF_FIBER_MODE	0x023014	/* bit 13: pins 0 and 1 belong to the bus */
#define UF_FIBER_BUS	(1U << 13)
#define UF_FIBER_ROUTE	0x000038	/* a set bit makes the pin a GPIO */
#define UF_FIBER_TRIES	5		/* with 3 ms of pauses in between */
#define UF_FIBER_SETTLE	10		/* readings of the chip, 1 ms apart */
#define UF_FIBER_UNI	0x0101U
#define UF_FIBER_VEIP	0x0601U
#define UF_FIBER_TCONT	0x8001U

/* The chip has one PON port. RTNL serializes every use. */
static struct uf_fiber *uf_fiber_line;

static struct uf_fiber *uf_fiber_of(const void *c)
{
	struct uf_fiber *f = uf_fiber_line;

	ASSERT_RTNL();
	return f && c && f->c == c ? f : NULL;
}

/* A single disturbed byte must not end the service, so it is asked again.
 * The reset is sent once, because it can cut its own acknowledge. */
static int uf_fiber_byte(struct uf_fiber *f, char rw, unsigned int dev, unsigned int reg, u8 *value)
{
	struct i2c_adapter *bus = f->line.status.bus;
	unsigned int tries = rw == I2C_SMBUS_WRITE && dev == UF_LDD_STAT && reg == UF_FIBER_RESET ?
			     1 : UF_FIBER_TRIES;
	union i2c_smbus_data data;
	int err;

	if (!bus)
		return -ENODEV;
	do {
		data.byte = *value;
		err = i2c_smbus_xfer(bus, dev, 0, rw, reg, I2C_SMBUS_BYTE_DATA, &data);
		/* One disturbance must not cover all tries. */
		if (err && tries > 1)
			usleep_range(200 << (UF_FIBER_TRIES - tries), 300 << (UF_FIBER_TRIES - tries));
	} while (err && --tries);
	if (!err)
		*value = data.byte;
	return uf_gpio_result(err);
}

static int uf_fiber_get(void *ctx, unsigned int dev, unsigned int reg, unsigned char *value)
{
	*value = 0;
	return uf_fiber_byte(ctx, I2C_SMBUS_READ, dev, reg, value);
}

static int uf_fiber_put(void *ctx, unsigned int dev, unsigned int reg, unsigned char value)
{
	return uf_fiber_byte(ctx, I2C_SMBUS_WRITE, dev, reg, &value);
}

/* Never shorter than asked. */
static void uf_fiber_wait(void *ctx, unsigned int us)
{
	if (us >= 20000)
		msleep(DIV_ROUND_UP(us, 1000));
	else
		usleep_range(us, us + us / 8 + 1);
}

static int uf_fiber_guard(void *ctx)
{
	struct uf_fiber *f = ctx;
	struct uf_supply_gpio *s = &f->line.supply;

	return uf_gpio_calibration_check(s, s->startup_end_ns);
}

static const struct uf_ldd_ops uf_fiber_chip = {
	.read = uf_fiber_get, .write = uf_fiber_put, .wait = uf_fiber_wait, .check = uf_fiber_guard,
	.uf_wifi_rev0 = true, /* uf_cal_guard checks uf_fiber_identity before each chunk */
};

static int uf_fiber_result(struct uf_fiber *f, const char *what, int err)
{
	if (err)
		netdev_err(f->c->net.pon, "Laser chip: %s failed at %02x.%02x: %d\n", what,
			   f->chip.bad >> 8, f->chip.bad & 0xff, err);
	return err;
}

/* The chip follows its pin within microseconds. A bus error is final, the
 * wrong state only after all readings. */
static int uf_fiber_witness(void *ctx, enum uf_gpio_state want)
{
	static const enum uf_ldd_state state[] = {
		[UF_GPIO_IS_OFF] = UF_LDD_IS_OFF, [UF_GPIO_IS_BLOCKED] = UF_LDD_IS_BLOCKED,
		[UF_GPIO_IS_OPEN] = UF_LDD_IS_OPEN,
	};
	struct uf_fiber *f = ctx;
	struct uf_ldd_view v;
	unsigned int i;
	int err;

	if ((unsigned int)want >= ARRAY_SIZE(state))
		return -EINVAL;
	for (i = 0; i < UF_FIBER_SETTLE; i++) {
		err = uf_ldd_witness(&f->chip, state[want]);
		if ((err != -ENOLINK && err != -EPERM) || i + 1 == UF_FIBER_SETTLE)
			break;
		uf_fiber_wait(f, 1000);
	}
	if (err && !uf_ldd_view(&f->chip, &v))
		netdev_err(f->c->net.pon, "Laser chip: control %02x status %02x signal %02x faults %02x\n",
			   v.control, v.status, v.signal, v.faults);
	return uf_fiber_result(f, "state", err);
}

static int uf_fiber_start(void *ctx)
{
	struct uf_fiber *f = ctx;
	int err;

	f->ani.valid = 0;
	err = uf_ldd_start(&f->chip);
	/* The factory does this when it leaves O1, before any grant. */
	if (!err)
		err = uf_ldd_steering(&f->chip);
	if (!err)
		err = uf_fiber_guard(f);
	return uf_fiber_result(f, "start", err);
}

static int uf_fiber_settled(void *ctx)
{
	struct uf_fiber *f = ctx;

	return uf_fiber_result(f, "normal mode", uf_ldd_integration(&f->chip));
}

static int uf_fiber_track(void *ctx)
{
	struct uf_fiber *f = ctx;
	int err;

	f->ani.valid = 0;
	err = uf_ldd_track(&f->chip);
	if (!err && f->chip.measured_dk && !f->chip.steering) {
		f->ani.temperature_mc = (int)f->chip.measured_dk * 100 - 273150;
		f->ani.stamp_ns = ktime_get_ns();
		f->ani.valid = UF_ANI_TEMPERATURE;
	}
	return uf_fiber_result(f, "temperature", err);
}

/* The four parts of the profile, each as its own window. */
static const struct uf_cal_map uf_fiber_map = {
	.revision = UF_FIBER_CHIP, .windows = UF_EU_PARTS, .count = UF_EU_PARTS,
	.window = {
		[UF_EU_A0] = { 256, 32, 32 }, [UF_EU_A2] = { 256, 32, 32 },
		[UF_EU_A4] = { 125, 32, 32 }, [UF_EU_POWER] = { 3, 3, 3 },
	},
	.span = {
		{ UF_EU_A0, 0, 256, UF_EU_A0, 0 }, { UF_EU_A2, 0, 256, UF_EU_A2, 0 },
		{ UF_EU_A4, 0, 125, UF_EU_A4, 0 }, { UF_EU_POWER, 0, 3, UF_EU_POWER, 0 },
	},
};

static int uf_fiber_identity(void *ctx, struct uf_cal_sample *sample)
{
	struct uf_fiber *f = ctx;
	unsigned char hi, lo, rev;
	int err = uf_ldd_get(&f->chip, UF_LDD_STAT, 0x90, &hi);

	if (!err)
		err = uf_ldd_get(&f->chip, UF_LDD_STAT, 0x91, &lo);
	if (!err)
		err = uf_ldd_get(&f->chip, UF_LDD_STAT, 0x94, &rev);
	if (err)
		return uf_fiber_result(f, "identity", err);
	/* Another revision may start differently. */
	sample->revision = rev & 15 ? 0 : hi << 8 | lo;
	sample->powered = !uf_gpio_powered(&f->line.supply, true);
	sample->inhibited = !uf_gpio_inhibited(&f->line.supply);
	return 0;
}

static int uf_fiber_approve(void *ctx, const struct uf_europa *p)
{
	struct uf_fiber *f = ctx;

	return uf_fiber_result(f, "reset", uf_ldd_begin(&f->chip, p));
}

/* The chip driver takes the bytes from the approved profile itself, because
 * some settings need a safe value first. Only the position counts here. */
static int uf_fiber_load(void *ctx, unsigned int part, unsigned int off,
			 const unsigned char *src, unsigned int len)
{
	struct uf_fiber *f = ctx;
	unsigned int i;
	int err;

	for (i = 0; i < len; i++) {
		err = uf_ldd_load(&f->chip, part, off + i);
		if (err)
			return uf_fiber_result(f, "profile", err);
	}
	return len;
}

static int uf_fiber_verify(void *ctx, unsigned int part, unsigned int off,
			   unsigned char *dst, unsigned int len)
{
	struct uf_fiber *f = ctx;
	unsigned int i;
	int err;

	for (i = 0; i < len; i++) {
		err = uf_ldd_verify(&f->chip, part, off + i, dst + i);
		if (err)
			return uf_fiber_result(f, "comparison", err);
	}
	return len;
}

static int uf_fiber_discard(void *ctx)
{
	struct uf_fiber *f = ctx;

	f->ani.valid = 0;
	return uf_fiber_result(f, "stop", uf_ldd_stop(&f->chip));
}

/* Independent of what the driver commanded, and without the bus. The MAC
 * registers do not answer while the MAC is in reset. */
static int uf_fiber_sense(void *ctx, struct uf_receiver_feedback *s)
{
	struct uf_fiber *f = ctx;
	struct regmap *map = f->line.cfg.lane;
	unsigned int clock, lane, reset, ds, los;
	int err = uf_gpio_read(&f->line.supply.wiring, UF_GPIO_INHIBITED);

	if (err < 0)
		return err;
	s->inhibited = err;
	err = regmap_read(map, UF_DIG00, &clock);
	if (!err)
		err = regmap_read(map, UF_FIBER_LANE, &lane);
	if (!err)
		err = regmap_read(map, UF_RESET, &reset);
	if (err)
		return err;
	if (clock == ~0U || lane == ~0U || reset == ~0U)
		return -EIO;
	s->locked = !!(lane & UF_FIBER_READY);
	s->reference = s->locked || (clock & UF_FIBER_CLOCK) == UF_FIBER_CLOCK;
	s->signal = s->alarm_clear = 0;
	if (!(reset & UF_RST_DONE) || (reset & UF_SOFT_RST))
		return 0;
	err = regmap_read(map, UF_DS_STATUS, &ds);
	if (!err)
		err = regmap_read(map, UF_LOS, &los);
	if (err)
		return err;
	if (ds == ~0U || los == ~0U)
		return -EIO;
	if (((los ^ f->input) & UF_FIBER_RAW || (ds ^ f->alarms) & UF_DS_LOSS) && net_ratelimit())
		netdev_info(f->c->net.pon, "Light input %03x, alarms %x\n", los & 0x51f, ds & 0xf);
	f->input = los;
	f->alarms = ds;
	s->alarm_clear = s->signal = !(ds & UF_DS_LOSS);
	return 0;
}

static int uf_fiber_password(void *ctx, unsigned long long epoch, unsigned int id, unsigned char *out)
{
	const struct uf_fiber *f = uf_fiber_of(ctx);

	if (!f)
		return -ENOLINK;
	if (!f->registered) {
		netdev_warn_once(f->line.c->net.pon, "The OLT asks for a PLOAM password and none is set\n");
		return -ENOKEY;
	}
	memcpy(out, f->password, sizeof(f->password));
	return sizeof(f->password);
}

/* Every path that the parser accepts is one that the plan can serve or
 * refuse by itself. */
static int uf_fiber_path(void *ctx, unsigned long long epoch, unsigned int revision,
			 const struct uf_path *path)
{
	return uf_fiber_of(ctx) ? 0 : -ENOLINK;
}

/* The I2C channel that the board tree enables, below its own switch. */
static struct fwnode_handle *uf_fiber_channel(const struct device *dev)
{
	struct device_node *child;

	for_each_available_child_of_node_scoped(dev->of_node, node) {
		if (!of_device_is_compatible(node, "realtek,rtl9607c-i2c"))
			continue;
		child = of_get_next_available_child(node, NULL);
		return child ? of_fwnode_handle(child) : NULL;
	}
	return NULL;
}

/* The bus can probe before the pin controller. A kernel without modules then
 * drops the pins of the bus without a word, and every byte reads as zero. */
static int uf_fiber_pins(struct uf_fiber *f)
{
	struct device_node *node = to_of_node(fwnode_get_parent(f->channel));
	struct platform_device *bus = node ? of_find_device_by_node(node) : NULL;
	unsigned int mode, route;
	int err;

	of_node_put(node);
	if (!bus)
		return -ENODEV;
	f->pins = pinctrl_get_select_default(&bus->dev);
	put_device(&bus->dev);
	err = PTR_ERR_OR_ZERO(f->pins);
	if (err) {
		f->pins = NULL;
		return err == -EPROBE_DEFER ? -ENODEV : err;
	}
	err = regmap_read(f->c->map, UF_FIBER_MODE, &mode);
	if (!err)
		err = regmap_read(f->c->map, UF_FIBER_ROUTE, &route);
	if (err)
		return err;
	return (mode & UF_FIBER_BUS) && !(route & 3) ? 0 : -EIO;
}

static int uf_fiber_profile(struct uf_fiber *f, const struct uf_fiber_board *board)
{
	int err;

	if (!f->c->factory)
		return -ENODATA;
	err = uf_ldd_check(f->c->factory);
	if (err)
		return err;
	f->reference = board->reference;
	if (f->reference)
		return 0;
	f->copy = kzalloc(sizeof(*f->copy), GFP_KERNEL);
	if (!f->copy)
		return -ENOMEM;
	f->reference = f->copy;
	return uf_ctl_profile(f->copy);
}

static void uf_fiber_inventory(struct uf_fiber *f, unsigned int vid)
{
	unsigned int i;

	for (i = 0; i < 8 * UF_FIBER_TCONTS; i++)
		f->queue[i] = (struct uf_queue_profile){
			0x8000 + i, UF_FIBER_TCONT + i / 8, i % 8, 64
		};
	f->queue[i++] = (struct uf_queue_profile){ 1, UF_FIBER_UNI, 0, 32 };
	f->queue[i++] = (struct uf_queue_profile){ 2, UF_FIBER_VEIP, 0, 32 };
	f->mib = (struct uf_mib_profile){
		.present = 1, .security = 1, .unit = 255, .queues = i, .queue = f->queue,
		.version = "UF-WIFI", .image = { { "OPENWRT", 1, 1, 1 }, { "OPENWRT", 0, 0, 1 } },
		.ethernet = UF_FIBER_UNI, .ethernet_type = 47, .veip = UF_FIBER_VEIP,
		.tconts = UF_FIBER_TCONTS, .service_vid = vid,
	};
}

int uf_fiber_describe(struct uf_fiber *f, struct uf_controller *c, const struct uf_fiber_board *board,
		      const struct uf_fiber_service *service, struct uf_uplink_config *cfg)
{
	static const struct uf_plan_slot slots[UF_FIBER_TCONTS] = {
		{ 0, 0 }, { 1, 1 }, { 2, 2 }, { 3, 3 }, { 4, 4 }, { 5, 5 }, { 6, 6 }, { 7, 7 },
	};
	static const struct uf_plan_queue down[] = { { 0, 0 }, { 1, 0 }, { 2, 0 } };
	static const struct uf_rx_irq_route route = {
		.policy = UF_RX_ACTIVE_HIGH_W1C, .enable = UF_RING2_ENABLE,
		.pending = UF_RING2_PENDING, .reserved = UF_RX_ISR1_OTHERS,
	};
	struct uf_rx2_format format;
	int err;

	if (!f || !c || !c->map || !c->net.pon || !board || !board->dev || !board->lower ||
	    !!board->gem != !!board->gem_interval_ns ||
	    (board->counters && !uf_pm_source_valid(board->counters)) ||
	    (board->optics && !uf_ani_power_valid(board->optics)) ||
	    !board->packet || !service || !cfg || f->c || f->line.stage || service->vid >= UF_DSA_FIRST_VID)
		return -EINVAL;
	*f = (struct uf_fiber){ .c = c, .chip = { .ops = &uf_fiber_chip, .ctx = f } };
	err = uf_fiber_profile(f, board);
	if (err)
		goto out;
	f->channel = board->channel ? fwnode_handle_get(board->channel) : uf_fiber_channel(board->dev);
	if (!f->channel) {
		err = -ENODEV;
		goto out;
	}
	if (!board->channel) {
		err = uf_fiber_pins(f);
		if (err) {
			netdev_err(c->net.pon, "Laser chip: its bus did not get the pins: %d\n", err);
			goto out;
		}
	}
	rtnl_lock();
	f->ring = (struct uf_ring2){ rtl9607c_gmac_data_port(board->lower), &f->source };
	format = uf_rx2_omci_format(f->ring.port && f->ring.port->extended);
	rtnl_unlock();
	f->gate = (struct uf_rx_gate){
		.ring = &f->ring, .policy = UF_GATE_ISOLATED_RX2, .route = UF_OMCI_ROUTE,
		.selector = UF_OMCI_RING, .priorities = UF_OMCI_PRIORITIES,
	};
	f->omcc = (struct uf_omcc_sid){
		UF_OMCC_SID_EXCLUSIVE, c->map, UF_OMCC_SID, UF_OMCC_TCONT, UF_OMCC_LOCAL
	};
	uf_fiber_inventory(f, service->vid);
	f->registered = service->password;
	if (service->password)
		memcpy(f->password, service->password, sizeof(f->password));
	f->mib.extended = format.extended;
	/* Tracking runs once per second. Expire the sample after two periods. */
	f->ani.supported = UF_ANI_TEMPERATURE;
	f->ani.max_age_ns = 2000ULL * NSEC_PER_MSEC;
	f->ani.power = board->optics;
	f->mib.ani = &f->ani;
	f->mib.counters = board->counters;

	*cfg = (struct uf_uplink_config){
		.dev = board->dev, .lane = board->lane ?: c->map, .packet = board->packet,
		.measured = {
			.rise_us = 100000, .fall_us = 100000, .poll_us = 1000,
			.witness = uf_fiber_witness, .witness_ctx = f,
		},
		.status = {
			.policy = UF_STATUS_RTL8290_I2C0, .channel = f->channel, .address = UF_LDD_STAT,
			.reference_hz = 62500000, .bus_hz = 100000,
		},
		.calibration = &uf_fiber_map,
		.trx = {
			.ctx = f, .reference = f->reference, .revision = UF_FIBER_CHIP, .settle_us = 30000,
			.sense = uf_fiber_identity, .approve = uf_fiber_approve,
			.write = uf_fiber_load, .read = uf_fiber_verify, .discard = uf_fiber_discard,
		},
		.optics = {
			.ctx = f, .start = uf_fiber_start, .settled = uf_fiber_settled, .track = uf_fiber_track,
			.stop = uf_fiber_discard,
		},
		.line = {
			.startup_timeout_ms = 10000, .settle_us = 30000, .shutdown_timeout_us = 1000000,
			.supervision_timeout_ms = 2000, .order = UF_TX_MSB_FIRST,
		},
		.receiver = {
			.qualified = 1, .los_online = UF_FIBER_LOS, .los_ignored = UF_FIBER_RAW,
			.interval_ns = 200 * NSEC_PER_MSEC, .ctx = f, .sense = uf_fiber_sense,
		},
		.lane_ms = { 200, 400, 600, 800, 1000 }, .frames_ms = 4000,
		.lower = board->lower, .gate = &f->gate, .route = &route,
		.format = format,
		.management = {
			.sid = UF_OMCC_SID, .tcont_slot = UF_OMCC_TCONT, .rx_reason = UF_OMCC_REASON,
			.completion_timeout_ms = 1000, .rx_timeout_ms = 1000, .upstream = &f->omcc,
		},
		.queues = {
			.policy = UF_QMAP_GPON_EXCLUSIVE, .drain = { .poll_us = 100, .timeout_us = 50000 },
			.gem = board->gem, .interval_ns = board->gem_interval_ns,
		},
		.stage_interval_ns = 200 * NSEC_PER_MSEC,
		.scheduler = {
			.tcont = UF_FIBER_TCONT, .data_timeout_ms = 1000, .inventory = &f->mib,
			.registration.load = uf_fiber_password,
			.key_exchange = true, .map_path = uf_fiber_path,
		},
		.plan = {
			.slot = slots, .slots = ARRAY_SIZE(slots), .queue = down, .queues = ARRAY_SIZE(down),
			.rx_sid = 1, .tx_sid = 1, .traffic = 2, .parked_us = 63, .parked_ds = 0,
			.management_slot = UF_OMCC_TCONT, .management_sid = UF_OMCC_SID,
			.shared_us = UF_OMCC_LOCAL + 1, .bare = 1,
			.vlans = { .native = !service->vid, .count = !!service->vid, .vid = { service->vid } },
		},
		/* Without a VLAN from the owner the first service of the OLT is
		 * the only one for a moment. Wait for the others to appear. */
		.settle_ms = service->vid ? 200 : 3000, .retry_ms = 1000, .retries = 5,
		.session = {
			.retry = UF_SESSION_CAUSES, .lock_ms = 100, .first_ms = 1000, .max_ms = 5000,
			/* Other lines share this fiber. A laser with a real fault
			 * may disturb them for an instant per minute at most. */
			.rest_first_ms = 5000, .rest_max_ms = 60000, .stable_ms = 30000, .limit = ~0U,
		},
	};
	rtnl_lock();
	if (uf_fiber_line)
		err = -EBUSY;
	else
		uf_fiber_line = f;
	rtnl_unlock();
	if (!err)
		return 0;
out:
	uf_fiber_forget(f);
	return err;
}

void uf_fiber_forget(struct uf_fiber *f)
{
	if (!f || !f->c || f->line.stage)
		return;
	rtnl_lock();
	if (uf_fiber_line == f)
		uf_fiber_line = NULL;
	rtnl_unlock();
	if (f->pins)
		pinctrl_put(f->pins);
	fwnode_handle_put(f->channel);
	kfree_sensitive(f->copy);
	memzero_explicit(f, sizeof(*f));
}

/* A bus error can hide that the session separated the two switch ports, and
 * without that nothing starts again. The line has no owner here, so separate
 * them once more. Only a full reading of all ports releases the path. */
static void uf_fiber_isolate(struct uf_controller *c)
{
	int err = -EBUSY;

	ASSERT_RTNL();
	if (!c->fabric.owned)
		return;
	if (!c->net.conduit && !c->io.running && !c->omcc.active)
		err = uf_switch_close(c->map, &c->fabric);
	if (c->fabric.owned)
		netdev_err(c->net.pon, "The switch ports are still not confirmed apart: %d\n", err);
}

int uf_fiber_open(struct uf_fiber *f, struct uf_controller *c, const struct uf_fiber_board *board,
		  const struct uf_fiber_service *service)
{
	struct uf_uplink_config *cfg = kzalloc(sizeof(*cfg), GFP_KERNEL);
	int err = cfg ? uf_fiber_describe(f, c, board, service, cfg) : -ENOMEM;

	if (!err) {
		rtnl_lock();
		uf_fiber_isolate(c);
		rtnl_unlock();
		err = uf_uplink_open(&f->line, c, cfg);
		/* Keeps everything if the owner could not let go of the board. */
		if (err) {
			uf_fiber_forget(f);
		} else {
			/* The rev. A profile has readback of the decoder and GEM.
			 * A board with an independent reader always requires it. */
			rtnl_lock();
			c->net.allow_olt_config = !board->gem;
			rtnl_unlock();
		}
	}
	kfree(cfg);
	return err;
}

int uf_fiber_order(struct uf_fiber *f, bool up)
{
	ASSERT_RTNL();
	return f && uf_fiber_line == f ? uf_uplink_order(&f->line, up) : -ENODEV;
}

int uf_fiber_close(struct uf_fiber *f)
{
	int err = f ? uf_uplink_close(&f->line) : -ENODEV;

	if (!err)
		uf_fiber_forget(f);
	return err;
}
