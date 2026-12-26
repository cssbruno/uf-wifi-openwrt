// SPDX-License-Identifier: GPL-2.0-only
/* The bus of the laser chip gets its pins before the first transfer, or the
 * order fails with its own reason. pins.inc is cut from rtl9607c_fiber.c. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#define EPROBE_DEFER	517
#define ERR_PTR(e)	((void *)(long)(e))
#define PTR_ERR_OR_ZERO(p) ((long)(p) < 0 && (long)(p) > -4096 ? (int)(long)(p) : 0)

struct device { int refs; };
struct device_node { int refs; };
struct fwnode_handle { int unused; };
struct platform_device { struct device dev; };
struct pinctrl { int refs; };
struct regmap { unsigned int mode, route; int fail; };
struct uf_controller { struct regmap *map; };
struct uf_fiber { struct uf_controller *c; struct fwnode_handle *channel; struct pinctrl *pins; };

static struct {
	struct fwnode_handle channel, parent;
	struct device_node node;
	struct platform_device bus;
	struct pinctrl pins;
	struct regmap map;
	bool orphan, unbound, silent;
	int error;
} sim;

static struct fwnode_handle *fwnode_get_parent(struct fwnode_handle *f)
{
	assert(f == &sim.channel);
	if (sim.orphan)
		return NULL;
	sim.node.refs++;
	return &sim.parent;
}

static struct device_node *to_of_node(struct fwnode_handle *f) { return f ? &sim.node : NULL; }
static void of_node_put(struct device_node *n) { if (n) n->refs--; }
static void put_device(struct device *d) { d->refs--; }

static struct platform_device *of_find_device_by_node(struct device_node *n)
{
	assert(n == &sim.node && n->refs == 1);
	if (sim.unbound)
		return NULL;
	sim.bus.dev.refs++;
	return &sim.bus;
}

/* What the pin controller does: bit 13 on, pins 0 and 1 no longer GPIO. */
static struct pinctrl *pinctrl_get_select_default(struct device *d)
{
	assert(d == &sim.bus.dev && d->refs == 1);
	if (sim.error)
		return ERR_PTR(sim.error);
	sim.pins.refs++;
	if (!sim.silent) {
		sim.map.mode |= 1U << 13;
		sim.map.route &= ~3U;
	}
	return &sim.pins;
}

static int regmap_read(struct regmap *m, unsigned int reg, unsigned int *v)
{
	assert(m == &sim.map && (reg == 0x23014 || reg == 0x38));
	if (m->fail == (int)reg)
		return -EIO;
	*v = reg == 0x38 ? m->route : m->mode;
	return 0;
}

#include "pins.inc"

static int run(bool held)
{
	struct uf_controller c = { &sim.map };
	struct uf_fiber f = { &c, &sim.channel, NULL };
	int err = uf_fiber_pins(&f);

	/* Only the pins stay, for uf_fiber_forget() to give back. */
	assert(!sim.node.refs && !sim.bus.dev.refs);
	assert(sim.pins.refs == held && f.pins == (held ? &sim.pins : NULL));
	memset(&sim, 0, sizeof(sim));
	return err;
}

int main(void)
{
	sim.map.mode = 0x10;		/* the serial console keeps its pins */
	assert(!run(true));
	sim.map.route = 0x40000017;	/* left as GPIO by the boot loader */
	assert(!run(true));
	/* Seen on the board: a mux that was never set, and no word of it. */
	sim.silent = true;
	assert(run(true) == -EIO);
	for (unsigned int route = 1; route <= 2; route++) {
		sim.silent = true;
		sim.map = (struct regmap){ .mode = 1U << 13, .route = route };
		assert(run(true) == -EIO);
	}
	sim.map.fail = 0x23014;
	assert(run(true) == -EIO);
	sim.map.fail = 0x38;
	assert(run(true) == -EIO);
	sim.orphan = true;
	assert(run(false) == -ENODEV);
	sim.unbound = true;
	assert(run(false) == -ENODEV);
	/* 517 means nothing to the page. */
	sim.error = -EPROBE_DEFER;
	assert(run(false) == -ENODEV);
	sim.error = -EBUSY;
	assert(run(false) == -EBUSY);
	puts("fiber pins: 10 cases ok");
	return 0;
}
