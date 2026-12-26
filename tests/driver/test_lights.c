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
	static const char * const wrong[] = { "", "\n", "off", "off\n\n", "offline\n", "ON\n", " off\n", "online \n", "blink\n" };
	unsigned int i, n = ARRAY_SIZE(uf_lights_setup);

	assert(uf_lights_parse("off\n") == 0 && uf_lights_parse("waiting\n") == 1 && uf_lights_parse("online\n") == 2);
	for (i = 0; i < ARRAY_SIZE(wrong); i++)
		assert(uf_lights_parse(wrong[i]) == -EINVAL);

	for (unsigned int fill = 0; ; fill = ~0U) {
		fresh(fill);
		assert(!uf_lights_set(words, update, false, 2) && calls == n + 2);
		assert((words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK) == 0x10000100);
		/* Everything outside the masks is as it was. */
		for (i = 0; i < WORDS; i++)
			assert((words[i] & ~touched[i]) == (fill & ~touched[i]));
		/* The pins of the laser and of the other bus stay where they are. */
		assert(touched[0x38 / 4] == 0x00301600 && touched[0x3c / 4] == 0x8 && !touched[0x1e04c / 4]);
		assert(!(touched[0x38 / 4] & (1U << 2 | 1U << 4 | 1U << 30 | 3U << 0)));
		calls = 0;
		assert(!uf_lights_set(words, update, true, 0) && calls == 2);
		assert(!(words[UF_LIGHTS_LOW / 4] & UF_LIGHTS_LOW_MASK));
		if (fill)
			break;
	}
	/* An error ends the order at once, and the next one starts over. */
	for (i = 1; i <= n + 2; i++) {
		fresh(0);
		fail_at = i;
		assert(uf_lights_set(words, update, false, 1) == -EIO && calls == i);
	}
	puts("PASS lights");
	return 0;
}
