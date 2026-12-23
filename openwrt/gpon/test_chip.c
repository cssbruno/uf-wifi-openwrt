// SPDX-License-Identifier: GPL-2.0-only
/* Host-only model for the GPIO 30 and RTL8290 ID test. No device access. */
#include <stdio.h>
#include <string.h>
#include "rtl9607c_chip.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define ROUTE  0x81000300U
#define MODE   0x00000068U
#define CONFIG 0x00000055U
#define PIN    UF_CHIP_PIN
#define LASER  0x14U

enum { ALWAYS, NEEDS_30, ABSENT, STUCK, WRONG, FLIPS };

struct model {
	unsigned int route, dir, latch, pads, mode, config, cmd, adr, rd, lane, reset, force;
	unsigned int ops, fail, ignore, drop, polls, transfers, driven_ms, id2;
	int chip, violation, driven_low;
};

static struct model board(int chip)
{
	return (struct model){ .route = ROUTE, .dir = 0x100, .latch = 0x40, .pads = LASER,
			       .mode = MODE, .config = CONFIG, .lane = 0x1f, .force = 1, .chip = chip };
}

static unsigned int level(const struct model *m)
{
	unsigned int pads = m->pads;

	if (m->drop && m->ops >= m->drop && (m->dir & PIN))
		pads &= ~4U;
	return (m->latch & m->dir) | (pads & ~m->dir);
}

static void watch(struct model *m)
{
	if (m->dir & LASER)
		m->violation = 1;
	if ((m->dir & PIN) && !(m->latch & PIN))
		m->driven_low = 1;
}

static int step(struct model *m)
{
	return ++m->ops == m->fail ? -EIO : 0;
}

static int rd(void *ctx, unsigned int reg, unsigned int *v)
{
	struct model *m = ctx;

	if (step(m))
		return -EIO;
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = m->lane; break;
	case UF_RESET: *v = m->reset; break;
	case UF_FORCE_BEN: *v = m->force; break;
	case UF_DIG02: *v = 0xd00; break;
	case UF_DIG03: *v = 0x40; break;
	case UF_DIG18: *v = 0; break;
	case UF_PIN_ROUTE: *v = m->route; break;
	case UF_IO_MODE: *v = m->mode; break;
	case UF_I2C_CONFIG: *v = m->config; break;
	case UF_I2C_ADR: *v = m->adr; break;
	case UF_I2C_CMD: *v = m->cmd; break;
	case UF_I2C_RD: *v = m->rd; break;
	default: m->violation = 1; return -EINVAL;
	}
	return 0;
}

static void transfer(struct model *m)
{
	int up = (m->dir & m->latch & m->route & PIN) != 0;

	m->transfers++;
	if ((m->config & UF_I2C_FIELDS) != UF_I2C_SETUP || !(m->mode & UF_I2C_MUX) ||
	    (m->adr != 0x90 && m->adr != 0x91 && m->adr != 0x94))
		m->violation = 1;
	m->cmd &= ~(UF_I2C_GO | UF_I2C_FAIL);
	if (m->chip == STUCK)
		m->cmd |= UF_I2C_BUSY;
	else if (m->chip == ABSENT || (m->chip == NEEDS_30 && !up))
		m->cmd |= UF_I2C_FAIL;
	else
		m->rd = 0xabcd00 | (m->chip == WRONG ? 0x11 : m->adr == 0x90 ? 0x82 :
				    m->adr == 0x91 ? 0x90 : m->id2);
	if (m->chip == FLIPS)
		m->rd ^= m->transfers & 1;
}

static int up(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct model *m = ctx;
	unsigned int *word = NULL;
	int err = step(m);

	if (reg == UF_PIN_ROUTE && mask == PIN)
		word = &m->route;
	else if (reg == UF_IO_MODE && mask == UF_I2C_MUX)
		word = &m->mode;
	else if (reg == UF_I2C_CONFIG && mask == UF_I2C_FIELDS)
		word = &m->config;
	else if (reg == UF_I2C_ADR && mask == ~0U)
		word = &m->adr;
	else if (reg == UF_I2C_CMD && mask == 3 && value <= 1)
		word = &m->cmd;
	if (!word || (value & ~mask)) {
		m->violation = 1;
		return -EINVAL;
	}
	/* A failed or ignored write leaves the register unchanged. */
	if (err || m->ops == m->ignore)
		return err;
	*word = (*word & ~mask) | value;
	if (reg == UF_I2C_CMD && value)
		transfer(m);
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

static void quiet(void *ctx) { ((struct model *)ctx)->polls++; }
static void waits(void *ctx, unsigned int ms)
{
	struct model *m = ctx;

	if (m->dir & PIN)
		m->driven_ms += ms;
}

static const struct uf_chip_ops ops = {
	{ rd, up, bank, quiet }, bank_write, quiet, waits
};

static int restored(const struct model *m)
{
	return m->route == ROUTE && m->mode == MODE && m->config == CONFIG && m->dir == 0x100;
}

static int refused(struct model m, int expected)
{
	struct uf_chip_report r;
	struct model old = m;

	CHECK(uf_chip_run(&m, &ops, &r) == expected && !r.touched && !r.driven && !m.transfers);
	m.ops = old.ops;
	CHECK(!memcmp(&m, &old, sizeof(m)));
	CHECK(!strcmp(uf_chip_name(&r.phase[1]), "not-asked"));
	return 0;
}

static int expect(int chip, unsigned int id2, const char *a, const char *b, const char *c)
{
	struct model m = board(chip);
	struct uf_chip_report r;

	m.id2 = id2;
	CHECK(!uf_chip_run(&m, &ops, &r) && r.driven && restored(&m) && !m.violation && !m.driven_low);
	CHECK(!(m.latch & PIN) && (m.latch & LASER) == LASER && m.driven_ms == UF_CHIP_UP_MS);
	CHECK(r.rest_low && !r.rest_high);
	CHECK(!strcmp(uf_chip_name(&r.phase[0]), a) && !strcmp(uf_chip_name(&r.phase[1]), b) &&
	      !strcmp(uf_chip_name(&r.phase[2]), c));
	return 0;
}

int main(void)
{
	struct uf_chip_report r;
	struct model m;
	unsigned int i, total, faults = 0, bad = 0, drops = 0, lows = 0;

	CHECK(!expect(NEEDS_30, 0, "no-answer", "RTL8290", "no-answer"));
	CHECK(!expect(NEEDS_30, 1, "no-answer", "RTL8290B", "no-answer"));
	CHECK(!expect(ALWAYS, 0x50, "RTL8290", "RTL8290", "RTL8290"));
	CHECK(!expect(ALWAYS, 2, "unexpected-id", "unexpected-id", "unexpected-id"));
	CHECK(!expect(ABSENT, 0, "no-answer", "no-answer", "no-answer"));
	CHECK(!expect(WRONG, 0, "unexpected-id", "unexpected-id", "unexpected-id"));
	CHECK(!expect(STUCK, 0, "bus-stuck", "bus-stuck", "bus-stuck"));
	CHECK(!expect(FLIPS, 0, "unstable", "unstable", "unstable"));

	for (i = 0; i < 32; i++) {
		if (!((LASER | PIN) >> i & 1))
			continue;
		m = board(ALWAYS); m.dir |= 1U << i;
		CHECK(!refused(m, i == 30 ? -EBUSY : -EPERM));
		m = board(ALWAYS); m.route |= 1U << i;
		CHECK(!refused(m, -EBUSY));
		if (i != 30) {
			m = board(ALWAYS); m.pads &= ~(1U << i);
			CHECK(!refused(m, -EPERM));
		}
	}
	m = board(ALWAYS); m.route |= 1; CHECK(!refused(m, -EBUSY));
	m = board(ALWAYS); m.route |= 2; CHECK(!refused(m, -EBUSY));
	m = board(ALWAYS); m.cmd = UF_I2C_BUSY; CHECK(!refused(m, -EBUSY));
	m = board(ALWAYS); m.lane = 8; CHECK(!refused(m, -EBUSY));
	m = board(ALWAYS); m.reset = 1; CHECK(!refused(m, -EBUSY));
	m = board(ALWAYS); m.force = 0; CHECK(!refused(m, -EPERM));
	m = board(ALWAYS); m.force = 3; CHECK(!refused(m, -EPERM));

	m = board(NEEDS_30);
	CHECK(!uf_chip_run(&m, &ops, &r));
	total = m.ops;
	/* One failed access, one ignored write and one laser pin drop at every step. */
	for (i = 1; i <= total; i++) {
		m = board(NEEDS_30); m.fail = i;
		CHECK(uf_chip_run(&m, &ops, &r) < 0 && !m.violation && !m.driven_low);
		CHECK(restored(&m) || r.restore_error);
		faults++;
		m = board(NEEDS_30); m.ignore = i;
		uf_chip_run(&m, &ops, &r);
		CHECK(!m.violation && (restored(&m) || r.restore_error));
		/* An input hides its latch. A lost latch write must stop the test at once. */
		CHECK(!m.driven_low || (r.error == -EIO && !m.driven_ms && !r.phase[1].done));
		lows += m.driven_low;
		bad++;
		m = board(NEEDS_30); m.drop = i;
		uf_chip_run(&m, &ops, &r);
		CHECK(!m.violation && restored(&m) && !r.restore_error);
		CHECK(!r.driven || !r.phase[1].done || r.error || m.driven_ms == UF_CHIP_UP_MS);
		if (r.error) {
			CHECK(r.error == -EPERM && !r.phase[2].done);
			drops++;
		}
	}
	CHECK(drops > 20 && lows == 1);
	printf("UF CHIP SIM ONLY: accesses=%u faults=%u ignored=%u laser-drops=%u OK\n",
	       total, faults, bad, drops);
	return 0;
}
