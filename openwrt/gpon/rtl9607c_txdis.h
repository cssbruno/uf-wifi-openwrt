/* SPDX-License-Identifier: GPL-2.0-only */
/* Does GPIO 2 reach the TX_DIS input of the RTL8290?
 *
 * Runs the whole chip test, with one more step while GPIO 30 is high: drive
 * GPIO 2 high, low for a few milliseconds, high again, then release it. The
 * chip reports its own TX_DIS level each time.
 *
 * Low lifts one of the two blocks seen on this board. The other one, the
 * laser driver enables in register 0x254, must read off before the pulse and
 * around every reading in it. GPIO 4 is never driven. No chip register is written.
 */
#ifndef UF_RTL9607C_TXDIS_H
#define UF_RTL9607C_TXDIS_H

struct uf_chip_ops;
struct uf_chip_report;
static inline int uf_txdis_step(void *ctx, const struct uf_chip_ops *ops,
				struct uf_chip_report *chip);
#define UF_CHIP_EXTRA uf_txdis_step
#include "rtl9607c_chip.h"

#define UF_TXDIS_PIN	(1U << 2)
#define UF_TXPWR_PIN	(1U << 4)
#define UF_TXDIS_ENABLES 0x0cU	/* 0x254: ENLD_L and TX_POW_CTL */

enum uf_txdis_stage { UF_TXDIS_HIGH, UF_TXDIS_LOW, UF_TXDIS_AGAIN, UF_TXDIS_FREE, UF_TXDIS_STAGES };

/* One reading: the enables, the pin level, the transmitter flag, the enables. */
struct uf_txdis_view {
	int bus;
	unsigned int done, pin;
	unsigned char control, status, signal;
};

struct uf_txdis_report {
	struct uf_chip_report chip;
	int release_error;
	unsigned int refused, pulsed;
	struct uf_txdis_view view[UF_TXDIS_STAGES];
};

/* The chip report must be the first member, as passed to uf_txdis_step(). */

/* level < 0: GPIO 2 is an input that must read high. */
static inline int uf_txdis_guard(void *ctx, const struct uf_chip_ops *ops, int level)
{
	unsigned int dir, data;
	int err = ops->pins.bank(ctx, &dir, &data);

	if (err)
		return err < 0 ? err : -EIO;
	if (dir == ~0U || data == ~0U)
		return -EIO;
	if ((dir & UF_TXPWR_PIN) || !(data & UF_TXPWR_PIN) ||
	    !(dir & UF_CHIP_PIN) || !(data & UF_CHIP_PIN))
		return -EPERM;
	if (!(dir & UF_TXDIS_PIN) != (level < 0))
		return -EPERM;
	return !(data & UF_TXDIS_PIN) == !level ? 0 : -EIO;
}

static inline int uf_txdis_bank(void *ctx, const struct uf_chip_ops *ops, int data, int set)
{
	unsigned int word[2], want;
	int err = ops->pins.bank(ctx, &word[0], &word[1]);

	if (err)
		return err < 0 ? err : -EIO;
	if (word[0] == ~0U || word[1] == ~0U)
		return -EIO;
	want = set ? word[data] | UF_TXDIS_PIN : word[data] & ~UF_TXDIS_PIN;
	err = ops->bank_write(ctx, data, want);
	if (err || data)
		return err;
	err = ops->pins.bank(ctx, &word[0], &word[1]);
	return err ? err : word[0] == want ? 0 : -EIO;
}

static inline int uf_txdis_enables_off(void *ctx, const struct uf_chip_ops *ops,
				       struct uf_txdis_view *v)
{
	int err = uf_chip_byte(ctx, ops, 0x54, 0x54, &v->bus, &v->control);

	if (err || v->bus)
		return err ? err : v->bus;
	return v->control & UF_TXDIS_ENABLES ? -EPERM : 0;
}

/* Any bus fault here ends the pulse: the chip can no longer be watched. */
static inline int uf_txdis_look(void *ctx, const struct uf_chip_ops *ops, int level,
				struct uf_txdis_view *v)
{
	int err = uf_txdis_guard(ctx, ops, level);

	if (!err)
		err = uf_txdis_enables_off(ctx, ops, v);
	if (!err)
		err = uf_chip_byte(ctx, ops, 0x55, 0x83, &v->bus, &v->status);
	if (!err && !v->bus)
		err = uf_chip_byte(ctx, ops, 0x55, 0xc2, &v->bus, &v->signal);
	if (!err)
		err = v->bus;
	if (!err && (v->signal & 0x10))
		err = -EPERM;
	if (!err)
		err = uf_txdis_enables_off(ctx, ops, v);
	if (!err)
		err = uf_txdis_guard(ctx, ops, level);
	v->pin = (v->status >> 3) & 1;
	v->done = !err;
	return err;
}

static inline int uf_txdis_pulse(void *ctx, const struct uf_chip_ops *ops,
				 struct uf_txdis_report *r)
{
	/* Latch high before enabling the output, so the first level is "blocked". */
	int err = uf_txdis_bank(ctx, ops, 1, 1);

	if (!err)
		err = uf_txdis_bank(ctx, ops, 0, 1);
	if (!err)
		err = uf_txdis_guard(ctx, ops, 1);
	if (!err)
		err = uf_chip_field(ctx, ops, UF_PIN_ROUTE, UF_TXDIS_PIN, UF_TXDIS_PIN);
	ops->pins.settle(ctx);
	if (!err)
		err = uf_txdis_look(ctx, ops, 1, &r->view[UF_TXDIS_HIGH]);
	if (!err && !r->view[UF_TXDIS_HIGH].pin)
		err = -EPERM;
	if (err)
		return err;

	r->pulsed = 1;
	err = uf_txdis_bank(ctx, ops, 1, 0);
	if (!err) {
		ops->pins.settle(ctx);
		err = uf_txdis_look(ctx, ops, 0, &r->view[UF_TXDIS_LOW]);
	}
	if (err)
		return err;
	err = uf_txdis_bank(ctx, ops, 1, 1);
	if (!err) {
		ops->pins.settle(ctx);
		err = uf_txdis_look(ctx, ops, 1, &r->view[UF_TXDIS_AGAIN]);
	}
	return err;
}

/* High first, then input, then the route. Attempt every step. */
static inline int uf_txdis_release(void *ctx, const struct uf_chip_ops *ops)
{
	int err = uf_txdis_bank(ctx, ops, 1, 1), next;

	next = uf_txdis_bank(ctx, ops, 0, 0);
	err = err ? err : next;
	next = uf_chip_field(ctx, ops, UF_PIN_ROUTE, UF_TXDIS_PIN, 0);
	return err ? err : next;
}

/* Called with GPIO 30 high, right after the chip ID and status were read. */
static inline int uf_txdis_step(void *ctx, const struct uf_chip_ops *ops,
				struct uf_chip_report *chip)
{
	struct uf_txdis_report *r = (struct uf_txdis_report *)chip;
	const struct uf_chip_status *s = &chip->status;
	int err, next;

	if (!s->done || s->bus || !(s->value[UF_CHIP_PINS] & 8) ||
	    (s->value[UF_CHIP_POLARITY] & 4) || (s->value[UF_CHIP_CONTROL2] & 3) == 3 ||
	    (s->value[UF_CHIP_CONTROL2] & UF_TXDIS_ENABLES) || (s->value[UF_CHIP_SIGNAL] & 0x10)) {
		r->refused = 1;
		return 0;
	}
	err = uf_txdis_pulse(ctx, ops, r);
	r->release_error = uf_txdis_release(ctx, ops);
	if (err || r->release_error)
		return err ? err : r->release_error;
	ops->pins.settle(ctx);
	next = uf_txdis_look(ctx, ops, -1, &r->view[UF_TXDIS_FREE]);
	return next;
}

static inline int uf_txdis_run(void *ctx, const struct uf_chip_ops *ops, struct uf_txdis_report *r)
{
	*r = (struct uf_txdis_report){ 0 };
	return uf_chip_run(ctx, ops, &r->chip);
}

static inline const char *uf_txdis_link(const struct uf_txdis_report *r)
{
	const struct uf_txdis_view *v = r->view;

	if (r->refused)
		return "refused";
	if (r->chip.error || r->chip.restore_error || !v[UF_TXDIS_FREE].done)
		return "unknown";
	if (!v[UF_TXDIS_HIGH].pin || !v[UF_TXDIS_AGAIN].pin)
		return "unclear";
	return v[UF_TXDIS_LOW].pin ? "not-seen" : "connected";
}
#endif
