// SPDX-License-Identifier: GPL-2.0-only
/* Host-only model for the GPIO 2 pulse test, on the board model of test_chip.c. */
#include "rtl9607c_txdis.h"
#define main chip_main
#include "test_chip.c"
#undef main

/* One settle, then four or five short I2C readings. */
#define LOW_LIMIT 5U

static struct model linked(int link)
{
	struct model m = board(NEEDS_30);

	m.allow = 4;
	m.linked = link;
	m.status = 0xd8;
	m.bank2[0] = 0x81;
	m.bank3 = 0x80;
	return m;
}

static int safe(const struct model *m)
{
	/* Never left low, and GPIO 4 never driven (the model flags that). */
	return !m->violation && !low(m) && !(m->dir & 0x10);
}

static int clean(const struct model *m)
{
	/* A run that stops before any data write leaves the original latches.
	 * A leftover GPIO 30 latch has no effect: restored() requires an input.
	 */
	return safe(m) && restored(m) && (m->latch == 0x40 || (m->latch & LASER) == LASER);
}

static int stops(struct model m, int refused, const char *name)
{
	struct uf_txdis_report r;
	int err = uf_txdis_run(&m, &ops, &r);

	CHECK(clean(&m) && r.refused == (unsigned int)refused && !strcmp(uf_txdis_link(&r), name));
	CHECK(refused ? !err && !m.low_ops && !r.pulsed : err && m.low_transfers <= LOW_LIMIT);
	return 0;
}

int main(void)
{
	struct uf_txdis_report r;
	struct model m;
	unsigned int i, total, faults = 0, lost = 0, drops = 0, stuck = 0, pulses = 0;

	m = linked(1);
	CHECK(!uf_txdis_run(&m, &ops, &r) && clean(&m) && r.pulsed && !r.release_error);
	CHECK(!strcmp(uf_txdis_link(&r), "connected") && m.low_transfers == 4);
	CHECK(r.view[0].pin && !r.view[1].pin && r.view[2].pin && r.view[3].pin);
	total = m.ops;
	m = linked(0);
	CHECK(!uf_txdis_run(&m, &ops, &r) && clean(&m) && !strcmp(uf_txdis_link(&r), "not-seen"));

	/* Refuse the pulse unless the chip is blocked with both enables off. */
	m = linked(1); m.bank2[0] = 0x85; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.bank2[0] = 0x89; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.bank2[0] = 0x83; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.bank2[1] = 4; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.bank3 = 0x90; CHECK(!stops(m, 1, "refused"));
	m = linked(0); m.status = 0xd0; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.chip = ABSENT; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.chip = STUCK; CHECK(!stops(m, 1, "refused"));
	m = linked(1); m.chip = WRONG; CHECK(!stops(m, 1, "refused"));
	/* The chip reacts to the pulse: raise the pin and stop. */
	m = linked(1); m.wakes = 1; CHECK(!stops(m, 0, "unknown"));
	m = linked(1); m.lights = 1; CHECK(!stops(m, 0, "unknown"));

	for (i = 1; i <= total; i++) {
		m = linked(1); m.fail = i;
		CHECK(uf_txdis_run(&m, &ops, &r) < 0 && safe(&m) && m.low_transfers <= LOW_LIMIT);
		CHECK(clean(&m) || r.chip.restore_error || r.release_error);
		CHECK(!r.pulsed || (m.latch & 4) || r.release_error);
		CHECK(!strcmp(uf_txdis_link(&r), "unknown"));
		pulses += r.pulsed;
		faults++;
		m = linked(1); m.ignore = i;
		uf_txdis_run(&m, &ops, &r);
		CHECK(safe(&m) && m.low_transfers <= LOW_LIMIT);
		CHECK(clean(&m) || r.chip.error || r.chip.restore_error || r.release_error);
		/* A lost "high" write before the output opens is caught by the next check. */
		CHECK(r.pulsed || !m.low_transfers);
		lost++;
		m = linked(1); m.drop = i;
		uf_txdis_run(&m, &ops, &r);
		CHECK(safe(&m) && restored(&m));
		drops += r.chip.error == -EPERM || r.chip.error == -EIO;
		stuck += !!r.release_error;
	}
	CHECK(pulses > 20 && drops > 20 && !stuck);
	printf("UF TXDIS SIM ONLY: accesses=%u faults=%u ignored=%u low-transfers=4 OK\n", total, faults, lost);
	return 0;
}
