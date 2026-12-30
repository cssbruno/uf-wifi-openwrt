/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_ACTIONS_H
#define UF_RTL9607C_ACTIONS_H

#include "rtl9607c_mib.h"

/* G.988 9.1.4, A.2.21..36 and I.3. No default image destination or
 * restart handler. The owner must provide exclusive staging memory and
 * independently authenticate and store the image before returning success.
 * All callbacks except confirmed run under RTNL. Return an OMCI result.
 * authorize_* only check readiness. confirmed schedules the authorized action
 * after the corresponding reply has left the DMA ring, once per transaction. */
struct uf_omci_owner {
	void *ctx;
	unsigned char *staging;
	unsigned int capacity, window;
	int (*store)(void *, unsigned long long, unsigned int, const unsigned char *,
		     unsigned int, unsigned char version[14]);
	int (*commit)(void *, unsigned long long, unsigned int);
	int (*authorize_activate)(void *, unsigned long long, unsigned int, unsigned int);
	int (*authorize_reboot)(void *, unsigned long long, unsigned int);
	void (*confirmed)(void *, unsigned long long, unsigned int, unsigned int);
};

struct uf_download {
	unsigned long long epoch;
	unsigned int id, size, window, next, offset, crc, start, saved_crc, failed;
};

static inline void uf_download_clear(struct uf_download *d, const struct uf_omci_owner *owner)
{
	if (d->epoch && owner && owner->staging && d->size <= owner->capacity) {
#ifdef __KERNEL__
		memzero_explicit(owner->staging, d->size);
#else
		memset(owner->staging, 0, d->size);
#endif
	}
	memset(d, 0, sizeof(*d));
}

static inline int uf_image_sink(const struct uf_mib_profile *p)
{
	const struct uf_omci_owner *o = p->management;

	return p->present && o && o->store && o->staging && o->capacity && o->window && o->window <= 256;
}

/* G.988 9.12.8. Neither capability table is included in MIB uploads.
 * Keep the two reads independent, including a Get of both sizes at once. */
struct uf_omci_catalog {
	unsigned long long last[2];
	unsigned int size[2];
	unsigned char data[2][96];
};

static inline void uf_catalog_snapshot(struct uf_omci_catalog *tables, const struct uf_mib_profile *p,
				       unsigned int index, unsigned long long now)
{
	static const unsigned short classes[] = {
		2, 5, 6, 7, 11, 45, 47, 84, 130, 131, 171, 256, 257, 262, 263, 264,
		266, 268, 272, 273, 274, 277, 280, 281, 287, 309, 310, 311, 312, 321, 322, 329, 341,
	};
	const struct uf_omci_owner *o = p->management;
	unsigned char *v = tables->data[index];
	unsigned int i, n = 0, sources = uf_pm_sources(p);
	int bridge = uf_bridged(p);

	if (!index) {
		for (i = 0; i < sizeof(classes) / sizeof(classes[0]); i++) {
			unsigned int cls = classes[i];

			if (cls != 287 && !uf_mib_mask(p, cls) && !uf_pm_mask(sources, cls) &&
			    !(bridge && uf_me_class(cls) && (p->tconts || (cls != 6 && cls < 280) || cls == 329)))
				continue;
			if ((cls == 11 && !p->ethernet) || (cls == 329 && !p->veip))
				continue;
			uf_put16(v + n, cls);
			n += 2;
		}
	} else {
		static const unsigned char actions[] = { 4, 6, 8, 9, 11, 12, 13, 14, 15 };

		memcpy(v, actions, sizeof(actions));
		n = sizeof(actions);
		/* ME 341 has no threshold crossing alert on G.984. */
		if ((sources & (UF_PM_FEC | UF_PM_DOWN | UF_PM_UP)) || uf_ani_mask(p->ani))
			v[n++] = 16;
		if (uf_ani_mask(p->ani))
			v[n++] = 17;
		v[n++] = 18;
		if (uf_image_sink(p)) {
			v[n++] = 19;
			v[n++] = 20;
			v[n++] = 21;
		}
		if (o && o->authorize_activate && o->confirmed)
			v[n++] = 22;
		if (o && o->commit)
			v[n++] = 23;
		v[n++] = 24;
		if (o && o->authorize_reboot && o->confirmed)
			v[n++] = 25;
		v[n++] = 26;
		v[n++] = 27;
		if (sources)
			v[n++] = 28;
		if (bridge && p->extended)
			v[n++] = 29;
	}
	tables->size[index] = n;
	tables->last[index] = now;
}

static inline unsigned int uf_catalog_read(struct uf_omci_catalog *t, const struct uf_mib_profile *p,
					  unsigned long long now, const unsigned char *m,
					  unsigned char *r, int ext)
{
	unsigned int mask = uf_be16(m + 8), i, n = 0;
	unsigned int next = m[2] == 0x5a;

	if (uf_be16(m + 6) || !mask) {
		r[0] = uf_be16(m + 6) ? 5 : 3;
		return next ? 3 : 7;
	}
	if (next) {
		unsigned int chunk = ext ? sizeof(t->data[0]) : 29;
		unsigned int start = uf_be16(m + 10) * chunk;

		i = mask == 0x4000;
		if (mask != (0x8000U >> i)) {
			r[0] = 3;
			return 3;
		}
		if (now < t->last[i] || now - t->last[i] >= 60000000000ULL)
			t->size[i] = 0;
		if (start >= t->size[i]) {
			r[0] = 3;
			return 3;
		}
		n = t->size[i] - start;
		if (n > chunk)
			n = chunk;
		t->last[i] = now;
		uf_put16(r + 1, mask);
		memcpy(r + 3, t->data[i] + start, n);
		return 3 + n;
	}
	if (mask & 0x3fff) {
		r[0] = 9;
		uf_put16(r + (ext ? 3 : 28), mask & 0x3fff);
	}
	uf_put16(r + 1, mask & 0xc000);
	for (i = 0; i < 2; i++)
		if (mask & (0x8000U >> i)) {
			uf_catalog_snapshot(t, p, i, now);
			uf_put16(r + (ext ? 7 : 3) + n + 2, t->size[i]);
			n += 4;
		}
	return n + 7;
}

static inline unsigned int uf_owner_result(int result)
{
	return result >= 0 && result <= 6 ? (unsigned int)result : 1;
}

static inline unsigned int uf_download_section(struct uf_download *d, const struct uf_omci_owner *o,
						unsigned long long epoch, unsigned int id, int ack, int ext,
						const unsigned char *v, unsigned int len)
{
	unsigned int i, size;

	if (!d->epoch || d->epoch != epoch || d->id != id)
		return 1;
	/* Null sections may fill out the last baseline window, never a new one. */
	if (d->start == d->size || len < 2 || v[0] != d->next || d->next >= d->window ||
	    (!ack && d->next + 1 == d->window))
		d->failed = 1;
	if (!d->failed) {
		len--;
		v++;
		size = d->size - d->offset;
		if (len < size)
			size = len;
		if (ext && size != len)
			d->failed = 1;
		for (i = size; i < len; i++)
			if (v[i])
				d->failed = 1;
		if (!d->failed) {
			memcpy(o->staging + d->offset, v, size);
			d->crc = uf_omci_crc_update(d->crc, v, size);
			d->offset += size;
			d->next++;
		}
	}
	if (!ack)
		return 0;
	d->next = 0;
	if (d->failed) {
		d->offset = d->start;
		d->crc = d->saved_crc;
		d->failed = 0;
		return 1;
	}
	d->start = d->offset;
	d->saved_crc = d->crc;
	return 0;
}

static inline unsigned int uf_image_action(struct uf_mib_profile *p, struct uf_download *d,
					   struct uf_omci_effect *effect, unsigned long long epoch,
					   unsigned int op, unsigned int id, const unsigned char *v,
					   unsigned int len, int ext, unsigned char *info)
{
	const struct uf_omci_owner *o = p->management;
	unsigned int flags, result, size;
	unsigned char version[14] = { 0 };

	if (!p->present)
		return 4;
	if (id > (op == 0x59 ? 0U : 1U))
		return 5;
	if (!o)
		return 2;
	if (op == 0x56 || op == 0x59) {
		if (!o->confirmed || (op == 0x56 ? !o->authorize_activate : !o->authorize_reboot))
			return 2;
		flags = len ? v[0] : 0;
		if (flags > 2 || (op == 0x56 && !p->image[id].valid))
			return 3;
		if (d->epoch)
			return 6;
		result = uf_owner_result(op == 0x56 ? o->authorize_activate(o->ctx, epoch, id, flags) :
						      o->authorize_reboot(o->ctx, epoch, flags));
		if (!result)
			*effect = (struct uf_omci_effect){ o->ctx, o->confirmed, op, id };
		return result;
	}
	if (op == 0x57) {
		if (!o->commit)
			return 2;
		if (d->epoch)
			return 6;
		if (!p->image[id].valid || !p->image[id].active)
			return 3;
		result = uf_owner_result(o->commit(o->ctx, epoch, id));
		if (!result) {
			p->image[id].committed = 1;
			p->image[1 - id].committed = 0;
		}
		return result;
	}
	if (!uf_image_sink(p))
		return 2;
	if (op == 0x53) {
		if (len < 5 || (len > 5 && v[5]) || p->image[id].active || p->image[id].committed)
			return 3;
		size = uf_be32(v + 1);
		if (!size || size > o->capacity)
			return 3;
		if (d->epoch)
			return 6;
		*d = (struct uf_download){ .epoch = epoch, .id = id, .size = size,
			.window = v[0] < o->window ? v[0] + 1U : o->window,
			.crc = ~0U, .saved_crc = ~0U };
		*info = d->window - 1;
		p->image[id].valid = 0;
		return 0;
	}
	if (op == 0x54 || op == 0x14) {
		*info = len ? v[0] : 0;
		return uf_download_section(d, o, epoch, id, op == 0x54, ext, v, len);
	}
	if (op != 0x55)
		return 2;
	if (!d->epoch || d->epoch != epoch || d->id != id)
		return 1;
	if (len < 8 || (len > 8 && v[8]))
		return 3;
	if (d->failed || d->next || d->offset != d->size || uf_be32(v + 4) != d->size ||
	    uf_be32(v) != ~d->crc) {
		uf_download_clear(d, o);
		return 1;
	}
	result = uf_owner_result(o->store(o->ctx, epoch, id, o->staging, d->size, version));
	if (result == 6)
		return 6;
	if (!result) {
		memcpy(p->image[id].version, version, sizeof(version));
		p->image[id].valid = 1;
	}
	uf_download_clear(d, o);
	return result;
}

/* A.2.39 and A.3.39. The TCI is the one from the Test request.
 * The response precedes the unsolicited result. Never repeat the test
 * or its notification when returning a cached response. */
static inline void uf_test_result(struct uf_omci_frame *out, const unsigned char *m,
				  int ext, const unsigned char *result, unsigned int length)
{
	unsigned char *p = out->bytes;
	unsigned int crc;

	memset(out, 0, sizeof(*out));
	memcpy(p, m, 8);
	p[2] = 0x1b;
	p[3] = ext ? 11 : 10;
	memcpy(p + (ext ? 10 : 8), result, length);
	if (!ext) {
		uf_omci_finish(p);
		out->len = 48;
		return;
	}
	uf_put16(p + 8, length);
	crc = uf_omci_crc_n(p, 10 + length);
	uf_put16(p + 10 + length, crc >> 16);
	uf_put16(p + 12 + length, crc);
	out->len = 14 + length;
}
#endif
