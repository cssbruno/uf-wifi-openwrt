// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The pads, the RTL8290 enable and the route are
 * models. TXDIS going low, or a pad connected before it is off, aborts. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t u64;
#define NSEC_PER_USEC 1000ULL
#define DIV_ROUND_UP_ULL(n, divisor) (((n) + (divisor) - 1) / (divisor))
#define min_t(type, x, y) ((type)(x) < (type)(y) ? (type)(x) : (type)(y))
#define IS_ERR_OR_NULL(ptr) (!(ptr) || (uintptr_t)(ptr) >= (uintptr_t)-4095)

struct gpio_desc { int input, low, slow, latch, stuck; };
enum { TXDIS, TXPWR, CHIP, INHIBITED, POWERED, PINS };
static struct gpio_desc pins[PINS];
static struct { u64 now; unsigned int calls, fail, slept, routed, asked; int error; bool chip, glow, wake_fault; } sim;

/* Undriven, both laser pads rest high and the enable rests low. */
static int level(const struct gpio_desc *p)
{
	if (p->stuck)
		return p->stuck - 1;
	if (p == pins + INHIBITED)
		return level(pins + TXDIS);
	if (p == pins + POWERED)
		return !level(pins + TXPWR);
	return p->input ? p != pins + CHIP : p->latch;
}
static void check(void)
{
	assert(level(pins + TXDIS) == 1 || pins[TXDIS].stuck);
	assert(!sim.routed || !pins[TXDIS].input);
}
static int step(void)
{
	return ++sim.calls == sim.fail ? sim.error : 0;
}
static int gpiod_cansleep(struct gpio_desc *p) { return p->slow; }
static int gpiod_is_active_low(struct gpio_desc *p) { return p->low; }
static int gpiod_get_direction(struct gpio_desc *p) { return step() ?: p->input; }
static int gpiod_get_raw_value(struct gpio_desc *p) { return step() ?: level(p); }
static int gpiod_get_value(struct gpio_desc *p)
{
	assert(p == pins + INHIBITED || p == pins + POWERED || (sim.chip && p <= pins + TXPWR));
	return step() ?: level(p) ^ p->low;
}
static int gpiod_direction_output_raw(struct gpio_desc *p, int value)
{
	int err = step();

	assert(p < pins + INHIBITED && value == 1);
	if (err)
		return err;
	if (p == pins + CHIP)
		assert(level(pins + TXPWR) == 1 && !pins[TXDIS].input && !pins[TXPWR].input);
	p->latch = value;
	p->input = 0;
	check();
	return 0;
}
static int gpiod_direction_input(struct gpio_desc *p)
{
	int err = step();

	assert(p == pins + CHIP);
	if (!err)
		p->input = 1;
	return err;
}
/* Only the supply backend uses logical levels. */
static int gpiod_set_value(struct gpio_desc *p, int value)
{
	assert((p == pins + TXDIS && value == 1) || p == pins + TXPWR);
	p->latch = value ^ p->low;
	check();
	return 0;
}
static u64 ktime_get_boottime_ns(void) { return sim.now += 100; }
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo <= hi); sim.now += lo * NSEC_PER_USEC; }
static void msleep(unsigned int ms)
{
	sim.slept += ms;
	if (sim.wake_fault && ms == 100) {
		assert(level(pins + CHIP));
		pins[TXPWR].latch = 0;
		sim.wake_fault = false;
	}
}

#include "rtl9607c_ufwifi.h"

static int route(void *ctx)
{
	int err = step();

	assert(ctx == &sim);
	assert(!pins[TXDIS].input && !pins[TXPWR].input && level(pins + TXDIS) && level(pins + TXPWR));
	if (!err)
		sim.routed = 1;
	return err;
}

static struct uf_ufwifi fresh(void)
{
	memset(&sim, 0, sizeof(sim));
	memset(pins, 0, sizeof(pins));
	for (unsigned int i = 0; i < PINS; i++)
		pins[i].input = 1;
	pins[TXPWR].low = 1;
	sim.error = -ENXIO;
	return (struct uf_ufwifi){ .txdis = pins + TXDIS, .txpwr = pins + TXPWR, .chip = pins + CHIP,
				   .route = route, .ctx = &sim };
}

static const struct uf_ufwifi_measured complete = {
	.dark_txdis = true, .dark_txpwr = true, .inhibited = pins + INHIBITED, .powered = pins + POWERED,
	.inhibited_active = UF_GPIO_HIGH, .powered_active = UF_GPIO_HIGH,
	.rise_us = 50, .fall_us = 50, .poll_us = 5,
};

static void check_hold(void)
{
	struct uf_ufwifi b;
	unsigned int i, total;

	for (i = 0; i < 10; i++) {
		b = fresh();
		switch (i) {
		case 0: b.txdis = NULL; break;
		case 1: b.txpwr = b.txdis; break;
		case 2: b.chip = b.txdis; break;
		case 3: b.chip = b.txpwr; break;
		case 4: pins[TXDIS].low = 1; break;	/* wrong polarity in the device tree */
		case 5: pins[TXPWR].low = 0; break;
		case 6: pins[CHIP].low = 1; break;
		case 7: pins[TXPWR].slow = 1; break;
		case 8: b.route = NULL; break;
		case 9: b.held = true; break;
		}
		assert(uf_ufwifi_hold(&b) == -EINVAL && !sim.calls && !sim.routed);
	}
	b = fresh();
	assert(!uf_ufwifi_hold(&b) && b.held && !b.awake && sim.routed);
	total = sim.calls;
	assert(!uf_ufwifi_blocked(&b) && pins[CHIP].input && !level(pins + CHIP));
	/* Every single failure, also on a pad that does not follow. */
	for (i = 1; i <= total; i++) {
		b = fresh();
		sim.fail = i;
		assert(uf_ufwifi_hold(&b) == -ENXIO && !b.held);
		assert(level(pins + TXDIS) && level(pins + TXPWR));
		assert(uf_ufwifi_chip(&b, true) == -ENODEV && pins[CHIP].input);
	}
	for (i = TXDIS; i <= TXPWR; i++) {
		b = fresh();
		pins[i].stuck = 1;
		assert(uf_ufwifi_hold(&b) == -EIO && !b.held && !sim.routed);
	}
}

static void check_chip(void)
{
	struct uf_ufwifi b = fresh();
	unsigned int i, before, total;

	assert(uf_ufwifi_chip(&b, true) == -ENODEV && !sim.calls);
	assert(!uf_ufwifi_hold(&b));
	before = sim.calls;
	assert(!uf_ufwifi_chip(&b, true) && b.awake && level(pins + CHIP) == 1 && sim.slept == 100);
	total = sim.calls - before;
	assert(!uf_ufwifi_chip(&b, false) && !b.awake && !level(pins + CHIP) && sim.slept == 300);
	for (i = 1; i <= total; i++) {
		b = fresh();
		assert(!uf_ufwifi_hold(&b));
		sim.fail = before + i;
		assert(uf_ufwifi_chip(&b, true) == -ENXIO && !b.awake && !level(pins + CHIP));
	}
	/* The laser supply came back while the chip was waking up. */
	b = fresh();
	assert(!uf_ufwifi_hold(&b));
	sim.wake_fault = true;
	assert(uf_ufwifi_chip(&b, true) == -EIO && !level(pins + CHIP) && !b.awake && !sim.wake_fault);
	pins[TXPWR].latch = 1;
	pins[CHIP].stuck = 2;
	assert(!uf_ufwifi_chip(&b, true));
	assert(uf_ufwifi_chip(&b, false) == -EIO && b.awake);
}

static void check_measured(void)
{
	struct uf_ufwifi b = fresh();
	struct uf_supply_config cfg = {0};
	struct uf_ufwifi_measured m;
	struct uf_supply_gpio s = {0};
	unsigned int i;

	assert(uf_ufwifi_supply(&b, &complete, &cfg) == -ENODEV);
	assert(!uf_ufwifi_hold(&b));
	/* What is known today. */
	assert(uf_ufwifi_missing(NULL) == UF_WIFI_NO_DATA);
	assert(uf_ufwifi_missing(&(struct uf_ufwifi_measured){0}) == UF_WIFI_NO_DATA);
	assert(uf_ufwifi_supply(&b, NULL, &cfg) == -ENODATA && !cfg.pin[0]);
	for (i = 0; i < 9; i++) {
		static const unsigned int gap[] = { 1, 2, 4, 4, 8, 8, 16, 16, 16 };

		m = complete;
		switch (i) {
		case 0: m.dark_txdis = false; break;
		case 1: m.dark_txpwr = false; break;
		case 2: m.inhibited = NULL; break;
		case 3: m.inhibited_active = UF_GPIO_UNKNOWN; break;
		case 4: m.powered = NULL; break;
		case 5: m.powered_active = UF_GPIO_UNKNOWN; break;
		case 6: m.rise_us = 0; break;
		case 7: m.fall_us = 0; break;
		case 8: m.poll_us = 0; break;
		}
		assert(uf_ufwifi_missing(&m) == gap[i]);
		assert(uf_ufwifi_supply(&b, &m, &cfg) == -ENODATA && !cfg.pin[0]);
	}
	/* A command is never its own feedback. */
	for (i = 0; i < 6; i++) {
		m = complete;
		if (i < 3)
			m.inhibited = pins + i;
		else
			m.powered = pins + i - 3;
		assert(uf_ufwifi_supply(&b, &m, &cfg) == -EINVAL && !cfg.pin[0]);
	}
	/* With all of them the existing backend takes over. TXDIS stays high. */
	assert(!uf_ufwifi_missing(&complete) && !uf_ufwifi_supply(&b, &complete, &cfg));
	assert(cfg.pin[UF_GPIO_INHIBIT] == pins + TXDIS && cfg.pin[UF_GPIO_POWER] == pins + TXPWR);
	assert(!uf_gpio_bind(&s, &cfg) && !uf_gpio_power(&s, true, 1000000000));
	assert(!level(pins + TXPWR) && level(pins + TXDIS));
	assert(uf_ufwifi_blocked(&b) == -EIO && uf_ufwifi_supply(&b, &complete, &cfg) == -EIO);
	assert(!uf_gpio_power(&s, false, 0) && level(pins + TXPWR) && !uf_ufwifi_blocked(&b));
}

/* The laser chip as the witness. It sees the block at its own input. */
static int witness(void *ctx, enum uf_gpio_state want)
{
	assert(ctx == &sim && sim.chip);
	sim.asked++;
	if (step())
		return sim.error;
	if (sim.glow)
		return -EPERM;
	return level(pins + TXDIS) == (want != UF_GPIO_IS_OPEN) ? 0 : -ENOLINK;
}

static int witness_start(struct uf_ufwifi *b, struct uf_supply_gpio *s, unsigned int fail)
{
	static const struct uf_ufwifi_measured m = {
		.rise_us = 50, .fall_us = 50, .poll_us = 5, .witness = witness, .witness_ctx = &sim,
	};
	struct uf_supply_config cfg = {0};

	*b = fresh();
	*s = (struct uf_supply_gpio){0};
	assert(!uf_ufwifi_missing(&m) && !uf_ufwifi_hold(b) && !uf_ufwifi_supply(b, &m, &cfg));
	assert(!cfg.pin[UF_GPIO_INHIBITED] && !cfg.pin[UF_GPIO_POWERED]);
	sim.chip = true;
	sim.calls = 0;
	sim.fail = fail;
	return uf_gpio_bind(s, &cfg);
}

static void check_witness(void)
{
	struct uf_ufwifi_measured m = { .witness = witness, .rise_us = 1, .fall_us = 1 };
	struct uf_supply_config cfg = {0};
	struct uf_supply_gpio s;
	struct uf_ufwifi b;
	unsigned int bound, total, i;

	/* It replaces the inputs, never the times, and never both at once. */
	assert(uf_ufwifi_missing(&m) == UF_WIFI_NO_TIMES);
	m.poll_us = 1;
	m.powered = pins + POWERED;
	m.powered_active = UF_GPIO_HIGH;
	b = fresh();
	assert(!uf_ufwifi_hold(&b) && uf_ufwifi_supply(&b, &m, &cfg) == -EINVAL && !cfg.pin[0]);
	assert(!witness_start(&b, &s, 0) && sim.asked == 1);
	bound = sim.calls;
	assert(!uf_gpio_power(&s, true, 1000000000) && !uf_gpio_powered(&s, true) && !uf_gpio_inhibited(&s));
	assert(sim.asked == 3 && level(pins + TXDIS) && !level(pins + TXPWR));
	assert(!uf_gpio_witness(&s.wiring, UF_GPIO_IS_BLOCKED) &&
	       uf_gpio_witness(&s.wiring, UF_GPIO_IS_OPEN) == -ENOLINK);
	/* A command pad that is no longer an output says nothing. */
	pins[TXPWR].input = 1;
	assert(uf_gpio_powered(&s, true) == -EPERM);
	pins[TXPWR].input = 0;
	/* Light behind the block: the cutoff is commanded, not confirmed. */
	sim.glow = true;
	assert(uf_gpio_power(&s, false, 0) == -EPERM && level(pins + TXPWR));
	sim.glow = false;
	assert(!uf_gpio_power(&s, false, 0) && !uf_gpio_powered(&s, false));
	/* Every single failure from the idle check to the confirmed supply. */
	assert(!witness_start(&b, &s, 0) && !uf_gpio_power(&s, true, 1000000000));
	total = sim.calls;
	for (i = 1; i <= total; i++) {
		int err = witness_start(&b, &s, i);

		assert(err ? i <= bound : i > bound);
		assert(err || uf_gpio_power(&s, true, 1000000000) < 0);
		assert(level(pins + TXDIS) && (err || !s.startup_end_ns));
	}
	printf("Laser chip as witness: %u failures refused, light behind the block never counts as off\n", total);
}

int main(void)
{
	check_hold();
	check_chip();
	check_measured();
	check_witness();
	puts("UF-WIFI pins: laser off first, chip awake only while it is off, no supply without measurements");
	return 0;
}
