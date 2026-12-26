/* SPDX-License-Identifier: GPL-2.0-only */
/* The kernel's memcmp after memcmp.patch, against a plain byte loop, for all
 * alignments, lengths and positions of the first difference that matter. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define __visible
#define EXPORT_SYMBOL(name)
#define IS_ALIGNED(value, size) (((value) & ((size) - 1)) == 0)
#define memcmp patched_memcmp
int memcmp(const void *cs, const void *ct, size_t count);
#include "memcmp.inc"
#undef memcmp

static int sign(int value) { return (value > 0) - (value < 0); }

static int plain(const unsigned char *a, const unsigned char *b, size_t count)
{
	for (; count; a++, b++, count--)
		if (*a != *b)
			return *a < *b ? -1 : 1;
	return 0;
}

int main(void)
{
	static _Alignas(16) unsigned char a[96], b[96];
	unsigned int runs = 0;

	for (unsigned int x = 0; x < 8; x++)
		for (unsigned int y = 0; y < 8; y++)
			for (unsigned int count = 0; count <= 72; count++)
				for (unsigned int at = 0; at <= count + 1; at++)
					for (unsigned int kind = 0; kind < 5; kind++) {
						for (unsigned int i = 0; i < sizeof(a); i++)
							a[i] = b[i] = 0x5a;
						for (unsigned int i = 0; i < count + 2; i++)
							a[x + i] = b[y + i] = (unsigned char)(i * 37 + 11);
						/* The bytes after the first difference disagree the other way. */
						if (kind == 4) {
							a[x + at] = 0x80;
							b[y + at] = 0;
						} else if (kind) {
							a[x + at] = kind & 1 ? 0xff : 0x01;
							b[y + at] = kind & 1 ? 0x01 : 0xff;
							if (kind == 3 && at + 1 < count) {
								a[x + at + 1] = 0;
								b[y + at + 1] = 0xff;
							}
						}
						if (sign(patched_memcmp(a + x, b + y, count)) != plain(a + x, b + y, count)) {
							printf("Wrong order: offsets %u %u, length %u, difference at %u\n",
							       x, y, count, at);
							return 1;
						}
						runs++;
					}
	printf("OK: %u comparisons, %u-bit words\n", runs, (unsigned int)sizeof(long) * 8);
	return 0;
}
