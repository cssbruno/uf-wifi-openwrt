// SPDX-License-Identifier: GPL-2.0-only
/* Optional board integration. Never enable a master, scan, make a bus
 * transfer or supply transceiver timings from this compilation unit. */
#include <linux/clk.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include "rtl8290_status.h"

#ifdef CONFIG_MIPS
static bool uf_status_pin(struct device_node *node, const char *property, const char *value)
{
	return of_property_count_strings(node, property) == 1 &&
	       of_property_match_string(node, property, value) == 0;
}

static int uf_status_board(const struct uf_status_claim *s)
{
	struct device *master = s->bus->dev.parent;
	struct device_node *node = master->of_node, *sw = s->parent->of_node;
	struct device_node *pins;
	struct clk *clk;
	bool valid;

	if (!sw || !node || !s->bus->dev.of_node ||
	    !of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_device_is_compatible(sw, "realtek,rtl9607c-switch") ||
	    !of_device_is_available(sw) || node->parent != sw ||
	    !of_device_is_compatible(node, "realtek,rtl9607c-i2c") ||
	    of_device_is_compatible(node, "realtek,rtl9607-i2c") ||
	    of_get_child_count(node) != 1 ||
	    !uf_status_pin(node, "pinctrl-names", "default") ||
	    of_property_count_u32_elems(node, "pinctrl-0") != 1)
		return -ENODEV;
	/* I2C1 may share the interrupt pin. No other enabled master. */
	for_each_available_child_of_node_scoped(sw, child) {
		if (child != node && (of_device_is_compatible(child, "realtek,rtl9607c-i2c") ||
				      of_device_is_compatible(child, "realtek,rtl9607-i2c")))
			return -EBUSY;
	}
	pins = of_parse_phandle(node, "pinctrl-0", 0);
	if (!pins)
		return -ENODEV;
	valid = pins->parent && pins->parent->parent == sw &&
		of_device_is_compatible(pins->parent, "realtek,rtl9607c-pinctrl") &&
		of_device_is_available(pins->parent) && of_device_is_available(pins) &&
		uf_status_pin(pins, "function", "i2c0") && uf_status_pin(pins, "groups", "i2c0");
	of_node_put(pins);
	if (!valid)
		return -ENODEV;
	clk = clk_get(master, NULL);
	if (IS_ERR(clk))
		return PTR_ERR(clk);
	valid = clk_get_rate(clk) == s->profile.reference_hz;
	clk_put(clk);
	return valid ? 0 : -ERANGE;
}
#endif

/* i2c_get_adapter_by_fwnode() can also match a parent. Require the
 * channel itself and the master instantiated below the selected switch. */
static int uf_status_route(const struct uf_status_claim *s)
{
	struct i2c_adapter *bus = s->bus;
	struct device *master = bus->dev.parent;
	struct fwnode_handle *channel = s->profile.channel, *node;
	u32 reg[2], scl, sda, hz;
	bool match;

	if (!uf_status_timing(&s->profile) || !master || master->parent != s->parent ||
	    !device_is_registered(s->parent) || !device_is_registered(master) ||
	    !device_is_registered(&bus->dev) || dev_fwnode(&bus->dev) != channel ||
	    !i2c_check_functionality(bus, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -ENODEV;
	node = fwnode_get_parent(channel);
	match = node && node == dev_fwnode(master) &&
		fwnode_device_is_available(node) && fwnode_device_is_available(channel) &&
		fwnode_property_count_u32(node, "reg") == 2 &&
		!fwnode_property_read_u32_array(node, "reg", reg, 2) &&
		reg[0] == 0xb4 && reg[1] == 4 &&
		fwnode_property_count_u32(node, "realtek,scl") == 1 &&
		!fwnode_property_read_u32(node, "realtek,scl", &scl) && !scl &&
		fwnode_property_count_u32(channel, "reg") == 1 &&
		!fwnode_property_read_u32(channel, "reg", &sda) && !sda &&
		fwnode_property_count_u32(channel, "clock-frequency") == 1 &&
		!fwnode_property_read_u32(channel, "clock-frequency", &hz) &&
		hz == s->profile.bus_hz;
	fwnode_handle_put(node);
	if (!match)
		return -ENODEV;
#ifdef CONFIG_MIPS
	return uf_status_board(s);
#elif defined(UF_STATUS_GUEST)
	return 0;
#else
	return -EOPNOTSUPP;
#endif
}

static int uf_status_check(const struct uf_status_claim *s)
{
	struct uf_eu_target probe = { .status_bus = s->bus, .status_client = s->client };
	int rc = uf_status_route(s);

	return rc ?: uf_eu_route(&probe);
}

int uf_status_reserve(struct uf_status_claim *s, struct device *parent,
		      const struct uf_status_profile *profile)
{
	struct uf_status_claim next;
	int rc;

	if (!s || IS_ERR_OR_NULL(parent) || !uf_status_timing(profile) ||
	    IS_ERR_OR_NULL(profile->channel))
		return -EINVAL;
	if (s->self || s->bus || s->client || s->owner || s->target)
		return -EBUSY;
	next = (struct uf_status_claim){ .self = s, .parent = parent, .profile = *profile };
	next.bus = i2c_get_adapter_by_fwnode(profile->channel);
	if (!next.bus)
		return -ENODEV;
	rc = uf_status_route(&next);
	if (rc)
		goto put;
	/* The I2C core claims exactly this address. Never adopt an existing
	 * client or try a different address after a collision. */
	next.client = i2c_new_dummy_device(next.bus, 0x55);
	if (IS_ERR(next.client)) {
		rc = PTR_ERR(next.client);
		goto put;
	}
	rc = uf_status_check(&next);
	if (rc) {
		i2c_unregister_device(next.client);
		goto put;
	}
	get_device(&next.client->dev);
	*s = next;
	return 0;
put:
	i2c_put_adapter(next.bus);
	return rc;
}

static bool uf_status_idle(const struct uf_controller *c)
{
	return !c->net.conduit && !c->io.monitor.status_bus && !c->io.monitor.status_client &&
	       !c->io.running && !c->io.watching && !c->io.hold_required && !c->io.requested &&
	       !c->io.routed && !c->io.staged;
}

int uf_status_bind(struct uf_status_claim *s, struct uf_controller *c, struct uf_eu_target *t)
{
	int rc;

	ASSERT_RTNL();
	if (!s || s->self != s || !c || !t || !c->net.pon ||
	    c->net.pon->dev.parent != s->parent)
		return -EINVAL;
	if (s->owner || s->target || t->status_client || t->status_bus ||
	    t->power_ok || t->power_ctx || !uf_status_idle(c))
		return -EBUSY;
	rc = uf_status_check(s);
	if (rc)
		return rc;
	s->owner = c;
	s->target = t;
	t->status_client = s->client;
	return 0;
}

int uf_status_attach(struct uf_status_claim *s, struct uf_controller *c,
		     struct net_device *lower, const struct uf_scheduler *ops)
{
	int rc;

	ASSERT_RTNL();
	if (!s || s->self != s || !c || s->owner != c || !s->target || !c->attach ||
	    !c->net.pon || c->net.pon->dev.parent != s->parent ||
	    !ops || !ops->optics || ops->optics->calibration != s->target ||
	    s->target->status_client != s->client || s->target->status_bus ||
	    s->target->power_ok || s->target->power_ctx)
		return -ESTALE;
	if (!uf_status_idle(c))
		return -EBUSY;
	rc = uf_status_check(s);
	return rc ?: c->attach(c, lower, ops);
}

int uf_status_unbind(struct uf_status_claim *s, struct uf_controller *c)
{
	ASSERT_RTNL();
	if (!s || s->self != s || !c || s->owner != c || !s->target ||
	    s->target->status_client != s->client || s->target->status_bus)
		return -ESTALE;
	if (!uf_status_idle(c))
		return -EBUSY;
	s->target->status_client = NULL;
	s->target = NULL;
	s->owner = NULL;
	return 0;
}

int uf_status_release(struct uf_status_claim *s)
{
	bool registered;

	if (!s || s->self != s)
		return -ESTALE;
	if (s->owner || s->target)
		return -EBUSY;
	registered = device_is_registered(&s->client->dev);
	if (registered)
		i2c_unregister_device(s->client);
	put_device(&s->client->dev);
	i2c_put_adapter(s->bus);
	*s = (struct uf_status_claim){};
	return registered ? 0 : -ENODEV;
}
