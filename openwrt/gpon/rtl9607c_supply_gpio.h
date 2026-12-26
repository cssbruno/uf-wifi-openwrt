/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_SUPPLY_GPIO_H
#define UF_RTL9607C_SUPPLY_GPIO_H

/* Optional supply backend for an exclusive board owner. No GPIO numbers,
 * lookup table, direction changes, power-on defaults or TX release here.
 * The owner requests and pins all four descriptors before binding, holds
 * the electrical inhibit independently and serializes changes under RTNL.
 * It must verify that feedback is physically independent of the commands.
 */
#ifdef __KERNEL__
#include <linux/delay.h>
#include <linux/err.h>
#include <linux/gpio/consumer.h>
#include <linux/ktime.h>
#endif

enum uf_gpio_role {
	UF_GPIO_INHIBIT, UF_GPIO_POWER, UF_GPIO_INHIBITED, UF_GPIO_POWERED, UF_GPIO_COUNT
};

enum uf_gpio_polarity { UF_GPIO_UNKNOWN, UF_GPIO_HIGH, UF_GPIO_LOW };

/* A board without feedback pins may have a laser driver that reports its
 * own transmitter. OFF: blocked, and not enabled. BLOCKED: its block input
 * is active and there is no light. OPEN: enabled, and free of faults. */
enum uf_gpio_state { UF_GPIO_IS_OFF, UF_GPIO_IS_BLOCKED, UF_GPIO_IS_OPEN };

struct uf_supply_config {
	struct gpio_desc *pin[UF_GPIO_COUNT];
	enum uf_gpio_polarity active[UF_GPIO_COUNT];
	unsigned int rise_us, fall_us, poll_us;
	/* Replaces both feedback pins, which must then be absent. The fast
	 * checks read the level at the two command pads. The witness uses a
	 * bus and may sleep, so it is asked only in process context: before
	 * power, after power, after the cutoff and when the block changes. */
	int (*witness)(void *ctx, enum uf_gpio_state want);
	void *witness_ctx;
};

struct uf_supply_gpio {
	struct uf_supply_config wiring;
	const struct uf_trx *owner; /* Optional, exclusive for the binding lifetime. */
	u64 confirmed_ns, startup_end_ns;
	int inhibit_error;
	bool bound;
};

static inline int uf_gpio_result(int err)
{
	return err > 0 ? -EIO : err;
}

static inline int uf_gpio_validate(const struct uf_supply_config *cfg)
{
	unsigned int i, j;

	if (!cfg || !cfg->poll_us || cfg->poll_us > cfg->rise_us ||
	    cfg->poll_us > cfg->fall_us)
		return -EINVAL;
	for (i = 0; i < UF_GPIO_COUNT; i++) {
		struct gpio_desc *pin = cfg->pin[i];
		int rc;

		if (cfg->witness && i >= UF_GPIO_INHIBITED) {
			if (pin || cfg->active[i] != UF_GPIO_UNKNOWN)
				return -EINVAL;
			continue;
		}
		if (IS_ERR_OR_NULL(pin) || (cfg->active[i] != UF_GPIO_HIGH &&
					     cfg->active[i] != UF_GPIO_LOW))
			return -EINVAL;
		for (j = 0; j < i; j++)
			if (pin == cfg->pin[j])
				return -EINVAL;
		if (gpiod_cansleep(pin))
			return -EOPNOTSUPP;
		if (gpiod_is_active_low(pin) != (cfg->active[i] == UF_GPIO_LOW))
			return -EINVAL;
		rc = gpiod_get_direction(pin);
		if (rc < 0)
			return rc;
		if (rc != (i == UF_GPIO_INHIBITED || i == UF_GPIO_POWERED))
			return -EINVAL;
	}
	return 0;
}

/* Logical levels. The GPIO subsystem applies the declared polarity once.
 * With feedback pins only these count, never the value of an output latch.
 * With a witness this is the pad of the command, still driven as output. */
static inline int uf_gpio_read(const struct uf_supply_config *cfg, enum uf_gpio_role input)
{
	struct gpio_desc *pin;
	int value;

	if (input != UF_GPIO_INHIBITED && input != UF_GPIO_POWERED)
		return -EINVAL;
	pin = cfg->pin[input];
	if (cfg->witness) {
		pin = cfg->pin[input == UF_GPIO_INHIBITED ? UF_GPIO_INHIBIT : UF_GPIO_POWER];
		value = gpiod_get_direction(pin);
		if (value)
			return value < 0 ? value : -EPERM;
	}
	value = gpiod_get_value(pin);
	if (value < 0)
		return value;
	if (value > 1)
		return -EIO;
	return value;
}

static inline int uf_gpio_sample(const struct uf_supply_config *cfg,
				 enum uf_gpio_role input, bool expected)
{
	int value = uf_gpio_read(cfg, input);

	return value < 0 ? value : value == expected ? 0 : -ENOLINK;
}

/* Process context only. Without a witness the pins have said it all. */
static inline int uf_gpio_witness(const struct uf_supply_config *cfg, enum uf_gpio_state want)
{
	return cfg->witness ? uf_gpio_result(cfg->witness(cfg->witness_ctx, want)) : 0;
}

/* Process context. */
static inline int uf_gpio_idle(const struct uf_supply_config *cfg)
{
	int err = uf_gpio_sample(cfg, UF_GPIO_INHIBITED, true);

	if (!err)
		err = uf_gpio_sample(cfg, UF_GPIO_POWERED, false);
	if (!err)
		err = uf_gpio_witness(cfg, UF_GPIO_IS_OFF);
	return err ?: uf_gpio_sample(cfg, UF_GPIO_INHIBITED, true);
}

/* Bind once to an already safe, unpowered assembly. The binding remains
 * valid until the owner has shut down, drained callbacks and detached.
 * A failed shutdown must never cause descriptor release or a new bind. */
static inline int uf_gpio_bind(struct uf_supply_gpio *s, const struct uf_supply_config *cfg)
{
	int err;

	if (!s || s->bound)
		return -EBUSY;
	err = uf_gpio_validate(cfg);
	if (!err)
		err = uf_gpio_idle(cfg);
	if (!err)
		*s = (struct uf_supply_gpio){ .wiring = *cfg, .bound = true };
	return err;
}

static inline int uf_gpio_powered(const struct uf_supply_gpio *s, bool on)
{
	if (!s || !s->bound)
		return -ENODEV;
	return uf_gpio_sample(&s->wiring, UF_GPIO_POWERED, on);
}

static inline int uf_gpio_inhibited(const struct uf_supply_gpio *s)
{
	int err;

	if (!s || !s->bound)
		return -ENODEV;
	err = uf_gpio_sample(&s->wiring, UF_GPIO_INHIBITED, true);
	return err ?: s->inhibit_error;
}

/* Serialize with power and halt. A calibration sample belongs to one
 * acknowledged startup only. Never renew its deadline during a transfer.
 * A lost interlock or a late read invalidates the rest of this startup. */
static inline int uf_gpio_calibration_check(struct uf_supply_gpio *s, u64 deadline)
{
	u64 before, after;
	int err;

	if (!s || !s->bound)
		return -ENODEV;
	before = ktime_get_boottime_ns();
	if (!s->startup_end_ns || deadline != s->startup_end_ns)
		err = -ESTALE;
	else if (before < s->confirmed_ns || before >= deadline)
		err = -ETIMEDOUT;
	else {
		err = uf_gpio_inhibited(s);
		if (!err)
			err = uf_gpio_powered(s, true);
		if (!err)
			err = uf_gpio_inhibited(s);
		after = ktime_get_boottime_ns();
		if (!err && (after < before || after >= deadline))
			err = -ETIMEDOUT;
		if (!err)
			s->confirmed_ns = after;
	}
	if (err)
		s->startup_end_ns = 0;
	return err;
}

/* The controller halt callback returns void. Retain the first command or
 * readback failure even if the next sample agrees. Still request cutoff. */
static inline int uf_gpio_assert_inhibit(struct uf_supply_gpio *s)
{
	int err, status;

	if (!s || !s->bound)
		return -ENODEV;
	s->startup_end_ns = 0;
	err = uf_gpio_result(gpiod_set_value(s->wiring.pin[UF_GPIO_INHIBIT], 1));
	status = uf_gpio_sample(&s->wiring, UF_GPIO_INHIBITED, true);
	if (!s->inhibit_error)
		s->inhibit_error = err ?: status;
	return s->inhibit_error;
}

/* Without RTNL, while the owner may be inside another operation. A single
 * write towards the safe side. The latched errors belong to that owner. */
static inline void uf_gpio_cut(struct uf_supply_gpio *s)
{
	if (s && s->bound)
		gpiod_set_value(s->wiring.pin[UF_GPIO_INHIBIT], 1);
}

/* Sleepable power callback only. The controller invokes shutdown on any
 * failed start, including a lost write acknowledgement. On shutdown the
 * supply command precedes all feedback checks, even with a failed hold.
 * The controller separately times the entire shutdown through readback. */
static inline int uf_gpio_power(struct uf_supply_gpio *s, bool on, u64 startup_end_ns)
{
	const struct uf_supply_config *cfg;
	u64 start, now, end, limit;
	int err;

	if (!s || !s->bound)
		return -ENODEV;
	s->startup_end_ns = 0;
	cfg = &s->wiring;
	start = ktime_get_boottime_ns();
	limit = (u64)(on ? cfg->rise_us : cfg->fall_us) * NSEC_PER_USEC;
	end = start + limit;
	if (on) {
		if (!startup_end_ns || end < start || start >= startup_end_ns)
			return -ETIMEDOUT;
		end = min_t(u64, end, startup_end_ns);
		if (s->inhibit_error)
			return s->inhibit_error;
		err = uf_gpio_validate(cfg);
		if (!err)
			err = uf_gpio_idle(cfg);
		if (err)
			return err;
		now = ktime_get_boottime_ns();
		if (now < start || now >= end)
			return -ETIMEDOUT;
	}
	err = uf_gpio_result(gpiod_set_value(cfg->pin[UF_GPIO_POWER], on));
	if (err)
		return err;
	for (;;) {
		unsigned int us;
		u64 before;

		if (on) {
			err = uf_gpio_inhibited(s);
			if (err)
				return err;
		}
		err = uf_gpio_read(cfg, UF_GPIO_POWERED);
		if (err < 0)
			return err;
		if (err == on) {
			err = uf_gpio_witness(cfg, UF_GPIO_IS_OFF);
			if (!err && on)
				err = uf_gpio_inhibited(s);
			if (err)
				return err;
			now = ktime_get_boottime_ns();
			if (now < start || now >= end)
				return -ETIMEDOUT;
			if (on) {
				s->confirmed_ns = now;
				s->startup_end_ns = startup_end_ns;
			}
			return 0;
		}
		now = ktime_get_boottime_ns();
		if (now < start || now >= end)
			return -ETIMEDOUT;
		us = min_t(u64, cfg->poll_us, DIV_ROUND_UP_ULL(end - now, NSEC_PER_USEC));
		before = now;
		usleep_range(us, us);
		now = ktime_get_boottime_ns();
		if (now <= before || now >= end)
			return -ETIMEDOUT;
	}
}
#endif
