/* SPDX-License-Identifier: GPL-2.0-only */
/* Does the RTL8290 answer on I2C, and does GPIO 30 decide it?
 *
 * The factory kernel drives GPIO 30 high at boot "to enable RTL8290".
 * Read the chip ID with the pin undriven, driven high, and undriven again.
 * GPIO 2 (TXDIS) and GPIO 4 (TXPWR) must stay undriven inputs that read high.
 * They are checked around every step, and nothing here can drive them.
 * While the pin is high, also read how the chip sees its TX_DIS input. The
 * registers are those of the factory _rtl8290_is_tx_disabled, plus TX_SD and
 * the ready flag. No RTL8290 register is ever written.
 */
#ifndef UF_RTL9607C_CHIP_H
#define UF_RTL9607C_CHIP_H
#include "rtl9607c_pins.h"

#define UF_CHIP_PIN	(1U << 30)
#define UF_CHIP_BUS	((1U << 0) | (1U << 1))	/* I2C0 pins */
#define UF_CHIP_ADDR	0x55U
#define UF_CHIP_PASSES	2U
#define UF_CHIP_IDS	3U
#define UF_CHIP_REST	16U
#define UF_CHIP_POLLS	200U
#define UF_CHIP_UP_MS	100U
#define UF_CHIP_DOWN_MS	200U

/* I2C master 0, as in i2c-rtl9300.c for the RTL9607C */
#define UF_I2C_ADR	0x0000bc
#define UF_I2C_CMD	0x0000c4
#define UF_I2C_RD	0x0000cc
#define UF_I2C_CONFIG	0x023004
#define UF_IO_MODE	0x023014
#define UF_I2C_MUX	(1U << 13)
#define UF_I2C_GO	(1U << 0)
#define UF_I2C_WRITE	(1U << 1)
#define UF_I2C_BUSY	(1U << 2)
#define UF_I2C_FAIL	(1U << 3)
/* Extension bit, device address, 8-bit register and data, 62.5 MHz / 625 */
#define UF_I2C_FIELDS	((1U << 26) | (0x7fU << 14) | (0xfU << 10) | 0x3ffU)
#define UF_I2C_SETUP	((1U << 26) | (UF_CHIP_ADDR << 14) | 624U)

/* Address and register. Bank 2xx answers at 0x54 and bank 3xx at 0x55. */
#define UF_CHIP_STATUS	7U
enum uf_chip_status_reg {
	UF_CHIP_PINS,		/* 0x383, bit 3: TX_DIS input level */
	UF_CHIP_POLARITY,	/* 0x25e, bit 2: set when TX_DIS is active low */
	UF_CHIP_CONTROL2,	/* 0x254: 1:0 TX_DIS_CTL, 2 TX_POW_CTL, 3 ENLD_L */
	UF_CHIP_CONTROL3,	/* 0x255: software disable bits */
	UF_CHIP_SOFT,		/* 0x39b, bit 1: read by the same factory check */
	UF_CHIP_SIGNAL,		/* 0x3c2, bit 4: transmitter signal detected */
	UF_CHIP_READY		/* 0x301, bit 7: ready */
};

enum uf_chip_phase { UF_CHIP_BEFORE, UF_CHIP_DRIVEN, UF_CHIP_AFTER, UF_CHIP_PHASES };

struct uf_chip_ops {
	struct uf_pins_ops pins;
	/* Write the bank 0 direction word, or its data word. */
	int (*bank_write)(void *ctx, int data, unsigned int value);
	void (*poll)(void *ctx);
	void (*wait)(void *ctx, unsigned int ms);
};

/* bus: 0 answered, -ENXIO no acknowledge, -ETIMEDOUT or -EBUSY stuck master,
 * -EAGAIN the two passes differ. These are results, not test failures.
 */
struct uf_chip_id {
	int bus;
	unsigned int done;
	unsigned char id[UF_CHIP_IDS];
};

struct uf_chip_status {
	int bus;
	unsigned int done;
	unsigned char value[UF_CHIP_STATUS];
};

struct uf_chip_report {
	int error, restore_error;
	unsigned int touched, driven;
	unsigned int rest_high, rest_low;
	struct uf_chip_id phase[UF_CHIP_PHASES];
	struct uf_chip_status status;
};

struct uf_chip_saved {
	unsigned int route, mode, config, data;
};

static inline int uf_chip_guard(void *ctx, const struct uf_chip_ops *ops)
{
	unsigned int data;
	int err = uf_pins_inputs(ctx, &ops->pins, &data);

	return err ? err : data == UF_PIN_MASK ? 0 : -EPERM;
}

static inline int uf_chip_field(void *ctx, const struct uf_chip_ops *ops, unsigned int reg,
				unsigned int mask, unsigned int value)
{
	unsigned int seen;
	int err = ops->pins.update(ctx, reg, mask, value);

	if (!err)
		err = uf_word(ctx, ops->pins.read, reg, &seen);
	return err ? err : (seen & mask) == value ? 0 : -EIO;
}

/* Change GPIO 30 alone. Input bits of the data word keep their pad level. */
static inline int uf_chip_bank(void *ctx, const struct uf_chip_ops *ops, int data, int set)
{
	unsigned int word[2], want;
	int err = ops->pins.bank(ctx, &word[0], &word[1]);

	if (err)
		return err < 0 ? err : -EIO;
	if (word[0] == ~0U || word[1] == ~0U)
		return -EIO;
	/* Never enable with a laser pin driven. Releasing is always allowed. */
	if (set && (word[0] & UF_PIN_MASK))
		return -EPERM;
	want = set ? word[data] | UF_CHIP_PIN : word[data] & ~UF_CHIP_PIN;
	err = ops->bank_write(ctx, data, want);
	if (err || data)
		return err;
	err = ops->pins.bank(ctx, &word[0], &word[1]);
	return err ? err : word[0] == want ? 0 : -EIO;
}

static inline int uf_chip_byte(void *ctx, const struct uf_chip_ops *ops, unsigned int addr,
			       unsigned int reg, int *bus, unsigned char *value)
{
	unsigned int cmd, word, i;
	int err = uf_word(ctx, ops->pins.read, UF_I2C_CMD, &cmd);

	if (err)
		return err;
	if (cmd & UF_I2C_BUSY) {
		*bus = -EBUSY;
		return 0;
	}
	err = uf_chip_field(ctx, ops, UF_I2C_CONFIG, 0x7fU << 14, addr << 14);
	if (!err)
		err = uf_chip_field(ctx, ops, UF_I2C_ADR, ~0U, reg);
	if (!err)
		err = uf_chip_field(ctx, ops, UF_I2C_CMD, UF_I2C_GO | UF_I2C_WRITE, 0);
	/* The start bit may clear before a read back. */
	if (!err)
		err = ops->pins.update(ctx, UF_I2C_CMD, UF_I2C_GO | UF_I2C_WRITE, UF_I2C_GO);
	if (err)
		return err;
	for (i = 0; i < UF_CHIP_POLLS; i++) {
		ops->poll(ctx);
		err = uf_word(ctx, ops->pins.read, UF_I2C_CMD, &cmd);
		if (err)
			return err;
		if (!(cmd & UF_I2C_BUSY))
			break;
	}
	if (cmd & UF_I2C_BUSY)
		*bus = -ETIMEDOUT;
	else if (cmd & UF_I2C_FAIL)
		*bus = -ENXIO;
	if (*bus)
		return 0;
	err = uf_word(ctx, ops->pins.read, UF_I2C_RD, &word);
	if (!err)
		*value = word & 0xff;
	return err;
}

static inline int uf_chip_ask(void *ctx, const struct uf_chip_ops *ops, struct uf_chip_id *r)
{
	static const unsigned char reg[UF_CHIP_IDS] = { 0x90, 0x91, 0x94 };
	unsigned char value = 0;
	unsigned int i;
	int err = 0;

	for (i = 0; !err && !r->bus && i < UF_CHIP_PASSES * UF_CHIP_IDS; i++) {
		err = uf_chip_guard(ctx, ops);
		if (!err)
			err = uf_chip_byte(ctx, ops, UF_CHIP_ADDR, reg[i % UF_CHIP_IDS], &r->bus, &value);
		if (err || r->bus)
			break;
		if (i < UF_CHIP_IDS)
			r->id[i] = value;
		else if (r->id[i % UF_CHIP_IDS] != value)
			r->bus = -EAGAIN;
	}
	if (!err)
		err = uf_chip_guard(ctx, ops);
	r->done = !err;
	return err;
}

static inline int uf_chip_known(const struct uf_chip_id *p)
{
	return p->done && !p->bus && p->id[0] == 0x82 && p->id[1] == 0x90 && (p->id[2] & 0xf) < 2;
}

static inline int uf_chip_look(void *ctx, const struct uf_chip_ops *ops, struct uf_chip_status *r)
{
	static const unsigned char at[UF_CHIP_STATUS][2] = {
		{ 0x55, 0x83 }, { 0x54, 0x5e }, { 0x54, 0x54 }, { 0x54, 0x55 },
		{ 0x55, 0x9b }, { 0x55, 0xc2 }, { 0x55, 0x01 },
	};
	unsigned char value = 0;
	unsigned int i, n;
	int err = 0;

	for (i = 0; !err && !r->bus && i < UF_CHIP_PASSES * UF_CHIP_STATUS; i++) {
		n = i % UF_CHIP_STATUS;
		err = uf_chip_guard(ctx, ops);
		if (!err)
			err = uf_chip_byte(ctx, ops, at[n][0], at[n][1], &r->bus, &value);
		if (err || r->bus)
			break;
		if (i < UF_CHIP_STATUS)
			r->value[n] = value;
		else if (r->value[n] != value)
			r->bus = -EAGAIN;
	}
	if (!err)
		err = uf_chip_guard(ctx, ops);
	r->done = !err;
	return err;
}

static inline int uf_chip_steps(void *ctx, const struct uf_chip_ops *ops, struct uf_chip_report *r)
{
	unsigned int dir, data, i;
	int err = uf_chip_field(ctx, ops, UF_PIN_ROUTE, UF_CHIP_PIN, UF_CHIP_PIN);

	for (i = 0; !err && i < UF_CHIP_REST; i++) {
		ops->pins.settle(ctx);
		err = uf_chip_guard(ctx, ops);
		if (!err)
			err = ops->pins.bank(ctx, &dir, &data);
		if (err)
			break;
		r->rest_high |= !!(data & UF_CHIP_PIN);
		r->rest_low |= !(data & UF_CHIP_PIN);
	}
	if (!err)
		err = uf_chip_field(ctx, ops, UF_I2C_CONFIG, UF_I2C_FIELDS, UF_I2C_SETUP);
	if (!err)
		err = uf_chip_field(ctx, ops, UF_IO_MODE, UF_I2C_MUX, UF_I2C_MUX);
	if (!err)
		err = uf_chip_ask(ctx, ops, &r->phase[UF_CHIP_BEFORE]);

	/* Latch high before enabling the output, so the pin never drives low. */
	if (!err)
		err = uf_chip_bank(ctx, ops, 1, 1);
	if (!err)
		err = uf_chip_guard(ctx, ops);
	if (err)
		return err;
	r->driven = 1;
	err = uf_chip_bank(ctx, ops, 0, 1);
	if (!err)
		err = uf_chip_guard(ctx, ops);
	if (!err)
		err = ops->pins.bank(ctx, &dir, &data);
	if (!err && !(data & UF_CHIP_PIN))
		err = -EIO;
	for (i = 0; !err && i < UF_CHIP_UP_MS; i += 10) {
		ops->wait(ctx, 10);
		err = uf_chip_guard(ctx, ops);
	}
	if (!err)
		err = uf_chip_ask(ctx, ops, &r->phase[UF_CHIP_DRIVEN]);
	if (!err && uf_chip_known(&r->phase[UF_CHIP_DRIVEN]))
		err = uf_chip_look(ctx, ops, &r->status);
#ifdef UF_CHIP_EXTRA
	if (!err)
		err = UF_CHIP_EXTRA(ctx, ops, r);
#endif
	if (err)
		return err;
	err = uf_chip_bank(ctx, ops, 0, 0);
	if (!err) {
		ops->wait(ctx, UF_CHIP_DOWN_MS);
		err = uf_chip_ask(ctx, ops, &r->phase[UF_CHIP_AFTER]);
	}
	return err;
}

/* Release the pin first, then attempt every other step whatever failed. */
static inline int uf_chip_restore(void *ctx, const struct uf_chip_ops *ops,
				  const struct uf_chip_saved *old, unsigned int driven)
{
	unsigned int route, dir, data;
	int err = 0, next;

	if (driven)
		err = uf_chip_bank(ctx, ops, 0, 0);
	next = uf_chip_field(ctx, ops, UF_PIN_ROUTE, UF_CHIP_PIN, 0);
	err = err ? err : next;
	if (driven && !(old->data & UF_CHIP_PIN)) {
		next = uf_chip_bank(ctx, ops, 1, 0);
		err = err ? err : next;
	}
	next = uf_chip_field(ctx, ops, UF_IO_MODE, UF_I2C_MUX, old->mode & UF_I2C_MUX);
	err = err ? err : next;
	next = uf_chip_field(ctx, ops, UF_I2C_CONFIG, UF_I2C_FIELDS, old->config & UF_I2C_FIELDS);
	err = err ? err : next;
	next = uf_word(ctx, ops->pins.read, UF_PIN_ROUTE, &route);
	if (!next && route != old->route)
		next = -EIO;
	if (!next)
		next = ops->pins.bank(ctx, &dir, &data);
	if (!next && (dir & UF_CHIP_PIN))
		next = -EIO;
	if (!next)
		next = uf_chip_guard(ctx, ops);
	if (!next)
		next = uf_pins_idle(ctx, &ops->pins);
	return err ? err : next;
}

static inline int uf_chip_run(void *ctx, const struct uf_chip_ops *ops, struct uf_chip_report *r)
{
	struct uf_chip_saved old = { 0 };
	unsigned int dir = ~0U, cmd = 0;
	int err;

	*r = (struct uf_chip_report){ 0 };
	err = uf_pins_idle(ctx, &ops->pins);
	if (!err)
		err = uf_word(ctx, ops->pins.read, UF_PIN_ROUTE, &old.route);
	if (!err)
		err = uf_word(ctx, ops->pins.read, UF_IO_MODE, &old.mode);
	if (!err)
		err = uf_word(ctx, ops->pins.read, UF_I2C_CONFIG, &old.config);
	if (!err)
		err = uf_word(ctx, ops->pins.read, UF_I2C_CMD, &cmd);
	if (!err && ((old.route & (UF_PIN_MASK | UF_CHIP_PIN | UF_CHIP_BUS)) || (cmd & UF_I2C_BUSY)))
		err = -EBUSY;
	if (!err)
		err = ops->pins.bank(ctx, &dir, &old.data);
	if (!err && (dir & UF_CHIP_PIN))
		err = -EBUSY;
	/* Refuse unless both laser pins are inputs that read high. */
	if (!err)
		err = uf_chip_guard(ctx, ops);
	r->error = err;
	if (err)
		return err;

	r->touched = 1;
	r->error = uf_chip_steps(ctx, ops, r);
	r->restore_error = uf_chip_restore(ctx, ops, &old, r->driven);
	return r->error ? r->error : r->restore_error;
}

static inline const char *uf_chip_name(const struct uf_chip_id *p)
{
	if (!p->done)
		return "not-asked";
	if (p->bus)
		return p->bus == -ENXIO ? "no-answer" : p->bus == -EAGAIN ? "unstable" : "bus-stuck";
	if (!uf_chip_known(p))
		return "unexpected-id";
	return p->id[2] & 0xf ? "RTL8290B" : "RTL8290";
}

/* What the TX_DIS input alone asks for. It says nothing about light. */
static inline const char *uf_chip_input(const struct uf_chip_status *p)
{
	if (!p->done || p->bus)
		return "unknown";
	if ((p->value[UF_CHIP_CONTROL2] & 3) == 3)
		return "ignored";
	return !(p->value[UF_CHIP_PINS] & 8) != !(p->value[UF_CHIP_POLARITY] & 4) ?
	       "blocked" : "allowed";
}
#endif
