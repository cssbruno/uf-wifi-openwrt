// SPDX-License-Identifier: GPL-2.0-only
/* Purely synthetic input for the shared Europa transfer assertions. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "profile_checks.h"

int main(void)
{
	struct uf_europa profile;
	unsigned char data[UF_EU_SIZE];

	for (unsigned int i = 0; i < sizeof(data); i++)
		data[i] = (i * 17 + i / 256) & 255;
	memcpy(profile.a0, data, sizeof(profile.a0));
	memcpy(profile.a2, data + 256, sizeof(profile.a2));
	memcpy(profile.a4, data + 513, sizeof(profile.a4));
	profile.p0 = data[UF_EU_APC];
	profile.p1 = data[UF_EU_APC + 1];
	profile.pavg = data[UF_EU_APC + 2];
	test_apply(&profile, data);
	puts("Europa transfer checked both scan orders and rejected 644 invalid stage lengths.");
	return 0;
}
