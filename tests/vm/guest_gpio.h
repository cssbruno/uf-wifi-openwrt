/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest only. Own a virtual GPIO chip, never resolve a board pin by name.
 * Test mixed polarities through Linux gpiolib, including the separate
 * status inputs. The synchronous command model has no electrical timing. */
#include <linux/gpio/driver.h>
#include <linux/gpio/machine.h>
#include "rtl9607c_supply_gpio.h"

#include "guest_ufwifi.h"

static struct uf_supply_gpio guest_gpio_supply;
static struct {
	struct gpio_chip chip;
	struct gpio_desc *lines[UF_GPIO_COUNT];
	unsigned int on, off, holds, powered, inhibited, bad, rejected;
	bool fail_feedback;
} gpio_lab;

static int guest_gpio_direction(struct gpio_chip *chip, unsigned int n)
{
	return n == UF_GPIO_POWERED || n == UF_GPIO_INHIBITED ?
		GPIO_LINE_DIRECTION_IN : GPIO_LINE_DIRECTION_OUT;
}

static int guest_gpio_read(struct gpio_chip *chip, unsigned int n)
{
	switch (n) {
	case UF_GPIO_INHIBITED:
		gpio_lab.inhibited++;
		if (gpio_lab.fail_feedback) {
			gpio_lab.fail_feedback = false;
			return -ENXIO;
		}
		return !line.held;
	case UF_GPIO_POWERED:
		gpio_lab.powered++;
		return lane.supply;
	default:
		gpio_lab.bad++;
		return -EPROTO;
	}
}

static int guest_gpio_write(struct gpio_chip *chip, unsigned int n, int raw)
{
	if (n == UF_GPIO_INHIBIT && raw == 1) {
		line.held = true;
		gpio_lab.holds++;
		return 0;
	}
	if (n == UF_GPIO_POWER && (raw == 1 || (raw == 0 && line.held && !lane.supply))) {
		lane.supply = !raw;
		if (lane.supply)
			gpio_lab.on++;
		else
			gpio_lab.off++;
		return 0;
	}
	gpio_lab.bad++;
	return -EPROTO;
}

static void guest_gpio_release(void *data)
{
	unsigned int i;

	for (i = 0; i < UF_GPIO_COUNT; i++)
		if (!IS_ERR_OR_NULL(gpio_lab.lines[i]))
			gpiochip_free_own_desc(gpio_lab.lines[i]);
}

static int guest_gpio_init(void)
{
	struct gpio_chip *gc = &gpio_lab.chip;
	struct uf_supply_gpio probe = {};
	struct uf_supply_config cfg = {
		.active = { UF_GPIO_HIGH, UF_GPIO_LOW, UF_GPIO_LOW, UF_GPIO_HIGH },
		.rise_us = 500000, .fall_us = 500000, .poll_us = 100,
	};
	unsigned int i, j;
	int err;

	*gc = (struct gpio_chip){
		.parent = root, .owner = THIS_MODULE, .label = "uf-virtual-supply",
		.base = -1, .ngpio = UF_GPIO_COUNT,
		.get_direction = guest_gpio_direction, .get = guest_gpio_read,
		.set = guest_gpio_write,
	};
	err = devm_gpiochip_add_data(root, gc, &gpio_lab);
	if (err)
		return err;
	err = devm_add_action_or_reset(root, guest_gpio_release, NULL);
	if (err)
		return err;
	for (i = 0; i < UF_GPIO_COUNT; i++) {
		enum gpio_lookup_flags flags = i == UF_GPIO_POWER || i == UF_GPIO_INHIBITED ?
			GPIO_ACTIVE_LOW : GPIO_ACTIVE_HIGH;
		struct gpio_desc *pin;

		pin = gpiochip_request_own_desc(gc, i, "uf-virtual-supply", flags, GPIOD_ASIS);
		if (IS_ERR(pin))
			return PTR_ERR(pin);
		gpio_lab.lines[i] = cfg.pin[i] = pin;
	}
	line.held = true;
	for (i = 0; i < UF_GPIO_COUNT; i++) {
		struct uf_supply_config wrong = cfg;

		wrong.active[i] = cfg.active[i] == UF_GPIO_HIGH ? UF_GPIO_LOW : UF_GPIO_HIGH;
		if (uf_gpio_bind(&guest_gpio_supply, &wrong) != -EINVAL)
			return -EPROTO;
		gpio_lab.rejected++;
		for (j = i + 1; j < UF_GPIO_COUNT; j++) {
			wrong = cfg;
			wrong.pin[j] = cfg.pin[i];
			if (uf_gpio_bind(&guest_gpio_supply, &wrong) != -EINVAL)
				return -EPROTO;
			gpio_lab.rejected++;
		}
	}
	line.held = false;
	if (uf_gpio_bind(&guest_gpio_supply, &cfg) != -ENOLINK)
		return -EPROTO;
	gpio_lab.rejected++;
	line.held = true;
	lane.supply = true;
	if (uf_gpio_bind(&guest_gpio_supply, &cfg) != -ENOLINK)
		return -EPROTO;
	gpio_lab.rejected++;
	lane.supply = false;
	if (gpio_lab.on || gpio_lab.off || gpio_lab.holds || gpio_lab.bad)
		return -EPROTO;
	/* An isolated binding with no supply command. Even a confirmed
	 * second hold cannot erase the earlier missing feedback. */
	if (uf_gpio_bind(&probe, &cfg))
		return -EPROTO;
	gpio_lab.inhibited = 0;
	gpio_lab.fail_feedback = true;
	if (uf_gpio_assert_inhibit(&probe) != -ENXIO || gpio_lab.fail_feedback ||
	    uf_gpio_assert_inhibit(&probe) != -ENXIO || !line.held || gpio_lab.inhibited != 2 ||
	    uf_gpio_power(&probe, true, U64_MAX) != -ENXIO ||
	    gpio_lab.holds != 2 || gpio_lab.on || gpio_lab.off || gpio_lab.bad)
		return -EPROTO;
	gpio_lab.holds = gpio_lab.inhibited = gpio_lab.powered = 0;
	err = guest_ufwifi();
	return err ?: uf_gpio_bind(&guest_gpio_supply, &cfg);
}

/* The final sample must follow the intentionally failed shutdown ACK. */
static int guest_gpio_summary(char *buf, const struct kernel_param *param)
{
	if (!ctl || !ctl->io.power_fault || ctl->io.running || lane.supply || !line.held ||
	    gpio_lab.bad || gpio_lab.rejected != 12 || !gpio_lab.on ||
	    gpio_lab.on != lane.enables || gpio_lab.off != gpio_lab.on ||
	    gpio_lab.holds < gpio_lab.off || gpio_lab.powered <= gpio_lab.on + gpio_lab.off ||
	    gpio_lab.inhibited <= gpio_lab.holds || uf_gpio_powered(&guest_gpio_supply, false) ||
	    uf_gpio_inhibited(&guest_gpio_supply))
		return -EPROTO;
	return sysfs_emit(buf, "gpio=v2 latched=1 refused=%u on=%u off=%u holds=%u power_samples=%u inhibit_samples=%u\n",
			  gpio_lab.rejected, gpio_lab.on, gpio_lab.off, gpio_lab.holds,
			  gpio_lab.powered, gpio_lab.inhibited);
}

static const struct kernel_param_ops guest_gpio_ops = { .get = guest_gpio_summary };
module_param_cb(supply_gpio, &guest_gpio_ops, NULL, 0400);
