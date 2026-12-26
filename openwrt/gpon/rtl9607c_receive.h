/* SPDX-License-Identifier: GPL-2.0-only */
/* Receive-only fiber start-up. The laser has four blocks, none of which this
 * code can lift: GPIO 2 driven high (TX_DIS), the RTL8290 laser enables in
 * register 0x254 off, burst enable forced off and its output pin disabled.
 *
 * Order: block, power the RTL8290 (GPIO 30), load its factory receive settings,
 * set the lane's analog fields with the lane off, start the lane and the MAC,
 * then watch the signal. GPIO 4 is never driven. The values and their order come
 * from the factory driver. Its laser steps, its 8051 code and the whole-switch
 * reset are left out.
 */
#ifndef UF_RTL9607C_RECEIVE_H
#define UF_RTL9607C_RECEIVE_H
#include "rtl9607c_chip.h"
#include "rtl9607c_wake.h"
#include "rtl9607c_serdes.h"
#ifdef __KERNEL__
#include <linux/math64.h>
#else
#define div_u64(a, b) ((unsigned long long)(a) / (b))
#endif

#define UF_RX_BLOCK	(1U << 2)	/* High blocks the transmitter */
#define UF_RX_TXPWR	(1U << 4)	/* Role unknown, stays an input */
#define UF_I2C_WD	0x0000b4

#define UF_RX_BEN_OE	(1U << 12)
#define UF_RX_BURST	0x900U		/* After lane step 2 */
#define UF_RX_DELAY	0x20U		/* After lane step 3 */
#define UF_RX_SDS_RST	0x000108
#define UF_RX_LEVEL	0x701008	/* Bits 0, 1, 3: LOS, LOF, LOM */
#define UF_RX_LANE_RAW	0x040a74

#define UF_RX_A4	125U
#define UF_RX_KELVIN	233U
#define UF_RX_BIASES	151U
#define UF_RX_COLD	263U
#define UF_RX_HOT	353U
#define UF_RX_LASER	0x0cU		/* 0x254: ENLD_L and TX_POW_CTL */
#define UF_RX_IDLE	0x81U		/* 0x254 as found on the bench */
#define UF_RX_SIGNAL	0x40U		/* 0x254: receive-signal output */

/* Private factory values. Never print them. */
struct uf_rx_profile {
	unsigned char a4[UF_RX_A4], bias[UF_RX_BIASES], user[3];
	unsigned int zero, square, slope, offset;	/* Receive power */
};

struct uf_rx_ops {
	struct uf_chip_ops chip;
	struct uf_wake_ops wake;
};

enum uf_rx_step {
	UF_RX_CHECK, UF_RX_HOLD, UF_RX_CHIP, UF_RX_OPTICS, UF_RX_ANALOG,
	UF_RX_MAC, UF_RX_FINISH, UF_RX_RUNNING, UF_RX_STOPPED
};

struct uf_rx_sample {
	unsigned int level, state, los, frame, lane_raw, clock, flag;
	unsigned int kelvin, control, pins, signal;
	unsigned int microvolt, nanowatt, moving;
	unsigned int adc[5], readings;	/* Signal, zero, full, high, low */
};

struct uf_rx_report {
	enum uf_rx_step step, failed_at;
	int error, stop_error;
	unsigned int touched, relocked, ready, differs, samples, locked, los_off;
	unsigned int bias_kelvin, link_before, link_after;
	struct uf_chip_saved old;
	struct uf_wake_report mac;
	struct uf_rx_sample now;
	unsigned int best_nw;
};

/* Every block that can be read on the switch side. */
static inline int uf_rx_guard(void *ctx, const struct uf_rx_ops *ops)
{
	const struct uf_pins_ops *pins = &ops->chip.pins;
	unsigned int dir, data, word;
	int err = pins->bank(ctx, &dir, &data);

	if (err)
		return err < 0 ? err : -EIO;
	if (dir == ~0U || data == ~0U)
		return -EIO;
	if (!(dir & UF_RX_BLOCK) || !(data & UF_RX_BLOCK) || (dir & UF_RX_TXPWR))
		return -EPERM;
	err = uf_word(ctx, pins->read, UF_FORCE_BEN, &word);
	if (!err && (word & 3) != UF_BEN_MODE)
		err = -EPERM;
	if (!err)
		err = uf_word(ctx, pins->read, UF_DIG18, &word);
	return err ? err : word & UF_RX_BEN_OE ? -EPERM : 0;
}

/* Change GPIO 2 or GPIO 30 alone and confirm the direction word. */
static inline int uf_rx_pin(void *ctx, const struct uf_rx_ops *ops, int data,
			    unsigned int pin, int set)
{
	unsigned int word[2], want;
	int err = ops->chip.pins.bank(ctx, &word[0], &word[1]);

	if (err)
		return err < 0 ? err : -EIO;
	if (word[0] == ~0U || word[1] == ~0U)
		return -EIO;
	want = set ? word[data] | pin : word[data] & ~pin;
	err = ops->chip.bank_write(ctx, data, want);
	if (err || data)
		return err;
	err = ops->chip.pins.bank(ctx, &word[0], &word[1]);
	return err ? err : word[0] == want ? 0 : -EIO;
}

static inline int uf_rx_get(void *ctx, const struct uf_rx_ops *ops, unsigned int reg,
			    unsigned char *value)
{
	int bus = 0, err;

	err = uf_chip_byte(ctx, &ops->chip, 0x52 + (reg >> 8), reg & 0xff, &bus, value);
	return err ? err : bus;
}

/* The laser enables must read off, and the chip must obey its TX_DIS pin. */
static inline int uf_rx_dark(void *ctx, const struct uf_rx_ops *ops)
{
	unsigned char control;
	int err = uf_rx_get(ctx, ops, 0x254, &control);

	return err ? err : (control & UF_RX_LASER) || (control & 3) != 1 ? -EPERM : 0;
}

/* Registers that set laser current or power, or can enable the laser. */
static inline int uf_rx_forbidden(unsigned int reg, unsigned int value)
{
	if (reg == 0x254)
		return (value & ~UF_RX_SIGNAL) != UF_RX_IDLE;
	if (reg == 0x25e)
		return value & 4;	/* TX_DIS must stay active high */
	if (reg == 0x253)
		return !(value & 4);	/* Keep the 8051 stopped */
	return reg == 0x236 || reg == 0x237 || reg == 0x23a || reg == 0x23b ||
	       reg == 0x23d || reg == 0x255 || reg < 0x200 || (reg > 0x27c && reg != 0x399);
}

static inline int uf_rx_send(void *ctx, const struct uf_rx_ops *ops, unsigned int reg,
			     unsigned int value)
{
	const struct uf_chip_ops *chip = &ops->chip;
	unsigned int cmd, i;
	int err;

	if (value > 0xff || uf_rx_forbidden(reg, value))
		return -EPERM;
	err = uf_rx_guard(ctx, ops);
	if (!err)
		err = uf_word(ctx, chip->pins.read, UF_I2C_CMD, &cmd);
	if (!err && (cmd & UF_I2C_BUSY))
		err = -EBUSY;
	if (!err)
		err = uf_chip_field(ctx, chip, UF_I2C_CONFIG, 0x7fU << 14,
				    (0x52 + (reg >> 8)) << 14);
	if (!err)
		err = uf_chip_field(ctx, chip, UF_I2C_ADR, ~0U, reg & 0xff);
	if (!err)
		err = uf_chip_field(ctx, chip, UF_I2C_WD, ~0U, value);
	if (!err)
		err = uf_chip_field(ctx, chip, UF_I2C_CMD, UF_I2C_GO | UF_I2C_WRITE, UF_I2C_WRITE);
	if (!err)
		err = chip->pins.update(ctx, UF_I2C_CMD, UF_I2C_GO | UF_I2C_WRITE,
					UF_I2C_GO | UF_I2C_WRITE);
	for (i = 0; !err && i < UF_CHIP_POLLS; i++) {
		chip->poll(ctx);
		err = uf_word(ctx, chip->pins.read, UF_I2C_CMD, &cmd);
		if (!err && !(cmd & UF_I2C_BUSY))
			break;
	}
	if (!err && (cmd & UF_I2C_BUSY))
		err = -ETIMEDOUT;
	if (!err && (cmd & UF_I2C_FAIL))
		err = -ENXIO;
	return err;
}

static inline int uf_rx_put(void *ctx, const struct uf_rx_ops *ops, unsigned int reg,
			    unsigned int value)
{
	int err = uf_rx_send(ctx, ops, reg, value);

	return err ? err : uf_rx_dark(ctx, ops);
}

static inline int uf_rx_set(void *ctx, const struct uf_rx_ops *ops, unsigned int reg,
			    unsigned int bits)
{
	unsigned char value;
	int err = uf_rx_get(ctx, ops, reg, &value);

	return err ? err : uf_rx_put(ctx, ops, reg, value | bits);
}

/* The factory driver averages ten readings. Three that agree are enough here. */
static inline int uf_rx_temperature(void *ctx, const struct uf_rx_ops *ops, unsigned int *kelvin)
{
	unsigned int i, t, low = ~0U, high = 0, sum = 0;
	unsigned char a, b;
	int err;

	for (i = 0; i < 3; i++) {
		err = uf_rx_get(ctx, ops, 0x302, &a);
		if (!err)
			err = uf_rx_get(ctx, ops, 0x303, &b);
		if (err)
			return err;
		t = (unsigned int)a << 1 | b >> 7;
		low = t < low ? t : low;
		high = t > high ? t : high;
		sum += t;
	}
	if (low < UF_RX_COLD || high > UF_RX_HOT)
		return -ERANGE;
	/* Zero denotes three valid but unsteady readings, never a bus error. */
	*kelvin = high - low > 4 ? 0 : sum / 3;
	return 0;
}

/* Receiver bias for the measured temperature. A wrong one can damage the
 * photodiode, so an implausible temperature ends the test instead.
 */
static inline int uf_rx_bias(void *ctx, const struct uf_rx_ops *ops,
			     const struct uf_rx_profile *p, struct uf_rx_report *r)
{
	unsigned int kelvin, far;
	int err = uf_rx_temperature(ctx, ops, &kelvin);

	if (err)
		return err;
	if (!kelvin)
		return r->step == UF_RX_RUNNING ? 0 : -EAGAIN;
	r->now.kelvin = kelvin;
	far = kelvin > r->bias_kelvin ? kelvin - r->bias_kelvin : r->bias_kelvin - kelvin;
	if (far < 2)
		return 0;
	err = uf_rx_put(ctx, ops, 0x264, p->bias[kelvin - UF_RX_KELVIN]);
	if (!err)
		r->bias_kelvin = kelvin;
	return err;
}

static inline int uf_rx_optics(void *ctx, const struct uf_rx_ops *ops,
			       const struct uf_rx_profile *p, struct uf_rx_report *r)
{
	static const unsigned short flow[][2] = {
		{ 0x269, 0x10 }, { 0x26a, 0x40 }, { 0x204, 0x100 }, { 0x229, 0x08 },
		{ 0x229, 0x28 }, { 0x228, 0xfb }, { 0x227, 0x00 }, { 0x231, 0xac },
		{ 0x226, 0x88 }, { 0x24b, 0x88 }, { 0x224, 0xbc }, { 0x223, 0x08 },
	};
	unsigned char value, seen;
	unsigned int i;
	int err = uf_rx_get(ctx, ops, 0x399, &value);

	if (err)
		return err;
	/* Only the reset write can cut its own acknowledgement. */
	err = uf_rx_send(ctx, ops, 0x399, value | 1);
	if (err && err != -ENXIO)
		return err;
	ops->chip.wait(ctx, 20);
	err = uf_rx_dark(ctx, ops);
	if (!err)
		err = uf_rx_set(ctx, ops, 0x253, 4);
	for (i = 0; !err && i < UF_RX_A4; i++) {
		value = p->a4[i];
		if (i == 0x5e)
			value &= ~4;
		/* 0x264 waits for the temperature, the others for a laser start-up. */
		if (i == 0x53 || i == 0x54 || i == 0x64 || uf_rx_forbidden(0x200 + i, value))
			continue;
		err = uf_rx_put(ctx, ops, 0x200 + i, value);
		if (!err)
			err = uf_rx_get(ctx, ops, 0x200 + i, &seen);
		if (!err)
			r->differs += seen != value;
	}
	/* As in the factory driver, a missing ready flag is not an error. */
	for (i = 0; !err && !r->ready && i < 50; i++) {
		err = uf_rx_get(ctx, ops, 0x383, &value);
		if (!err)
			err = uf_rx_get(ctx, ops, 0x301, &seen);
		if (!err && (value & 0xe0) == 0xc0 && (seen & 0x80))
			r->ready = 1;
		else if (!err)
			ops->chip.wait(ctx, 10);
	}
	for (i = 0; !err && i < sizeof(flow) / sizeof(flow[0]); i++)
		err = flow[i][1] > 0xff ? uf_rx_set(ctx, ops, flow[i][0], 0x10) :
					  uf_rx_put(ctx, ops, flow[i][0], flow[i][1]);
	if (!err)
		err = uf_rx_bias(ctx, ops, p, r);
	if (!err && p->user[0] >= 1 && p->user[0] <= 7)
		err = uf_rx_put(ctx, ops, 0x25b, p->user[0]);
	if (!err && p->user[1])
		err = uf_rx_put(ctx, ops, 0x269, p->user[1]);
	if (!err && p->user[2])
		err = uf_rx_put(ctx, ops, 0x26a, p->user[2]);
	if (err)
		return err;
	ops->chip.wait(ctx, 200);
	return uf_rx_put(ctx, ops, 0x254, UF_RX_IDLE | UF_RX_SIGNAL);
}

static inline int uf_rx_fields(void *ctx, const struct uf_rx_ops *ops,
			       const struct uf_rx_field *f, unsigned int count)
{
	unsigned int i;
	int err = uf_rx_guard(ctx, ops);

	for (i = 0; !err && i < count; i++)
		err = ops->chip.pins.update(ctx, f[i].reg, ((1U << f[i].width) - 1) << f[i].low,
					    (unsigned int)f[i].value << f[i].low);
	return err ? err : uf_rx_guard(ctx, ops);
}

/* The bench-proven MAC wake, with the burst fields the analog steps leave. */
static inline int uf_rx_mac(void *ctx, const struct uf_rx_ops *ops, struct uf_rx_report *r)
{
	struct uf_wake_base base;
	int err = uf_tx_pair(ctx, ops->wake.read, &base.tx);

	if (!err)
		err = uf_word(ctx, ops->wake.read, UF_DIG00, &base.clock);
	if (err)
		return err;
	base.clock &= UF_WAKE_CLOCK_BITS;
	if (base.tx.force != UF_BEN_MODE || base.tx.burst != UF_RX_BURST ||
	    base.tx.delay != UF_RX_DELAY || base.tx.output)
		return -EPERM;
	r->mac = (struct uf_wake_report){ .step = UF_WAKE_CHECK };
	return uf_wake_steps(ctx, &ops->wake, &base, &r->mac);
}

static inline int uf_rx_start(void *ctx, const struct uf_rx_ops *ops,
			      const struct uf_rx_profile *p, struct uf_rx_report *r)
{
	struct uf_chip_id id = { 0 };
	unsigned char value;
	unsigned int i;
	int err;

	r->step = UF_RX_HOLD;
	/* Latch high before enabling the output, so the pin never drives low. */
	err = uf_rx_pin(ctx, ops, 1, UF_RX_BLOCK, 1);
	if (!err)
		err = uf_rx_pin(ctx, ops, 0, UF_RX_BLOCK, 1);
	if (!err)
		err = uf_chip_field(ctx, &ops->chip, UF_PIN_ROUTE, UF_RX_BLOCK, UF_RX_BLOCK);
	if (!err)
		err = uf_rx_guard(ctx, ops);

	if (!err) {
		r->step = UF_RX_CHIP;
		err = uf_chip_field(ctx, &ops->chip, UF_PIN_ROUTE, UF_CHIP_PIN, UF_CHIP_PIN);
	}
	if (!err)
		err = uf_chip_field(ctx, &ops->chip, UF_I2C_CONFIG, UF_I2C_FIELDS, UF_I2C_SETUP);
	if (!err)
		err = uf_chip_field(ctx, &ops->chip, UF_IO_MODE, UF_I2C_MUX, UF_I2C_MUX);
	if (!err)
		err = uf_rx_pin(ctx, ops, 1, UF_CHIP_PIN, 1);
	if (!err)
		err = uf_rx_pin(ctx, ops, 0, UF_CHIP_PIN, 1);
	if (err)
		return err;
	ops->chip.wait(ctx, UF_CHIP_UP_MS);
	for (i = 0; !err && i < UF_CHIP_IDS; i++)
		err = uf_rx_get(ctx, ops, 0x390 + (i == 2 ? 4 : i), &id.id[i]);
	id.done = !err;
	/* The stored calibration is for the RTL8290, not the RTL8290B. */
	if (!err && (!uf_chip_known(&id) || (id.id[2] & 0xf)))
		err = -ENODEV;
	if (!err)
		err = uf_rx_dark(ctx, ops);
	/* The chip itself must see TX_DIS high, active high, and no transmitter. */
	if (!err)
		err = uf_rx_get(ctx, ops, 0x383, &value);
	if (!err && !(value & 8))
		err = -EPERM;
	if (!err)
		err = uf_rx_get(ctx, ops, 0x25e, &value);
	if (!err && (value & 4))
		err = -EPERM;

	if (!err) {
		r->step = UF_RX_OPTICS;
		err = uf_rx_optics(ctx, ops, p, r);
	}
	if (!err) {
		r->step = UF_RX_ANALOG;
		err = uf_rx_fields(ctx, ops, uf_rx_analog, sizeof(uf_rx_analog) / sizeof(uf_rx_analog[0]));
	}
	if (!err) {
		r->step = UF_RX_MAC;
		err = uf_rx_mac(ctx, ops, r);
	}
	if (!err) {
		r->step = UF_RX_FINISH;
		err = uf_rx_fields(ctx, ops, uf_rx_final, sizeof(uf_rx_final) / sizeof(uf_rx_final[0]));
	}
	if (!err)
		r->step = UF_RX_RUNNING;
	return err;
}

/* Lane first, then the chip supply, then the transmit block. Try every step. */
static inline int uf_rx_stop(void *ctx, const struct uf_rx_ops *ops, struct uf_rx_report *r)
{
	const struct uf_chip_ops *chip = &ops->chip;
	struct uf_switch ports;
	unsigned int route, dir, data;
	int err, next;

	err = ops->wake.update(ctx, UF_SDS0, UF_MODE_MASK, UF_MODE_OFF);
#define UF_RX_NEXT(call) do { next = (call); err = err ? err : next; } while (0)
	UF_RX_NEXT(uf_rx_pin(ctx, ops, 0, UF_CHIP_PIN, 0));
	ops->chip.wait(ctx, UF_CHIP_DOWN_MS);
	UF_RX_NEXT(uf_chip_field(ctx, chip, UF_PIN_ROUTE, UF_CHIP_PIN, 0));
	UF_RX_NEXT(uf_chip_field(ctx, chip, UF_IO_MODE, UF_I2C_MUX, r->old.mode & UF_I2C_MUX));
	UF_RX_NEXT(uf_chip_field(ctx, chip, UF_I2C_CONFIG, UF_I2C_FIELDS, r->old.config & UF_I2C_FIELDS));
	UF_RX_NEXT(uf_pins_idle(ctx, &chip->pins));
	/* GPIO 2 rests high on its own, but keep driving it if anything failed. */
	if (err)
		goto out;
	UF_RX_NEXT(uf_rx_pin(ctx, ops, 1, UF_RX_BLOCK, 1));
	UF_RX_NEXT(uf_rx_pin(ctx, ops, 0, UF_RX_BLOCK, 0));
	UF_RX_NEXT(uf_chip_field(ctx, chip, UF_PIN_ROUTE, UF_RX_BLOCK, 0));
	UF_RX_NEXT(uf_word(ctx, chip->pins.read, UF_PIN_ROUTE, &route));
	if (!err && route != r->old.route)
		err = -EIO;
	UF_RX_NEXT(chip->pins.bank(ctx, &dir, &data));
	if (!err && ((dir & (UF_PIN_MASK | UF_CHIP_PIN)) || !(data & UF_RX_BLOCK)))
		err = -EPERM;
	UF_RX_NEXT(uf_read_switch(ctx, ops->wake.read, &ports));
	if (!err)
		r->link_after = ports.link;
#undef UF_RX_NEXT
out:
	r->step = UF_RX_STOPPED;
	r->stop_error = err;
	return err;
}

/* Any error stops everything. Nothing is retried. */
static inline int uf_rx_end(void *ctx, const struct uf_rx_ops *ops, struct uf_rx_report *r, int err)
{
	if (err) {
		r->error = err;
		r->failed_at = r->step;
		uf_rx_stop(ctx, ops, r);
	}
	return err;
}

static inline int uf_rx_begin(void *ctx, const struct uf_rx_ops *ops,
			      const struct uf_rx_profile *p, struct uf_rx_report *r)
{
	const struct uf_pins_ops *pins = &ops->chip.pins;
	struct uf_wake_report base_report = { 0 };
	struct uf_wake_base base;
	unsigned int dir = ~0U, cmd = 0, data;
	int err;

	*r = (struct uf_rx_report){ 0 };
	err = uf_wake_baseline(ctx, &ops->wake, &base, &base_report);
	r->link_before = base_report.link_before;
	if (!err)
		err = uf_word(ctx, pins->read, UF_PIN_ROUTE, &r->old.route);
	if (!err)
		err = uf_word(ctx, pins->read, UF_IO_MODE, &r->old.mode);
	if (!err)
		err = uf_word(ctx, pins->read, UF_I2C_CONFIG, &r->old.config);
	if (!err)
		err = uf_word(ctx, pins->read, UF_I2C_CMD, &cmd);
	if (!err && ((r->old.route & (UF_PIN_MASK | UF_CHIP_PIN | UF_CHIP_BUS)) || (cmd & UF_I2C_BUSY)))
		err = -EBUSY;
	if (!err)
		err = pins->bank(ctx, &dir, &r->old.data);
	if (!err && (dir & UF_CHIP_PIN))
		err = -EBUSY;
	if (!err)
		err = uf_pins_inputs(ctx, pins, &data);
	if (!err && data != UF_PIN_MASK)
		err = -EPERM;
	r->error = err;
	if (err)
		return err;
	r->touched = 1;
	return uf_rx_end(ctx, ops, r, uf_rx_start(ctx, ops, p, r));
}

/* Second try for a receiver that sees light but no frames: the factory SerDes
 * reset, then the factory release of the forced 125 MHz clock. The reset may
 * clear the burst override, so it is written again at once. GPIO 2 and the
 * RTL8290 keep the laser blocked meanwhile.
 */
static inline int uf_rx_relock(void *ctx, const struct uf_rx_ops *ops, struct uf_rx_report *r)
{
	static const struct uf_rx_field clock[] = { { UF_DIG00, 4, 1, 0 } };
	unsigned int word;
	int err;

	if (r->step != UF_RX_RUNNING || r->relocked)
		return -EALREADY;
	r->relocked = 1;
	r->locked = 0;
	r->los_off = 0;
	err = uf_rx_guard(ctx, ops);
	if (!err)
		err = uf_rx_dark(ctx, ops);
	if (!err)
		err = ops->wake.update(ctx, UF_RX_SDS_RST, 7, 1);
	if (!err)
		err = ops->wake.update(ctx, UF_FORCE_BEN, 3, UF_BEN_MODE);
	if (err)
		return uf_rx_end(ctx, ops, r, err);
	ops->wake.settle(ctx);
	r->step = UF_RX_ANALOG;
	err = uf_rx_fields(ctx, ops, uf_rx_analog, sizeof(uf_rx_analog) / sizeof(uf_rx_analog[0]));
	if (!err) {
		r->step = UF_RX_MAC;
		err = uf_rx_mac(ctx, ops, r);
	}
	if (!err) {
		r->step = UF_RX_FINISH;
		err = uf_rx_fields(ctx, ops, uf_rx_final, sizeof(uf_rx_final) / sizeof(uf_rx_final[0]));
	}
	/* Stock releases the clock only when this flag is up. */
	if (!err)
		err = uf_word(ctx, ops->wake.read, UF_WAKE_LANE_FLAG, &word);
	if (!err && (word & (1U << 13)))
		err = uf_rx_fields(ctx, ops, clock, 1);
	if (!err)
		r->step = UF_RX_RUNNING;
	return uf_rx_end(ctx, ops, r, err);
}

/* Let the MAC search for frames without the chip's light signal, or use it
 * again. This changes only the MAC's loss-of-signal input.
 */
static inline int uf_rx_los(void *ctx, const struct uf_rx_ops *ops, struct uf_rx_report *r,
			    unsigned int off)
{
	const struct uf_rx_field input = { UF_LOS, 0, 5, off ? 0 : 3 };
	int err;

	if (r->step != UF_RX_RUNNING || r->los_off == off)
		return -EALREADY;
	err = uf_rx_fields(ctx, ops, &input, 1);
	if (!err)
		r->los_off = off;
	return uf_rx_end(ctx, ops, r, err);
}

static inline int uf_rx_adc(void *ctx, const struct uf_rx_ops *ops, unsigned int reg,
			    unsigned int *out)
{
	unsigned char b[3];
	unsigned int i;
	int err = 0;

	for (i = 0; !err && i < 3; i++)
		err = uf_rx_get(ctx, ops, reg + i, &b[i]);
	if (!err)
		*out = (unsigned int)b[0] << 16 | b[1] << 8 | b[2];
	return err;
}

static inline int uf_rx_channel(void *ctx, const struct uf_rx_ops *ops, unsigned int select,
				unsigned int *out)
{
	int err = uf_rx_put(ctx, ops, 0x212, select);

	if (err)
		return err;
	ops->chip.wait(ctx, 20);
	err = uf_rx_put(ctx, ops, 0x212, select | 8);
	return err ? err : uf_rx_adc(ctx, ops, 0x30e, out);
}

/* The factory interpolation between two reference channels, in microvolts. */
static inline int uf_rx_voltage(void *ctx, const struct uf_rx_ops *ops, unsigned int *out,
				unsigned int *adc)
{
	unsigned int signal = 0, zero = 0, full = 0, high = 0, low = 0, vh, vl, span, step;
	unsigned char value;
	int err = uf_rx_channel(ctx, ops, 0xc2, &signal);

	if (!err)
		err = uf_rx_adc(ctx, ops, 0x314, &zero);
	if (!err)
		err = uf_rx_adc(ctx, ops, 0x305, &full);
	if (!err)
		err = uf_rx_channel(ctx, ops, 0x62, &high);
	if (!err)
		err = uf_rx_channel(ctx, ops, 0x82, &low);
	if (!err)
		err = uf_rx_get(ctx, ops, 0x212, &value);
	if (!err)
		err = uf_rx_put(ctx, ops, 0x212, value & ~8);
	if (err)
		return err;
	adc[0] = signal;
	adc[1] = zero;
	adc[2] = full;
	adc[3] = high;
	adc[4] = low;
	if (full <= zero || high < zero || low < zero || high == low)
		return -ENODATA;
	vl = div_u64(3300000ULL * (low - zero), full - zero);
	vh = div_u64(3300000ULL * (high - zero), full - zero);
	span = high > low ? high - low : low - high;
	step = vh > vl ? vh - vl : vl - vh;
	if (signal >= low) {
		*out = vl + (unsigned int)div_u64((unsigned long long)step * (signal - low), span);
	} else {
		step = div_u64((unsigned long long)step * (low - signal), span);
		*out = step > vl ? 0 : vl - step;
	}
	return 0;
}

/* The factory power formula, kept in nanowatts instead of its 0.1 uW steps. */
static inline unsigned int uf_rx_power(const struct uf_rx_profile *p, unsigned int microvolt)
{
	unsigned int x = microvolt > p->zero ? 2 * (microvolt - p->zero) : 0;
	unsigned int scale = x < 0x10000 ? 10 : 100, n = x / scale;
	long long square = (long long)(n * n / 1000) * scale * scale * (int)p->square;
	long long sum = (square >> 30) + (long long)((n * p->slope) >> 13) * scale +
			(long long)(int)p->offset * 1000 / 4096;

	return sum > 0 ? sum : 0;
}

static inline int uf_rx_watch(void *ctx, const struct uf_rx_ops *ops,
			      const struct uf_rx_profile *p, struct uf_rx_report *r)
{
	struct uf_rx_sample s = r->now;
	unsigned char control, pins, signal;
	unsigned int frame, i, uv, sum = 0, count = 0;
	uf_read_fn read = ops->wake.read;
	int err = uf_rx_guard(ctx, ops);

	if (!err)
		err = uf_rx_get(ctx, ops, 0x383, &pins);
	if (!err)
		err = uf_rx_get(ctx, ops, 0x3c2, &signal);
	if (!err)
		err = uf_rx_get(ctx, ops, 0x254, &control);
	/* Stop if the chip no longer sees the block or reports a transmitter. */
	if (!err && (!(pins & 8) || (signal & 0x10)))
		err = -EPERM;
	if (!err)
		err = uf_rx_dark(ctx, ops);
	if (!err)
		err = uf_rx_bias(ctx, ops, p, r);
	for (i = 0; !err && i < 2; i++) {
		err = uf_rx_voltage(ctx, ops, &uv, s.adc);
		if (err == -ENODATA) {
			err = 0;
			continue;
		}
		if (!err) {
			sum += uv;
			count++;
		}
	}
	if (!err)
		err = uf_word(ctx, read, UF_RX_LEVEL, &s.level);
	if (!err)
		err = uf_word(ctx, read, UF_STATE, &s.state);
	if (!err)
		err = uf_word(ctx, read, UF_LOS, &s.los);
	if (!err)
		err = uf_word(ctx, read, UF_RX_LANE_RAW, &s.lane_raw);
	if (!err)
		err = uf_word(ctx, read, UF_DIG00, &s.clock);
	if (!err)
		err = uf_word(ctx, read, UF_WAKE_LANE_FLAG, &s.flag);
	if (!err)
		err = uf_word(ctx, read, UF_SUPERFRAME, &frame);
	if (err)
		return uf_rx_end(ctx, ops, r, err);
	frame &= UF_FRAME_MASK;
	s.moving = r->samples && frame != s.frame;
	s.frame = frame;
	s.kelvin = r->now.kelvin;
	s.control = control;
	s.pins = pins;
	s.signal = signal;
	s.readings = count;
	s.microvolt = count ? sum / count : 0;
	s.nanowatt = count ? uf_rx_power(p, s.microvolt) : 0;
	r->now = s;
	r->samples++;
	r->locked += !(s.level & 0xb) && s.moving;
	if (s.nanowatt > r->best_nw)
		r->best_nw = s.nanowatt;
	return 0;
}

static inline const char *uf_rx_verdict(const struct uf_rx_report *r)
{
	const struct uf_rx_sample *s = &r->now;

	if (r->step != UF_RX_RUNNING || !r->samples)
		return "unknown";
	if (r->los_off && (s->level & 0xa))
		return "no-frames-ignoring-los";
	if (s->level & 1)
		return "no-light";
	if (s->level & 0xa)
		return "light-no-frames";
	return s->moving ? "receiving" : "frames-not-counting";
}
#endif
