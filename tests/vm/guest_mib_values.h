/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_GUEST_MIB_VALUES_H
#define UF_GUEST_MIB_VALUES_H

/* Independent expected byte strings for the isolated VM's inventory
 * and service. Do not call the encoder under test or print attributes. */
static unsigned int guest_mib_expected(const unsigned char identity[8], unsigned int revision,
				       unsigned int entity, unsigned int id, unsigned int mask,
				       unsigned char out[32])
{
	static const unsigned char ani[] = { 0, 0, 1, 0, 48, 4, 0, 5, 9 };
	static const unsigned char features[] = { 1, 1, 0, 8, 0, 1 };
	static const unsigned char iw[] = { 1, 0x45, 1, 0, 3, 0, 0, 0, 1, 0 };
	static const unsigned char ctp[] = { 6, 0xbc, 0x80, 1, 3, 0x80, 2, 0, 0, 0, 0x23, 0, 0 };

	memset(out, 0, 32);
	if (revision != 2 && revision != 6 && revision != 10)
		return 0;
	switch (entity) {
	case 2:
		out[0] = revision == 6 ? 4 : 0;
		return !id && mask == 0x8000 ? 1 : 0;
	case 5:
		out[0] = 255;
		return id == 256 && mask == 0xc000 ? 2 : 0;
	case 7:
		memcpy(out, id ? "TEST-B" : "TEST-A", 6);
		out[14] = out[15] = !id;
		out[16] = 1;
		return id < 2 && mask == 0xf000 ? 17 : 0;
	case 256:
		if (id)
			return 0;
		if (mask == 0x5600) {
			memcpy(out, "VM-TEST", 7);
			return 17;
		}
		memcpy(out, identity, 4);
		if (mask == 0xa000) {
			memcpy(out + 4, identity, 8);
			return 12;
		}
		memcpy(out + 4, "VM-TEST", 7);
		memcpy(out + 18, identity, 8);
		return mask == 0xf600 ? 29 : 0;
	case 257:
		if (id)
			return 0;
		if (mask == 0x1f00) {
			memcpy(out, features, sizeof(features));
			return sizeof(features);
		}
		memcpy(out, "UF-WIFI rev. A", sizeof("UF-WIFI rev. A") - 1);
		out[20] = 0xb4;
		if (mask == 0xc000)
			return 21;
		memcpy(out + 21, features, sizeof(features));
		return mask == 0xdf00 ? 27 : 0;
	case 262:
		/* Bound from the PLOAM assignment before and after the Set. */
		out[0] = 5;
		out[1] = 0xab;
		out[2] = 1;
		return id == 0x8001 && mask == 0xe000 ? 4 : 0;
	case 263:
		memcpy(out, ani, sizeof(ani));
		return id == 1 && mask == 0xfe00 ? sizeof(ani) : 0;
	case 266:
		memcpy(out, iw, sizeof(iw));
		return revision == 6 && id == 10 && mask == 0xf300 ? sizeof(iw) : 0;
	case 268:
		memcpy(out, ctp, sizeof(ctp));
		return revision == 6 && id == 0x145 && mask == 0xfa80 ? sizeof(ctp) : 0;
	case 272:
		out[1] = 48;
		return revision == 6 && id == 1 && mask == 0x8000 ? 2 : 0;
	}
	return 0;
}
#endif
