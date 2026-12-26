// SPDX-License-Identifier: GPL-2.0-only
/* Host-only model for the input-only pin reading. No device access. */
#include <stdio.h>
#include <string.h>
#include "rtl9607c_pins.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)
#define ROUTE 0x81000300U	/* Unrelated routes that must survive */

struct model {
	unsigned int route, dir, data, lane, reset, force;
	unsigned int reads, banks, writes, settled;
	unsigned int fail_read, fail_bank, fail_write, ignore_write, flip_bank, dir_bank;
	int violation;
};

static struct model board(unsigned int data)
{
	return (struct model){ .route = ROUTE, .dir = 0x100, .data = data | 0x40, .lane = 0x1f, .force = 1 };
}

static int rd(void *ctx, unsigned int reg, unsigned int *v)
{
	struct model *m = ctx;

	if (++m->reads == m->fail_read)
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
	default: m->violation = 1; return -EINVAL;
	}
	return 0;
}

static int up(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct model *m = ctx;

	m->writes++;
	if (reg != UF_PIN_ROUTE || mask != 0x14 || (value && value != 0x14) || (m->dir & 0x14))
		m->violation = 1;
	if (m->writes != m->ignore_write)
		m->route = (m->route & ~mask) | value;
	return m->writes == m->fail_write ? -EIO : 0;
}

static int bank(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct model *m = ctx;

	if (m->writes == 1 && m->settled != m->banks)
		m->violation = 1;
	if (++m->banks == m->fail_bank)
		return -EIO;
	*dir = m->dir | (m->banks == m->dir_bank ? 4 : 0);
	*data = m->data ^ (m->banks == m->flip_bank ? 4 : 0);
	return 0;
}

static void settle(void *ctx)
{
	struct model *m = ctx;

	if (m->writes != 1 || m->settled + 1 != m->banks)
		m->violation = 1;
	m->settled++;
}

static const struct uf_pins_ops ops = { rd, up, bank, settle };

static int refused(struct model m, int expected)
{
	struct uf_pins_report r;

	CHECK(uf_pins_run(&m, &ops, &r) == expected && !m.writes && !r.touched && !m.violation);
	CHECK(!strcmp(uf_pins_level(&r, 2), "unknown"));
	return 0;
}

int main(void)
{
	static const char * const names[] = { "low", "high" };
	struct uf_pins_report r;
	struct model m;
	unsigned int i, reads, banks, faults = 0;

	for (i = 0; i < 4; i++) {
		m = board((i & 1) << 2 | (i >> 1) << 4);
		CHECK(!uf_pins_run(&m, &ops, &r) && m.writes == 2 && m.route == ROUTE && !m.violation);
		CHECK(m.settled == UF_PIN_SAMPLES);
		CHECK(!strcmp(uf_pins_level(&r, 2), names[i & 1]) && !strcmp(uf_pins_level(&r, 4), names[i >> 1]));
	}
	reads = m.reads;
	banks = m.banks;
	m = board(0); m.dir |= 4; CHECK(!refused(m, -EPERM));
	m = board(0); m.dir |= 16; CHECK(!refused(m, -EPERM));
	m = board(0); m.dir = ~0U; CHECK(!refused(m, -EIO));
	m = board(0); m.route |= 4; CHECK(!refused(m, -EBUSY));
	m = board(0); m.route |= 16; CHECK(!refused(m, -EBUSY));
	m = board(0); m.lane = 8; CHECK(!refused(m, -EBUSY));
	m = board(0); m.reset = 1; CHECK(!refused(m, -EBUSY));
	m = board(0); m.force = 0; CHECK(!refused(m, -EPERM));
	m = board(0); m.force = 3; CHECK(!refused(m, -EPERM));
	for (i = 1; i <= reads; i++, faults++) {
		m = board(0); m.fail_read = i;
		CHECK(uf_pins_run(&m, &ops, &r) == -EIO && m.route == ROUTE && !m.violation);
		CHECK(m.writes == 0 || m.writes == 2);
	}
	for (i = 1; i <= banks; i++, faults += 2) {
		m = board(0); m.fail_bank = i;
		CHECK(uf_pins_run(&m, &ops, &r) == -EIO && m.route == ROUTE && !m.violation);
		m = board(0); m.dir_bank = i;
		CHECK(uf_pins_run(&m, &ops, &r) == -EPERM && m.route == ROUTE && !m.violation);
	}
	for (i = 1; i <= 2; i++, faults += 2) {
		m = board(0); m.fail_write = i;
		CHECK(uf_pins_run(&m, &ops, &r) == -EIO && m.writes == 2 && m.route == ROUTE);
		CHECK(i == 1 || r.restore_error == -EIO);
		m = board(0); m.ignore_write = i;
		CHECK(uf_pins_run(&m, &ops, &r) < 0 && m.writes == 2 && (i == 1 || r.restore_error == -EIO));
	}
	m = board(0); m.flip_bank = 20;
	CHECK(!uf_pins_run(&m, &ops, &r) && !strcmp(uf_pins_level(&r, 2), "changing"));
	CHECK(!strcmp(uf_pins_level(&r, 4), "low"));
	printf("UF PINS SIM ONLY: writes=2 refusals=9 faults=%u OK\n", faults);
	return 0;
}
