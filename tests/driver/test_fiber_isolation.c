// SPDX-License-Identifier: GPL-2.0-only
/* The two switch ports of the line after a bus error. The switch code, the
 * rule of the session and the opening are real, the registers are a model. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint16_t u16;
typedef uint32_t u32;
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((~0U >> (31 - (h))) & (~0U << (l)))
#define ASSERT_RTNL() assert(locked)

static bool locked = true;
static unsigned int complaints;

struct net_device { int id; };
static void netdev_err(struct net_device *dev, const char *text, int err) { complaints += dev && text && err; }
struct regmap { u32 iso[11]; unsigned int calls, first, last; bool lands; };
struct uf_switch_path { bool owned; };
struct uf_controller {
	struct regmap *map;
	struct { struct net_device *conduit, *pon; struct { bool blocked; } bank; } net;
	struct { bool running, power_fault; } io;
	struct { bool active; } omcc;
	struct uf_switch_path fabric;
};

/* Every transfer from the first to the last one fails. A write may land. */
static bool lost(struct regmap *m)
{
	m->calls++;
	return m->first && m->calls >= m->first && m->calls <= m->last;
}

static u32 *port(struct regmap *m, unsigned int reg)
{
	assert(reg >= 0x27000 && reg < 0x27000 + 44 && !(reg & 3));
	return &m->iso[(reg - 0x27000) / 4];
}

static int regmap_read(struct regmap *m, unsigned int reg, u32 *v)
{
	if (lost(m))
		return -EIO;
	*v = *port(m, reg);
	return 0;
}

static int regmap_update_bits(struct regmap *m, unsigned int reg, u32 mask, u32 v)
{
	bool fails = lost(m);

	assert(reg == 0x27000 + 4 * 5 || reg == 0x27000 + 4 * 9);
	if (!fails || m->lands)
		*port(m, reg) = (*port(m, reg) & ~mask) | v;
	return fails ? -EIO : 0;
}
#define regmap_set_bits(m, r, b) regmap_update_bits(m, r, b, b)
#define regmap_clear_bits(m, r, b) regmap_update_bits(m, r, b, 0)

#include "isolation.inc"

static struct net_device lan, pon;
static struct regmap map;
static struct uf_controller c;

static void fresh(void)
{
	unsigned int i;

	memset(&map, 0, sizeof(map));
	for (i = 0; i < 11; i++)
		map.iso[i] = i < 4 ? BIT(9) : i == 9 ? 0xf : 0;
	c = (struct uf_controller){ .map = &map, .net.pon = &pon };
	complaints = 0;
}

static bool apart(void)
{
	return !(map.iso[5] & BIT(9)) && !(map.iso[9] & BIT(5));
}

int main(void)
{
	unsigned int first, length, kept = 0, i;

	for (i = 0; i < 2; i++)
		for (first = 1; first <= 13; first++)
			for (length = 1; length <= 13; length++) {
				fresh();
				assert(!uf_switch_open(&map, &c.fabric) && c.fabric.owned);
				assert((map.iso[5] & BIT(9)) && (map.iso[9] & BIT(5)));
				map.calls = 0;
				map.first = first;
				map.last = first + length - 1;
				map.lands = i;
				uf_switch_close(&map, &c.fabric);
				/* Released only if really apart. Otherwise no session starts. */
				assert(c.fabric.owned || apart());
				assert(uf_session_barred(&c) == c.fabric.owned);
				if (!c.fabric.owned)
					continue;
				kept++;
				/* The bus is still broken: nothing is released. */
				map.calls = 0;
				map.first = 1;
				map.last = ~0U;
				uf_fiber_isolate(&c);
				assert(uf_session_barred(&c) && complaints == 1);
				/* Someone else still holds the line: no register is touched. */
				map.first = map.calls = 0;
				c.net.conduit = &lan;
				uf_fiber_isolate(&c);
				c.net.conduit = NULL;
				c.io.running = true;
				uf_fiber_isolate(&c);
				c.io.running = false;
				c.omcc.active = true;
				uf_fiber_isolate(&c);
				c.omcc.active = false;
				assert(!map.calls && uf_session_barred(&c));
				/* A LAN port that reaches the fiber keeps it closed. */
				map.iso[2] |= BIT(5);
				uf_fiber_isolate(&c);
				assert(uf_session_barred(&c) && map.iso[2] == (BIT(9) | BIT(5)));
				map.iso[2] &= ~BIT(5);
				/* The next opening confirms it, and a session can start. */
				uf_fiber_isolate(&c);
				assert(!uf_session_barred(&c) && apart() && complaints == 5);
				assert(map.iso[9] == 0xf && !uf_switch_open(&map, &c.fabric));
			}
	assert(kept > 100);
	/* A path that nobody holds costs no transfer. */
	fresh();
	uf_fiber_isolate(&c);
	assert(!map.calls && !complaints);
	printf("Switch ports: %u unconfirmed separations, all released by the next opening\n", kept);
	return 0;
}
