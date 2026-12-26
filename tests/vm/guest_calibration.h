/* SPDX-License-Identifier: GPL-2.0-only */
/* Independent volatile destination in the isolated guest. No bus commands. */
#include "calibration_map.h"

/* Independently specified oracle for the synthetic JFFS2 fixture. */
static const struct uf_europa guest_reference = {
	.a0 = { 7 }, .a2 = { 8 }, .a4 = { 9 }, .p0 = 'x', .p1 = 'y', .pavg = 'z',
};
static struct {
	unsigned int fault, rejected, revision;
	unsigned int writes, reads, sent, received, senses;
	bool in_use;
} cal_lab;

/* The transceiver whose turn it is. */
static struct uf_trx *cal_trx = &guest_trx;

static int cal_sense(void *ctx, struct uf_cal_sample *sample)
{
	unsigned int n;
	u64 end = ctl->io.start_deadline_ns;

	ASSERT_RTNL();
	if (ctx != &eu || !end || ctl->io.running || line.gate || ctl->io.routed)
		return -ENODEV;
	if (end != cal_trx->deadline)
		return -ESTALE;
	if (!cal_lab.in_use) {
		cal_lab.in_use = true;
		eu.ready = false;
		eu.writes = eu.reads = eu.samples = 0;
		cal_lab.writes = cal_lab.reads = cal_lab.sent = cal_lab.received = cal_lab.senses = 0;
	}
	n = ++cal_lab.senses;
	sample->revision = cal_lab.revision;
	sample->powered = 1;
	sample->inhibited = 1;
	/* Two samples surround approval, then two per transfer. */
	if ((cal_lab.fault == 1 && n == 1) || (cal_lab.fault == 2 && n == 2) ||
	    (cal_lab.fault == 3 && n == 4) || (cal_lab.fault == 4 && n == 106) ||
	    (cal_lab.fault == 5 && n == 108) || (cal_lab.fault == 6 && n == 314))
		sample->revision++;
	if (cal_lab.fault == 7 && n == 24)
		sample->powered = 0;
	if (cal_lab.fault == 8 && n == 52)
		sample->inhibited = 0;
	if ((cal_lab.fault == 9 && n == 209) || ktime_get_boottime_ns() >= end)
		return -ETIMEDOUT;
	return 0;
}

static int cal_approve(void *ctx, const struct uf_europa *p)
{
	if (lane.on_checks < 2 || ktime_get_boottime_ns() - lane.first_on_ns <
	    (u64)ctl->io.line.settle_us * NSEC_PER_USEC)
		return -EPROTO;
	return ctx == &eu && p == &guest_profile && cal_lab.fault != 10 ? 0 : -EINVAL;
}

static int cal_window(void *ctx, unsigned int window, unsigned int offset, unsigned int len)
{
	const struct uf_cal_window *w;

	if (ctx != &eu || !lane.supply || !line.held || line.gate || ctl->io.running ||
	    window >= ARRAY_SIZE(eu.bank) || !len)
		return -EINVAL;
	w = lab_cal_map.window + window;
	if (offset >= w->size || len > w->size - offset || len > w->limit ||
	    len > w->page - offset % w->page)
		return -EPROTO;
	return 0;
}

static int cal_write(void *ctx, unsigned int window, unsigned int offset,
		     const u8 *src, unsigned int len)
{
	if (cal_window(ctx, window, offset, len) || cal_lab.reads)
		return -EPROTO;
	/* These spans contain identical bytes. Also verify which part of
	 * the calibration snapshot was used for each mapped transfer. */
	if (!window && offset >= 37 && offset < 220 &&
	    src != cal_trx->cal.expected + 256 + 45 + (offset - 37))
		return -EPROTO;
	if (window == 1 && offset >= 45 && offset < 228 &&
	    src != cal_trx->cal.expected + 37 + (offset - 45))
		return -EPROTO;
	eu.writes = cal_trx->cal.written + 1;
	cal_lab.writes++;
	if (eu.miscount == eu.writes || (cal_lab.fault == 11 && cal_lab.writes == 52))
		len--;
	memcpy(eu.bank[window] + offset, src, len);
	cal_lab.sent += len;
	if (cal_lab.fault == 12 && cal_lab.writes == 7)
		return -ENXIO;
	return len;
}

static int cal_read(void *ctx, unsigned int window, unsigned int offset,
		    u8 *dst, unsigned int len)
{
	if (cal_window(ctx, window, offset, len) || cal_lab.writes != 52 || cal_lab.sent != 640)
		return -EPROTO;
	if (eu.reads % (2 * UF_EU_PARTS) == cal_trx->cal.scan)
		eu.reads++;
	if (eu.reads > 6 * UF_EU_PARTS)
		return -EPROTO;
	cal_lab.reads++;
	if (cal_lab.fault == 13 && cal_lab.reads == 104)
		len--;
	memcpy(dst, eu.bank[window] + offset, len);
	if (window == 3 && offset + len == 3 && len) {
		if (eu.corrupt)
			dst[len - 1] ^= 1;
		if (eu.reads == UF_EU_PARTS && eu.drift)
			eu.bank[UF_EU_A0][255] ^= 1;
	}
	cal_lab.received += len;
	if (cal_lab.fault == 14 && cal_lab.reads == 91)
		return len + 1;
	return len;
}

static int cal_discard(void *ctx)
{
	memzero_explicit(eu.bank, sizeof(eu.bank));
	cal_lab.in_use = false;
	eu.ready = false;
	if (!cal_trx->halted)
		eu.aborts++;
	return 0;
}

static int guest_cal_init(void)
{
	const struct uf_trx_config cfg = {
		.reference = &guest_reference, .revision = 73, .settle_us = 10,
		.ctx = &eu, .approve = cal_approve, .sense = cal_sense,
		.write = cal_write, .read = cal_read, .discard = cal_discard,
	};
	int err;

	cal_lab.revision = 73;
	err = uf_trx_bind(&guest_trx, &guest_target, &guest_gpio_supply, &lab_cal_map, &cfg);
	if (!err)
		guest_target.inhibited = eu_inhibited; /* Add fault injection to the real guard. */
	return err;
}

/* Compare the destination directly, without decoding through the map. */
static bool guest_cal_banks(void)
{
	return !memcmp(eu.bank[0], guest_profile.a0, 37) &&
		!memcmp(eu.bank[0] + 37, guest_profile.a2 + 45, 183) &&
		!memcmp(eu.bank[0] + 220, guest_profile.a0 + 220, 36) &&
		!memcmp(eu.bank[1], guest_profile.a2, 45) &&
		!memcmp(eu.bank[1] + 45, guest_profile.a0 + 37, 183) &&
		!memcmp(eu.bank[1] + 228, guest_profile.a2 + 228, 28) &&
		!memcmp(eu.bank[2], guest_profile.a4, 125) && !memcmp(eu.bank[3], "xyz", 3) &&
		!memchr_inv(eu.bank[2] + 125, 0, 131) && !memchr_inv(eu.bank[3] + 3, 0, 253) &&
		guest_trx.pending && guest_trx.source == &guest_profile &&
		!memchr_inv(guest_trx.cal.expected, 0, sizeof(guest_trx.cal.expected));
}

static bool guest_cal_clean(void)
{
	const struct uf_calibration *cal = &guest_trx.cal;

	return !cal_lab.in_use && !cal->active && !cal->failed && !cal->written && !cal->scan &&
		!guest_trx.requested && !guest_trx.pending && !guest_trx.source &&
		!guest_trx.deadline && !guest_trx.ready_ns && guest_trx.halted &&
		!memchr_inv(cal->expected, 0, sizeof(cal->expected)) &&
		!memchr_inv(eu.bank, 0, sizeof(eu.bank));
}

static int guest_cal_faults(const struct uf_scheduler *ops, u64 session)
{
	static const struct {
		int error;
		unsigned int writes, reads;
	} tests[] = {
		{ -ESTALE, 0, 0 }, { -ESTALE, 0, 0 }, { -ESTALE, 1, 0 },
		{ -ESTALE, 52, 0 }, { -ESTALE, 52, 1 }, { -ESTALE, 52, 104 },
		{ -EPERM, 11, 0 }, { -EPERM, 25, 0 }, { -ETIMEDOUT, 52, 51 },
		{ -EINVAL, 0, 0 }, { -EIO, 52, 0 }, { -ENXIO, 7, 0 },
		{ -EIO, 52, 104 }, { -EIO, 52, 91 },
	};
	unsigned int i, aborts = eu.aborts, trips = ctl->io.trips;
	u64 epoch = ctl->gtc.epoch;

	for (i = 0; i < ARRAY_SIZE(tests); i++) {
		int err;

		cal_lab.fault = i + 1;
		err = ctl->attach(ctl, gmac, ops);
		if (err != tests[i].error || cal_lab.writes != tests[i].writes ||
		    cal_lab.reads != tests[i].reads || eu.aborts != aborts + i + 1 ||
		    ctl->io.last_trip != UF_TRIP_PROFILE || ctl->io.trips != trips + i + 1 ||
		    ctl->io.power_fault || ctl->io.running || ctl->io.requested || ctl->io.routed ||
		    lane.supply || !line.held || line.gate || ctl->gtc.epoch != epoch ||
		    !guest_cal_clean() || ctl->net.conduit || ctl->start(ctl, session) != -ENODEV) {
			pr_err("Guest calibration fault %u failed errno %d W%u R%u samples %u\n",
			       i + 1, err, cal_lab.writes, cal_lab.reads, cal_lab.senses);
			return -EPROTO;
		}
		cal_lab.rejected++;
	}
	cal_lab.fault = 0;
	return 0;
}

static int guest_cal_summary(char *buf, const struct kernel_param *kp)
{
	if (!guest_cal_clean() || lane.supply || !line.held || !ctl->io.power_fault ||
	    cal_lab.fault || cal_lab.rejected != 14 || cal_lab.writes != 52 || cal_lab.reads != 312 ||
	    cal_lab.sent != 640 || cal_lab.received != 3840 || cal_lab.senses != 730)
		return -EPROTO;
	return sysfs_emit(buf, "calmap=v1 spans=%u faults=%u writes=%u reads=%u sent=%u received=%u senses=%u\n",
			  lab_cal_map.count, cal_lab.rejected, cal_lab.writes, cal_lab.reads,
			  cal_lab.sent, cal_lab.received, cal_lab.senses);
}

static const struct kernel_param_ops guest_cal_ops = { .get = guest_cal_summary };
module_param_cb(calibration_map, &guest_cal_ops, NULL, 0400);
