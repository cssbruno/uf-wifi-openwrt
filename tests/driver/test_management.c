// SPDX-License-Identifier: GPL-2.0-only
/* Pure byte-array tests of the dedicated management profile. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "rtl9607c_management.h"

static void addresses(unsigned int proto, unsigned char *p, unsigned int len, unsigned int offset)
{
	static const unsigned char prefixes[][3] = {
		{ 192, 168, 57 }, { 192, 168, 58 }, { 192, 168, 59 },
		{ 192, 169, 58 }, { 193, 168, 58 }, { 0, 0, 0 },
	};
	unsigned char saved[4];
	unsigned int i, n;

	memcpy(saved, p + offset, sizeof(saved));
	for (i = 0; i < sizeof(prefixes)/sizeof(prefixes[0]); i++) {
		memcpy(p + offset, prefixes[i], 3);
		for (n = 0; n <= 255; n++) {
			p[offset + 3] = n;
			assert(uf_management_permitted(proto, p, len, len) == (i != 1));
		}
	}
	memcpy(p + offset, saved, sizeof(saved));
}

int main(void)
{
	unsigned char bytes[64], *p;
	unsigned int i, n, align;

	for (align = 0; align < 4; align++) {
		p = bytes + align;
		memset(p, 0, 60);
		p[0] = 0x45;
		p[3] = 20;
		addresses(0x800, p, 20, 12);
		addresses(0x800, p, 20, 16);
		assert(uf_management_permitted(0x800, p, 20, 46));
		for (i = 0; i < 20; i++) {
			assert(!uf_management_permitted(0x800, p, i, 20));
			assert(!uf_management_permitted(0x800, p, 20, i));
		}
		for (i = 0; i < 256; i++) {
			p[0] = i;
			for (n = 0; n <= 61; n++) {
				p[3] = n;
				assert(uf_management_permitted(0x800, p, 20, 60) ==
				       (i >= 0x45 && i <= 0x4f && (i & 15) * 4 <= n && n <= 60));
			}
		}
		memset(p, 0, 60);
		p[1] = 1;
		p[2] = 8;
		p[4] = 6;
		p[5] = 4;
		p[7] = 1;
		addresses(0x806, p, 28, 14);
		addresses(0x806, p, 28, 24);
		p[7] = 2;
		assert(uf_management_permitted(0x806, p, 28, 46));
		for (i = 0; i < 28; i++) {
			assert(!uf_management_permitted(0x806, p, i, 28));
			assert(!uf_management_permitted(0x806, p, 28, i));
		}
		for (i = 0; i < 6; i++) {
			p[i] ^= 0x80;
			assert(!uf_management_permitted(0x806, p, 28, 28));
			p[i] ^= 0x80;
		}
	}
	assert(!uf_management_permitted(0x800, NULL, 20, 20));
	assert(!uf_management_permitted(0x806, NULL, 28, 28));
	assert(uf_management_permitted(0x86dd, NULL, 0, 0));
	assert(uf_management_permitted(0x88b5, NULL, 0, 0));
	puts("Wired isolation: 24576 address cases, 63488 IPv4 lengths, four alignments, short headers refused.");
	return 0;
}
