/* SPDX-License-Identifier: GPL-2.0-only */
/* Laser control pins of the UF-WIFI rev. A, for its board owner.
 *
 *   GPIO 2   TXDIS   high stops transmission   the RTL8290 follows it on the board
 *   GPIO 4   TXPWR   high removes power        factory name and two Realtek sources
 *   GPIO 30  enable  high wakes the RTL8290    seen on the board
 *
 * Nothing here can drive GPIO 2 low, so this code cannot allow a burst.
 * GPIO 4 goes low only through the supply backend, and uf_ufwifi_supply()
 * does not describe that backend without a way to confirm the result.
 */
#ifndef UF_RTL9607C_UFWIFI_H
#define UF_RTL9607C_UFWIFI_H

#include "rtl9607c_supply_gpio.h"

#define UF_WIFI_TXDIS	(1U << 2)
#define UF_WIFI_TXPWR	(1U << 4)
#define UF_WIFI_CHIP	(1U << 30)
#define UF_WIFI_PINS	(UF_WIFI_TXDIS | UF_WIFI_TXPWR | UF_WIFI_CHIP)
/* The waits of the chip test that ran on the board. */
#define UF_WIFI_CHIP_UP_MS	100U
#define UF_WIFI_CHIP_DOWN_MS	200U

/* How the board proves that the laser is off. Zero means not known. */
struct uf_ufwifi_measured {
	/* A power meter found no light with only this pin at its off level. */
	bool dark_txdis, dark_txpwr;
	/* Inputs that report the result and not the command. */
	struct gpio_desc *inhibited, *powered;
	enum uf_gpio_polarity inhibited_active, powered_active;
	unsigned int rise_us, fall_us, poll_us;
	/* Or, instead of the four above, the RTL8290 itself. It senses TXDIS
	 * at its own input, so this is not the command read back. */
	int (*witness)(void *ctx, enum uf_gpio_state want);
	void *witness_ctx;
};

enum uf_ufwifi_missing {
	UF_WIFI_NO_DARK_TXDIS = 1, UF_WIFI_NO_DARK_TXPWR = 2, UF_WIFI_NO_INHIBITED = 4,
	UF_WIFI_NO_POWERED = 8, UF_WIFI_NO_TIMES = 16, UF_WIFI_NO_DATA = 31
};

struct uf_ufwifi {
	/* TXDIS and the chip enable are active high, TXPWR is active low. */
	struct gpio_desc *txdis, *txpwr, *chip;
	/* Connect the three pads to the GPIO block and confirm it. */
	int (*route)(void *ctx);
	void *ctx;
	bool held, awake;
};

static inline unsigned int uf_ufwifi_missing(const struct uf_ufwifi_measured *m)
{
	if (!m)
		return UF_WIFI_NO_DATA;
	if (m->witness)
		return m->rise_us && m->fall_us && m->poll_us ? 0 : UF_WIFI_NO_TIMES;
	return (m->dark_txdis ? 0 : UF_WIFI_NO_DARK_TXDIS) |
	       (m->dark_txpwr ? 0 : UF_WIFI_NO_DARK_TXPWR) |
	       (m->inhibited && m->inhibited_active != UF_GPIO_UNKNOWN ? 0 : UF_WIFI_NO_INHIBITED) |
	       (m->powered && m->powered_active != UF_GPIO_UNKNOWN ? 0 : UF_WIFI_NO_POWERED) |
	       (m->rise_us && m->fall_us && m->poll_us ? 0 : UF_WIFI_NO_TIMES);
}

/* Confirms the command at the pin. It says nothing about light. */
static inline int uf_ufwifi_driven(struct gpio_desc *pin)
{
	int value = gpiod_get_direction(pin);

	if (value)
		return value < 0 ? value : -EPERM;
	value = gpiod_get_raw_value(pin);
	return value < 0 ? value : value == 1 ? 0 : -EIO;
}

static inline int uf_ufwifi_blocked(const struct uf_ufwifi *b)
{
	int err;

	if (!b || !b->held)
		return -ENODEV;
	err = uf_ufwifi_driven(b->txdis);
	return err ?: uf_ufwifi_driven(b->txpwr);
}

/* Take both laser pins at their off level. A failure leaves whatever was
 * already driven high as it is and never connects an unconfirmed pin. */
static inline int uf_ufwifi_hold(struct uf_ufwifi *b)
{
	struct gpio_desc *pin[3];
	unsigned int i;
	int err, next;

	if (!b || !b->route || b->held || b->awake)
		return -EINVAL;
	pin[0] = b->txdis;
	pin[1] = b->txpwr;
	pin[2] = b->chip;
	for (i = 0; i < 3; i++)
		if (IS_ERR_OR_NULL(pin[i]) || pin[i] == pin[(i + 1) % 3] || gpiod_cansleep(pin[i]) ||
		    !gpiod_is_active_low(pin[i]) != (i != 1))
			return -EINVAL;
	/* The GPIO driver writes the level before the direction. */
	err = uf_gpio_result(gpiod_direction_output_raw(b->txdis, 1));
	next = uf_gpio_result(gpiod_direction_output_raw(b->txpwr, 1));
	err = err ?: next;
	next = uf_gpio_result(gpiod_direction_input(b->chip));
	err = err ?: next;
	if (!err)
		err = uf_ufwifi_driven(b->txdis);
	if (!err)
		err = uf_ufwifi_driven(b->txpwr);
	if (!err)
		err = uf_gpio_result(b->route(b->ctx));
	if (err)
		return err;
	b->held = true;
	err = uf_ufwifi_blocked(b);
	if (err)
		b->held = false;
	return err;
}

/* Wake the RTL8290 only while both laser pins are off. Letting it sleep
 * is always allowed. The pin is released, as in the test on the board. */
static inline int uf_ufwifi_chip(struct uf_ufwifi *b, bool on)
{
	int err = 0, next;

	if (!b || !b->chip)
		return -ENODEV;
	if (on) {
		err = uf_ufwifi_blocked(b);
		if (err)
			return err;
		b->awake = true;
		err = uf_gpio_result(gpiod_direction_output_raw(b->chip, 1));
		if (!err)
			err = uf_ufwifi_driven(b->chip);
		if (!err) {
			msleep(UF_WIFI_CHIP_UP_MS);
			err = uf_ufwifi_blocked(b);
		}
		if (!err)
			return 0;
	}
	/* A failed start needs the same confirmation as a normal stop. */
	next = uf_gpio_result(gpiod_direction_input(b->chip));
	if (next)
		return err ?: next;
	msleep(UF_WIFI_CHIP_DOWN_MS);
	next = gpiod_get_raw_value(b->chip);
	if (next)
		return err ?: (next < 0 ? next : -EIO);
	b->awake = false;
	return err;
}

/* The wiring for uf_gpio_bind(). Without the measurements there is none. */
static inline int uf_ufwifi_supply(const struct uf_ufwifi *b, const struct uf_ufwifi_measured *m,
				   struct uf_supply_config *out)
{
	struct uf_supply_config cfg;
	int err = uf_ufwifi_blocked(b);

	if (err)
		return err;
	if (!out)
		return -EINVAL;
	if (uf_ufwifi_missing(m))
		return -ENODATA;
	cfg = (struct uf_supply_config){
		.pin = {
			[UF_GPIO_INHIBIT] = b->txdis, [UF_GPIO_POWER] = b->txpwr,
			[UF_GPIO_INHIBITED] = m->inhibited, [UF_GPIO_POWERED] = m->powered,
		},
		.active = {
			[UF_GPIO_INHIBIT] = UF_GPIO_HIGH, [UF_GPIO_POWER] = UF_GPIO_LOW,
			[UF_GPIO_INHIBITED] = m->inhibited_active, [UF_GPIO_POWERED] = m->powered_active,
		},
		.rise_us = m->rise_us, .fall_us = m->fall_us, .poll_us = m->poll_us,
		.witness = m->witness, .witness_ctx = m->witness_ctx,
	};
	/* The enable of the chip is a command too, never feedback. */
	if (m->inhibited == b->chip || m->powered == b->chip)
		return -EINVAL;
	err = uf_gpio_validate(&cfg);
	if (!err)
		*out = cfg;
	return err;
}

#ifdef __KERNEL__
struct device;
struct regmap;
/* Process context. The device names the pins txdis, txpwr and chip. The
 * recorded images reserve all three, so gpiolib refuses this request there. */
int uf_ufwifi_claim(struct uf_ufwifi *b, struct device *dev, struct regmap *map);
/* Refused unless both laser pins read off, and leaves them driven there.
 * The caller first removes any supply binding that uses them. */
int uf_ufwifi_release(struct uf_ufwifi *b);
#endif
#endif
