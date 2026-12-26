// SPDX-License-Identifier: GPL-2.0-only
/* The code of rtl9607c_fiber.c around the laser chip, the owner of its two
 * pins and a bus that is silent for a while. The chip keeps its registers
 * when the pins are off, as measured on the board. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint64_t u64;
typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;
#define NSEC_PER_USEC 1000ULL
#define NSEC_PER_MSEC 1000000ULL
#define DIV_ROUND_UP(n, d) (((n) + (d) - 1) / (d))
#define DIV_ROUND_UP_ULL DIV_ROUND_UP
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min_t(type, x, y) ((type)(x) < (type)(y) ? (type)(x) : (type)(y))
#define IS_ERR_OR_NULL(p) (!(p))

struct gpio_desc { int low, pad; };
enum { TXDIS, TXPWR };
static struct gpio_desc pins[2];
static u64 now;
static int gpiod_cansleep(struct gpio_desc *p) { (void)p; return 0; }
static int gpiod_get_direction(struct gpio_desc *p) { (void)p; return 0; }
static int gpiod_is_active_low(struct gpio_desc *p) { return p->low; }
static int gpiod_set_value(struct gpio_desc *p, int value) { p->pad = value ^ p->low; return 0; }
static int gpiod_get_value(struct gpio_desc *p) { return p->pad ^ p->low; }
static u64 ktime_get_boottime_ns(void) { return now += 100; }
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo <= hi); now += lo * NSEC_PER_USEC; }
static void msleep(unsigned int ms) { now += ms * NSEC_PER_MSEC; }

#include "rtl8290_profile.h"
#include "rtl8290_transceiver.h"
#include "rtl8290_start.h"

#define UF_FIBER_CHIP 0x8290U
struct i2c_adapter { int unused; };
struct net_device { int unused; };
struct uf_controller { struct { struct net_device *pon; } net; };
struct uf_uplink_optics { int (*stop)(void *ctx); void *ctx; };
struct uf_uplink {
	struct { struct i2c_adapter *bus; } status;
	struct uf_supply_gpio supply;
	struct { struct uf_uplink_optics optics; } cfg;
};
struct uf_fiber { struct uf_uplink line; struct uf_ldd chip; struct uf_controller *c; };
#define netdev_err(dev, ...) ((void)(dev), (void)snprintf((char[160]){ 0 }, 160, __VA_ARGS__))

union i2c_smbus_data { u8 byte; };
enum { I2C_SMBUS_WRITE, I2C_SMBUS_READ, I2C_SMBUS_BYTE_DATA };
static struct { u8 reg[4][256]; u64 from, to; unsigned int resets; } chip;	/* 0x50, 0x51, 0x54, 0x55 */

static u8 *cell(unsigned int dev, unsigned int reg)
{
	assert(reg < 256 && (dev == 0x50 || dev == 0x51 || dev == 0x54 || dev == 0x55));
	return &chip.reg[dev - (dev < 0x54 ? 0x50 : 0x52)][reg];
}

static void defaults(void)
{
	/* As read on the board with no profile loaded. */
	memset(chip.reg[2], 0, 256);
	*cell(0x54, 0x54) = 0x81;
	*cell(0x55, 0x83) = 0xd0;
	*cell(0x55, 0x01) = 0xea;
	*cell(0x55, 0x99) = 0;
	*cell(0x55, 0x90) = 0x82;
	*cell(0x55, 0x91) = 0x90;
	*cell(0x55, 0x82) = 4;
	*cell(0x55, 0x1e) = 0x80;
	*cell(0x55, 0x1d) = 0x35;
	*cell(0x55, 0x02) = 149;
	*cell(0x55, 0x20) = *cell(0x55, 0x21) = 0x30;
}

static int i2c_smbus_xfer(struct i2c_adapter *bus, u16 dev, unsigned int flags, char rw, u8 reg, int size,
			  union i2c_smbus_data *data)
{
	assert(bus && !flags && size == I2C_SMBUS_BYTE_DATA);
	now += 450 * NSEC_PER_USEC;	/* a byte at 100 kHz */
	if (now >= chip.from && now < chip.to)
		return -EIO;
	if (rw == I2C_SMBUS_READ) {
		data->byte = *cell(dev, reg);
		if (dev == 0x55 && reg == 0x83)
			data->byte = (data->byte & ~8) | (pins[TXDIS].pad ? 8 : 0);
		return 0;
	}
	*cell(dev, reg) = data->byte;
	if (dev == 0x55 && reg == 0x99 && data->byte & 1) {
		chip.resets++;
		defaults();
		return -EIO;	/* The reset takes its own acknowledge with it. */
	}
	return 0;
}

#include "outage.inc"
#include "dark.inc"

static struct uf_fiber f;
static struct uf_trx trx;
static struct uf_eu_target target;
static struct uf_europa profile, reference;
static struct i2c_adapter bus;
static struct net_device pon;
static struct uf_controller ctl = { { &pon } };

static int power_ok(void *ctx) { (void)ctx; return uf_gpio_powered(&f.line.supply, true); }
static int read_status(void *ctx, unsigned char reg)
{
	u8 value = 0;

	(void)ctx;
	return uf_fiber_get(&f, 0x55, reg, &value) ?: value;
}

/* A line in service, with the laser following the MAC. */
static void up(void)
{
	const struct uf_supply_config wiring = {
		.pin = { pins + TXDIS, pins + TXPWR }, .active = { UF_GPIO_HIGH, UF_GPIO_LOW },
		.rise_us = 100000, .fall_us = 100000, .poll_us = 1000,
		.witness = uf_fiber_witness, .witness_ctx = &f,
	};
	const struct uf_trx_config cfg = {
		.ctx = &f, .reference = &reference, .revision = UF_FIBER_CHIP, .settle_us = 30000,
		.sense = uf_fiber_identity, .approve = uf_fiber_approve, .write = uf_fiber_load,
		.read = uf_fiber_verify, .discard = uf_fiber_discard,
	};
	unsigned int i;

	memset(&chip, 0, sizeof(chip));
	memset(&trx, 0, sizeof(trx));
	memset(&target, 0, sizeof(target));
	now = 1000000000;
	pins[TXDIS] = (struct gpio_desc){ 0, 1 };
	pins[TXPWR] = (struct gpio_desc){ 1, 1 };
	f = (struct uf_fiber){ .c = &ctl, .line = { .status.bus = &bus, .cfg.optics = { uf_fiber_discard, &f } },
			       .chip = { .ops = &uf_fiber_chip, .ctx = &f } };
	defaults();
	for (i = 0; i < 256; i++) {
		profile.a0[i] = 3 * i;
		profile.a2[i] = 5 * i + 1;
	}
	memset(profile.a4, 0x9b, sizeof(profile.a4));
	profile.a4[0x5e] = 1;
	profile.p0 = 40;
	profile.p1 = 160;
	profile.pavg = 100;
	for (i = 0; i < 151; i++) {
		profile.laser[2 * i] = i + 1;
		profile.laser[2 * i + 1] = i + 2;
		profile.apd[i] = i + 3;
	}
	reference = profile;
	assert(!uf_gpio_bind(&f.line.supply, &wiring));
	assert(!uf_trx_bind(&trx, &target, &f.line.supply, &uf_fiber_map, &cfg));
	target.power_ok = power_ok;
	target.read_status = read_status;
	assert(!uf_trx_start(&trx, &profile, now + 10000 * NSEC_PER_MSEC));
	now = trx.ready_ns + 1000;
	assert(!uf_eu_apply(&profile, &target) && !uf_fiber_start(&f));
	gpiod_set_value(pins + TXDIS, 0);
	assert(!uf_gpio_witness(&f.line.supply.wiring, UF_GPIO_IS_OPEN));
	assert(!uf_fiber_settled(&f) && !uf_fiber_track(&f));
}

/* What uf_board_unbind() asks before it gives the line back. */
static int idle(void) { return uf_gpio_idle(&f.line.supply.wiring); }

int main(void)
{
	unsigned int ms, on = 0, first = 0, second = 0, resets;
	int stop;

	for (ms = 0; ms <= 120; ms += 5) {
		up();
		chip.from = now;
		chip.to = now + ms * NSEC_PER_MSEC;
		if (!uf_gpio_witness(&f.line.supply.wiring, UF_GPIO_IS_OPEN)) {
			on++;
			continue;
		}
		uf_trx_halt(&trx);
		stop = uf_trx_stop(&trx);
		assert(gpiod_get_value(pins + TXDIS) == 1 && !gpiod_get_value(pins + TXPWR));
		if (!stop) {
			assert(!idle());
			first++;
			continue;
		}
		/* Still enabled in the chip, and no amount of reading helps. */
		now = chip.to;
		assert(*cell(0x54, 0x54) & UF_LDD_LASER && idle() == -EPERM && idle() == -EPERM);
		uf_uplink_dark(&f.line);
		assert(!idle() && !(*cell(0x54, 0x54) & UF_LDD_LASER) && !f.line.supply.inhibit_error);
		/* A chip that reads dark is left alone. */
		resets = chip.resets;
		uf_uplink_dark(&f.line);
		assert(resets == chip.resets);
		second++;
	}
	assert(on && first && second >= 20 && on + first + second == 25);

	/* A bus that stays silent, and a pin that does not read off. */
	up();
	chip.from = 0;
	chip.to = ~0ULL;
	uf_trx_halt(&trx);
	assert(uf_trx_stop(&trx));
	f.line.supply.inhibit_error = -EIO;
	uf_uplink_dark(&f.line);
	assert(idle() == -EIO && f.line.supply.inhibit_error == -EIO);
	chip.to = 0;
	gpiod_set_value(pins + TXPWR, 1);
	resets = chip.resets;
	uf_uplink_dark(&f.line);
	assert(resets == chip.resets && idle() && f.line.supply.inhibit_error == -EIO);
	gpiod_set_value(pins + TXPWR, 0);
	uf_uplink_dark(&f.line);
	assert(resets + 1 == chip.resets && !idle() && !f.line.supply.inhibit_error);

	printf("Silent bus of the laser chip: %u lengths ridden out, %u stopped at once, %u only by the close\n",
	       on, first, second);
	return 0;
}
