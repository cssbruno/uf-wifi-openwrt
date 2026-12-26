// SPDX-License-Identifier: GPL-2.0-only
/* Run the MIPS-specific firmware and clock checks without a live adapter,
 * electrical I/O or a kernel. Only the property accessors are simulated. */
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <errno.h>

typedef uint32_t u32;
#define CONFIG_MIPS 1
#define fwnode_handle device_node
#include "rtl8290_status.h"

struct device_node {
	const char *compatible, *state, *function, *groups;
	struct device_node *parent, *pins, *children[3];
	unsigned int reg[2], cells, freq, scl, states, phandles, funcs, sets, nchildren;
	bool disabled, missing_scl, missing_rate, alias;
};
struct device { struct device *parent; struct device_node *of_node; bool gone; };
struct i2c_adapter { struct device dev; bool supported; };
struct uf_status_claim {
	struct uf_status_profile profile;
	struct device *parent;
	struct i2c_adapter *bus;
};
struct clk { unsigned int rate; bool missing; };
static struct clk source;
static int clk_refs, pin_refs, node_refs;
static const char *machine;

#define dev_fwnode(d) ((d)->of_node)
#define device_is_registered(d) (!(d)->gone)
#define I2C_FUNC_SMBUS_READ_BYTE_DATA 1
#define i2c_check_functionality(a, bit) ((bit) == 1 && (a)->supported)
#define of_device_is_available(n) (!(n)->disabled)
#define fwnode_device_is_available(n) of_device_is_available(n)
#define of_machine_is_compatible(name) (!strcmp(machine, name))
#define of_get_child_count(n) ((n)->nchildren)
#define for_each_available_child_of_node_scoped(n, c) \
	for (struct device_node **pos = (n)->children, *c; (c = *pos); pos++) \
		if (of_device_is_available(c))
#define IS_ERR(p) (!(p))
#define PTR_ERR(p) (-ENOENT)

static struct clk *clk_get(struct device *dev, const char *id)
{
	assert(!id && dev);
	if (source.missing)
		return NULL;
	clk_refs++;
	return &source;
}
static void clk_put(struct clk *clk) { assert(clk == &source); clk_refs--; }
static unsigned long clk_get_rate(struct clk *clk) { return clk->rate; }

static bool of_device_is_compatible(struct device_node *node, const char *name)
{
	return (node->compatible && !strcmp(node->compatible, name)) ||
	       (node->alias && !strcmp(name, "realtek,rtl9607-i2c"));
}

static int of_property_count_strings(struct device_node *node, const char *key)
{
	if (!strcmp(key, "pinctrl-names")) return node->states;
	if (!strcmp(key, "function")) return node->funcs;
	if (!strcmp(key, "groups")) return node->sets;
	return -EINVAL;
}

static int of_property_match_string(struct device_node *n, const char *key, const char *str)
{
	const char *val = !strcmp(key, "function") ? n->function :
			  !strcmp(key, "groups") ? n->groups : n->state;
	return val && !strcmp(val, str) ? 0 : -ENODATA;
}

static int of_property_count_u32_elems(struct device_node *n, const char *key)
{
	assert(!strcmp(key, "pinctrl-0"));
	return n->phandles;
}

static struct device_node *of_parse_phandle(struct device_node *n, const char *key, int i)
{
	assert(!strcmp(key, "pinctrl-0") && !i);
	if (n->pins)
		pin_refs++;
	return n->pins;
}

static void of_node_put(struct device_node *n) { assert(n); pin_refs--; }
static struct device_node *fwnode_get_parent(struct device_node *n)
{
	if (n->parent)
		node_refs++;
	return n->parent;
}

static void fwnode_handle_put(struct device_node *n) { if (n) node_refs--; }

static int fwnode_property_count_u32(struct device_node *n, const char *key)
{
	if (!strcmp(key, "reg")) return n->cells;
	if (!strcmp(key, "realtek,scl")) return !n->missing_scl;
	if (!strcmp(key, "clock-frequency")) return !n->missing_rate;
	return -EINVAL;
}

static int fwnode_property_read_u32_array(struct device_node *n, const char *key, u32 *v, int len)
{
	assert(!strcmp(key, "reg") && len == 2);
	memcpy(v, n->reg, sizeof(n->reg));
	return 0;
}

static int fwnode_property_read_u32(struct device_node *n, const char *key, u32 *v)
{
	assert(fwnode_property_count_u32(n, key) == 1);
	*v = !strcmp(key, "reg") ? n->reg[0] :
	     !strcmp(key, "realtek,scl") ? n->scl : n->freq;
	return 0;
}

#include "status_route.h"

int main(void)
{
	struct device_node sw = { .compatible = "realtek,rtl9607c-switch" };
	struct device_node mux = { .parent = &sw, .compatible = "realtek,rtl9607c-pinctrl" };
	struct device_node pins = { .parent = &mux, .function = "i2c0", .groups = "i2c0",
				    .sets = 1, .funcs = 1 };
	struct device_node master = { .parent = &sw, .compatible = "realtek,rtl9607c-i2c",
		.reg = { 0xb4, 4 }, .cells = 2, .state = "default", .states = 1,
		.pins = &pins, .phandles = 1, .nchildren = 1 };
	struct device_node other = { .parent = &sw, .compatible = "realtek,rtl9607c-i2c",
				     .disabled = true };
	struct device_node ch = { .parent = &master, .cells = 1, .freq = 100000 };
	struct device chip = { .of_node = &sw };
	struct device dev = { .parent = &chip, .of_node = &master };
	struct i2c_adapter bus = { .dev = { .parent = &dev, .of_node = &ch }, .supported = true };
	struct uf_status_claim s = { .profile = { UF_STATUS_RTL8290_I2C0, &ch, 0x55, 62500000, 100000 },
				     .parent = &chip, .bus = &bus };
	unsigned int refused = 0;

	sw.children[0] = &master;
	sw.children[1] = &other;
	machine = "ubnt,uf-wifi";
	source.rate = 62500000;
	assert(!uf_status_route(&s));
#define REJECT(field, bad, err) do { \
	__typeof__(field) saved = field; \
	field = bad; \
	assert(uf_status_route(&s) == err); \
	assert(!clk_refs && !pin_refs && !node_refs); \
	field = saved; \
	assert(!uf_status_route(&s)); \
	assert(!clk_refs && !pin_refs && !node_refs); \
	refused++; \
} while (0)
	REJECT(bus.dev.parent, NULL, -ENODEV);
	REJECT(bus.dev.gone, true, -ENODEV);
	REJECT(bus.dev.of_node, &master, -ENODEV);
	REJECT(bus.supported, false, -ENODEV);
	REJECT(ch.parent, NULL, -ENODEV);
	REJECT(ch.parent, &other, -ENODEV);
	REJECT(ch.disabled, true, -ENODEV);
	REJECT(ch.cells, 2, -ENODEV);
	REJECT(ch.reg[0], 1, -ENODEV);
	REJECT(ch.missing_rate, true, -ENODEV);
	REJECT(ch.freq, 125000, -ENODEV);
	REJECT(dev.parent, &bus.dev, -ENODEV);
	REJECT(dev.gone, true, -ENODEV);
	REJECT(dev.of_node, &other, -ENODEV);
	REJECT(master.reg[0], 0xb8, -ENODEV);
	REJECT(master.reg[1], 0, -ENODEV);
	REJECT(master.cells, 1, -ENODEV);
	REJECT(master.scl, 1, -ENODEV);
	REJECT(master.missing_scl, true, -ENODEV);
	REJECT(master.parent, &other, -ENODEV);
	REJECT(master.disabled, true, -ENODEV);
	REJECT(master.compatible, "other", -ENODEV);
	REJECT(master.alias, true, -ENODEV);
	REJECT(master.nchildren, 2, -ENODEV);
	REJECT(master.pins, NULL, -ENODEV);
	REJECT(master.phandles, 2, -ENODEV);
	REJECT(master.states, 2, -ENODEV);
	REJECT(master.state, "idle", -ENODEV);
	REJECT(other.disabled, false, -EBUSY);
	other.compatible = "realtek,rtl9607-i2c";
	REJECT(other.disabled, false, -EBUSY);
	REJECT(pins.parent, NULL, -ENODEV);
	REJECT(pins.function, "i2c1", -ENODEV);
	REJECT(pins.groups, "i2c1", -ENODEV);
	REJECT(pins.funcs, 0, -ENODEV);
	REJECT(pins.sets, 2, -ENODEV);
	REJECT(pins.disabled, true, -ENODEV);
	REJECT(mux.parent, &other, -ENODEV);
	REJECT(mux.disabled, true, -ENODEV);
	REJECT(mux.compatible, "other", -ENODEV);
	REJECT(chip.of_node, NULL, -ENODEV);
	REJECT(chip.gone, true, -ENODEV);
	REJECT(sw.compatible, "other", -ENODEV);
	REJECT(sw.disabled, true, -ENODEV);
	REJECT(machine, "other", -ENODEV);
	REJECT(source.rate, 62500001, -ERANGE);
	REJECT(source.missing, true, -ENOENT);
	printf("Status route: %u firmware, mux and clock refusals, no retained references.\n", refused);
	return 0;
}
