/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_MIB_H
#define UF_RTL9607C_MIB_H

#include "rtl9607c_service.h"
#include "rtl9607c_links.h"
#include "rtl9607c_pm.h"

/* G.988 A.3 and I.1. The serial and T-CONT instance are fixed for the
 * activation epoch. Latch the mutable part once, independently of Get.
 */
struct uf_mib {
	struct uf_pm pm;
	struct uf_ani_levels levels;
	struct uf_software_image images[2];
	struct uf_path snapshot;
	struct uf_bridge_mib bridge;
	struct uf_links links;
	unsigned long long last_ns;
	unsigned int count, format;
	unsigned char sync, snapshot_sync;
};

/* G.988 Table 11.2.2-1 and A.1.4.2. MIB Reset is neither a new OMCC
 * session nor Get All Alarms. Keep the delivery sequence and the last
 * reported ANI bitmap so removing a power limit can clear an old alarm.
 * Keep the ONU-wide PM clock for any monitors the OLT creates again. */
static inline void uf_mib_reset(struct uf_mib *mib, unsigned long long now)
{
	struct uf_pm *pm = &mib->pm;
	struct uf_pm_notice pending = pm->pending;
	unsigned long long boundary = pm->boundary;
	unsigned int interval = pm->interval, sequence = pm->sequence;
	unsigned int ani = pm->ani.instance, reported = pm->ani.reported;

	memset(mib, 0, sizeof(*mib));
	pm->boundary = boundary;
	pm->interval = interval;
	pm->sequence = sequence;
	uf_ani_restart(&pm->ani, now);
	pm->ani.instance = ani;
	pm->ani.settings = uf_ani_settings(NULL);
	pm->ani.reported = reported;
	if (pending.cookie && pending.sequence) {
		/* The sequence was consumed at submission. Only mark the bitmap
		 * reported on TX success. All OLT-created slots are retired. */
		if (pending.slot != UF_PM_ANI_SLOT)
			pending.slot = UF_PM_RETIRED_SLOT;
		pm->pending = pending;
	}
}

static inline unsigned char uf_mib_increment(unsigned char value)
{
	return value == 255 ? 1 : value + 1;
}

/* Each value is appended in attribute order. Capabilities and software
 * inventory are supplied by the owner, never inferred from a boot flag. */
static inline unsigned int uf_mib_mask(const struct uf_mib_profile *p, unsigned int entity)
{
	switch (entity) {
	case 2:   return 0x8000;
	case 5:   return p->present ? 0xc000 : 0;
	case 7:   return p->present ? 0xf000 : 0;
	case 256: return p->present ? 0xf600 : 0xa000;
	case 257: return p->present ? 0xdf00 : 0xc000;
	case 262: return 0xe000;
	case 263: return p->present ? 0xfe00 | uf_ani_mask(p->ani) : 0;
	case 266: return 0xf300;
	case 268: return 0xfa80;
	case 272: return 0x8000;
	default:  return 0;
	}
}

/* G.988 9.1.2: only upstream queues outside circuit packs. On the
 * integrated router the PON pack already reports every upstream queue.
 * A profile without a list supplies the global count directly. */
static inline unsigned int uf_global_queues(const struct uf_mib_profile *p)
{
	unsigned int i, count = 0;

	if (!p->queue)
		return p->queues;
	if (p->tconts && uf_me_class(6))
		return 0;
	for (i = 0; i < p->queues; i++)
		count += !!(p->queue[i].id & 0x8000);
	return count;
}

/* At most 29 bytes (ONU-G). The caller splits long baseline reports. */
static inline unsigned int uf_mib_values(const struct uf_mib_profile *profile,
					 const struct uf_onu_serial *sn, unsigned int tcont,
					 const struct uf_path *path, unsigned int sync,
					 unsigned int entity, unsigned int instance,
					 unsigned int mask, unsigned char *dst)
{
	static const unsigned char equipment[20] = "UF-WIFI rev. A";
	unsigned char *p = dst;

#define UF_BYTE(bit, v) do { if (mask & (bit)) *p++ = (v); } while (0)
#define UF_WORD(bit, v) do { if (mask & (bit)) { uf_put16(p, (v)); p += 2; } } while (0)
#define UF_COPY(bit, v, n) do { if (mask & (bit)) { memcpy(p, (v), (n)); p += (n); } } while (0)
	switch (entity) {
	case 2:
		UF_BYTE(0x8000, sync);
		break;
	case 5:
		UF_BYTE(0x8000, profile->unit);
		UF_BYTE(0x4000, path->expected_type);
		break;
	case 7:
		if (instance > 1)
			return 0;
		UF_COPY(0x8000, profile->image[instance].version, 14);
		UF_BYTE(0x4000, profile->image[instance].committed);
		UF_BYTE(0x2000, profile->image[instance].active);
		UF_BYTE(0x1000, profile->image[instance].valid);
		break;
	case 256:
		UF_COPY(0x8000, sn->bytes, 4);
		UF_COPY(0x4000, profile->version, 14);
		UF_COPY(0x2000, sn->bytes, 8);
		UF_BYTE(0x1000, profile->traffic);
		UF_BYTE(0x0400, path->battery);
		UF_BYTE(0x0200, path->admin);
		break;
	case 257:
		UF_COPY(0x8000, equipment, sizeof(equipment));
		UF_BYTE(0x4000, profile->extended ? 0xb4 : 0xa4);
		UF_BYTE(0x1000, profile->security);
		UF_BYTE(0x0800, profile->security);
		UF_WORD(0x0400, uf_global_queues(profile));
		UF_BYTE(0x0200, profile->schedulers);
		UF_BYTE(0x0100, 1);
		break;
	case 262:
		UF_WORD(0x8000, path->assigned ? path->alloc : 0xffff);
		UF_BYTE(0x4000, 1);
		UF_BYTE(0x2000, 0);
		break;
	case 263:
		UF_BYTE(0x8000, 0);
		UF_WORD(0x4000, profile->tconts ? profile->tconts : 1);
		UF_WORD(0x2000, path->block ? path->block : 48);
		UF_BYTE(0x1000, 4);
		UF_BYTE(0x0800, 0);
		UF_BYTE(0x0400, path->sf ? path->sf : 5);
		UF_BYTE(0x0200, path->sd ? path->sd : 9);
		break;
	case 266:
		UF_WORD(0x8000, path->ctp);
		UF_BYTE(0x4000, path->passive ? 6 : path->mapper ? 5 : 1);
		UF_WORD(0x2000, path->bridge);
		UF_WORD(0x1000, path->iw_tp);
		UF_WORD(0x0200, path->gal);
		UF_BYTE(0x0100, 0);
		break;
	case 268:
		UF_WORD(0x8000, path->gem);
		UF_WORD(0x4000, path->passive ? path->tcont : tcont);
		UF_BYTE(0x2000, path->passive ? 2 : 3);
		UF_WORD(0x1000, path->upstream);
		UF_WORD(0x0800, path->us_descriptor);
		UF_WORD(0x0200, path->downstream);
		UF_WORD(0x0080, path->ds_descriptor);
		break;
	case 272:
		UF_WORD(0x8000, path->payload);
		break;
	}
#undef UF_BYTE
#undef UF_WORD
#undef UF_COPY
	return p - dst;
}

static inline int uf_mib_instance(const struct uf_mib_profile *p, unsigned int entity,
				   unsigned int tcont,
				   const struct uf_path *path, unsigned int id)
{
	switch (entity) {
	case 5:   return id == 0x100;
	case 7:   return id <= 1;
	case 262: return id == tcont;
	case 263: return id == uf_ani_id(p);
	case 266: return path->iw_present && id == path->iw;
	case 268: return path->created && id == path->ctp;
	case 272: return path->gal_present && id == path->gal;
	default:  return !id;
	}
}

/* Keep controls and measurements in G.988 attribute order even when
 * one of the two measurement fields is unavailable. */
static inline unsigned int uf_ani_append(struct uf_ani_levels levels, unsigned int mask,
					 unsigned char *out)
{
	unsigned int n = 0;

	mask &= levels.mask;
	if (mask & UF_ANI_ARC)
		out[n++] = levels.settings.arc;
	if (mask & UF_ANI_INTERVAL)
		out[n++] = levels.settings.interval;
	if (mask & UF_ANI_RX_MASK) {
		uf_put16(out + n, levels.rx);
		n += 2;
	}
	if (mask & 0x0020)
		out[n++] = levels.settings.rx_low;
	if (mask & 0x0010)
		out[n++] = levels.settings.rx_high;
	if (mask & UF_ANI_TX_MASK) {
		uf_put16(out + n, levels.tx);
		n += 2;
	}
	if (mask & 0x0002)
		out[n++] = levels.settings.tx_low;
	if (mask & 0x0001)
		out[n++] = levels.settings.tx_high;
	return n;
}

/* A.2.8 reserves the masks before the values. A.3.8 puts them at the
 * end of the message. Return the exact extended content length. */
static inline unsigned int uf_mib_get(const struct uf_mib_profile *profile,
				       const struct uf_onu_serial *sn, unsigned int tcont,
				       const struct uf_path *path, unsigned int sync,
				       const unsigned char *m, unsigned char *r, int ext,
				       unsigned long long now, const struct uf_ani_control *ani)
{
	unsigned int entity = uf_be16(m + 4), id = uf_be16(m + 6), mask = uf_be16(m + 8);
	unsigned int supported = uf_mib_mask(profile, entity), size = 0, failed = 0;
	unsigned char values[32];

	if (!supported)
		r[0] = 4;
	else if (!uf_mib_instance(profile, entity, tcont, path, id))
		r[0] = 5;
	else if (!mask)
		r[0] = 3;
	else {
		size = uf_mib_values(profile, sn, tcont, path, sync, entity, id,
				     mask & supported, values);
		if (entity == 263 && (mask & uf_ani_mask(profile->ani))) {
			struct uf_ani_levels levels = uf_ani_levels(profile->ani, ani, now);

			failed = mask & supported & (UF_ANI_RX_MASK | UF_ANI_TX_MASK) & ~levels.mask;
			size += uf_ani_append(levels, mask, values + size);
		}
		if (!ext && size > 25) {
			r[0] = 3;
			return 0;
		}
		if ((mask & ~supported) || failed) {
			r[0] = 9;
			uf_put16(r + (ext ? 3 : 28), mask & ~supported);
			uf_put16(r + (ext ? 5 : 30), failed);
		}
		uf_put16(r + 1, mask & supported & ~failed);
		memcpy(r + (ext ? 7 : 3), values, size);
	}
	return 7 + size;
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

/* Freeze all mutable fields at Upload. An extended report includes the
 * value length before the ME. Baseline reports split at attribute boundaries. */
struct uf_mib_row {
	unsigned int entity, id, mask;
};

static inline unsigned int uf_mib_rows(const struct uf_mib_profile *p,
					const struct uf_path *path, unsigned int tcont,
					int ext, unsigned int seq, struct uf_mib_row *row)
{
	unsigned int count = 0;

#define UF_ROW(me, inst, bits) do { if (count++ == seq) *row = (struct uf_mib_row){ (me), (inst), (bits) }; } while (0)
	UF_ROW(2, 0, 0x8000);
	UF_ROW(256, 0, ext ? uf_mib_mask(p, 256) : 0xa000);
	UF_ROW(257, 0, ext ? uf_mib_mask(p, 257) : 0xc000);
	UF_ROW(262, tcont, 0xe000);
	if (path->created)
		UF_ROW(268, path->ctp, 0xfa80);
	if (p->present) {
		UF_ROW(5, 0x100, 0xc000);
		UF_ROW(7, 0, 0xf000);
		UF_ROW(7, 1, 0xf000);
		UF_ROW(263, uf_ani_id(p), 0xfe00);
		if (!ext) {
			UF_ROW(256, 0, 0x5600);
			UF_ROW(257, 0, 0x1f00);
		}
	}
	if (path->gal_present)
		UF_ROW(272, path->gal, 0x8000);
	if (path->iw_present)
		UF_ROW(266, path->iw, 0xf300);
#undef UF_ROW
	return count;
}

static inline unsigned int uf_mib_upload(struct uf_mib *mib, const struct uf_mib_profile *p,
					  const struct uf_onu_serial *sn, unsigned int tcont,
					  const struct uf_path *now_path,
					  const struct uf_bridge_mib *bridge,
					  const struct uf_links *links, unsigned long long now,
					  const unsigned char *m, unsigned char *r, int ext)
{
	struct uf_mib_row row = { 0 };
	unsigned int seq = uf_be16(m + 8), size, fixed, own;
	/* The selected connection is one of the links. Report it there. */
	static const struct uf_path none;
	const struct uf_path *path = p->tconts ? &none : now_path;
	struct uf_link_view view;
	unsigned char get[10] = { 0 };
	unsigned char *me = r + (ext ? 2 : 0);
	struct uf_me value;

	if (m[2] == 0x4d) {
		mib->levels = uf_ani_levels(p->ani, &mib->pm.ani, now);
		memcpy(mib->images, p->image, sizeof(mib->images));
		mib->snapshot = *now_path;
		mib->bridge = *bridge;
		if (p->tconts)
			mib->links = *links;
		mib->snapshot_sync = mib->sync;
		mib->last_ns = now;
		mib->format = ext;
		mib->count = uf_mib_rows(p, path, tcont, ext, 0, &row) +
			     uf_bridge_rows(p, bridge, ext, 0, &row.entity, &row.id, &row.mask);
		if (p->tconts)
			mib->count += uf_links_rows(p, links, tcont, ext, 0, &row.entity, &row.id,
						    &row.mask);
		mib->count += uf_pm_freeze(&mib->pm, ext);
		uf_put16(r, mib->count);
		return 2;
	}
	if (now < mib->last_ns || now - mib->last_ns >= 60000000000ULL)
		mib->count = 0;
	if (seq >= mib->count || mib->format != (unsigned int)ext)
		return 0;
	mib->last_ns = now;
	if (seq >= mib->count - mib->pm.rows)
		return uf_pm_upload(&mib->pm, seq - (mib->count - mib->pm.rows), r, ext);
	fixed = uf_mib_rows(p, p->tconts ? &none : &mib->snapshot, tcont, ext, seq, &row);
	own = fixed;
	if (seq >= fixed)
		own += uf_bridge_rows(p, &mib->bridge, ext, seq - fixed, &row.entity, &row.id,
				      &row.mask);
	if (seq >= own)
		uf_links_rows(p, &mib->links, tcont, ext, seq - own, &row.entity, &row.id, &row.mask);
	if (row.entity == 263)
		row.mask |= mib->levels.mask;
	uf_put16(me, row.entity);
	uf_put16(me + 2, row.id);
	uf_put16(me + 4, row.mask);
	if (p->tconts && (row.entity == 262 || row.entity == 266 || row.entity == 268 ||
			  row.entity == 272)) {
		uf_put16(get + 4, row.entity);
		uf_put16(get + 6, row.id);
		uf_links_view(p, &mib->links, tcont, get, &view);
		size = uf_mib_values(p, sn, view.tcont, &view.path, 0, row.entity, row.id, row.mask,
				     me + 6);
	} else if (seq < fixed && row.entity == 7) {
		const struct uf_software_image *image = &mib->images[row.id];

		memcpy(me + 6, image->version, 14);
		me[20] = image->committed;
		me[21] = image->active;
		me[22] = image->valid;
		size = 17;
	} else if (seq < fixed)
		size = uf_mib_values(p, sn, tcont, &mib->snapshot, mib->snapshot_sync,
				     row.entity, row.id, row.mask, me + 6);
	else if (seq >= own)
		size = uf_me_values(uf_me_class(row.entity),
				    uf_links_me(&mib->links, row.entity, row.id), 0, row.mask, me + 6);
	else if (uf_me_read(p, &mib->bridge, row.entity, row.id, &value)) {
		uf_pack_identity(p, sn, &value);
		size = uf_me_values(uf_me_class(row.entity), &value, 0, row.mask, me + 6);
	} else
		return 0;
	if (row.entity == 263)
		size += uf_ani_append(mib->levels, row.mask, me + 6 + size);
	if (ext)
		uf_put16(r, size);
	return 8 + size;
}
#endif
