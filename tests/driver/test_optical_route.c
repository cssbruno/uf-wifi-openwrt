// SPDX-License-Identifier: GPL-2.0-only
/* The x86 guest exercises the Linux I2C core. Here run the additional MIPS
 * route predicate with synthetic device-tree properties on both CPUs. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
struct device_node {
	struct device_node *parent;
	const char *compatible;
	int reg, scl;
	bool disabled;
};

struct device {
	struct device *parent;
	struct device_node *of_node;
	bool removed;
};

struct i2c_adapter {
	struct device dev;
	bool read_byte;
};

struct i2c_client {
	struct device dev;
	struct i2c_adapter *adapter;
	unsigned int addr, flags;
};

struct uf_eu_target {
	struct i2c_client *status_client;
	struct i2c_adapter *status_bus;
};

#define CONFIG_MIPS 1
#define I2C_FUNC_SMBUS_READ_BYTE_DATA 1
#define device_is_registered(d) (!(d)->removed)
#define of_device_is_available(n) (!(n)->disabled)
#define i2c_check_functionality(bus, feature) ((bus)->read_byte && (feature) == I2C_FUNC_SMBUS_READ_BYTE_DATA)
static const char *board;
#define of_machine_is_compatible(name) (!strcmp(board, name))

static bool of_device_is_compatible(struct device_node *node, const char *compatible)
{
	return node && node->compatible && !strcmp(node->compatible, compatible);
}

static int of_property_read_u32(struct device_node *node, const char *key, u32 *out)
{
	int value = !strcmp(key, "reg") ? node->reg :
		    !strcmp(key, "realtek,scl") ? node->scl : -1;

	if (value < 0)
		return -EINVAL;
	*out = (u32)value;
	return 0;
}

#include "route_check.h"
#include "rtl8290_status.h"

static void check_timing(void)
{
	struct uf_status_profile p = { .policy = UF_STATUS_RTL8290_I2C0,
		.address = 0x55, .bus_hz = 100000, .reference_hz = 62500000 };
	unsigned int n;

	assert(!uf_status_timing(NULL) && uf_status_timing(&p));
	for (n = 0; n < 1026; n++) {
		p.reference_hz = n * p.bus_hz;
		assert(uf_status_timing(&p) == (n && n <= 1024));
		p.reference_hz++;
		assert(!uf_status_timing(&p));
	}
	p.reference_hz = UINT32_MAX;
	p.bus_hz = 0;
	assert(!uf_status_timing(&p));
	p.bus_hz = UINT32_MAX;
	for (n = 0; n < 128; n++) {
		p.address = n;
		assert(uf_status_timing(&p) == (n == 0x55));
	}
	p.address = 0x55;
	p.policy = UF_STATUS_UNKNOWN;
	assert(!uf_status_timing(&p));
	puts("Status clock: all 1024 dividers, 1026 fractional rates and 128 addresses checked.");
}

int main(void)
{
	struct device_node chip = { .compatible = "realtek,rtl9607c-switch" };
	struct device_node master = { .parent = &chip, .compatible = "realtek,rtl9607c-i2c", .reg = 0xb4 };
	struct device_node channel = { .parent = &master };
	struct device_node part = { .parent = &channel, .reg = 0x55 };
	struct device owner = { .of_node = &master };
	struct i2c_adapter bus = { .dev = { .parent = &owner, .of_node = &channel }, .read_byte = true };
	struct i2c_client client = { .adapter = &bus, .addr = 0x55,
			.dev = { .parent = &bus.dev, .of_node = &part } };
	struct uf_eu_target t = { &client, &bus };
	unsigned int failures = 0;

	board = "ubnt,uf-wifi";
	check_timing();
	assert(!uf_eu_route(&t));
	/* A board-supplied client need not have a firmware node. */
	client.dev.of_node = NULL;
	assert(!uf_eu_route(&t));
	client.dev.of_node = &part;

#define REJECT(field, bad) do { \
	__typeof__(field) original = field; \
	field = bad; \
	assert(uf_eu_route(&t) == -ENODEV); \
	field = original; \
	assert(!uf_eu_route(&t)); \
	failures++; \
} while (0)

	REJECT(t.status_bus, NULL);
	REJECT(t.status_client, NULL);
	REJECT(client.adapter, NULL);
	REJECT(client.dev.parent, &owner);
	REJECT(client.dev.removed, true);
	REJECT(bus.dev.removed, true);
	REJECT(bus.dev.parent, NULL);
	REJECT(owner.removed, true);
	REJECT(client.addr, 0x54);
	REJECT(client.flags, 1);
	REJECT(bus.read_byte, false);
	REJECT(owner.of_node, NULL);
	REJECT(bus.dev.of_node, NULL);
	REJECT(channel.parent, &chip);
	REJECT(master.disabled, true);
	REJECT(channel.disabled, true);
	REJECT(board, "other");
	REJECT(master.compatible, "other");
	REJECT(master.parent, NULL);
	REJECT(chip.compatible, "other");
	REJECT(master.reg, -1);
	REJECT(master.reg, 0xb8);
	REJECT(master.scl, -1);
	REJECT(master.scl, 1);
	REJECT(channel.reg, -1);
	REJECT(channel.reg, 1);
	REJECT(part.parent, &master);
	REJECT(part.disabled, true);
	REJECT(part.reg, -1);
	REJECT(part.reg, 0x54);
	printf("MIPS optical route rejected %u mismatches in simulated devices and properties.\n", failures);
	return 0;
}
