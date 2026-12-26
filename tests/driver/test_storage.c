/* SPDX-License-Identifier: GPL-2.0-only */
#include <assert.h>
#include "onu_storage.h"

int main(void)
{
	/* Python writer fixtures. The second record intentionally clears both fields. */
	unsigned char a[64] = "UFONUP1\0\0\0\0\1\0\043both LabS01AB00FF 02:00:00:ca:fe:01";
	unsigned char b[64] = "UFONUP1\0\0\0\0\2\1\007restore";
	unsigned char erased[64], initial[6] = {2, 4, 6, 7, 8, 9};
	struct uf_saved_profile got;
	unsigned int i;

	memset(erased, 0xff, sizeof(erased));
	memcpy(a + 60, "\x28\xba\x0a\xbd", 4);
	memcpy(b + 60, "\x36\x7c\xbc\x61", 4);
	assert(!uf_profile_select(erased, erased, initial, &got));
	assert(uf_profile_select(a, erased, initial, &got) == 1);
	assert(got.generation == 1 && !got.bench && got.edit.serial.present);
	assert(!memcmp(got.edit.serial.bytes, "LabS\x01\xab\x00\xff", 8));
	assert(!memcmp(got.edit.mac, "\x02\x00\x00\xca\xfe\x01", 6));
	assert(uf_profile_select(a, b, initial, &got) == 1);
	assert(got.generation == 2 && got.bench && !got.edit.serial.present);
	assert(!memcmp(got.edit.mac, initial, 6));
	assert(uf_profile_select(b, a, initial, &got) == -EINVAL);
	for (i = 0; i < 512; i++) {
		b[i/8] ^= 1 << (i%8);
		assert(uf_profile_select(a, b, initial, &got) == 2);
		assert(got.generation == 1 && !got.bench && got.edit.serial.present);
		assert(!memcmp(got.edit.serial.bytes, "LabS\x01\xab\x00\xff", 8));
		assert(!memcmp(got.edit.mac, "\x02\x00\x00\xca\xfe\x01", 6));
		assert(uf_profile_select(erased, b, initial, &got) == -EINVAL);
		b[i/8] ^= 1 << (i%8);
	}
	return 0;
}
