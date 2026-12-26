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

int main(void)
{
	static const char * const wrong[] = { "", "\n", "off\n", "010020", "010020\n\n", "01002\n", "0100200\n", "010030\n", "01002/\n", " 10020\n" };
	unsigned int i, n = ARRAY_SIZE(uf_lights_setup), seen[2] = { 0, 0 };

	assert(!uf_lights_parse("000000\n") && !uf_lights_parse("012012\n"));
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
		/* Each light has two bits of its own, and all of them fill the masks. */
		for (i = 0; i < UF_LIGHTS; i++) {
			char line[] = "000000\n";

			line[i] = '1';
			assert(!uf_lights_set(words, update, true, line));
			seen[0] += words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK;
			seen[1] += words[UF_LIGHTS_HIGH / 4] & UF_LIGHTS_HIGH_MASK;
			line[i] = '2';
			assert(!uf_lights_set(words, update, true, line));
			seen[0] += words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK;
			seen[1] += words[UF_LIGHTS_HIGH / 4] & UF_LIGHTS_HIGH_MASK;
		}
		assert(seen[0] == UF_LIGHTS_LOW_MASK && seen[1] == UF_LIGHTS_HIGH_MASK);
		seen[0] = seen[1] = 0;
		if (fill)
			break;
	}
	/* An error ends the order at once, and the next one starts over. */
	for (i = 1; i <= n + 2; i++) {
		fresh(0);
		fail_at = i;
		assert(uf_lights_set(words, update, false, "020020\n") == -EIO && calls == i);
	}
	puts("PASS lights");
	return 0;
}
