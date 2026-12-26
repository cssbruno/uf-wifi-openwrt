// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
#include "rtl8290_profile.h"
#include "rtl8290_transceiver.h"
#define KEEP_TRX(fn) static typeof(fn) * const __used keep_##fn = fn
KEEP_TRX(uf_trx_bind);
KEEP_TRX(uf_trx_start);
KEEP_TRX(uf_trx_halt);
KEEP_TRX(uf_trx_stop);
#else
#include "test_gpio_model.h"
#include "calibration_types.h"
#include "rtl8290_transceiver.h"
#include "vm/calibration_map.h"

static const struct uf_europa reference = {
	.a0 = { 7 }, .a2 = { 8 }, .a4 = { 9 }, .p0 = 'x', .p1 = 'y', .pavg = 'z',
};
static struct {
	struct uf_europa profile;
	struct uf_trx trx;
	struct uf_eu_target target;
	struct uf_supply_gpio supply;
	unsigned char bank[4][256];
	unsigned int senses, writes, reads, discards, fault;
	int discard_error;
} lab;

static int sense(void *ctx, struct uf_cal_sample *sample)
{
	assert(ctx == &lab && sim.desired);
	*sample = (struct uf_cal_sample){ 73, 1, 1 };
	if (++lab.senses == 3) {
		switch (lab.fault) {
		case 1: sample->revision++; break;
		case 2: sim.now = lab.trx.deadline; break;
		case 3: pins[UF_GPIO_INHIBITED].physical ^= 1; break;
		case 4: pins[UF_GPIO_POWERED].physical ^= 1; break;
		case 5: lab.profile.pavg ^= 1; break;
		}
	}
	return 0;
}

static int approve(void *ctx, const struct uf_europa *p)
{
	assert(ctx == &lab && p == &lab.profile && lab.senses == 1);
	return lab.fault == 6 ? -ERANGE : 0;
}

static int put(void *ctx, unsigned int w, unsigned int off, const unsigned char *src, unsigned int len)
{
	assert(ctx == &lab && sim.desired && lab.trx.pending && !lab.reads);
	memcpy(lab.bank[w] + off, src, len);
	lab.writes++;
	return lab.fault == 7 ? -ENXIO : (int)len;
}

static int get(void *ctx, unsigned int w, unsigned int off, unsigned char *dst, unsigned int len)
{
	assert(ctx == &lab && sim.desired && lab.writes == 52);
	memcpy(dst, lab.bank[w] + off, len);
	lab.reads++;
	return len;
}

static int discard(void *ctx)
{
	assert(ctx == &lab && sim.desired && !lab.discards++);
	if (!lab.discard_error)
		memset(lab.bank, 0, sizeof(lab.bank));
	return lab.discard_error;
}

static int power_ok(void *ctx)
{
	return uf_gpio_powered(ctx, true);
}

static int status(void *ctx, unsigned char reg)
{
	assert(ctx == &lab.trx.cal && (reg == 1 || reg == 0x83));
	return reg == 1 ? 0x80 : 0xc0;
}

static void setup(unsigned int mask)
{
	struct uf_trx_config cfg = {
		.ctx = &lab, .reference = &reference, .revision = 73, .settle_us = 4,
		.sense = sense, .approve = approve, .write = put, .read = get, .discard = discard,
	};
	struct uf_trx *t = &lab.trx;

	memset(&lab, 0, sizeof(lab));
	lab.profile = reference;
	lab.supply = bound(mask);
	cfg.revision++;
	assert(uf_trx_bind(t, &lab.target, &lab.supply, &lab_cal_map, &cfg) == -EINVAL);
	cfg.revision--;
	cfg.reference = NULL;
	assert(uf_trx_bind(t, &lab.target, &lab.supply, &lab_cal_map, &cfg) == -EINVAL);
	cfg.reference = &reference;
	assert(!uf_trx_bind(t, &lab.target, &lab.supply, &lab_cal_map, &cfg));
	assert(uf_trx_bind(t, &lab.target, &lab.supply, &lab_cal_map, &cfg) == -EBUSY);
	assert(uf_trx_bind(&(struct uf_trx){ 0 }, &(struct uf_eu_target){ 0 },
			   &lab.supply, &lab_cal_map, &cfg) == -EBUSY);
	assert(!sim.writes);
	lab.target.power_ok = power_ok;
	lab.target.power_ctx = &lab.supply;
	lab.target.read_status = status;
}

static void start(void)
{
	assert(!uf_trx_start(&lab.trx, &lab.profile, 50000));
	assert(sim.desired && lab.trx.ready_ns == 14000);
	assert(uf_trx_start(&lab.trx, &lab.profile, 60000) == -EBUSY);
	sim.now = lab.trx.ready_ns;
}

static void stop(int error)
{
	uf_trx_halt(&lab.trx);
	assert(!lab.trx.source && !lab.trx.pending && !lab.trx.deadline && !lab.trx.cal.active);
	assert(!memcmp(lab.trx.cal.expected, (unsigned char[640]){ 0 }, 640));
	assert(uf_trx_stop(&lab.trx) == error);
	assert(!sim.desired && !uf_gpio_powered(&lab.supply, false) && !lab.trx.requested);
	if (error) {
		unsigned int n = sim.writes;

		assert(uf_trx_start(&lab.trx, &lab.profile, 90000) == error && n == sim.writes);
	}
}

int main(void)
{
	static const int failures[] = { -EAGAIN, -ESTALE, -ETIMEDOUT, -ENOLINK,
					-ENOLINK, -EUCLEAN, -ERANGE, -ENXIO };
	unsigned int i;

	setup(0);
	assert(uf_trx_start(&lab.trx, &reference, 50000) == -EINVAL);
	assert(uf_trx_start(&lab.trx, &lab.profile, 14000) == -ETIMEDOUT);
	assert(sizeof(reference) == 1098);
	for (i = 0; i < sizeof(reference); i++) {
		((unsigned char *)&lab.profile)[i] ^= 1;
		assert(uf_trx_start(&lab.trx, &lab.profile, 50000) == -EUCLEAN);
		lab.profile = reference;
	}
	assert(!sim.writes);
	for (i = 0; i < 16; i++) {
		setup(i);
		start();
		assert(!uf_eu_apply(&lab.profile, &lab.target));
		assert(!uf_eu_recheck(&lab.profile, &lab.target));
		assert(!uf_eu_recheck(&lab.profile, &lab.target));
		assert(lab.writes == 52 && lab.reads == 312 && lab.senses == 730);
		stop(0);
		assert(lab.discards == 1 && !memcmp(lab.bank, (unsigned char[4][256]){{ 0 }}, sizeof(lab.bank)));
		assert(!uf_trx_start(&lab.trx, &lab.profile, 60000));
		stop(0);
		assert(lab.discards == 1);
	}
	for (i = 0; i < sizeof(failures) / sizeof(*failures); i++) {
		setup(9);
		start();
		lab.fault = i;
		if (!i)
			sim.now--;
		assert(uf_eu_apply(&lab.profile, &lab.target) == failures[i]);
		assert(lab.writes == (i == 7) && !lab.reads && lab.discards == 1);
		assert(uf_eu_apply(&lab.profile, &lab.target) ==
		       (i == 3 || i == 4 ? -ENOLINK : -ENODEV));
		stop(0);
		assert(lab.discards == 1);
	}
	/* With the source intact the recheck must detect destination drift. */
	setup(2);
	start();
	assert(!uf_eu_apply(&lab.profile, &lab.target));
	lab.bank[3][0] ^= 1;
	assert(uf_eu_recheck(&lab.profile, &lab.target) == -EIO && lab.reads > 104);
	stop(0);
	/* A changed source and matching destination must not corroborate each other. */
	setup(2);
	start();
	assert(!uf_eu_apply(&lab.profile, &lab.target));
	lab.profile.p0 ^= 1;
	lab.bank[3][0] ^= 1;
	assert(uf_eu_recheck(&lab.profile, &lab.target) == -EUCLEAN && lab.reads == 104);
	stop(0);
	for (i = 0; i < 2; i++) {
		setup(4);
		start();
		lab.fault = i ? 7 : 0;
		lab.discard_error = i ? -ETIMEDOUT : 1;
		assert(uf_eu_apply(&lab.profile, &lab.target) == (i ? -ENXIO : 0));
		stop(i ? -ETIMEDOUT : -EIO);
		assert(lab.discards == 1);
	}
	for (i = 1; i <= 3; i++) {
		setup(5);
		sim.fail_write = i;
		sim.error = -ENXIO;
		assert(uf_trx_start(&lab.trx, &lab.profile, 50000) == (i == 1 ? -ENXIO : 0));
		stop(i == 1 ? 0 : -ENXIO);
		assert(sim.writes == 3);
	}
	printf("Transceiver: %zu pre-power refusals, 16 polarities, settling, drift and shutdown checked.\n",
	       sizeof(reference));
	return 0;
}
#endif
