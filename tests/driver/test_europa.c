// SPDX-License-Identifier: GPL-2.0-only
/* Userspace harness for the board's exact parser. It takes two bounded
 * partition snapshots on stdin, never prints their contents. */
#include <stdio.h>
#include <stdlib.h>
#undef NDEBUG
#include <assert.h>
#include "rtl8290_profile.h"

struct mock_nor {
	unsigned char cfg[0x3c000], hw[0x10000];
	unsigned int reads, fail, change;
};

static int read_block(void *ctx, unsigned int offset, unsigned char *out)
{
	struct mock_nor *nor = ctx;

	assert(!(offset % UF_EU_BLOCK));
	if (++nor->reads == nor->fail)
		return -EIO;
	if (offset >= 0x44000 && offset < 0x80000)
		memcpy(out, nor->cfg + (offset - 0x44000), UF_EU_BLOCK);
	else {
		assert(offset >= 0x1fe0000 && offset < 0x1ff0000);
		memcpy(out, nor->hw + (offset - 0x1fe0000), UF_EU_BLOCK);
	}
	/* Simulate a change after the first pass, even in erased space. */
	if (nor->reads == nor->change)
		out[UF_EU_BLOCK - 1] ^= 1;
	return 0;
}

struct bench {
	unsigned char banks[UF_EU_PARTS][256];
	unsigned int writes, reads, checks, trip, aborted, omit, miscount;
	int report;
	int reject, fail, corrupt, short_read;
	unsigned int sample, bad, unstable, bus_error;
	unsigned int supply_checks, expire;
};

static int validate(void *ctx, const struct uf_europa *p)
{
	assert(p);
	return ((struct bench *)ctx)->reject ? -ERANGE : 0;
}

static int inhibited(void *ctx)
{
	struct bench *b = ctx;
	return ++b->checks == b->trip ? -EPERM : 0;
}

static int supply(void *ctx)
{
	struct bench *b = ctx;
	return ++b->supply_checks == b->expire ? -ETIMEDOUT : 0;
}

static int stage(void *ctx, enum uf_eu_part part, const unsigned char *src, unsigned int n)
{
	struct bench *b = ctx;
	assert(part == b->writes++ && n <= 256);
	memcpy(b->banks[part], src, n - (b->miscount == b->writes));
	if (b->fail == (int)part + 1)
		return -ETIMEDOUT;
	return b->miscount == b->writes ? b->report : (int)n;
}

static int readback(void *ctx, enum uf_eu_part part, unsigned char *dst, unsigned int n)
{
	struct bench *b = ctx;
	assert(b->writes == UF_EU_PARTS);
	assert(b->reads < 2 * UF_EU_PARTS);
	assert(part == (b->reads < UF_EU_PARTS ? b->reads : 2 * UF_EU_PARTS - 1 - b->reads));
	b->reads++;
	memcpy(dst, b->banks[part], n - (b->omit == b->reads));
	if (b->corrupt == (int)b->reads)
		dst[n-1] ^= 1;
	return (int)n - b->short_read;
}

static void discard(void *ctx)
{
	struct bench *b = ctx;
	memset(b->banks, 0, sizeof(b->banks));
	b->aborted++;
}

static int status_byte(void *ctx, unsigned char reg)
{
	struct bench *b = ctx;
	static const unsigned char order[] = { 0x83, 1, 1, 0x83 };
	int value = reg == 1 ? 0x80 : 0xc0;

	assert(b->sample < 8 && reg == order[b->sample % 4]);
	if (++b->sample == b->bus_error)
		return -ENXIO;
	if (b->sample == b->unstable)
		return value ^ 1;
	return b->bad == reg ? 0 : value;
}

static void test_recheck(const struct uf_europa *p, const struct bench *staged)
{
	struct bench b;
	struct uf_eu_target t = { .ctx = &b, .inhibited = inhibited,
				  .readback = readback, .read_status = status_byte,
				  .power_ctx = &b, .power_ok = supply };
	struct bench baseline = *staged;
	unsigned int i;

	baseline.reads = baseline.checks = baseline.sample = baseline.supply_checks = 0;
	b = baseline;
	assert(!uf_eu_recheck(p, &t) && b.sample == 8 && b.reads == 8 && b.checks == 18);
	assert(!b.aborted && b.writes == 4 && !memcmp(b.banks, staged->banks, sizeof(b.banks)));
	assert(uf_eu_apply(p, &t) == -EOPNOTSUPP);
	for (i = 1; i <= 18; i++) {
		b = baseline;
		b.trip = i;
		assert(uf_eu_recheck(p, &t) == -EPERM && b.checks == i);
		assert(b.reads == (i <= 6 ? 0 : i < 14 ? i-6 : 8));
		assert(b.sample == (i <= 2 ? 0 : i < 6 ? i-2 : i < 14 ? 4 : i-10));
		b = baseline;
		b.expire = i;
		assert(uf_eu_recheck(p, &t) == -ETIMEDOUT && b.supply_checks == i);
		assert(!b.aborted && !memcmp(b.banks, staged->banks, sizeof(b.banks)));
	}
	for (i = 1; i <= 8; i++) {
		b = baseline;
		b.corrupt = i;
		assert(uf_eu_recheck(p, &t) == -EIO && b.reads == i);
		b = baseline;
		b.omit = i;
		assert(uf_eu_recheck(p, &t) == -EIO && b.reads == i);
		b = baseline;
		b.bus_error = i;
		assert(uf_eu_recheck(p, &t) == -ENXIO && b.sample == i);
		b = baseline;
		b.unstable = i;
		assert(uf_eu_recheck(p, &t) == -EAGAIN && b.sample <= (i <= 4 ? 4 : 8));
	}
}

static void test_apply(const struct uf_europa *p, const unsigned char *reference)
{
	struct bench b = { 0 };
	struct uf_eu_target t = { &b, validate, inhibited, stage, readback, discard, status_byte,
				  &b, NULL };
	unsigned int i;

	assert(uf_eu_apply(p, NULL) == -EOPNOTSUPP);
	assert(uf_eu_apply(p, &t) == -EOPNOTSUPP && !b.writes && !b.checks);
	t.power_ok = supply;
	assert(uf_eu_apply(NULL, &t) == -ENODATA);
	assert(!uf_eu_apply(p, &t) && !b.aborted && b.reads == 8 && b.checks == 22 && b.sample == 8);
	assert(!memcmp(b.banks[UF_EU_A0], reference, 256));
	assert(!memcmp(b.banks[UF_EU_A2], reference + 256, 256));
	assert(!memcmp(b.banks[UF_EU_A4], reference + 513, 125));
	assert(!memcmp(b.banks[UF_EU_POWER], reference + 1346, 3));
	test_recheck(p, &b);
	for (i = 1; i <= 22; ++i) {
		b = (struct bench){ .trip = i };
		assert(uf_eu_apply(p, &t) == -EPERM && b.aborted == 1);
		assert(b.checks == i && b.writes == (i <= 6 ? 0 : i < 10 ? i-6 : 4));
		assert(b.reads == (i <= 10 ? 0 : i < 18 ? i-10 : 8));
		assert(b.sample == (i <= 2 ? 0 : i < 6 ? i-2 : i < 18 ? 4 : i-14));
		assert(!memcmp(b.banks, (unsigned char[UF_EU_PARTS][256]){{0}}, sizeof(b.banks)));
		b = (struct bench){ .expire = i };
		assert(uf_eu_apply(p, &t) == -ETIMEDOUT && b.aborted == 1 && b.supply_checks == i);
		assert(b.writes == (i <= 6 ? 0 : i < 10 ? i-6 : 4));
		assert(!memcmp(b.banks, (unsigned char[UF_EU_PARTS][256]){{0}}, sizeof(b.banks)));
	}
	for (i = 1; i <= 2 * UF_EU_PARTS; ++i) {
		b = (struct bench){ .omit = i };
		assert(uf_eu_apply(p, &t) == -EIO && b.aborted == 1 && b.reads == i);
		b = (struct bench){ .corrupt = (int)i };
		assert(uf_eu_apply(p, &t) == -EIO && b.aborted == 1);
		assert(b.reads == i);
	}
	for (i = 1; i <= UF_EU_PARTS; ++i) {
		static const int lengths[] = { 256, 256, 125, 3 };
		int len = lengths[i-1];

		b = (struct bench){ .fail = (int)i };
		assert(uf_eu_apply(p, &t) == -ETIMEDOUT && b.aborted == 1 && b.writes == i);
		for (int count = 0; count <= len + 1; count++) {
			if (count == len)
				continue;
			b = (struct bench){ .miscount = i, .report = count };
			assert(uf_eu_apply(p, &t) == -EIO && b.aborted == 1);
			assert(b.writes == i && !b.reads && b.sample == 4);
			assert(!memcmp(b.banks, (unsigned char[UF_EU_PARTS][256]){{0}}, sizeof(b.banks)));
		}
	}
	for (i = 1; i <= 8; ++i) {
		b = (struct bench){ .bus_error = i };
		assert(uf_eu_apply(p, &t) == -ENXIO && b.aborted == 1 && b.sample == i);
		assert(b.writes == (i <= 4 ? 0 : 4));
		b = (struct bench){ .unstable = i };
		assert(uf_eu_apply(p, &t) == -EAGAIN && b.aborted == 1);
	}
	b = (struct bench){ .bad = 0x83 };
	assert(uf_eu_apply(p, &t) == -EAGAIN && !b.writes);
	b = (struct bench){ .bad = 1 };
	assert(uf_eu_apply(p, &t) == -EAGAIN && !b.writes);
	b = (struct bench){ .short_read = 1 };
	assert(uf_eu_apply(p, &t) == -EIO && b.aborted == 1);
	b = (struct bench){ .reject = 1 };
	assert(uf_eu_apply(p, &t) == -ERANGE && !b.writes && b.aborted == 1);
}

int main(int argc, char **argv)
{
	static struct mock_nor nor;
	static struct uf_eu_work work;
	struct uf_europa out, empty = { 0 };
	unsigned char reference[UF_EU_SIZE];
	int rc;

	if (argc >= 2)
		nor.fail = atoi(argv[1]);
	if (argc == 3)
		nor.change = atoi(argv[2]);
	if (fread(nor.cfg, sizeof(nor.cfg), 1, stdin) != 1 ||
	    fread(nor.hw, sizeof(nor.hw), 1, stdin) != 1)
		return 2;
	memset(&out, 0xaa, sizeof(out));
	rc = uf_europa_load(&nor, read_block, &work, &out);
	if (rc) {
		assert(!memcmp(&out, &empty, sizeof(out)));
	} else {
		assert(nor.reads == 2 * (sizeof(nor.cfg) + sizeof(nor.hw)) / UF_EU_BLOCK);
		assert(fread(reference, sizeof(reference), 1, stdin) == 1);
		test_apply(&out, reference);
		assert(!memcmp(reference, work.file[0], UF_EU_SIZE));
		assert(!memcmp(reference, work.file[1], UF_EU_SIZE));
		assert(!memcmp(out.a0, reference, 256));
		assert(!memcmp(out.a2, reference + 256, 256));
		assert(!memcmp(out.a4, reference + 513, 125));
		assert(out.p0 == reference[1346] && out.p1 == reference[1347]);
		assert(out.pavg == reference[1348] && out.dac == reference[1349]);
		assert(!memcmp(out.laser, reference + 1024, 302));
		assert(!memcmp(out.apd, reference + 768, 151));
		assert(out.crossing == reference[1370] && out.step == reference[1385]);
		assert(!memcmp(out.rx, reference + 1386, 2));
	}
	printf("%d\n", rc);
	return 0;
}
