/* SPDX-License-Identifier: GPL-2.0-only */
/* PC and MIPS userspace. No kernel device, clock access or actual sleep. */
#undef NDEBUG
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t u64;
#define NSEC_PER_USEC 1000ULL
#define DIV_ROUND_UP_ULL(n, divisor) (((n) + (divisor) - 1) / (divisor))
#define min_t(type, x, y) ((type)(x) < (type)(y) ? (type)(x) : (type)(y))
#define IS_ERR_OR_NULL(ptr) (!(ptr) || (uintptr_t)(ptr) >= (uintptr_t)-4095)

struct gpio_desc {
	int input, low, slow, physical;
};
static struct gpio_desc pins[4];
static struct {
	u64 now;
	unsigned int writes, reads, waits, lag, fail_read, fail_write, late, drop;
	int error;
	bool stopped, reverse, desired;
} sim;

static int gpiod_cansleep(struct gpio_desc *p) { return p->slow; }
static int gpiod_get_direction(struct gpio_desc *p) { return p->input; }
static int gpiod_is_active_low(struct gpio_desc *p) { return p->low; }
static u64 ktime_get_boottime_ns(void) { return sim.now; }
static void usleep_range(unsigned int lo, unsigned int hi);
static int gpiod_set_value(struct gpio_desc *pin, int level);
static int gpiod_get_value(struct gpio_desc *pin);

#include "rtl9607c_supply_gpio.h"

static void supply_edge(void)
{
	struct gpio_desc *p = pins + UF_GPIO_POWERED;
	p->physical = sim.desired ^ p->low;
}

static void usleep_range(unsigned int lo, unsigned int hi)
{
	assert(lo && lo <= hi && lo <= 3 && ++sim.waits < 10);
	if (!sim.stopped)
		sim.now += sim.reverse ? -1ULL : lo * NSEC_PER_USEC;
	if (sim.waits == sim.lag)
		supply_edge();
}

static int gpiod_set_value(struct gpio_desc *pin, int level)
{
	assert(pin == pins + UF_GPIO_INHIBIT || pin == pins + UF_GPIO_POWER);
	assert(!pin->input && (level == 1 || (!level && pin == pins + UF_GPIO_POWER)));
	pin->physical = level ^ pin->low;
	if (pin == pins + UF_GPIO_POWER) {
		sim.desired = level;
		if (!sim.lag)
			supply_edge();
	} else {
		pins[UF_GPIO_INHIBITED].physical = 1 ^ pins[UF_GPIO_INHIBITED].low;
	}
	return ++sim.writes == sim.fail_write ? sim.error : 0;
}

static int gpiod_get_value(struct gpio_desc *pin)
{
	assert(pin == pins + UF_GPIO_INHIBITED || pin == pins + UF_GPIO_POWERED);
	assert(pin->input == 1);
	if (++sim.reads == sim.late)
		sim.now += 100000;
	if (sim.reads == sim.drop)
		pins[UF_GPIO_INHIBITED].physical = pins[UF_GPIO_INHIBITED].low;
	if (sim.reads == sim.fail_read)
		return sim.error;
	return pin->physical ^ pin->low;
}

static struct uf_supply_config config(unsigned int mask)
{
	struct uf_supply_config cfg = { .poll_us = 3, .rise_us = 10, .fall_us = 10 };

	memset(&sim, 0, sizeof(sim));
	sim.now = 10000;
	for (unsigned int i = 0; i < UF_GPIO_COUNT; i++) {
		int low = !!(mask & (1U << i));

		pins[i] = (struct gpio_desc){ .input = i >= UF_GPIO_INHIBITED, .low = low,
			.physical = low ^ (i == UF_GPIO_INHIBIT || i == UF_GPIO_INHIBITED) };
		cfg.active[i] = low ? UF_GPIO_LOW : UF_GPIO_HIGH;
		cfg.pin[i] = &pins[i];
	}
	return cfg;
}

static struct uf_supply_gpio bound(unsigned int mask)
{
	struct uf_supply_config cfg = config(mask);
	struct uf_supply_gpio s = {0};

	assert(!uf_gpio_bind(&s, &cfg) && !sim.writes && sim.reads == 3);
	memset(&cfg, 0, sizeof(cfg));
	assert(uf_gpio_bind(&s, &cfg) == -EBUSY);
	sim.reads = 0;
	return s;
}
