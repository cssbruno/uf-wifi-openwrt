/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_ONU_STORAGE_H
#define UF_ONU_STORAGE_H

#include "onu_identity.h"

/* Two separate 64 KiB erase units in the unused tail of the second
 * rootfs on this 32 MiB board. Only the first 64 bytes contain data.
 * The bootloader on the bench owns updates. Linux has no flash writer.
 */
#define UF_RECORD_SIZE 64
struct uf_saved_profile {
	struct uf_onu_edit edit;
	unsigned int generation;
	unsigned char bench;
};

static inline unsigned int uf_record_uint(const unsigned char *p)
{
	return (unsigned int)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3];
}

static inline unsigned int uf_record_crc(const unsigned char *p)
{
	unsigned int crc = ~0U, i, j;

	for (i = 0; i < UF_RECORD_SIZE - 4; i++) {
		crc ^= p[i];
		for (j = 0; j < 8; j++)
			crc = (crc >> 1) ^ (crc & 1 ? 0xedb88320U : 0);
	}
	return ~crc;
}

static inline int uf_record_decode(const unsigned char *p, unsigned int slot,
				   const unsigned char initial[6], struct uf_saved_profile *out)
{
	struct uf_saved_profile profile = {0};
	unsigned int i, n = p[13];

	for (i = 0; i < UF_RECORD_SIZE && p[i] == 0xff; i++)
		;
	if (i == UF_RECORD_SIZE)
		return 0;
	profile.generation = uf_record_uint(p + 8);
	if (memcmp(p, "UFONUP1\0", 8) || uf_record_uint(p + 60) != uf_record_crc(p) ||
	    !profile.generation || ((profile.generation - 1) & 1) != slot ||
	    p[12] > 1 || !n || n > 35 || p[13+n] == '\n')
		return -EINVAL;
	for (i = 14+n; i < 60; i++)
		if (p[i])
			return -EINVAL;
	profile.bench = p[12];
	if (uf_onu_parse((const char *)p + 14, n, initial, &profile.edit))
		return -EINVAL;
	*out = profile;
	return 1;
}

/* Never merge fields across generations. A torn write in one sector
 * leaves the other usable. A valid reset record supersedes older data.
 */
static inline int uf_profile_select(const unsigned char *a, const unsigned char *b,
				    const unsigned char initial[6], struct uf_saved_profile *out)
{
	struct uf_saved_profile first = {0}, second = {0};
	int x = uf_record_decode(a, 0, initial, &first);
	int y = uf_record_decode(b, 1, initial, &second);

	memset(out, 0, sizeof(*out));
	if (x <= 0 && y <= 0)
		return x < 0 || y < 0 ? -EINVAL : 0;
	*out = first.generation > second.generation ? first : second;
	return x < 0 || y < 0 ? 2 : 1;
}
#endif
