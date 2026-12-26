// SPDX-License-Identifier: GPL-2.0-only
/* A start reads two readiness bytes twice, before and after the profile. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include "rtl8290_profile.h"

static struct {
	unsigned int asked, from, lost, guards, trip, step;
	int error;
	bool torn;
} lab;

static int inhibited(void *ctx) { assert(ctx == &lab); return ++lab.guards == lab.trip ? -EPERM : 0; }
static int supply(void *ctx) { assert(ctx == &lab); return 0; }
static int readback(void *ctx, enum uf_eu_part part, unsigned char *dst, unsigned int n)
{
	(void)ctx; (void)part; (void)dst; (void)n;
	assert(0);
	return -EIO;
}

/* The bytes always come in this order. A lost one is asked again. */
static int status(void *ctx, unsigned char reg)
{
	static const unsigned char order[] = { 0x83, 1, 1, 0x83 };

	assert(ctx == &lab && lab.step < 4 && reg == order[lab.step]);
	assert(lab.guards == lab.asked + 1);	/* the block, before each try */
	lab.asked++;
	if (lab.asked >= lab.from && lab.asked < lab.from + lab.lost)
		return lab.error;
	lab.step++;
	return (reg == 1 ? 0x80 : 0xc0) ^ (lab.torn && lab.step == 3);
}

static int ready(unsigned int from, unsigned int lost, int error, unsigned int trip)
{
	const struct uf_eu_target t = {
		.ctx = &lab, .inhibited = inhibited, .power_ctx = &lab, .power_ok = supply,
		.readback = readback, .read_status = status,
	};

	memset(&lab, 0, sizeof(lab));
	lab.from = from;
	lab.lost = lost;
	lab.error = error;
	lab.trip = trip;
	return uf_eu_power_on(&t);
}

int main(void)
{
	static const int errors[] = { -EIO, -ENXIO, -ETIMEDOUT, 256 };
	unsigned int from, lost, i, trip;

	assert(!ready(0, 0, 0, 0) && lab.asked == 4);
	assert(ready(1, 1, -EOPNOTSUPP, 0) == -EOPNOTSUPP && lab.asked == 1);
	for (i = 0; i < 4; i++)
		for (from = 1; from <= 4; from++) {
			const int want = errors[i] > 0 ? -EIO : errors[i];

			for (lost = 1; lost <= 4; lost++)
				assert(!ready(from, lost, errors[i], 0) && lab.asked == 4 + lost);
			assert(ready(from, 5, errors[i], 0) == want && lab.asked == from + 4);
			/* The block goes away between two tries. */
			for (trip = from + 1; trip <= from + 4; trip++)
				assert(ready(from, 9, errors[i], trip) == -EPERM && lab.asked == trip - 1);
		}
	/* Two readings that differ are a state of the chip, not of the bus. */
	memset(&lab, 0, sizeof(lab));
	lab.torn = true;
	{
		const struct uf_eu_target t = {
			.ctx = &lab, .inhibited = inhibited, .power_ctx = &lab, .power_ok = supply,
			.readback = readback, .read_status = status,
		};

		assert(uf_eu_power_on(&t) == -EAGAIN && lab.asked == 3);
	}
	puts("Readiness of the laser chip: up to 4 lost transfers asked again, never without the block");
	return 0;
}
