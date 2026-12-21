/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_MIB_H
#define UF_RTL9607C_MIB_H

#include "rtl9607c_service.h"

/* G.988 A.3 and I.1. The serial and T-CONT instance are fixed for the
 * activation epoch. Latch the mutable part once, independently of Get.
 */
struct uf_mib {
	struct uf_path snapshot;
	unsigned long long last_ns;
	unsigned int count;
	unsigned char sync, snapshot_sync;
};

static inline void uf_put16(unsigned char *p, unsigned int value)
{
	p[0] = value >> 8;
	p[1] = value;
}

static inline unsigned char uf_mib_increment(unsigned char value)
{
	return value == 255 ? 1 : value + 1;
}

/* Only expose attributes backed by the current implementation. No inferred
 * encryption, optical levels, queue capabilities or vendor-specific MEs.
 * Get has 25 bytes for values, Upload Next has 26. The largest set below
 * is 21 bytes. Omitted attributes never occupy space in the wire image.
 */
static inline unsigned int uf_mib_mask(unsigned int entity)
{
	switch (entity) {
	case 2:   return 0x8000; /* ONU data */
	case 256: return 0xa000; /* ONU-G vendor and serial */
	case 257: return 0xc000; /* ONU2-G equipment and OMCC message set */
	case 262: return 0xe000; /* T-CONT allocation, deprecated, null policy */
	case 268: return 0xfa80; /* GEM CTP, excluding UNI count and encryption */
	default:  return 0;
	}
}

static inline void uf_mib_values(const struct uf_onu_serial *sn, unsigned int tcont,
				 const struct uf_path *path, unsigned int sync,
				 unsigned int entity, unsigned int mask, unsigned char *p)
{
	static const unsigned char equipment[20] = "UF-WIFI rev. A";

	switch (entity) {
	case 2:
		if (mask & 0x8000)
			*p = sync;
		break;
	case 256:
		if (mask & 0x8000) {
			memcpy(p, sn->bytes, 4);
			p += 4;
		}
		if (mask & 0x2000)
			memcpy(p, sn->bytes, sizeof(sn->bytes));
		break;
	case 257:
		if (mask & 0x8000) {
			memcpy(p, equipment, sizeof(equipment));
			p += sizeof(equipment);
		}
		if (mask & 0x4000)
			*p = 0xa4; /* Annex A baseline only */
		break;
	case 262:
		if (mask & 0x8000) {
			uf_put16(p, path->assigned ? path->alloc : 0xffff);
			p += 2;
		}
		if (mask & 0x4000)
			*p++ = 1;
		if (mask & 0x2000)
			*p = 0;
		break;
	case 268:
		if (mask & 0x8000) {
			uf_put16(p, path->gem);
			p += 2;
		}
		if (mask & 0x4000) {
			uf_put16(p, tcont);
			p += 2;
		}
		if (mask & 0x2000)
			*p++ = 3;
		if (mask & 0x1000) {
			uf_put16(p, path->upstream);
			p += 2;
		}
		if (mask & 0x0800) {
			uf_put16(p, path->us_descriptor);
			p += 2;
		}
		if (mask & 0x0200) {
			uf_put16(p, path->downstream);
			p += 2;
		}
		if (mask & 0x0080)
			uf_put16(p, path->ds_descriptor);
		break;
	}
}

static inline unsigned int uf_mib_instance(unsigned int entity, unsigned int tcont,
					    const struct uf_path *path)
{
	return entity == 262 ? tcont : entity == 268 ? path->ctp : 0;
}

/* G.988 A.3.6-8. Replies arrive zeroed. Do not use unknown masks to
 * parse variable-width Set payloads or to change a subset of the object.
 */
static inline void uf_mib_get(const struct uf_onu_serial *sn, unsigned int tcont,
			      const struct uf_path *path, unsigned int sync,
			      const unsigned char *m, unsigned char *r)
{
	unsigned int entity = uf_be16(m + 4), mask = uf_be16(m + 8);
	unsigned int supported = uf_mib_mask(entity);

	if (!supported) {
		r[8] = 4;
	} else if ((entity == 268 && !path->created) ||
		   uf_be16(m + 6) != uf_mib_instance(entity, tcont, path)) {
		r[8] = 5;
	} else if (!mask) {
		r[8] = 3;
	} else {
		if (mask & ~supported) {
			r[8] = 9;
			uf_put16(r + 36, mask & ~supported);
		}
		uf_put16(r + 9, mask & supported);
		uf_mib_values(sn, tcont, path, sync, entity, mask & supported, r + 11);
	}
}

static inline void uf_mib_set_sync(struct uf_mib *mib, const unsigned char *m,
				   unsigned char *r)
{
	if (uf_be16(m + 6))
		r[8] = 5;
	else if (uf_be16(m + 8) != 0x8000)
		r[8] = 3;
	else
		mib->sync = uf_mib_increment(m[10]);
}

/* One snapshot per OMCC. Sequence numbers are zero-based; invalid,
 * expired or missing snapshots produce a zero-filled response body.
 */
static inline void uf_mib_upload(struct uf_mib *mib, const struct uf_onu_serial *sn,
				 unsigned int tcont, const struct uf_path *path,
				 unsigned long long now, const unsigned char *m, unsigned char *r)
{
	static const unsigned int entities[] = { 2, 256, 257, 262, 268 };
	unsigned int seq = uf_be16(m + 8), entity, mask;

	if (m[2] == 0x4d) {
		mib->snapshot = *path;
		mib->snapshot_sync = mib->sync;
		mib->last_ns = now;
		mib->count = sizeof(entities) / sizeof(entities[0]) - !path->created;
		uf_put16(r + 8, mib->count);
		return;
	}
	if (now < mib->last_ns || now - mib->last_ns >= 60000000000ULL)
		mib->count = 0;
	if (seq >= mib->count)
		return;
	mib->last_ns = now;
	entity = entities[seq];
	mask = uf_mib_mask(entity);
	uf_put16(r + 8, entity);
	uf_put16(r + 10, uf_mib_instance(entity, tcont, &mib->snapshot));
	uf_put16(r + 12, mask);
	uf_mib_values(sn, tcont, &mib->snapshot, mib->snapshot_sync, entity, mask, r + 14);
}

#endif
