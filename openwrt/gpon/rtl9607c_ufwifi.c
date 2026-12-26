// SPDX-License-Identifier: GPL-2.0-only
/* Optional pin owner of the UF-WIFI rev. A. It registers nothing, and it
 * has no operation that lets the laser transmit. */
#include <linux/device.h>
#include <linux/regmap.h>
#include "rtl9607c_ufwifi.h"

#define UF_PIN_ROUTE	0x38	/* IO_GPIO_EN, bank 0 */

static int uf_ufwifi_route(void *ctx)
{
	unsigned int seen;
	int err = regmap_update_bits(ctx, UF_PIN_ROUTE, UF_WIFI_PINS, UF_WIFI_PINS);

	if (!err)
		err = regmap_read(ctx, UF_PIN_ROUTE, &seen);
	return err ?: seen != U32_MAX && (seen & UF_WIFI_PINS) == UF_WIFI_PINS ? 0 : -EIO;
}

static void uf_ufwifi_put(struct uf_ufwifi *b)
{
	gpiod_put(b->chip);
	gpiod_put(b->txpwr);
	gpiod_put(b->txdis);
	*b = (struct uf_ufwifi){};
}

int uf_ufwifi_claim(struct uf_ufwifi *b, struct device *dev, struct regmap *map)
{
	static const char * const name[] = { "txdis", "txpwr", "chip" };
	struct gpio_desc *pin[ARRAY_SIZE(name)];
	unsigned int i;
	int err;

	if (!b || !dev || !map || b->txdis)
		return -EINVAL;
	/* Ask for no level: the first one written must be the off level. */
	for (i = 0; i < ARRAY_SIZE(name); i++) {
		pin[i] = gpiod_get(dev, name[i], GPIOD_ASIS);
		if (IS_ERR(pin[i])) {
			err = PTR_ERR(pin[i]);
			while (i--)
				gpiod_put(pin[i]);
			return err;
		}
	}
	*b = (struct uf_ufwifi){
		.txdis = pin[0], .txpwr = pin[1], .chip = pin[2], .route = uf_ufwifi_route, .ctx = map,
	};
	err = uf_ufwifi_hold(b);
	if (err)
		uf_ufwifi_put(b);
	return err;
}

int uf_ufwifi_release(struct uf_ufwifi *b)
{
	int err = uf_ufwifi_blocked(b);

	if (!err)
		err = uf_ufwifi_chip(b, false);
	if (!err)
		uf_ufwifi_put(b);
	return err;
}
