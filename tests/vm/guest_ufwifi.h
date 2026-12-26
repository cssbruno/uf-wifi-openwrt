/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest only. Claim three virtual pads by name through Linux gpiolib and
 * regmap, with the resting levels and the route word of the real board. */
#include "rtl9607c_ufwifi.h"

enum { UFW_TXDIS, UFW_TXPWR, UFW_CHIP, UFW_PADS };
static struct {
	struct gpio_chip chip;
	unsigned int out, latch, route, bad;
	bool stuck, refuse;
} ufw_lab;

static int ufw_direction(struct gpio_chip *gc, unsigned int n)
{
	return ufw_lab.out & BIT(n) ? GPIO_LINE_DIRECTION_OUT : GPIO_LINE_DIRECTION_IN;
}

static int ufw_input(struct gpio_chip *gc, unsigned int n)
{
	if (n != UFW_CHIP)
		ufw_lab.bad++;
	ufw_lab.out &= ~BIT(n);
	return 0;
}

static int ufw_set(struct gpio_chip *gc, unsigned int n, int raw)
{
	if (!raw)
		ufw_lab.bad++;
	ufw_lab.latch |= BIT(n);
	return 0;
}

static int ufw_output(struct gpio_chip *gc, unsigned int n, int raw)
{
	/* The enable never rises before both laser pads are driven. */
	if (n == UFW_CHIP && (ufw_lab.out & 3) != 3)
		ufw_lab.bad++;
	ufw_set(gc, n, raw);
	ufw_lab.out |= BIT(n);
	return 0;
}

static int ufw_get(struct gpio_chip *gc, unsigned int n)
{
	if (n == UFW_TXPWR && ufw_lab.stuck)
		return 0;
	return ufw_lab.out & BIT(n) ? !!(ufw_lab.latch & BIT(n)) : n != UFW_CHIP;
}

static int ufw_reg_read(void *ctx, unsigned int reg, unsigned int *value)
{
	*value = ufw_lab.route;
	return reg == 0x38 ? 0 : -EINVAL;
}

static int ufw_reg_write(void *ctx, unsigned int reg, unsigned int value)
{
	if (ufw_lab.stuck || reg != 0x38 || (ufw_lab.out & 3) != 3 || (value & 0x80000003) != 0x80000003)
		ufw_lab.bad++;
	if (!ufw_lab.refuse)
		ufw_lab.route = value;
	return 0;
}

static struct gpiod_lookup_table ufw_names = {
	.table = {
		GPIO_LOOKUP("uf-virtual-pads", UFW_TXDIS, "txdis", GPIO_ACTIVE_HIGH),
		GPIO_LOOKUP("uf-virtual-pads", UFW_TXPWR, "txpwr", GPIO_ACTIVE_LOW),
		GPIO_LOOKUP("uf-virtual-pads", UFW_CHIP, "chip", GPIO_ACTIVE_HIGH),
		{ }
	},
};

static int ufw_cases(struct regmap *map)
{
	struct uf_ufwifi b = {};
	struct uf_supply_config cfg = {};

	/* A pad that does not follow is never connected, then a lost route. */
	ufw_lab.stuck = true;
	if (uf_ufwifi_claim(&b, root, map) != -EIO || b.txdis || ufw_lab.route != 0x80000003)
		return -EPROTO;
	ufw_lab.stuck = false;
	ufw_lab.refuse = true;
	if (uf_ufwifi_claim(&b, root, map) != -EIO || b.txdis || (ufw_lab.out & 3) != 3)
		return -EPROTO;
	ufw_lab.refuse = false;
	if (uf_ufwifi_claim(&b, root, map) || !b.held || uf_ufwifi_claim(&b, root, map) != -EINVAL ||
	    ufw_lab.route != (0x80000003 | UF_WIFI_PINS) || ufw_lab.out != 3)
		return -EPROTO;
	if (uf_ufwifi_chip(&b, true) || !b.awake || ufw_lab.out != 7 ||
	    uf_ufwifi_supply(&b, &(struct uf_ufwifi_measured){}, &cfg) != -ENODATA || cfg.pin[0])
		return -EPROTO;
	/* The release lets the chip sleep and keeps both pads off. */
	if (uf_ufwifi_release(&b) || b.txdis || ufw_lab.out != 3 || ufw_lab.bad ||
	    uf_ufwifi_release(&b) != -ENODEV)
		return -EPROTO;
	return 0;
}

static int guest_ufwifi(void)
{
	static const struct regmap_config words = {
		.reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.reg_read = ufw_reg_read, .reg_write = ufw_reg_write,
	};
	struct gpio_chip *gc = &ufw_lab.chip;
	struct regmap *map;
	int err;

	*gc = (struct gpio_chip){
		.parent = root, .owner = THIS_MODULE, .label = "uf-virtual-pads",
		.base = -1, .ngpio = UFW_PADS, .get_direction = ufw_direction,
		.direction_input = ufw_input, .direction_output = ufw_output,
		.get = ufw_get, .set = ufw_set,
	};
	ufw_lab.route = 0x80000003;
	map = regmap_init(root, NULL, NULL, &words);
	if (IS_ERR(map))
		return PTR_ERR(map);
	err = gpiochip_add_data(gc, &ufw_lab);
	if (!err) {
		ufw_names.dev_id = dev_name(root);
		gpiod_add_lookup_table(&ufw_names);
		err = ufw_cases(map);
		gpiod_remove_lookup_table(&ufw_names);
		gpiochip_remove(gc);
	}
	regmap_exit(map);
	if (err)
		pr_err("Guest UF-WIFI pads failed %d: out %x, route %x, bad %u\n", err, ufw_lab.out,
		       ufw_lab.route, ufw_lab.bad);
	return err;
}
