/* SPDX-License-Identifier: GPL-2.0-only */
/* The kernel's memmove after memmove.patch, against a copy through a second
 * buffer, for the lengths, alignments and distances of tags in a frame. */
#include <stdio.h>
#include <string.h>

void *patched_memmove(void *dst, const void *src, size_t count);

int main(void)
{
	static _Alignas(16) unsigned char a[128], b[128], copy[64];
	unsigned int runs = 0;

	for (unsigned int from = 32; from < 40; from++)
		for (int by = -28; by <= 28; by++)
			for (unsigned int count = 0; count <= 40; count++) {
				unsigned int to = from + by;

				for (unsigned int i = 0; i < sizeof(a); i++)
					a[i] = b[i] = (unsigned char)(i * 37 + 11);
				memcpy(copy, b + from, count);
				memcpy(b + to, copy, count);
				/* The whole buffer, so that a byte outside the area counts too. */
				if (patched_memmove(a + to, a + from, count) != a + to || memcmp(a, b, sizeof(a))) {
					printf("Wrong copy: from %u to %u, length %u\n", from, to, count);
					return 1;
				}
				runs++;
			}
	printf("OK: %u copies\n", runs);
	return 0;
}
