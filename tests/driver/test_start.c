// SPDX-License-Identifier: GPL-2.0-only
/* The laser chip driver against a chip in memory. With the argument
 * "trace" it reads a 1600-byte profile and the status values from standard
 * input and prints every access, for check_start.py. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "calibration_types.h"
#include "rtl8290_start.h"

static struct {
	struct uf_ldd l;
	struct uf_europa p;
	unsigned char reg[4][256];	/* 0x50, 0x51, 0x54, 0x55 */
	unsigned int calls, fail, guards, refuse, waited, puts, on, offsets, heat;
	bool held, trace, stuck;
	bool project_fault2;
	unsigned char fault2_read, fault2_write;
	int error;
} lab;

static unsigned char *cell(unsigned int dev, unsigned int reg)
{
	assert(reg < 256 && (dev == 0x50 || dev == 0x51 || dev == 0x54 || dev == 0x55));
	return &lab.reg[dev - (dev < 0x54 ? 0x50 : 0x52)][reg];
}

static void defaults(void)
{
	/* As read on the board with no profile loaded. */
	*cell(0x54, 0x54) = 0x81;
	*cell(0x54, 0x5e) = 0;
	*cell(0x55, 0x83) = 0xd0;
	*cell(0x55, 0x01) = 0xea;
	*cell(0x55, 0x99) = 0;
}

static int get(void *ctx, unsigned int dev, unsigned int reg, unsigned char *value)
{
	assert(ctx == &lab);
	if (++lab.calls == lab.fail)
		return lab.error;
	*value = *cell(dev, reg);
	if (!lab.trace && dev == 0x55 && reg == 0x83)
		*value = (*value & ~8) | (lab.held ? 8 : 0);
	/* The same noise as in check_start.py. */
	if (lab.trace && dev == 0x55 && reg == 0x1d)
		*value = 37 * lab.offsets++ % 251;
	if (lab.trace && dev == 0x55 && reg == 0x02)
		*value += lab.heat++ % 7 ? 0 : 20;
	return 0;
}

static int put(void *ctx, unsigned int dev, unsigned int reg, unsigned char value)
{
	assert(ctx == &lab);
	if (++lab.calls == lab.fail)
		return lab.error;
	if (lab.trace)
		printf("W %02x %02x %02x\n", dev, reg, value);
	/* The board has seen TX_DIS obeyed in this mode only. The laser may be
	 * enabled only by the start-up, and only while the pin blocks it. */
	if (dev == 0x54 && reg == 0x54) {
		assert((value & 3) == 1);
		if (value & 0x0c && !(*cell(0x54, 0x54) & 0x0c)) {
			assert(lab.held && lab.guards);
			lab.on++;
		}
	}
	if (dev == 0x54 && reg == 0x53)
		assert(value & 4);
	if (dev == 0x54 && reg == 0x5e)
		assert(!(value & 4));
	assert(dev != 0x50 || reg < 0x80);
	assert(dev != 0x51 || reg < 0x60);
	*cell(dev, reg) = value;
	if (lab.project_fault2 && dev == 0x54 && reg == 0x63) {
		lab.fault2_write = value;
		*cell(dev, reg) = lab.fault2_read;
	}
	lab.puts++;
	if (dev == 0x55 && reg == 0x99 && !lab.stuck && !lab.trace) {
		memset(lab.reg[2], 0, 256);
		defaults();
		/* The reset takes its own acknowledge with it. */
		return -ENXIO;
	}
	return 0;
}

static void wait(void *ctx, unsigned int us)
{
	assert(ctx == &lab && us);
	lab.waited += us;
	if (lab.trace)
		printf("D %u\n", us);
}

static int guard(void *ctx)
{
	assert(ctx == &lab);
	return ++lab.guards == lab.refuse ? -ETIMEDOUT : 0;
}

static const struct uf_ldd_ops ops = { .read = get, .write = put, .wait = wait, .check = guard };

static void setup(void)
{
	unsigned int i;

	memset(&lab, 0, sizeof(lab));
	lab.l = (struct uf_ldd){ .ops = &ops, .ctx = &lab };
	lab.held = true;
	lab.error = -EIO;
	defaults();
	*cell(0x55, 0x82) = 4;
	*cell(0x55, 0x1e) = 0x80;
	*cell(0x55, 0x1d) = 0x35;
	*cell(0x55, 0x02) = 149;	/* 298 K */
	*cell(0x55, 0x20) = *cell(0x55, 0x21) = 0x30;
	for (i = 0; i < 256; i++) {
		lab.p.a0[i] = 3 * i;
		lab.p.a2[i] = 5 * i + 1;
	}
	for (i = 0; i < 125; i++)
		lab.p.a4[i] = 0x9b;	/* Laser enables on, 8051 running */
	lab.p.a4[0x5e] = 1;
	lab.p.p0 = 40;
	lab.p.p1 = 160;
	lab.p.pavg = 100;
	for (i = 0; i < 151; i++) {
		lab.p.laser[2 * i] = i + 1;
		lab.p.laser[2 * i + 1] = i + 2;
		lab.p.apd[i] = i + 3;
	}
}

static int load(void)
{
	static const unsigned int size[] = { 256, 256, 125, 3 };
	unsigned int part, i;
	int err = uf_ldd_begin(&lab.l, &lab.p);

	for (part = 0; !err && part < 4; part++)
		for (i = 0; !err && i < size[part]; i++)
			err = uf_ldd_load(&lab.l, part, i);
	return err;
}

static int check(void)
{
	static const unsigned int size[] = { 256, 256, 125, 3 };
	const unsigned char *bank[] = { lab.p.a0, lab.p.a2, lab.p.a4, &lab.p.p0 };
	unsigned int part, i;
	unsigned char v;
	int err = 0;

	for (part = 0; !err && part < 4; part++)
		for (i = 0; !err && i < size[part]; i++) {
			v = ~bank[part][i];
			err = uf_ldd_verify(&lab.l, part, i, &v);
			assert(err || v == bank[part][i]);
		}
	return err;
}

static int whole(void)
{
	int err = load();

	if (!err)
		err = check();
	if (!err)
		err = uf_ldd_start(&lab.l);
	if (!err)
		err = check();
	return err;
}

static void test_flow(void)
{
	unsigned int i;

	setup();
	assert(uf_ldd_start(&lab.l) == -EPERM && uf_ldd_track(&lab.l) == -EPERM);
	assert(uf_ldd_steering(&lab.l) == -EPERM && uf_ldd_integration(&lab.l) == -EPERM);
	assert(uf_ldd_load(&lab.l, UF_EU_A4, 0) == -EPERM);
	assert(!load() && lab.l.loaded);
	lab.fail = lab.calls + 1;
	assert(uf_ldd_load(&lab.l, UF_EU_POWER, 2) == -EIO && !lab.l.loaded);
	setup();
	assert(!load() && !lab.on && !uf_ldd_witness(&lab.l, UF_LDD_IS_OFF));
	assert(*cell(0x54, 0x54) == 0x91 && *cell(0x54, 0x53) == 0x9f);
	assert(*cell(0x54, 0x3a) == 40 && *cell(0x54, 0x3b) == 160 && *cell(0x54, 0x3d) == 100);
	assert(!check() && !uf_ldd_start(&lab.l) && lab.on == 1 && !check());
	assert(uf_ldd_start(&lab.l) == -EPERM && uf_ldd_load(&lab.l, UF_EU_A4, 0) == -EPERM);
	assert(*cell(0x54, 0x54) == 0x4d && *cell(0x54, 0x36) == 66 && *cell(0x54, 0x37) == 67 &&
	       *cell(0x54, 0x64) == 68 && *cell(0x54, 0x3f) == 0xb5);
	assert(lab.waited > 380000 && lab.waited < 500000);
	/* Blocked and open are never mistaken for each other. */
	assert(!uf_ldd_witness(&lab.l, UF_LDD_IS_BLOCKED));
	assert(uf_ldd_witness(&lab.l, UF_LDD_IS_OPEN) == -ENOLINK);
	assert(uf_ldd_witness(&lab.l, UF_LDD_IS_OFF) == -EPERM);
	*cell(0x55, 0xc2) = 0x10;
	assert(uf_ldd_witness(&lab.l, UF_LDD_IS_BLOCKED) == -EPERM);
	lab.held = false;
	assert(!uf_ldd_witness(&lab.l, UF_LDD_IS_OPEN));
	assert(uf_ldd_witness(&lab.l, UF_LDD_IS_BLOCKED) == -ENOLINK);
	for (i = 0; i < 8; i++) {
		*cell(0x55, 0x89) = 1U << i;
		assert(uf_ldd_witness(&lab.l, UF_LDD_IS_OPEN) == (i == 3 || i == 5 ? -EIO : 0));
	}
	*cell(0x55, 0x89) = *cell(0x55, 0xc2) = 0;
	/* Both loops, once each. */
	assert(!uf_ldd_integration(&lab.l) && !uf_ldd_steering(&lab.l) && lab.l.steering);
	i = lab.calls;
	assert(!uf_ldd_steering(&lab.l) && lab.calls == i);
	assert(*cell(0x54, 0x3d) == (40 * 8 + 160 * 25) / 32 && *cell(0x54, 0x4a) == 0x09);
	/* A failed change of loop must invalidate the cached steering mode. */
	lab.fail = lab.calls + 2;
	assert(uf_ldd_integration(&lab.l) == -EIO && *cell(0x54, 0x44) == 0xf8);
	i = lab.puts;
	assert(!uf_ldd_steering(&lab.l) && lab.puts > i && *cell(0x54, 0x44) == 0x81);
	assert(!uf_ldd_integration(&lab.l) && !lab.l.steering && *cell(0x54, 0x4a) == 0x19);
	/* One degree is noise. The bias of the laser belongs to the loop. */
	*cell(0x55, 0x03) = 0x80;
	i = lab.puts;
	assert(!uf_ldd_track(&lab.l) && lab.puts == i);
	assert(lab.l.measured_dk == 2990 && lab.l.kelvin == 298);
	*cell(0x55, 0x02) = 150;
	assert(!uf_ldd_track(&lab.l) && lab.puts == i + 1 && *cell(0x54, 0x64) == 71);
	*cell(0x55, 0x02) = 100;
	assert(!uf_ldd_track(&lab.l) && *cell(0x54, 0x64) == lab.p.apd[0]);
	assert(!lab.l.measured_dk);
	*cell(0x55, 0x02) = 0xff;
	assert(!uf_ldd_track(&lab.l) && *cell(0x54, 0x64) == lab.p.apd[sizeof(lab.p.apd) - 1]);
	assert(!lab.l.measured_dk);
	lab.held = true;
	assert(!uf_ldd_stop(&lab.l) && !lab.l.started && !lab.l.loaded && !lab.l.profile);
	assert(!uf_ldd_witness(&lab.l, UF_LDD_IS_OFF) && lab.on == 1);
	/* A chip that ignores the shutdown is reported. */
	setup();
	assert(!whole());
	lab.stuck = true;
	*cell(0x55, 0xc2) = 0x10;
	assert(uf_ldd_stop(&lab.l) == -EPERM);
	/* The lowest currents of the factory. */
	setup();
	*cell(0x55, 0x20) = *cell(0x55, 0x21) = 1;
	assert(!whole() && !uf_ldd_steering(&lab.l));
	assert(*cell(0x54, 0x36) == 0x10 && *cell(0x54, 0x37) == 0x15 && *cell(0x54, 0x45) == 0x13);
}

static void test_fault2_readback(void)
{
	struct uf_ldd_ops board = ops;
	unsigned int i;

	board.uf_wifi_rev0 = true;
	for (i = 0; i < 256; i++) {
		setup();
		lab.l.ops = &board;
		lab.p.a4[0x63] = 0xff;
		lab.project_fault2 = true;
		lab.fault2_read = i;
		if (i == 0x07 || i == 0xff) {
			assert(!load() && !check() && !check());
			assert(lab.l.image[0x63] == i && lab.p.a4[0x63] == 0xff);
			/* Even a switch to the other form must fail on subsequent scans. */
			*cell(0x54, 0x63) ^= 0xf8;
			assert(check() == -EIO && lab.l.bad == 0x5463);
		} else {
			assert(load() == -EIO && !lab.l.loaded && lab.l.bad == 0x5463);
		}
		assert(lab.fault2_write == 0xff && !lab.on);
	}
	setup();
	lab.p.a4[0x63] = 0xff;
	lab.project_fault2 = true;
	lab.fault2_read = 7;
	assert(!load() && check() == -EIO && lab.l.bad == 0x5463);
	lab.l.ops = &board;
	lab.p.a4[0x63] = 0x0f;
	assert(!load() && check() == -EIO && lab.l.bad == 0x5463);
	lab.p.a4[0x63] = 0xff;
	lab.p.a4[0x62] = 0xff;
	assert(!load() && !check());
	*cell(0x54, 0x62) = 7;
	assert(check() == -EIO && lab.l.bad == 0x5462);
	for (i = 1; i <= 2; i++) {
		assert(!uf_ldd_begin(&lab.l, &lab.p));
		lab.fail = lab.calls + i;
		assert(uf_ldd_load(&lab.l, UF_EU_A4, 0x63) == -EIO);
		assert(lab.l.bad == 0x5463 && !lab.l.loaded && !lab.on);
	}
	lab.fail = 0;
	assert(!whole() && !check() && lab.l.started);
	*cell(0x54, 0x63) = 0xff;
	assert(check() == -EIO && lab.l.bad == 0x5463);
	assert(!uf_ldd_stop(&lab.l) && !lab.l.started);
}

static void test_faults(void)
{
	unsigned int i, calls, guards, n;

	setup();
	assert(!whole());
	calls = lab.calls;
	guards = lab.guards;
	for (i = 1; i <= calls; i++) {
		setup();
		lab.fail = i;
		lab.error = i % 2 ? -EIO : 1;	/* A driver may also return nonsense. */
		n = whole();
		/* Only the acknowledge of the reset itself may be missing. */
		assert(i == 2 || (n && !!lab.l.bad));
		assert(!lab.on || lab.held);
		assert(!uf_ldd_stop(&lab.l) && !(*cell(0x54, 0x54) & 0x0c));
	}
	for (i = 1; i <= guards; i++) {
		setup();
		lab.refuse = i;
		assert(whole() == -ETIMEDOUT && !lab.l.started);
	}
	for (i = 0; i < 125; i++) {
		setup();
		assert(!load() && !uf_ldd_start(&lab.l));
		*cell(0x54, i) ^= 0x20;
		assert(check() == -EIO && lab.l.bad == (0x5400 | i));
	}
	/* Bits that never come. */
	for (i = 0; i < 3; i++) {
		static const unsigned char reg[] = { 0x82, 0x1e };

		setup();
		if (i < 2)
			*cell(0x55, reg[i]) = 0;
		else
			lab.p.a4[0x5e] = 4;
		assert(whole() == (i < 2 ? -ETIMEDOUT : -EINVAL) && !lab.l.started);
		assert(i == 1 || !lab.on);
	}
	setup();
	lab.p.laser[301] = 0xff;
	assert(whole() == -EINVAL && !lab.puts);
	setup();
	lab.p.p0 = lab.p.p1 = 255;
	assert(whole() == -EINVAL && !lab.puts);
	/* Another mode of TX_DIS, and a pin that does not reach the chip. */
	setup();
	*cell(0x54, 0x54) = 0x83;
	assert(uf_ldd_witness(&lab.l, UF_LDD_IS_OFF) == -ENOLINK);
	lab.held = false;
	assert(whole() == -ENOLINK && !lab.on);
}

static int trace(void)
{
	unsigned char file[1600], pair[2];
	int err;

	setup();
	lab.trace = true;
	if (fread(file, sizeof(file), 1, stdin) != 1)
		return 2;
	while (fread(pair, 2, 1, stdin) == 1)
		*cell(0x55, pair[0]) = pair[1];
	*cell(0x55, 0x83) |= 8;
	memcpy(lab.p.a0, file, 256);
	memcpy(lab.p.a2, file + 256, 256);
	memcpy(lab.p.a4, file + 513, 125);
	lab.p.p0 = file[1346];
	lab.p.p1 = file[1347];
	lab.p.pavg = file[1348];
	memcpy(lab.p.laser, file + 1024, 302);
	memcpy(lab.p.apd, file + 768, 151);
	lab.p.dac = file[1349];
	lab.p.crossing = file[1370];
	lab.p.step = file[1385];
	memcpy(lab.p.rx, file + 1386, 2);
	err = load();
	puts("F start");
	if (!err)
		err = uf_ldd_start(&lab.l);
	puts("F steering");
	if (!err)
		err = uf_ldd_steering(&lab.l);
	puts("F integration");
	if (!err)
		err = uf_ldd_integration(&lab.l);
	printf("E %d %x\n", err, lab.l.bad);
	return 0;
}

int main(int argc, char **argv)
{
	if (argc > 1 && !strcmp(argv[1], "trace"))
		return trace();
	test_flow();
	test_fault2_readback();
	test_faults();
	puts("Laser chip: load, start, both loops, temperature, shutdown and every failed access checked.");
	return 0;
}
