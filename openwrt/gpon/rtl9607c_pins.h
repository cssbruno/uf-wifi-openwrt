/* SPDX-License-Identifier: GPL-2.0-only */
/* Read the resting level of GPIO 2 (TXDIS) and GPIO 4 (TXPWR) as inputs.
 * The only field written is the GPIO route of these two pins. The pins must
 * already be set as inputs, so nothing here ever drives them. The route is
 * restored after every attempted write.
 */
#ifndef UF_RTL9607C_PINS_H
#define UF_RTL9607C_PINS_H
#include "rtl9607c_gpon.h"

#define UF_PIN_ROUTE   0x38	/* IO_GPIO_EN, bank 0 */
#define UF_PIN_MASK    ((1U << 2) | (1U << 4))
#define UF_PIN_SAMPLES 64U

struct uf_pins_ops {
	uf_read_fn read;
	int (*update)(void *ctx, unsigned int reg, unsigned int mask, unsigned int value);
	/* Bank 0 direction and data. Read only. */
	int (*bank)(void *ctx, unsigned int *dir, unsigned int *data);
	void (*settle)(void *ctx);
};

struct uf_pins_report {
	int error, restore_error;
	unsigned int touched, samples;
	unsigned int before, after;	/* Data bits while the pins are unrouted */
	unsigned int high, low;		/* Pins seen high and low while routed */
};

static inline int uf_pins_inputs(void *ctx, const struct uf_pins_ops *ops, unsigned int *data)
{
	unsigned int dir = ~0U, value = ~0U;
	int err = ops->bank(ctx, &dir, &value);

	if (err)
		return err < 0 ? err : -EIO;
	if (dir == ~0U || value == ~0U)
		return -EIO;
	if (dir & UF_PIN_MASK)
		return -EPERM;
	*data = value & UF_PIN_MASK;
	return 0;
}

/* Lane off and bursts held by the digital override, as recorded at idle. */
static inline int uf_pins_idle(void *ctx, const struct uf_pins_ops *ops)
{
	struct uf_startup s;
	struct uf_tx_settings tx;
	int err = uf_startup_read(ctx, ops->read, &s);

	if (err)
		return err;
	if (s.mode != UF_MODE_OFF || s.soft_rst || s.rst_done)
		return -EBUSY;
	err = uf_tx_pair(ctx, ops->read, &tx);
	if (err)
		return err;
	return tx.force == UF_BEN_MODE ? 0 : -EPERM;
}

static inline int uf_pins_sample(void *ctx, const struct uf_pins_ops *ops,
				 unsigned int expected, struct uf_pins_report *r)
{
	unsigned int data, route;
	int err = uf_word(ctx, ops->read, UF_PIN_ROUTE, &route);

	if (err)
		return err;
	if (route != expected)
		return -EAGAIN;
	while (r->samples < UF_PIN_SAMPLES) {
		ops->settle(ctx);
		err = uf_pins_inputs(ctx, ops, &data);
		if (err)
			return err;
		r->high |= data;
		r->low |= ~data & UF_PIN_MASK;
		r->samples++;
	}
	return 0;
}

static inline int uf_pins_run(void *ctx, const struct uf_pins_ops *ops,
			      struct uf_pins_report *r)
{
	unsigned int route, seen;
	int err;

	*r = (struct uf_pins_report){ 0 };
	err = uf_pins_idle(ctx, ops);
	if (!err)
		err = uf_word(ctx, ops->read, UF_PIN_ROUTE, &route);
	if (!err && (route & UF_PIN_MASK))
		err = -EBUSY;
	/* The direction check is the last access before the route changes. */
	if (!err)
		err = uf_pins_inputs(ctx, ops, &r->before);
	r->error = err;
	if (err)
		return err;

	r->touched = 1;
	r->error = ops->update(ctx, UF_PIN_ROUTE, UF_PIN_MASK, UF_PIN_MASK);
	if (!r->error)
		r->error = uf_pins_sample(ctx, ops, route | UF_PIN_MASK, r);

	r->restore_error = ops->update(ctx, UF_PIN_ROUTE, UF_PIN_MASK, 0);
	err = uf_word(ctx, ops->read, UF_PIN_ROUTE, &seen);
	if (!err && seen != route)
		err = -EIO;
	if (!err)
		err = uf_pins_inputs(ctx, ops, &r->after);
	if (!err)
		err = uf_pins_idle(ctx, ops);
	if (!r->restore_error)
		r->restore_error = err;
	return r->error ? r->error : r->restore_error;
}

/* A result needs a full set of identical samples. */
static inline const char *uf_pins_level(const struct uf_pins_report *r, unsigned int pin)
{
	if (r->error || r->samples != UF_PIN_SAMPLES)
		return "unknown";
	if (r->high & r->low & (1U << pin))
		return "changing";
	return r->high & (1U << pin) ? "high" : "low";
}
#endif
