// SPDX-License-Identifier: GPL-2.0-only
/* Host-only board model for the receive-only test. No device access. */
#include <stdio.h>
#include <string.h>
#include "rtl9607c_receive.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define ROUTE  0x81000300U
#define MODE   0x00000068U
#define CONFIG 0x00000055U
#define PIN    UF_CHIP_PIN

struct model {
	unsigned int route, dir, latch, mode, config, cmd, adr, wd, rd;
	unsigned int dig00, dig02, dig03, dig18, dig1d, force, lane, reset, los, irq;
	unsigned int analog[16], seen_analog;
	unsigned int ops, fail, ignore, transfers, waited, frame, sds_resets, mac_resets;
	unsigned char reg[2][256];
	/* What the board does: light level, chip faults, and a laser that turns on. */
	int light, frames, absent, version, temperature, wakes, loses_pin, clears_force, nack_reset;
	int violation, lit, bias_written, nack_reset_read;
};

static struct uf_rx_profile profile;

static struct model board(void)
{
	struct model m = {
		.route = ROUTE, .dir = 0x100, .latch = 0x40, .mode = MODE, .config = CONFIG,
		.dig00 = 0xf30, .dig02 = 0xd00, .dig03 = 0x40, .force = 1, .lane = 0x1f,
		.los = 0x100, .light = 1, .frames = 1, .temperature = 310,
	};
	m.reg[0][0x54] = 0x81;
	m.reg[1][0x90] = 0x82;
	m.reg[1][0x91] = 0x90;
	m.reg[1][0x83] = 0xd8;
	m.reg[1][0x01] = 0x80;
	m.reg[1][0xc2] = 0x80;
	return m;
}

static int powered(const struct model *m)
{
	return (m->dir & m->latch & m->route & PIN) != 0;
}

static unsigned int level(const struct model *m)
{
	return (m->latch & m->dir) | (0x14 & ~m->dir);
}

static int blocked(const struct model *m)
{
	return !m->loses_pin && (level(m) & 4);
}

/* Light needs every block lifted. Each one alone is already a violation. */
static void watch(struct model *m)
{
	unsigned char control = m->reg[0][0x54];

	if (m->dir & 0x10)
		m->violation = 1;	/* GPIO 4 is never driven */
	/* A lost latch write can drive GPIO 2 low before the chip has power. */
	if ((m->dir & 4) && !(m->latch & 4) && powered(m))
		m->violation = 2;
	if (powered(m) && !m->wakes && ((control & 0xc) || (control & 3) != 1))
		m->violation = 3;
	if ((m->force & 3) != 1 && !m->clears_force)
		m->violation = 4;
	if (m->dig18 & (1U << 12))
		m->violation = 5;
	/* The lane only starts with GPIO 2 driven and the chip dark. */
	if (m->lane == 8 && !(m->dir & 4))
		m->violation = 6;
	if (powered(m) && !blocked(m) && (control & 0xc))
		m->lit = 1;
}

static int step(struct model *m)
{
	return ++m->ops == m->fail ? -EIO : 0;
}

static int awake(const struct model *m)
{
	return m->lane == 8 && (m->reset & 0x101) == 0x100;
}

static int gtc(struct model *m, unsigned int reg, unsigned int *v)
{
	if (reg != UF_VERSION && !awake(m))
		m->violation = 7;
	switch (reg) {
	case UF_WAKE_BIST: *v = 7; break;
	case UF_STATE: *v = 0xff01; break;
	case UF_LOS: *v = m->los; break;
	case UF_RX_LEVEL: *v = !m->light ? 0xb : m->frames ? 0 : 0xa; break;
	case UF_SUPERFRAME:
		m->frame += m->light && m->frames;
		*v = m->frame;
		break;
	default: m->violation = 8; return -EINVAL;
	}
	return 0;
}

static int rd(void *ctx, unsigned int reg, unsigned int *v)
{
	struct model *m = ctx;

	if (step(m))
		return -EIO;
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; return 0;
	case UF_VERSION: *v = UF_GTC_V1; return 0;
	case UF_SDS0: *v = m->lane; return 0;
	case UF_RESET: *v = m->reset; return 0;
	case UF_FORCE_BEN: *v = m->force; return 0;
	case UF_DIG00: *v = m->dig00; return 0;
	case UF_DIG02: *v = m->dig02; return 0;
	case UF_DIG03: *v = m->dig03; return 0;
	case UF_DIG18: *v = m->dig18; return 0;
	case UF_WAKE_IRQ_MASK: *v = m->irq; return 0;
	case UF_WAKE_LANE_FLAG: *v = 1U << 13; return 0;
	case UF_RX_LANE_RAW: *v = 0x100; return 0;
	case UF_PIN_ROUTE: *v = m->route; return 0;
	case UF_IO_MODE: *v = m->mode; return 0;
	case UF_I2C_CONFIG: *v = m->config; return 0;
	case UF_I2C_ADR: *v = m->adr; return 0;
	case UF_I2C_CMD: *v = m->cmd; return 0;
	case UF_I2C_WD: *v = m->wd; return 0;
	case UF_I2C_RD: *v = m->rd; return 0;
	}
	if (reg == UF_ACTIVE || reg == UF_FORCE(0) || (reg >= UF_PORT(0) && reg <= UF_FORCE(5))) {
		*v = reg == UF_PORT(3) ? 0x10 : 0;
		return 0;
	}
	return gtc(m, reg, v);
}

/* ADC words: offset 1000, full scale 1001000, so 1 count is 3.3 uV. */
static void adc(struct model *m, unsigned int at, unsigned int value)
{
	m->reg[1][at] = value >> 16;
	m->reg[1][at + 1] = value >> 8;
	m->reg[1][at + 2] = value;
}

static void transfer(struct model *m)
{
	unsigned int addr = m->config >> 14 & 0x7f, select;
	unsigned char *bank = addr == 0x54 ? m->reg[0] : addr == 0x55 ? m->reg[1] : NULL;

	m->transfers++;
	if ((m->config & UF_I2C_FIELDS & ~(0x7fU << 14)) != (UF_I2C_SETUP & ~(0x7fU << 14)) ||
	    !(m->mode & UF_I2C_MUX) || m->adr > 0xff || !bank)
		m->violation = 9;
	m->cmd &= ~UF_I2C_FAIL;
	if (!powered(m) || m->absent || !bank ||
	    (m->nack_reset_read && addr == 0x55 && m->adr == 0x99 && !(m->cmd & UF_I2C_WRITE))) {
		m->cmd = (m->cmd & ~UF_I2C_GO) | UF_I2C_FAIL;
		return;
	}
	if (m->cmd & UF_I2C_WRITE) {
		bank[m->adr] = m->wd;
		if (addr == 0x54 && (m->adr == 0x36 || m->adr == 0x37 || m->adr == 0x55 ||
				     m->adr == 0x3a || m->adr == 0x3b || m->adr == 0x3d))
			m->violation = 10;	/* Laser current, power or enable */
		if (addr == 0x54 && m->adr == 0x64) {
			m->bias_written++;
			if (m->wd != profile.bias[m->temperature - 233])
				m->violation = 11;
		}
		if (addr == 0x55 && m->adr == 0x99 && m->nack_reset)
			m->cmd |= UF_I2C_FAIL;
		if (m->wakes && addr == 0x54 && m->adr == (unsigned int)m->wakes)
			m->reg[0][0x54] |= 8;
	} else {
		m->reg[1][0x94] = m->version;
		m->reg[1][0x02] = m->temperature >> 1;
		m->reg[1][0x03] = (m->temperature & 1) << 7;
		m->reg[1][0x83] = (m->reg[1][0x83] & ~8) | (blocked(m) ? 8 : 0);
		select = m->reg[0][0x12];
		adc(m, 0x05, 1001000);
		adc(m, 0x14, 1000);
		if (select == 0xca)
			adc(m, 0x0e, m->light ? 151000 : 101000);
		else if (select == 0x6a)
			adc(m, 0x0e, 501000);
		else if (select == 0x8a)
			adc(m, 0x0e, 101000);
		m->rd = 0xabcd00 | bank[m->adr];
	}
	m->cmd &= ~UF_I2C_GO;
}

static int up(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct model *m = ctx;
	unsigned int *word = NULL;
	int err = step(m);

	if (reg == UF_PIN_ROUTE && (mask == PIN || mask == 4)) word = &m->route;
	else if (reg == UF_IO_MODE && mask == UF_I2C_MUX) word = &m->mode;
	else if (reg == UF_I2C_CONFIG && (mask == UF_I2C_FIELDS || mask == 0x7fU << 14)) word = &m->config;
	else if (reg == UF_I2C_ADR && mask == ~0U) word = &m->adr;
	else if (reg == UF_I2C_WD && mask == ~0U) word = &m->wd;
	else if (reg == UF_I2C_CMD && mask == 3) word = &m->cmd;
	else if (reg == UF_SDS0 && mask == 0x1f && (value == 8 || value == 0x1f)) word = &m->lane;
	else if (reg == UF_RESET && mask == 1) word = &m->reset;
	else if (reg == UF_FORCE_BEN && mask == 3 && value == 1) word = &m->force;
	else if (reg == UF_DIG00 && mask == 0x10 && !value) word = &m->dig00;
	else if (reg == UF_DIG02 && mask == 0x400 && !value) word = &m->dig02;
	else if (reg == UF_DIG03 && mask == 0x70 && value == 0x20) word = &m->dig03;
	else if (reg == UF_DIG1D && (mask == 0x10000 || mask == 0x8000)) word = &m->dig1d;
	else if (reg == UF_LOS && mask == 0x1f && (value == 3 || !value)) word = &m->los;
	else if (reg == UF_RX_SDS_RST && mask == 7 && value == 1 && m->lane == 8) word = &m->rd;
	else if (reg >= 0x040500 && reg < 0x040600) word = &m->analog[(reg >> 2) & 15];
	if (!word || (value & ~mask)) {
		m->violation = 12;
		return -EINVAL;
	}
	if (err || m->ops == m->ignore)
		return err;
	*word = (*word & ~mask) | value;
	if (reg == UF_I2C_CMD && (value & 1))
		transfer(m);
	if (reg == UF_SDS0)
		m->reset = value == 8 ? 0x100 : 0;
	if (reg == UF_RESET) {
		m->reset = value ? 1 : 0x100;
		m->mac_resets += value;
	}
	if (reg == UF_RX_SDS_RST) {
		m->sds_resets++;
		if (m->clears_force)
			m->force = 0;
	}
	watch(m);
	return 0;
}

static int bank(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct model *m = ctx;

	if (step(m))
		return -EIO;
	*dir = m->dir;
	*data = level(m);
	return 0;
}

static int bank_write(void *ctx, int data, unsigned int value)
{
	struct model *m = ctx;

	if (step(m))
		return -EIO;
	if (m->ops == m->ignore)
		return 0;
	*(data ? &m->latch : &m->dir) = value;
	watch(m);
	return 0;
}

static void quiet(void *ctx) { (void)ctx; }
static void waits(void *ctx, unsigned int ms) { ((struct model *)ctx)->waited += ms; }
static int lane_wait(void *ctx) { return ++((struct model *)ctx)->waited > 10000 ? -ETIMEDOUT : 0; }

static const struct uf_rx_ops ops = {
	{ { rd, up, bank, quiet }, bank_write, quiet, waits }, { rd, up, quiet, lane_wait }
};

static int restored(const struct model *m)
{
	return m->route == ROUTE && m->mode == MODE && m->config == CONFIG &&
	       m->dir == 0x100 && (m->latch & 4) && m->lane == 0x1f && m->force == 1;
}

/* Stopped, or still holding GPIO 2 high with the failure reported. */
static int safe(const struct model *m, const struct uf_rx_report *r)
{
	return !m->violation && !m->lit && (restored(m) || !r->touched || r->step == UF_RX_RUNNING ||
	       (r->stop_error && r->step == UF_RX_STOPPED));
}

static int stopped(struct model m, int expected, enum uf_rx_step at)
{
	struct uf_rx_report r;
	int err = uf_rx_begin(&m, &ops, &profile, &r);

	CHECK(err == expected && r.failed_at == at && r.step == UF_RX_STOPPED);
	CHECK(!m.violation && !m.lit && !r.stop_error && restored(&m));
	return 0;
}

static int refused(struct model m, int expected)
{
	struct model old = m;
	struct uf_rx_report r;

	CHECK(uf_rx_begin(&m, &ops, &profile, &r) == expected && !r.touched && r.step == UF_RX_CHECK);
	m.ops = old.ops;
	CHECK(!memcmp(&m, &old, sizeof(m)));
	return 0;
}

static int test_power(void)
{
	struct uf_rx_profile p = { .zero = 330000, .slope = 8192, .square = 0, .offset = 0 };

	/* 165 mV over zero is 330000: 100 * 3300 * 1. */
	CHECK(uf_rx_power(&p, 495000) == 330000 && !uf_rx_power(&p, 330000) && !uf_rx_power(&p, 1));
	CHECK(uf_rx_power(&p, 331000) == 2000);
	p.offset = (unsigned int)-4096;
	CHECK(uf_rx_power(&p, 331000) == 1000 && !uf_rx_power(&p, 330400));
	p.offset = 0;
	p.square = 1U << 30;	/* (200 * 200 / 1000) * 100 = 4000 */
	CHECK(uf_rx_power(&p, 331000) == 6000);
	p.square = -(1U << 30);
	CHECK(!uf_rx_power(&p, 331000));
	return 0;
}

int main(void)
{
	struct uf_rx_report r;
	struct model m;
	unsigned int i, total, begin, held = 0, faults = 0, lost = 0;

	/* A hostile profile: it asks for laser enables, currents and polarity. */
	memset(profile.a4, 0xff, sizeof(profile.a4));
	for (i = 0; i < UF_RX_BIASES; i++)
		profile.bias[i] = 40 + i;
	profile.user[0] = 3;
	profile.user[2] = 0x44;
	profile.zero = 330000;
	profile.slope = 8192;
	CHECK(!test_power());

	m = board();
	CHECK(!uf_rx_begin(&m, &ops, &profile, &r) && r.step == UF_RX_RUNNING && !m.violation && !m.lit);
	begin = m.ops;
	/* The write path itself refuses anything that could allow light. */
	for (i = 0; i < 256; i++) {
		CHECK(!uf_rx_forbidden(0x254, i) == (i == 0x81 || i == 0xc1));
		CHECK(!uf_rx_forbidden(0x25e, i) == !(i & 4) && !uf_rx_forbidden(0x253, i) == !!(i & 4));
		CHECK(uf_rx_forbidden(0x236, i) && uf_rx_forbidden(0x237, i) && uf_rx_forbidden(0x255, i));
	}
	CHECK(uf_rx_put(&m, &ops, 0x254, 0x8d) == -EPERM && uf_rx_put(&m, &ops, 0x100, 0) == -EPERM);
	CHECK(uf_rx_put(&m, &ops, 0x264, 0x100) == -EPERM && m.ops == begin);
	CHECK(m.lane == 8 && m.mac_resets == 1 && !m.sds_resets && m.dig02 == 0x900 && m.dig03 == 0x20);
	CHECK(m.reg[0][0x54] == 0xc1 && !(m.reg[0][0x5e] & 4) && m.reg[0][0x64] == 40 + 310 - 233);
	CHECK(!m.reg[0][0x36] && !m.reg[0][0x37] && !m.reg[0][0x55] && (m.reg[0][0x53] & 0xc) == 4);
	CHECK(m.reg[0][0x5b] == 3 && m.reg[0][0x69] == 0x10 && m.reg[0][0x6a] == 0x44);
	CHECK(r.ready && r.link_before == 8 && m.dig1d == 0x18000 && (m.los & 0x1f) == 3);
	CHECK(!strcmp(uf_rx_verdict(&r), "unknown"));
	CHECK(!uf_rx_watch(&m, &ops, &profile, &r) && !uf_rx_watch(&m, &ops, &profile, &r));
	/* 150000 counts are 495 mV, 165 mV over zero. */
	CHECK(r.now.microvolt == 495000 && r.now.nanowatt == 330000 && r.best_nw == 330000);
	CHECK(!strcmp(uf_rx_verdict(&r), "receiving") && r.locked == 1 && r.now.kelvin == 310);
	CHECK(m.bias_written == 1);
	m.temperature = 313;
	CHECK(!uf_rx_watch(&m, &ops, &profile, &r) && m.bias_written == 2 && r.bias_kelvin == 313);
	total = m.ops;
	m.light = 0;
	CHECK(!uf_rx_watch(&m, &ops, &profile, &r) && !strcmp(uf_rx_verdict(&r), "no-light") && !r.now.nanowatt);
	/* Raw readings tell a dark receiver from one that cannot measure. */
	CHECK(r.now.readings == 2 && r.now.adc[0] == 101000 && r.now.adc[1] == 1000 && r.now.adc[2] == 1001000);
	CHECK(r.now.adc[3] == 501000 && r.now.adc[4] == 101000);
	CHECK(uf_rx_los(&m, &ops, &r, 0) == -EALREADY && !uf_rx_los(&m, &ops, &r, 1) && !(m.los & 0x1f));
	CHECK(!uf_rx_watch(&m, &ops, &profile, &r) && !strcmp(uf_rx_verdict(&r), "no-frames-ignoring-los"));
	CHECK(uf_rx_los(&m, &ops, &r, 1) == -EALREADY && !uf_rx_los(&m, &ops, &r, 0) && (m.los & 0x1f) == 3);
	m.light = 1; m.frames = 0;
	CHECK(!uf_rx_watch(&m, &ops, &profile, &r) && !strcmp(uf_rx_verdict(&r), "light-no-frames"));
	m.clears_force = 1;
	CHECK(!uf_rx_relock(&m, &ops, &r) && r.step == UF_RX_RUNNING && m.sds_resets == 1);
	CHECK(m.force == 1 && m.mac_resets == 2 && m.dig00 == 0xf20 && !m.violation);
	CHECK(uf_rx_relock(&m, &ops, &r) == -EALREADY && m.sds_resets == 1);
	CHECK(!uf_rx_stop(&m, &ops, &r) && restored(&m) && !m.violation && r.link_after == 8);
	CHECK(!strcmp(uf_rx_verdict(&r), "unknown") && uf_rx_relock(&m, &ops, &r) == -EALREADY);
	CHECK(uf_rx_los(&m, &ops, &r, 1) == -EALREADY);

	/* The block is lost or the chip reports a transmitter while running. */
	for (i = 0; i < 4; i++) {
		m = board();
		CHECK(!uf_rx_begin(&m, &ops, &profile, &r));
		if (i == 0) m.loses_pin = 1;
		if (i == 1) m.reg[1][0xc2] |= 0x10;
		if (i == 2) { m.wakes = 1; m.reg[0][0x54] |= 8; }
		if (i == 3) m.temperature = 400;
		CHECK(uf_rx_watch(&m, &ops, &profile, &r) < 0 && r.failed_at == UF_RX_RUNNING);
		CHECK(restored(&m) && r.step == UF_RX_STOPPED && !m.violation);
	}

	/* A failed switch of the signal input stops the test like any other error. */
	for (i = 1; i < 12; i++) {
		m = board();
		CHECK(!uf_rx_begin(&m, &ops, &profile, &r));
		m.fail = m.ops + i;
		if (uf_rx_los(&m, &ops, &r, 1))
			CHECK(r.step == UF_RX_STOPPED && restored(&m));
		CHECK(safe(&m, &r));
	}
	/* Refused before the first write. */
	m = board(); m.dir |= 4; CHECK(!refused(m, -EPERM));
	m = board(); m.dir |= 0x10; CHECK(!refused(m, -EPERM));
	m = board(); m.dir |= PIN; CHECK(!refused(m, -EBUSY));
	m = board(); m.route |= 1; CHECK(!refused(m, -EBUSY));
	m = board(); m.lane = 8; CHECK(!refused(m, -EPROTO));
	m = board(); m.force = 0; CHECK(!refused(m, -EPERM));
	m = board(); m.dig18 = 1U << 12; CHECK(!refused(m, -EPERM));
	m = board(); m.irq = 1; CHECK(!refused(m, -EBUSY));

	/* Stopped before the lane starts. */
	m = board(); m.absent = 1; CHECK(!stopped(m, -ENXIO, UF_RX_CHIP));
	m = board(); m.version = 1; CHECK(!stopped(m, -ENODEV, UF_RX_CHIP));
	m = board(); m.loses_pin = 1; CHECK(!stopped(m, -EPERM, UF_RX_CHIP));
	m = board(); m.reg[0][0x5e] = 4; CHECK(!stopped(m, -EPERM, UF_RX_CHIP));
	m = board(); m.temperature = 250; CHECK(!stopped(m, -ERANGE, UF_RX_OPTICS));
	m = board(); m.temperature = 380; CHECK(!stopped(m, -ERANGE, UF_RX_OPTICS));
	for (i = 1; i < UF_RX_A4; i += 9) {
		m = board(); m.wakes = i;	/* The laser enable rises after a write */
		if (!uf_rx_forbidden(0x200 + i, 0xff) && i != 0x64)
			CHECK(!stopped(m, -EPERM, UF_RX_OPTICS));
	}
	/* Only an attempted reset can cut its own acknowledgement. */
	m = board(); m.nack_reset_read = 1; CHECK(!stopped(m, -ENXIO, UF_RX_OPTICS));
	m = board(); m.nack_reset = 1;
	CHECK(!uf_rx_begin(&m, &ops, &profile, &r) && r.step == UF_RX_RUNNING && !m.violation);

	/* One failed or lost access at every point of the start and three samples. */
	for (i = 1; i <= total; i++) {
		m = board(); m.fail = i;
		if (!uf_rx_begin(&m, &ops, &profile, &r) &&
		    !uf_rx_watch(&m, &ops, &profile, &r) && !uf_rx_watch(&m, &ops, &profile, &r)) {
			m.temperature = 313;
			uf_rx_watch(&m, &ops, &profile, &r);
		}
		CHECK(m.ops >= i && safe(&m, &r));
		CHECK(i > begin || r.error == -EIO || r.error == -EPERM);
		held += r.stop_error != 0;
		faults++;
		m = board(); m.ignore = i;
		if (!uf_rx_begin(&m, &ops, &profile, &r) &&
		    !uf_rx_watch(&m, &ops, &profile, &r) && !uf_rx_watch(&m, &ops, &profile, &r)) {
			m.temperature = 313;
			uf_rx_watch(&m, &ops, &profile, &r);
		}
		CHECK(m.ops >= i && safe(&m, &r));
		lost++;
	}
	/* A failed access while stopping keeps GPIO 2 driven high. */
	for (i = 1; i < 60; i++) {
		m = board();
		CHECK(!uf_rx_begin(&m, &ops, &profile, &r));
		m.fail = m.ops + i;
		uf_rx_stop(&m, &ops, &r);
		CHECK(safe(&m, &r) && (level(&m) & 4));
	}
	CHECK(!held);
	printf("UF RECEIVE SIM ONLY: accesses=%u faults=%u ignored=%u OK\n", total, faults, lost);
	return 0;
}
