// SPDX-License-Identifier: GPL-2.0-only
/* The front lights: only the known bits change, in the right order. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define ARRAY_SIZE(x) (sizeof(x) / sizeof((x)[0]))
#include "rtl9607c_lights.h"

#define WORDS 0x10000
static unsigned int words[WORDS], touched[WORDS];
static unsigned int calls, fail_at;

static int update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	assert(ctx == words && !(reg & 3) && reg / 4 < WORDS && !(value & ~mask));
	if (++calls == fail_at)
		return -EIO;
	/* A pin changes hands only while its light is dark. */
	if (reg == 0x38 || reg == 0x3c)
		assert(!(words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK) && !(words[UF_LIGHTS_HIGH / 4] & UF_LIGHTS_HIGH_MASK));
	words[reg / 4] = (words[reg / 4] & ~mask) | value;
	touched[reg / 4] |= mask;
	return 0;
}

static void fresh(unsigned int fill)
{
	unsigned int i;

	for (i = 0; i < WORDS; i++)
		words[i] = fill;
	memset(touched, 0, sizeof(touched));
	calls = fail_at = 0;
}

/* All 4096 patterns, including slow and fast at the same time. The bus
 * should only see the steady levels. A steady pattern needs no more work. */
static void check_cycles(void)
{
	char order[UF_LIGHTS_LINE] = "000000\n", frame[UF_LIGHTS_LINE];
	unsigned int bits, tick, i, step, next;

	assert(UF_LIGHTS_TICK_MS == 250);
	fresh(~0U);
	for (bits = 0; bits < 4096; bits++) {
		for (i = 0; i < UF_LIGHTS; i++)
			order[i] = '0' + ((bits >> (2 * i)) & 3);
		assert(!uf_lights_parse(order));
		step = strchr(order, '3') ? 1 : strchr(order, '2') ? 4 : 0;
		for (tick = 0; tick < 8; tick += step ? step : 8) {
			next = uf_lights_frame(order, tick, frame);
			assert(next == step && !uf_lights_parse(frame));
			assert(!uf_lights_set(words, update, true, frame));
			for (i = 0; i < UF_LIGHTS; i++) {
				unsigned int word = words[uf_lights_place[i].reg / 4];
				bool on = order[i] == '1' || (order[i] == '2' && tick < 4) ||
					  (order[i] == '3' && tick % 2 == 0);

				assert(((word >> uf_lights_place[i].shift) & 3) == on);
			}
		}
	}
	assert(!(touched[0x38 / 4] | touched[0x3c / 4]));
	assert(touched[UF_LIGHTS_LOW / 4] == UF_LIGHTS_LOW_MASK);
	assert(touched[UF_LIGHTS_HIGH / 4] == UF_LIGHTS_HIGH_MASK);
}

int main(void)
{
	static const char * const wrong[] = { "", "\n", "off\n", "010020", "010020\n\n", "01002\n", "0100200\n", "010040\n", "01002/\n", " 10020\n" };
	unsigned int i, n = ARRAY_SIZE(uf_lights_setup);

	assert(!uf_lights_parse("000000\n") && !uf_lights_parse("012013\n"));
	for (i = 0; i < ARRAY_SIZE(wrong); i++)
		assert(uf_lights_parse(wrong[i]) == -EINVAL);

	for (unsigned int fill = 0; ; fill = ~0U) {
		fresh(fill);
		assert(!uf_lights_set(words, update, false, "010010\n") && calls == n + 2);
		assert((words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK) == 0x10000100);
		/* Everything outside the masks is as it was. */
		for (i = 0; i < WORDS; i++)
			assert((words[i] & ~touched[i]) == (fill & ~touched[i]));
		/* The pins of the laser and of the other bus stay where they are. */
		assert(touched[0x38 / 4] == 0x00301600 && touched[0x3c / 4] == 0x8 && !touched[0x1e04c / 4]);
		assert(!(touched[0x38 / 4] & (1U << 2 | 1U << 4 | 1U << 30 | 3U << 0)));
		calls = 0;
		assert(!uf_lights_set(words, update, true, "000000\n") && calls == 2);
		assert(!(words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK));
		/* Confirm the exact location of every light, independently of the driver table. */
		for (i = 0; i < UF_LIGHTS; i++) {
			static const unsigned int shift[] = { 6, 8, 10, 26, 28, 2 };
			char line[] = "000000\n";

			line[i] = '1';
			assert(!uf_lights_set(words, update, true, line));
			assert((words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK) == (i < 5 ? 1U << shift[i] : 0));
			assert((words[UF_LIGHTS_HIGH / 4] & UF_LIGHTS_HIGH_MASK) == (i == 5 ? 4U : 0));
		}
		if (fill)
			break;
	}
	check_cycles();
	fresh(0);
	assert(uf_lights_set(words, update, false, "020020\n") == -EINVAL && !calls);
	assert(uf_lights_set(words, update, true, "030030\n") == -EINVAL && !calls);
	/* An error ends the order at once, and the next one starts over. */
	for (i = 1; i <= n + 2; i++) {
		fresh(0);
		fail_at = i;
		assert(uf_lights_set(words, update, false, "010010\n") == -EIO && calls == i);
	}
	puts("PASS lights");
	return 0;
}
