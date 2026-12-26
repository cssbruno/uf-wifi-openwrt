// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
/* Compile all optional entry points for the target. Never link this object. */
#include "rtl8290_profile.h"
#include "rtl8290_calibration.h"
#define KEEP_CAL(fn) static typeof(fn) * const __used keep_##fn = fn
KEEP_CAL(uf_cal_setup);
KEEP_CAL(uf_cal_bind);
KEEP_CAL(uf_cal_begin);
KEEP_CAL(uf_cal_transfer);
KEEP_CAL(uf_cal_retire);
#else
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "calibration_types.h"
#include "rtl8290_calibration.h"
#include "vm/calibration_map.h"

struct lab {
	struct uf_calibration c;
	struct uf_europa profile;
	unsigned char window[4][256], expected[4][256];
	unsigned int writes, reads, senses, approvals, aborted;
	unsigned int sense_at, transfer_at, change, silent, mode;
};

static int sense(void *ctx, struct uf_cal_sample *s)
{
	struct lab *l = ctx;

	*s = (struct uf_cal_sample){ 73, 1, 1 };
	if (++l->senses == l->sense_at) {
		switch (l->mode) {
		case 0: s->revision++; break;
		case 1: s->powered = 0; break;
		case 2: s->inhibited = 0; break;
		case 3: s->powered = 2; break;
		case 4: s->inhibited = 2; break;
		case 5: return -ETIMEDOUT;
		case 6: return 1;
		}
	}
	return 0;
}

static int approve(void *ctx, const struct uf_europa *p)
{
	struct lab *l = ctx;

	assert(p == &l->profile && l->senses == 1 && !l->approvals);
	l->approvals++;
	return 0;
}

static int count(struct lab *l, unsigned int w, unsigned int off, unsigned int len)
{
	const struct uf_cal_window *window = &l->c.map.window[w];

	assert(w < 4 && len && len <= window->limit && off + len <= window->size);
	assert(off / window->page == (off + len - 1) / window->page);
	assert(l->approvals == 1 && l->senses == 1 + 2 * (l->reads + l->writes));
	if (l->reads + l->writes == l->transfer_at)
		return l->mode == 0 ? (int)len - 1 : l->mode == 1 ? (int)len + 1 : -ENXIO;
	return len;
}

static int put(void *ctx, unsigned int w, unsigned int off, const unsigned char *src, unsigned int len)
{
	struct lab *l = ctx;
	int rc;

	assert(!l->reads);
	l->writes++;
	rc = count(l, w, off, len);
	assert(!memcmp(src, l->expected[w] + off, len));
	memcpy(l->window[w] + off, src, len);
	return rc;
}

static int get(void *ctx, unsigned int w, unsigned int off, unsigned char *dst, unsigned int len)
{
	struct lab *l = ctx;
	unsigned int i;
	int rc;

	l->reads++;
	rc = count(l, w, off, len);
	for (i = 0; i < len; i++) {
		unsigned int pos = w * 256 + off + i + 1;

		if (l->silent != pos)
			dst[i] = l->window[w][off + i] ^ (l->change == pos);
	}
	return rc;
}

static void reset(struct lab *l, const struct uf_cal_map *m)
{
	struct uf_cal_ops ops = {
		.ctx = l, .sense = sense, .approve = approve, .write = put, .read = get,
	};
	unsigned int i;

	memset(l, 0, sizeof(*l));
	assert(!uf_cal_setup(&l->c, m, &ops));
	memset(l->window, 0xa5, sizeof(l->window));
	memset(l->expected, 0xa5, sizeof(l->expected));
	for (i = 0; i < 256; i++) {
		l->profile.a0[i] = i;
		l->profile.a2[i] = 255 - i;
		if (i < 125)
			l->profile.a4[i] = (i + 29) * 7;
	}
	l->profile.p0 = 9;
	l->profile.p1 = 31;
	l->profile.pavg = 22;
	/* Independent oracle for the two interleaved windows. */
	memcpy(l->expected[0], l->profile.a0, 256);
	memcpy(l->expected[1], l->profile.a2, 256);
	memcpy(l->expected[0] + 37, l->profile.a2 + 45, 183);
	memcpy(l->expected[1] + 45, l->profile.a0 + 37, 183);
	memcpy(l->expected[2], l->profile.a4, 125);
	memcpy(l->expected[3], (unsigned char[]){ 9, 31, 22 }, 3);
}

static int good(void *ctx)
{
	return ctx ? 0 : -EINVAL;
}

static int status(void *ctx, unsigned char reg)
{
	assert(ctx && (reg == 0x83 || reg == 1));
	return reg == 0x83 ? 0xc0 : 0x80;
}

static int begin(void *ctx, const struct uf_europa *p)
{
	return uf_cal_begin(&((struct lab *)ctx)->c, p);
}

static int stage(void *ctx, enum uf_eu_part part, const unsigned char *src, unsigned int len)
{
	return uf_cal_transfer(&((struct lab *)ctx)->c, part, src, NULL, len);
}

static int readback(void *ctx, enum uf_eu_part part, unsigned char *dst, unsigned int len)
{
	return uf_cal_transfer(&((struct lab *)ctx)->c, part, NULL, dst, len);
}

static void discard(void *ctx)
{
	struct lab *l = ctx;

	memset(l->window, 0, sizeof(l->window));
	l->aborted++;
}

static int run(struct lab *l)
{
	struct uf_eu_target target = {
		.ctx = l, .validate = begin, .stage = stage, .readback = readback,
		.abort_stage = discard, .power_ctx = l, .inhibited = good,
		.power_ok = good, .read_status = status,
	};
	int rc = uf_eu_apply(&l->profile, &target);

	if (!rc)
		rc = uf_eu_recheck(&l->profile, &target);
	if (!rc)
		rc = uf_eu_recheck(&l->profile, &target);
	assert(!memcmp(l->c.expected, (unsigned char[640]){ 0 }, 640));
	return rc;
}

static unsigned int invalid_maps(void)
{
	struct uf_cal_map m;
	unsigned int cases = 0, i;
	struct uf_calibration c = { 0 };
	struct uf_cal_ops ops = { .sense = sense, .approve = approve, .write = put, .read = get };

#define BAD_MAP(action) do { m = lab_cal_map; action; \
	assert(uf_cal_setup(&c, &m, &ops) == -EINVAL && !c.self); cases++; } while (0)
	assert(!uf_cal_valid(NULL));
	BAD_MAP(m.revision = 0);
	BAD_MAP(m.windows = 0);
	BAD_MAP(m.windows = UF_CAL_WINDOWS + 1);
	BAD_MAP(m.count = 0);
	BAD_MAP(m.count--);
	BAD_MAP(m.count = UF_CAL_SPANS + 1);
	BAD_MAP(m.span[4].offset--);
	BAD_MAP(m.span[4].offset++);
	BAD_MAP(m.span[4].window = 1);
	for (i = 0; i < lab_cal_map.windows; i++) {
		BAD_MAP(m.window[i].size = 0);
		BAD_MAP(m.window[i].size = ~0U);
		BAD_MAP(m.window[i].limit = 0);
		BAD_MAP(m.window[i].limit = 257);
		BAD_MAP(m.window[i].page = 0);
		BAD_MAP(m.window[i].page = 257);
	}
	for (i = 0; i < lab_cal_map.count; i++) {
		BAD_MAP(m.span[i].part++);
		BAD_MAP(m.span[i].first++);
		BAD_MAP(m.span[i].window = m.windows);
		BAD_MAP(m.span[i].length = 0);
		BAD_MAP(m.span[i].length++);
		BAD_MAP(m.span[i].length = ~0U);
		BAD_MAP(m.span[i].offset = ~0U);
		BAD_MAP(m.span[i].offset = 256);
	}
#undef BAD_MAP
	assert(!c.self);
	return cases;
}

static void binding(void)
{
	struct uf_eu_target target = { 0 }, other = { 0 }, monitor;
	struct uf_cal_ops ops;
	struct lab l;
	unsigned int i;

	reset(&l, &lab_cal_map);
	ops = l.c.ops;
	ops.inhibited = good;
	ops.discard = discard;
	memset(&l.c, 0, sizeof(l.c));
	for (i = 0; i < 6; i++) {
		struct uf_cal_ops missing = ops;

		switch (i) {
		case 0: missing.sense = NULL; break;
		case 1: missing.approve = NULL; break;
		case 2: missing.read = NULL; break;
		case 3: missing.write = NULL; break;
		case 4: missing.inhibited = NULL; break;
		case 5: missing.discard = NULL; break;
		}
		assert(uf_cal_bind(&l.c, &target, &lab_cal_map, &missing) == -EINVAL);
		assert(!l.c.self && !target.ctx && !l.senses);
	}
	for (i = 0; i < 9; i++) {
		struct uf_eu_target busy = { 0 };

		switch (i) {
		case 0: busy.ctx = &l; break;
		case 1: busy.validate = begin; break;
		case 2: busy.inhibited = good; break;
		case 3: busy.stage = stage; break;
		case 4: busy.readback = readback; break;
		case 5: busy.abort_stage = discard; break;
		case 6: busy.power_ctx = &l; break;
		case 7: busy.power_ok = good; break;
		case 8: busy.read_status = status; break;
		}
		assert(uf_cal_bind(&l.c, &busy, &lab_cal_map, &ops) == -EBUSY);
		assert(!l.c.self && !l.senses);
	}
	assert(!uf_cal_bind(&l.c, &target, &lab_cal_map, &ops));
	assert(uf_cal_bind(&l.c, &other, &lab_cal_map, &ops) == -EBUSY);
	assert(!other.ctx && !l.senses && target.ctx == &l.c);
	target.power_ctx = &l;
	target.power_ok = good;
	target.read_status = status;
	monitor = target;
	monitor.validate = NULL;
	monitor.stage = NULL;
	monitor.abort_stage = NULL;
	assert(!uf_eu_apply(&l.profile, &target));
	assert(!uf_eu_recheck(&l.profile, &monitor) && !uf_eu_recheck(&l.profile, &monitor));
	assert(l.senses == 730 && l.writes == 52 && l.reads == 312 && !l.aborted);
	assert(!memcmp(l.window, l.expected, sizeof(l.window)));
	target.abort_stage(target.ctx);
	assert(!l.c.active && !l.c.failed && l.aborted == 1);
	assert(!memcmp(l.window, (unsigned char[4][256]){ { 0 } }, sizeof(l.window)));
	assert(uf_eu_recheck(&l.profile, &monitor) == -ENODEV);
	l.approvals = l.senses = l.writes = l.reads = 0;
	l.transfer_at = 9;
	assert(uf_eu_apply(&l.profile, &target) == -EIO);
	assert(l.writes == 9 && !l.reads && l.aborted == 2 && !l.c.active);
	assert(!memcmp(l.window, (unsigned char[4][256]){ { 0 } }, sizeof(l.window)));
	assert(!memcmp(l.c.expected, (unsigned char[640]){ 0 }, 640));
	puts("Calibration target: 6 missing callbacks, 9 busy fields and 1 duplicate binding rejected.");
}

static void blocked(struct lab *l)
{
	unsigned int calls = l->senses;

	assert(l->c.failed && uf_cal_begin(&l->c, &l->profile) == -EBUSY);
	assert(stage(l, UF_EU_A0, l->profile.a0, 256) == -ENODEV);
	assert(l->senses == calls);
	uf_cal_retire(&l->c);
	assert(!l->c.active && !l->c.failed && !l->c.written && !l->c.scan);
}

int main(void)
{
	struct uf_cal_map map = lab_cal_map;
	struct lab l, copy;
	unsigned int i, n, cases = invalid_maps();
	unsigned char scratch[256];

	binding();
	reset(&l, &map);
	map.span[0].offset = 1;
	map.window[0].limit = 0;
	copy = l;
	assert(begin(&copy, &copy.profile) == -EINVAL);
	assert(uf_cal_setup(&l.c, &lab_cal_map, &l.c.ops) == -EBUSY);
	assert(!run(&l) && !l.aborted && l.writes == 52 && l.reads == 312 && l.senses == 730);
	assert(!memcmp(l.window, l.expected, sizeof(l.window)));
	assert(readback(&l, UF_EU_A2, scratch, 256) == -EPROTO);
	blocked(&l);
	map = lab_cal_map;
	for (i = 0; i < map.windows; i++)
		map.window[i].limit = 1;
	reset(&l, &map);
	assert(!run(&l) && l.writes == 640 && l.reads == 3840 && l.senses == 8962);
	assert(!memcmp(l.window, l.expected, sizeof(l.window)));
	map = lab_cal_map;
	for (i = 0; i < map.windows; i++) {
		map.window[i].page = 7;
		map.window[i].limit = 13;
	}
	reset(&l, &map);
	assert(!run(&l) && !memcmp(l.window, l.expected, sizeof(l.window)));
	for (i = 1; i <= 730; i++) {
		static const int errors[] = { -ESTALE, -EPERM, -EPERM, -EPERM, -EPERM, -ETIMEDOUT, -EIO };

		for (n = 0; n < 7; n++) {
			reset(&l, &lab_cal_map);
			l.sense_at = i;
			l.mode = n;
			assert(run(&l) == errors[n] && l.senses == i);
			assert(l.writes + l.reads == (i < 3 ? 0 : (i - 2) / 2));
			assert(l.aborted == (i <= 314));
			blocked(&l);
		}
	}
	for (i = 1; i <= 364; i++) {
		for (n = 0; n < 3; n++) {
			reset(&l, &lab_cal_map);
			l.transfer_at = i;
			l.mode = n;
			assert(run(&l) == (n == 2 ? -ENXIO : -EIO));
			assert(l.writes + l.reads == i && l.senses == 1 + 2 * i);
			assert(l.aborted == (i <= 156));
			blocked(&l);
		}
	}
	for (i = 0; i < 640; i++) {
		unsigned int pos = i < 637 ? i + 1 : 3 * 256 + i - 637 + 1;

		reset(&l, &lab_cal_map);
		l.change = pos;
		assert(run(&l) == -EIO && l.aborted == 1);
		reset(&l, &lab_cal_map);
		l.silent = pos;
		assert(run(&l) == -EIO && l.aborted == 1);
		reset(&l, &lab_cal_map);
		assert(!begin(&l, &l.profile));
		for (n = 0; n < 4; n++) {
			unsigned int first = uf_cal_start(n), length = uf_cal_size(n);

			memcpy(scratch, l.c.expected + first, length);
			if (i < first + length) {
				scratch[i - first] ^= 1;
				assert(stage(&l, n, scratch, length) == -EPROTO);
				blocked(&l);
				break;
			}
			assert(stage(&l, n, scratch, length) == (int)length);
		}
	}
	printf("Calibration: %u rejected maps, 5110 guard failures, 1092 transfer failures, 1920 byte checks.\n", cases);
	return 0;
}
#endif
