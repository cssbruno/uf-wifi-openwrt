// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The packet buffer owner is real. The registers are
 * RAM that starts with garbage and enforces the order of the set-up. With
 * UF_TRACE the file becomes a library for check_ponip.py. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint32_t dma_addr_t;
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((~0U >> (31 - (h))) & (~0U << (l)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define GFP_KERNEL 0
#define UF_MAX_SID 127
#define ASSERT_RTNL() assert(sim.rtnl)
#define dev_warn(dev, ...) ((void)(dev), sim.reports++, (void)snprintf((char[160]){ 0 }, 160, __VA_ARGS__))

struct device { int unused; };
struct regmap { int unused; };
struct reset_control { int deasserts; };
enum { UP_DMA = 0x04200000, DOWN_DMA = 0x04400000, WORDS = 1024 };

static struct {
	bool rtnl, switched, strict;
	unsigned int calls, fail, sticky, reports, joined, writes, busy, allocated, no_memory, skew;
	unsigned int reg[WORDS], word[WORDS], used, garbage;
	char memory[2];
	bool held[2];
} sim;
static struct regmap map;
static struct device dev;
static struct reset_control block, second;

static unsigned int *cell(unsigned int reg)
{
	unsigned int i = (reg * 2654435761U) >> 22;

	assert(!(reg & 3));
	for (; sim.reg[i] != reg; i = (i + 1) % WORDS)
		if (!sim.reg[i]) {
			assert(++sim.used < WORDS - 8);
			sim.reg[i] = reg;
			sim.word[i] = sim.garbage;
			break;
		}
	return sim.word + i;
}
static int step(void) { return ++sim.calls == sim.fail ? -EIO : 0; }
#include "rtl9607c_queues.h"
#include "ponip_code.h"

static int reset_control_deassert(struct reset_control *r)
{
	int err = step();

	r->deasserts += !err;
	return err;
}
static int reset_control_assert(struct reset_control *r)
{
	assert(r->deasserts == 1);
	if (r == &block)
		assert(!second.deasserts);
	r->deasserts--;
	return 0;
}
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo == 50 && hi >= lo && !sim.writes); }
static bool engines(void) { return (*cell(UF_PONIP_UP) | *cell(UF_PONIP_DOWN)) & 1; }

static int regmap_read(struct regmap *m, unsigned int reg, unsigned int *value)
{
	assert(m == &map && block.deasserts && second.deasserts);
	if (step())
		return -EIO;
	*value = *cell(reg);
	if (reg == UF_PON_DRAIN && sim.busy)
		sim.busy--;
	else if (reg == UF_PON_DRAIN)
		*value &= ~UF_PON_DRAIN_BUSY;
	return 0;
}

static void ordered(unsigned int reg, unsigned int mask, unsigned int value)
{
	unsigned int i;

	if (!sim.strict)
		return;
	/* Addresses and sizes never change under a running engine, and no
	 * engine runs without them. No stream is ever made valid here. */
	if (reg == UF_PONIP_UP_DMA || reg == UF_PONIP_DOWN_DMA || reg == 0xf020f0 || reg == 0xf0a0c4)
		assert(!engines());
	if ((reg == UF_PONIP_UP || reg == UF_PONIP_DOWN) && (value & mask & 1))
		assert(*cell(UF_PONIP_UP_DMA) == UP_DMA && *cell(UF_PONIP_DOWN_DMA) == DOWN_DMA &&
		       (*cell(0xf020f0) & 0x1fff) == 0x7e && (*cell(0xf0a0c4) & 0x1fff) == 0x1e);
	if (reg >= UF_PONIP_VALID && reg < UF_PONIP_VALID + 16)
		assert(!(value & mask));
	else
		for (i = 0; i < 4; i++)
			assert(!*cell(UF_PONIP_VALID + 4 * i));
	/* A queue joins its T-CONT only after it was emptied. */
	if (reg >= UF_PONIP_MEMBER && reg < UF_PONIP_MEMBER + 128 && (value & mask)) {
		unsigned int tcont = (reg - UF_PONIP_MEMBER) / 4;

		assert(sim.joined && (*cell(UF_PON_DRAIN) >> 3) / 32 == tcont / 8 &&
		       value == BIT((*cell(UF_PON_DRAIN) >> 3) % 32));
	}
	/* The link of the port never comes up during the set-up. */
	if (reg == UF_PONIP_LINK)
		assert(!(value & mask & UF_PONIP_LINK_UP) || engines());
}

static int regmap_write_bits(struct regmap *m, unsigned int reg, unsigned int mask, unsigned int value)
{
	assert(m == &map && !(value & ~mask) && block.deasserts && second.deasserts);
	sim.writes++;
	ordered(reg, mask, value);
	if (step())
		return -EIO;
	if (reg != sim.sticky)
		*cell(reg) = (*cell(reg) & ~mask) | value;
	return 0;
}

static int regmap_write(struct regmap *m, unsigned int reg, unsigned int value)
{
	assert(m == &map && reg == UF_PON_DRAIN && (value & 7) == 6 && value >> 3 < 128);
	assert(!sim.strict || engines());
	sim.joined++;
	sim.busy = 5;
	return regmap_write_bits(m, reg, ~0U, value | UF_PON_DRAIN_BUSY);
}

static int uf_switch_check(struct regmap *m, bool active)
{
	assert(m == &map && !active && !sim.writes);
	return step() ?: sim.switched ? -EACCES : 0;
}

static void *dma_alloc_coherent(struct device *d, size_t bytes, dma_addr_t *dma, int flags)
{
	unsigned int which = sim.allocated;

	assert(d == &dev && bytes == 0x101000 && !flags && !sim.rtnl && which < 2);
	if (sim.no_memory == which + 1)
		return NULL;
	assert(!sim.held[which]);
	sim.held[which] = true;
	sim.allocated++;
	*dma = (which ? DOWN_DMA : UP_DMA) + sim.skew;
	return sim.memory + which;
}
static void dma_free_coherent(struct device *d, size_t bytes, void *p, dma_addr_t dma)
{
	unsigned int which = p == sim.memory + 1;

	assert(d == &dev && bytes == 0x101000 && p == sim.memory + which && sim.allocated);
	assert(sim.held[which] && dma == (which ? DOWN_DMA : UP_DMA) + sim.skew);
	sim.held[which] = false;
	sim.allocated--;
}

#include "ponip_drain.h"
#include "ponip_body.h"

static struct uf_ponip p;
static const struct uf_ponip_queue rows[] = {
	{ 31, 24 }, { 31, 25 }, { 0, 0 }, { 1, 1 }, { 2, 2 }, { 3, 3 }, { 4, 4 }, { 5, 5 }, { 6, 6 }, { 7, 7 },
};

static void fresh(unsigned int garbage)
{
	memset(&sim, 0, sizeof(sim));
	memset(&p, 0, sizeof(p));
	block.deasserts = second.deasserts = 0;
	p.block = &block;
	p.clock = &second;
	sim.garbage = garbage;
	assert(!uf_ponip_reserve(&p, &dev, &map) && !sim.calls);
	sim.rtnl = true;
}

#ifdef UF_TRACE
/* The registers after the set-up over the given garbage. */
unsigned int trace(unsigned int garbage, unsigned int *out)
{
	unsigned int i, n = 0;

	fresh(garbage);
	if (uf_ponip_start(&p, rows, 1))
		return 0;
	for (i = 0; i < WORDS; i++)
		if (sim.reg[i]) {
			out[n++] = sim.reg[i];
			out[n++] = sim.word[i];
		}
	return n;
}
#else
static void exact(void)
{
	unsigned int i, j;

	for (i = 0; i < 128; i++) {
		unsigned int queue = *cell(UF_PONIP_SELECT + i / 4 * 4) >> i % 4 * 7 & 127;

		assert(queue == (i == 127 ? 120 : 63));
		assert(!(*cell(UF_PONIP_VALID + i / 32 * 4) >> i % 32 & 1));
		assert((*cell(UF_PONIP_DS + i / 16 * 4) >> i % 16 * 2 & 3) == (i == 127 ? 2 : 0));
		assert((*cell(UF_PONIP_LEVEL + 4 * i) & 0x1fff1fff) == 0x960082);
		assert((*cell(UF_PONIP_WEIGHT + i / 3 * 4) >> i % 3 * 10 & 0x3ff) == 1);
	}
	for (i = 0; i < 32; i++) {
		unsigned int want = 0;

		for (j = 0; j < ARRAY_SIZE(rows); j++)
			if (rows[j].tcont == i)
				want |= BIT(rows[j].local);
		assert(*cell(UF_PONIP_MEMBER + 4 * i) == want && (*cell(UF_PONIP_TCONT) >> i & 1) == !!want);
	}
	assert((*cell(UF_PONIP_OMCI) & 127) == 127 && p.running && sim.joined == ARRAY_SIZE(rows));
	assert((*cell(UF_PONIP_UP) & 7) == 3 && (*cell(UF_PONIP_DOWN) & 5) == 1);
	assert((*cell(UF_PONIP_UP_IO) & 0x30) == 0x30 && (*cell(UF_PONIP_DOWN_IO) & 0x30) == 0x30);
	assert((*cell(UF_PONIP_LINK) & 0x1ff) == 6 && (*cell(UF_PONIP_FORCE) & 0xffff) == 0xbfff);
	assert(*cell(0x02a014) == 1 && !(*cell(0x013014) & 0xfff000) && (*cell(0x013004) & 0x20));
}

static bool stopped(void)
{
	return !engines() && !((*cell(UF_PONIP_UP_IO) | *cell(UF_PONIP_DOWN_IO)) & 0x30) &&
	       !(*cell(UF_PONIP_LINK) & UF_PONIP_LINK_UP);
}

int main(void)
{
	static const unsigned int garbage[] = { 0, 0x5a5a5a5a, 0xa5a5a5a5, 0xfffffffe };
	struct uf_ponip_queue wrong[] = { { 32, 0 }, { 0, 32 }, { 31, 31 } };
	unsigned int i, calls, stop;

	for (i = 0; i < ARRAY_SIZE(garbage); i++) {
		fresh(garbage[i]);
		sim.strict = true;
		assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) && !p.odd && !sim.reports);
		exact();
		assert(!uf_ponip_link(&p, true) && (*cell(UF_PONIP_LINK) & UF_PONIP_LINK_UP));
		/* Again, over everything the last session left. */
		*cell(UF_PONIP_VALID) = *cell(UF_PONIP_SELECT) = ~0U;
		sim.joined = sim.writes = 0;
		assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)));
		exact();
		assert(block.deasserts == 1 && second.deasserts == 1);
		assert(uf_ponip_release(&p) == -EBUSY && sim.allocated == 2);
		assert(!uf_ponip_stop(&p) && !p.running && stopped() && !uf_ponip_stop(&p));
		assert(block.deasserts == 1 && second.deasserts == 1);
		assert(!uf_ponip_release(&p) && !sim.allocated && !uf_ponip_release(&p));
		assert(!block.deasserts && !second.deasserts);
	}
	/* One failure at every access. No stream is valid afterwards, and the
	 * stop still brings both engines to rest. */
	fresh(0xa5a5a5a5);
	assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)));
	calls = sim.calls;
	for (i = 1; i <= calls; i++) {
		fresh(0xa5a5a5a5);
		sim.strict = true;
		sim.fail = i;
		assert(uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) == -EIO);
		sim.fail = 0;
		if (i <= 2) {
			assert(uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) == -EIO);
			assert(sim.calls == i && !sim.writes);
		}
		assert(!p.running || (!uf_ponip_stop(&p) && stopped()));
		assert(!uf_ponip_release(&p));
		assert(!block.deasserts && !second.deasserts);
	}
	/* A stop that fails keeps the memory and can be repeated. */
	fresh(0);
	assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)));
	sim.calls = 0;
	assert(!uf_ponip_stop(&p));
	stop = sim.calls;
	for (i = 1; i <= stop; i++) {
		fresh(0);
		assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)));
		sim.calls = 0;
		sim.fail = i;
		assert(uf_ponip_stop(&p) == -EIO && p.running && uf_ponip_release(&p) == -EBUSY);
		assert(!uf_ponip_stop(&p) && stopped() && !uf_ponip_release(&p));
	}
	/* What traffic or memory depends on must read back. The rest is told
	 * once, because the factory never looked at it. */
	{
		static const unsigned int final[] = {
			UF_PONIP_VALID + 4, UF_PONIP_TCONT, UF_PONIP_MEMBER, UF_PONIP_SELECT,
			UF_PONIP_UP_DMA, UF_PONIP_DOWN_DMA, UF_PONIP_UP, UF_PONIP_DS,
		};
		static const unsigned int told[] = {
			UF_PONIP_CIR, UF_PONIP_LEVEL + 8, 0xf0a0dc, 0x011144, 0x013014, UF_PONIP_FORCE,
		};

		for (i = 0; i < ARRAY_SIZE(final); i++) {
			fresh(0xa5a5a5a4);
			sim.sticky = final[i];
			assert(uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) == -EIO);
		}
		for (i = 0; i < ARRAY_SIZE(told); i++) {
			fresh(0xa5a5a5a4);
			sim.sticky = told[i];
			assert(!uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) && p.odd && sim.reports == 1);
		}
	}
	/* Refused before the first write. */
	fresh(0);
	sim.switched = true;
	assert(uf_ponip_start(&p, rows, ARRAY_SIZE(rows)) == -EACCES && !sim.writes && !p.running);
	fresh(0);
	assert(uf_ponip_start(&p, rows, 0) == -EINVAL && uf_ponip_start(&p, NULL, 1) == -EINVAL &&
	       uf_ponip_start(NULL, rows, 1) == -EINVAL && !sim.calls);
	for (i = 0; i < ARRAY_SIZE(wrong); i++) {
		fresh(0);
		assert(uf_ponip_start(&p, wrong + i, 1) == -EINVAL && !uf_ponip_stop(&p) && stopped());
	}
	/* Both buffers, on whole pages, or none. */
	for (i = 1; i <= 3; i++) {
		memset(&sim, 0, sizeof(sim));
		memset(&p, 0, sizeof(p));
		sim.no_memory = i;
		sim.skew = i == 3 ? 0x800 : 0;
		assert(uf_ponip_reserve(&p, &dev, &map) == -ENOMEM && !sim.allocated && !p.up && !p.down);
		sim.rtnl = true;
		assert(uf_ponip_start(&p, rows, 1) == -EINVAL && !sim.calls);
	}
	printf("Packet buffer: 4 kinds of garbage, %u accesses each refused, %u stops repeated\n", calls, stop);
	return 0;
}
#endif
