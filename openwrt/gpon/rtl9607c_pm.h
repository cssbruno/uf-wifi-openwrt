/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_PM_H
#define UF_RTL9607C_PM_H

#include "rtl9607c_links.h"
#ifdef __KERNEL__
#include <linux/math64.h>
#endif

/* G.988 I.4, 9.2, 9.3 and 9.12. The owner opts in separately for each
 * physical source. PON payload, Ethernet and DMA counts are not equivalent.
 * Like the rest of the channel, all operations are serialized by RTNL. */
#define UF_PM_SLOTS 16U
#define UF_PM_CLOSINGS 16U

struct uf_pm_control {
	unsigned short entity, id, threshold;
	unsigned char values[28];
};

struct uf_pm_bin {
	unsigned long long accumulating[14], previous[14];
	struct uf_pm_sample last;
	unsigned long long since_ns;
	unsigned char measured, usable, history, arc_reference;
	unsigned char alarms, reported, closing, clearing;
	unsigned char queued[UF_PM_CLOSINGS - 1], depth;
};

/* At most one unsolicited alarm or ARC notification is awaiting TX
 * completion. A zero sequence denotes an AVC. */
#define UF_PM_ANI_SLOT UF_PM_SLOTS
#define UF_PM_RETIRED_SLOT (UF_PM_SLOTS + 1)
struct uf_pm_notice {
	unsigned long long cookie;
	unsigned char slot, bits, sequence, expired;
};

struct uf_pm {
	struct uf_ani_control ani;
	struct uf_pm_notice pending;
	struct uf_pm_control control[UF_PM_SLOTS], snapshot[UF_PM_SLOTS];
	struct uf_pm_bin bin[UF_PM_SLOTS];
	struct {
		unsigned short entity, id;
		unsigned char bits;
	} active[UF_PM_SLOTS + 1]; /* plus the ONU-created ANI-G */
	unsigned int alarms, alarm_format;
	unsigned long long alarm_ns;
	unsigned long long boundary;
	unsigned int rows;
	unsigned char interval, sequence;
};

static inline unsigned int uf_pm_mask(unsigned int sources, unsigned int entity)
{
	switch (entity) {
	case 273: case 274: return sources ? 0xfe00 : 0;
	case 312: return sources & UF_PM_FEC ? 0xfe00 : 0;
	case 341: return sources & UF_PM_GEM ? 0xfc00 : 0;
	case 321: return sources & UF_PM_DOWN ? 0xffff : 0;
	case 322: return sources & UF_PM_UP ? 0xffff : 0;
	default: return 0;
	}
}

static inline unsigned int uf_pm_slot(const struct uf_pm *pm, unsigned int entity, unsigned int id)
{
	unsigned int i;

	for (i = 0; i < UF_PM_SLOTS; i++)
		if (pm->control[i].entity == entity && pm->control[i].id == id)
			break;
	return i;
}

/* A.1.4.3. ANI-G reporting control covers its dependent FEC monitor.
 * A retired slot no longer identifies an instance, even if reused. */
static inline int uf_pm_under_arc(const struct uf_pm *pm, unsigned int slot)
{
	return pm->ani.settings.arc && (slot == UF_PM_ANI_SLOT ||
		(slot < UF_PM_SLOTS && pm->control[slot].entity == 312));
}

static inline int uf_pm_fec_configured(const struct uf_pm *pm, unsigned int slot)
{
	unsigned int t, i;

	if (slot >= UF_PM_SLOTS || pm->control[slot].entity != 312)
		return 0;
	t = uf_pm_slot(pm, 273, pm->control[slot].threshold);
	if (t == UF_PM_SLOTS)
		return 0;
	for (i = 0; i < 4; i++) {
		unsigned int limit = uf_be32(pm->control[t].values + 4 * i);

		if (limit && limit != 0xffff)
			return 1;
	}
	return 0;
}

/* A continuous reading at rollover is enough to keep an ANI quiet, but
 * it cannot supply a delta for Get Current Data in the new interval. */
static inline int uf_pm_fec_blocked(const struct uf_pm *pm, unsigned int slot)
{
	const struct uf_pm_bin *b;

	if (slot >= UF_PM_SLOTS || pm->control[slot].entity != 312)
		return 0;
	b = &pm->bin[slot];
	return b->alarms || (!b->usable && !b->arc_reference && uf_pm_fec_configured(pm, slot));
}

/* Record the interruption immediately. A subsequent Delete can remove
 * the evidence of a fault before the next optical observation. */
static inline void uf_pm_check_arc(struct uf_pm *pm, unsigned int slot)
{
	if (pm->ani.timing && uf_pm_fec_blocked(pm, slot))
		pm->ani.timing = 0;
}

/* A discontinuity requires a fresh pair of observations before another
 * delta or threshold comparison. Keep the provider's series watermark
 * even while the previous observation cannot serve as a reference. */
static inline void uf_pm_rebase(struct uf_pm *pm, unsigned long long now)
{
	unsigned int i;

	for (i = 0; i < UF_PM_SLOTS; i++) {
		struct uf_pm_bin *b = &pm->bin[i];

		b->since_ns = now;
		b->last.count = b->measured = b->usable = b->arc_reference = 0;
		uf_pm_check_arc(pm, i);
	}
}

/* O6 also interrupts optical supervision, even without a FEC monitor. */
static inline void uf_pm_resume(struct uf_pm *pm, unsigned long long now)
{
	uf_ani_restart(&pm->ani, now);
	uf_pm_rebase(pm, now);
}

static inline void uf_pm_sync(struct uf_pm *pm, unsigned long long now, unsigned int offset)
{
	unsigned int i;

	pm->pending.expired = 1;
	uf_pm_rebase(pm, now);
	for (i = 0; i < UF_PM_SLOTS; i++) {
		struct uf_pm_bin *b = &pm->bin[i];

		memset(b->accumulating, 0, sizeof(b->accumulating));
		memset(b->previous, 0, sizeof(b->previous));
		b->history = b->alarms = b->closing = b->depth = 0;
		b->clearing = !!b->reported;
	}
	pm->interval = 0;
	pm->boundary = now + (900U - offset) * 1000000000ULL;
}

static inline unsigned int uf_pm_width(unsigned int entity, unsigned int index)
{
	if (entity == 312 && index == 4)
		return 2;
	if (entity == 341 && index >= 2)
		return 8;
	return 4;
}

/* Dropping the delta reference on rebase does not reset the provider's
 * series. Keep rejecting regressions until it starts a new one. */
static inline int uf_pm_ordered(const struct uf_pm_sample *last, const struct uf_pm_sample *s)
{
	unsigned int i;

	if (s->stamp_ns < last->stamp_ns)
		return 0;
	if (s->revision != last->revision || s->series > last->series)
		return 1;
	if (s->series < last->series)
		return 0;
	if (s->stamp_ns == last->stamp_ns)
		return !memcmp(s->total, last->total, s->count * sizeof(s->total[0]));
	for (i = 0; i < s->count; i++)
		if (s->total[i] < last->total[i])
			return 0;
	return 1;
}

static inline void uf_pm_accumulate(struct uf_pm_bin *b, const struct uf_pm_sample *s)
{
	unsigned int i;

	for (i = 0; i < s->count; i++) {
		unsigned int width = uf_pm_width(s->entity, i);
		unsigned long long limit = ~0ULL >> (64 - width * 8);
		unsigned long long old = b->accumulating[i];
		unsigned long long delta = s->total[i] - b->last.total[i];

		b->accumulating[i] = delta > limit - old ? limit : old + delta;
	}
	b->last = *s;
	b->measured = b->usable = 1;
}

/* A fresh sample up to the boundary can finish the old interval.
 * Only a sample at or after the boundary can seed the new one. */
static inline int uf_pm_boundary_sample(struct uf_pm_bin *b, const struct uf_pm_source *src,
					unsigned long long boundary, unsigned long long now)
{
	const struct uf_pm_sample *last = &b->last;
	struct uf_pm_sample s = { .id = ~0U, .gem = ~0U };

	if (!last->count || last->stamp_ns >= boundary ||
	    src->read(src->ctx, last->entity, last->id, &s) ||
	    s.stamp_ns > now || now - s.stamp_ns >= src->max_age_ns ||
	    s.count != last->count || s.epoch != last->epoch || s.revision != last->revision ||
	    s.entity != last->entity || s.id != last->id || s.gem != last->gem ||
	    !s.series || !uf_pm_ordered(last, &s))
		return 0;
	b->arc_reference = s.stamp_ns >= boundary && s.entity == 312 && b->history && s.series == last->series &&
			   s.stamp_ns - last->stamp_ns <= src->max_age_ns;
	if (s.stamp_ns <= boundary && s.series == last->series) {
		/* A fresh duplicate can confirm a measured delta after a read
		 * failure. Repeating the first observation cannot create one. */
		if (s.stamp_ns == last->stamp_ns)
			b->usable = b->measured;
		else
			uf_pm_accumulate(b, &s);
		b->history = b->usable;
	} else {
		b->last = s;
		b->usable = 0;
	}
	/* Keep the series and totals even on reset, but never take a
	 * difference from a pre-boundary sample into the next interval. */
	if (s.stamp_ns < boundary)
		b->last.count = 0;
	return 1;
}

/* The first four threshold attributes map to the indicated PM counters.
 * The optional XG-PON key index counter is absent on G.984. */
static inline void uf_pm_compare(struct uf_pm *pm, unsigned int slot)
{
	static const unsigned char fec[] = { 0, 1, 2, 4 }, eth[] = { 0, 5, 6, 7 };
	const struct uf_pm_control *c = &pm->control[slot];
	struct uf_pm_bin *b = &pm->bin[slot];
	unsigned int i, t;
	const unsigned char *map = c->entity == 312 ? fec : eth;

	if (!b->usable || c->entity < 312 || c->entity == 341)
		return;
	/* G.988 clause 9: an optional pointer is null when its target
	 * is absent. I.4 disables individual limits by value, below. */
	t = uf_pm_slot(pm, 273, c->threshold);
	if (t == UF_PM_SLOTS)
		return;
	for (i = 0; i < 4; i++) {
		unsigned int threshold = uf_be32(pm->control[t].values + i * 4);
		if (threshold && threshold != 0xffff && b->accumulating[map[i]] >= threshold)
			b->alarms |= 0x80U >> (c->entity == 312 ? map[i] : i);
	}
}

/* A busy OMCC can outlast a quiet interval. Keep the oldest bitmap
 * intact through TX confirmation and separate subsequent intervals
 * with clears. Bound storage to four hours of consecutive crossings,
 * merging additional bits into the last waiting bitmap on overflow. */
static inline void uf_pm_close_alarm(struct uf_pm_bin *b)
{
	if (!b->alarms)
		return;
	if (!b->closing && !b->clearing) {
		if (b->alarms != b->reported)
			b->closing = b->alarms;
	} else if (b->depth < sizeof(b->queued)) {
		b->queued[b->depth++] = b->alarms;
	} else {
		b->queued[b->depth - 1] |= b->alarms;
	}
}

static inline void uf_pm_tick(struct uf_pm *pm, unsigned long long now, const struct uf_pm_source *src)
{
	unsigned long long elapsed, boundary, max_age_ns = src->max_age_ns;
	unsigned int i;

	if (!pm->boundary)
		pm->boundary = now + UF_PM_PERIOD;
	if (now < pm->boundary) {
		/* A Set can lower a threshold without polling the counter.
		 * Never compare the new limit against an expired reading. */
		for (i = 0; i < UF_PM_SLOTS; i++) {
			struct uf_pm_bin *b = &pm->bin[i];

			if ((b->usable || b->arc_reference) &&
			    (now < b->last.stamp_ns || now - b->last.stamp_ns >= max_age_ns)) {
				b->usable = b->arc_reference = 0;
				uf_pm_check_arc(pm, i);
			}
		}
		return;
	}
#ifdef __KERNEL__
	elapsed = 1 + div64_u64(now - pm->boundary, UF_PM_PERIOD);
#else
	elapsed = 1 + (now - pm->boundary) / UF_PM_PERIOD;
#endif
	boundary = pm->boundary;
	pm->boundary += elapsed * UF_PM_PERIOD;
	pm->interval += (unsigned char)elapsed;
	pm->pending.expired = 1;
	for (i = 0; i < UF_PM_SLOTS; i++) {
		struct uf_pm_bin *b = &pm->bin[i];

		b->arc_reference = 0;
		b->history = elapsed == 1 && b->usable && boundary >= b->last.stamp_ns &&
			     boundary - b->last.stamp_ns < max_age_ns;
		if (elapsed != 1 || !uf_pm_boundary_sample(b, src, boundary, now))
			b->last.count = 0;
		else if (b->usable)
			uf_pm_compare(pm, i);
		/* I.4. A final crossing may occur at the boundary itself,
		 * or while another bitmap is still in flight. Keep the
		 * previous interval's last unsent bitmap out of live audits. */
		if (!uf_pm_under_arc(pm, i))
			uf_pm_close_alarm(b);
		if (b->alarms)
			b->arc_reference = 0;
		if (b->since_ns < pm->boundary - UF_PM_PERIOD)
			b->since_ns = pm->boundary - UF_PM_PERIOD;
		if (b->history)
			memcpy(b->previous, b->accumulating, sizeof(b->previous));
		else
			memset(b->previous, 0, sizeof(b->previous));
		memset(b->accumulating, 0, sizeof(b->accumulating));
		b->measured = b->usable = 0;
		b->clearing = !!b->reported;
		b->alarms = 0;
		uf_pm_check_arc(pm, i);
	}
}

/* One complete snapshot per monitor. A missing sample must never become
 * a successful Get of zeros. Do not advance the cursor on a failed read,
 * a mixed snapshot or a regression in any one of the counters. */
static inline void uf_pm_measure(struct uf_pm *pm, unsigned int slot, const struct uf_pm_source *src,
				 unsigned long long epoch, unsigned int revision, unsigned int gem,
				 unsigned long long now)
{
	const struct uf_pm_control *c = &pm->control[slot];
	struct uf_pm_bin *b = &pm->bin[slot];
	struct uf_pm_sample sample = { .id = ~0U, .gem = ~0U }, *last = &b->last;
	unsigned int entity = c->entity, count = entity == 312 ? 5 : entity == 341 ? 4 : 14;
	unsigned int was_usable = b->usable, arc_reference = b->arc_reference;

	/* A Set can redirect the same CTP to another GEM even if it is not
	 * the selected service. Retire both intervals before reading its
	 * new source. The binding survives a tick even when count is zero. */
	if (last->epoch && (last->epoch != epoch || last->gem != gem)) {
		unsigned long long since = b->since_ns;

		memset(b, 0, sizeof(*b));
		b->since_ns = since > now ? since : now;
	}
	last->epoch = epoch;
	last->gem = gem;
	b->usable = b->arc_reference = 0;
	if (src->read(src->ctx, entity, c->id, &sample) || sample.count != count ||
	    sample.epoch != epoch || sample.revision != revision || sample.entity != entity ||
	    sample.id != c->id || sample.gem != gem || !sample.series ||
	    sample.stamp_ns < b->since_ns || sample.stamp_ns > now ||
	    now - sample.stamp_ns >= src->max_age_ns)
		return;
	if (!uf_pm_ordered(last, &sample))
		return;
	/* First observation after creation, sync, a new bin, a rebinding or
	 * a counter reset. No difference across any of those transitions. */
	if (!last->count || last->revision != revision || sample.series != last->series) {
		*last = sample;
		b->measured = 0;
		return;
	}
	if (sample.stamp_ns == last->stamp_ns) {
		b->usable = b->measured;
		b->arc_reference = arc_reference;
		/* A limit may have changed while the cached reading was
		 * unavailable. Recheck it without accumulating another delta. */
		if (!was_usable && b->usable)
			uf_pm_compare(pm, slot);
		return;
	}
	uf_pm_accumulate(b, &sample);
	uf_pm_compare(pm, slot);
}

static inline int uf_pm_parent(const struct uf_mib_profile *p, const struct uf_path *path,
			       const struct uf_links *links, const struct uf_bridge_mib *bridge,
			       unsigned int entity, unsigned int id)
{
	if (entity == 312)
		return p->present && id == uf_ani_id(p);
	if (entity == 341)
		return p->tconts ? uf_links_path(links, 268, id) < UF_LINKS :
			path->created && path->ctp == id;
	if (entity == 321 || entity == 322) {
		struct uf_me port;

		return p->tconts ? !!uf_links_me(links, 47, id) : uf_me_read(p, bridge, 47, id, &port);
	}
	return 1;
}

/* OLT-created monitors remain attached through their parent's instance
 * ID. Reusing that ID must never expose counters from a previous port. */
static inline int uf_pm_references(const struct uf_pm *pm, unsigned int entity, unsigned int id)
{
	if (entity == 268)
		return uf_pm_slot(pm, 341, id) < UF_PM_SLOTS;
	return entity == 47 && (uf_pm_slot(pm, 321, id) < UF_PM_SLOTS ||
				uf_pm_slot(pm, 322, id) < UF_PM_SLOTS);
}

/* A.3.7 and A.3.40 limit the requested bytes, even when the
 * measurements are unavailable and would not occupy a reply field. */
static inline int uf_pm_fits(unsigned int entity, unsigned int fields, int ext)
{
	unsigned int i, size = 0;

	if (ext)
		return 1;
	for (i = 0; i < 16; i++)
		if (fields & (0x8000U >> i))
			size += entity < 312 ? 4 : i < 2 ? i + 1 : uf_pm_width(entity, i - 2);
	return size <= 25;
}

static inline unsigned int uf_pm_read(const struct uf_pm_control *c, const struct uf_pm_bin *b,
				       unsigned int interval, unsigned int op, unsigned int mask,
				       unsigned int known, unsigned char *r, int ext)
{
	const unsigned long long *values = op == 0x5c ? b->accumulating : b->previous;
	unsigned int i, n = 0, failed = 0;
	unsigned char data[59];

	if (!mask || (c->entity < 312 && op == 0x5c) || !uf_pm_fits(c->entity, mask & known, ext)) {
		r[0] = mask && c->entity < 312 && op == 0x5c ? 2 : 3;
		return 7;
	}
	if (c->entity >= 312 && !(op == 0x5c ? b->usable : b->history))
		failed = mask & known & 0x3fff;
	for (i = 0; i < 16; i++) {
		unsigned int j, width;

		if (!(mask & known & ~failed & (0x8000U >> i)))
			continue;
		if (c->entity < 312) {
			memcpy(data + n, c->values + 4 * i, 4);
			n += 4;
		} else if (i == 0) {
			data[n++] = interval;
		} else if (i == 1) {
			uf_put16(data + n, c->threshold);
			n += 2;
		} else {
			width = uf_pm_width(c->entity, i - 2);
			for (j = width; j; j--)
				data[n++] = values[i - 2] >> (8 * (j - 1));
		}
	}
	if ((mask & ~known) || failed) {
		r[0] = 9;
		uf_put16(r + (ext ? 3 : 28), mask & ~known);
		uf_put16(r + (ext ? 5 : 30), failed);
	}
	uf_put16(r + 1, mask & known & ~failed);
	memcpy(r + (ext ? 7 : 3), data, n);
	return 7 + n;
}

/* The control attributes are the only persistent fields. Check the
 * entire write before updating an instance or one of its thresholds. */
static inline unsigned int uf_pm_request(struct uf_pm *pm, unsigned int known, int parent,
					  const unsigned char *m, unsigned int len,
					  unsigned char *r, int ext)
{
	unsigned int entity = uf_be16(m + 4), id = uf_be16(m + 6), op = m[2];
	unsigned int slot = uf_pm_slot(pm, entity, id), i, n = 0;
	unsigned int mask = uf_be16(m + 8), width = entity < 312 ? 4 : 2;
	unsigned int writable = entity < 312 ? 0xfe00 : 0x4000;
	unsigned int size = op == 0x49 || op == 0x5c ? 7 : 1;
	const unsigned char *v = m + 8;
	struct uf_pm_control *c;

	if (op == 0x44) {
		if (slot < UF_PM_SLOTS)
			r[0] = 7;
		else if (!parent)
			r[0] = 3;
		else {
			slot = uf_pm_slot(pm, 0, 0);
			if (slot == UF_PM_SLOTS)
				r[0] = 1;
		}
		mask = writable;
	} else if (slot == UF_PM_SLOTS) {
		r[0] = 5;
	}
	if (r[0])
		return size;
	c = &pm->control[slot];
	if (op == 0x49 || op == 0x5c)
		return uf_pm_read(c, &pm->bin[slot], pm->interval, op, mask, known, r, ext);
	if (op == 0x46) {
		/* Keep the sequence of a frame already submitted, but never
		 * apply its bitmap to the next occupant of this slot. */
		if (pm->pending.cookie && pm->pending.slot == slot)
			pm->pending.slot = UF_PM_RETIRED_SLOT;
		memset(c, 0, sizeof(*c));
		memset(&pm->bin[slot], 0, sizeof(pm->bin[slot]));
		return 1;
	}
	if (op == 0x48) {
		if (len < 2 || !mask || (mask & ~writable)) {
			r[0] = 3;
			return 1;
		}
		v += 2;
		len -= 2;
	} else if (op != 0x44) {
		r[0] = 2;
		return 1;
	}
	for (i = 0; i < 7; i++)
		if (mask & (0x8000U >> i))
			n += width;
	if (n > len) {
		r[0] = 3;
		return 1;
	}
	c->entity = entity;
	c->id = id;
	if (entity >= 312) {
		c->threshold = uf_be16(v);
	} else {
		for (i = 0; i < 7; i++)
			if (mask & (0x8000U >> i)) {
				memcpy(c->values + i * 4, v, 4);
				v += 4;
			}
	}
	for (i = 0; i < UF_PM_SLOTS; i++) {
		uf_pm_compare(pm, i);
		uf_pm_check_arc(pm, i);
	}
	return 1;
}

static inline unsigned int uf_pm_freeze(struct uf_pm *pm, int ext)
{
	unsigned int i;

	pm->rows = 0;
	memcpy(pm->snapshot, pm->control, sizeof(pm->snapshot));
	for (i = 0; i < UF_PM_SLOTS; i++)
		if (pm->snapshot[i].entity)
			pm->rows += (!ext && pm->snapshot[i].entity < 312) ? 2 : 1;
	return pm->rows;
}

static inline void uf_pm_watch_ani(struct uf_pm *pm, const struct uf_mib_profile *p,
				  unsigned long long now)
{
	unsigned int id, slot;

	if (!p->present || !uf_ani_mask(p->ani))
		return;
	id = uf_ani_id(p);
	slot = uf_pm_slot(pm, 312, id);
	uf_ani_watch(&pm->ani, p->ani, id, now, uf_pm_fec_blocked(pm, slot));
}

/* One bitmap per reply in both formats. A frozen alarm sequence and
 * a frozen MIB upload may be read concurrently. */
static inline unsigned int uf_pm_alarms(struct uf_pm *pm, unsigned long long now,
					const unsigned char *m, unsigned char *r, int ext)
{
	unsigned int i, n;

	if (m[2] == 0x4b) {
		int filtered = m[8] & 1;

		pm->alarms = 0;
		pm->sequence = 0;
		/* A.1.4.2. Reset the sequence for either mode. Only the
		 * instances covered by this snapshot supersede in-flight
		 * alarms. A late completion for an omitted instance must
		 * still update its bitmap so ARC release can clear it. */
		if (pm->pending.sequence && !(filtered && uf_pm_under_arc(pm, pm->pending.slot)))
			pm->pending.cookie = 0;
		pm->alarm_ns = now;
		pm->alarm_format = ext;
		if (!filtered || !uf_pm_under_arc(pm, UF_PM_ANI_SLOT)) {
			pm->ani.reported = pm->ani.alarms;
			if (pm->ani.alarms) {
				pm->active[0].entity = 263;
				pm->active[0].id = pm->ani.instance;
				pm->active[0].bits = pm->ani.alarms;
				pm->alarms++;
			}
		}
		for (i = 0; i < UF_PM_SLOTS; i++) {
			if (filtered && uf_pm_under_arc(pm, i))
				continue;
			pm->bin[i].reported = pm->bin[i].alarms;
			pm->bin[i].closing = pm->bin[i].clearing = pm->bin[i].depth = 0;
			if (!pm->bin[i].alarms)
				continue;
			n = pm->alarms++;
			pm->active[n].entity = pm->control[i].entity;
			pm->active[n].id = pm->control[i].id;
			pm->active[n].bits = pm->bin[i].alarms;
		}
		uf_put16(r, pm->alarms);
		return 2;
	}
	n = uf_be16(m + 8);
	if (now < pm->alarm_ns || now - pm->alarm_ns >= 60000000000ULL)
		pm->alarms = 0;
	if (n >= pm->alarms || pm->alarm_format != (unsigned int)ext)
		return 0;
	pm->alarm_ns = now;
	uf_put16(r, pm->active[n].entity);
	uf_put16(r + 2, pm->active[n].id);
	r[4] = pm->active[n].bits;
	return 32;
}

/* A.2.19/20 and A.3.19/20. Frame preparation has no delivery side effects. */
static inline int uf_pm_emit(const struct uf_pm *pm, int ext, struct uf_omci_frame *out,
			      struct uf_pm_notice *next, unsigned int slot, unsigned int bits, int avc)
{
	unsigned char *p = out->bytes;
	unsigned int size = avc ? 3 : 29;

	*next = (struct uf_pm_notice){ .slot = slot, .bits = bits };
	memset(out, 0, sizeof(*out));
	p[2] = avc ? 0x11 : 0x10;
	p[3] = ext ? 11 : 10;
	uf_put16(p + 4, slot == UF_PM_ANI_SLOT ? 263 : pm->control[slot].entity);
	uf_put16(p + 6, slot == UF_PM_ANI_SLOT ? pm->ani.instance : pm->control[slot].id);
	if (avc) {
		uf_put16(p + (ext ? 10 : 8), UF_ANI_ARC); /* new ARC value is zero */
	} else {
		next->sequence = pm->sequence == 255 ? 1 : pm->sequence + 1;
		p[ext ? 10 : 8] = bits;
		p[ext ? 38 : 39] = next->sequence;
	}
	if (ext) {
		unsigned int crc;

		uf_put16(p + 8, size);
		crc = uf_omci_crc_n(p, 10 + size);
		uf_put16(p + 10 + size, crc >> 16);
		uf_put16(p + 12 + size, crc);
		out->len = 14 + size;
	} else {
		uf_omci_finish(p);
		out->len = 48;
	}
	return 1;
}

/* A.1.4 and A.2.19/A.3.19. Drain at most one change per pass. A
 * quarter-hour boundary must clear an old alert even when the new bin
 * has already reached the same threshold. Caller reserves TX first. */
static inline int uf_pm_prepare(const struct uf_pm *pm, int ext, struct uf_omci_frame *out,
				 struct uf_pm_notice *next)
{
	const struct uf_ani_control *a = &pm->ani;
	unsigned int i;

	if (pm->pending.cookie)
		return 0;
	if (a->avc)
		return uf_pm_emit(pm, ext, out, next, UF_PM_ANI_SLOT, 0, 1);
	if (!a->settings.arc && a->reported != a->alarms)
		return uf_pm_emit(pm, ext, out, next, UF_PM_ANI_SLOT, a->alarms, 0);
	for (i = 0; i < UF_PM_SLOTS; i++) {
		const struct uf_pm_bin *b = &pm->bin[i];
		const struct uf_pm_control *c = &pm->control[i];

		if (!c->entity || uf_pm_under_arc(pm, i))
			continue;
		if (b->closing) {
			uf_pm_emit(pm, ext, out, next, i, b->closing, 0);
			next->expired = 1;
			return 1;
		}
		if (b->clearing || b->reported != b->alarms)
			return uf_pm_emit(pm, ext, out, next, i, b->clearing ? 0 : b->alarms, 0);
	}
	return 0;
}

/* A.1.4.1-2. Consume a number for each attempted alarm, including a
 * failed submission (cookie 0). A lost message must leave a gap. An AVC
 * carries no sequence, and ARC-suppressed alarms never reach this point. */
static inline void uf_pm_submitted(struct uf_pm *pm, const struct uf_pm_notice *n,
				   unsigned long long cookie)
{
	if (n->sequence)
		pm->sequence = n->sequence;
	if (cookie) {
		pm->pending = *n;
		pm->pending.cookie = cookie;
	}
}

/* Run under RTNL. The completion callback records only the cookie.
 * Live alarm conditions may have changed while the frame was in flight. */
static inline void uf_pm_confirm(struct uf_pm *pm, unsigned long long cookie)
{
	struct uf_pm_notice *n = &pm->pending;

	if (!cookie || n->cookie != cookie)
		return;
	n->cookie = 0;
	if (!n->sequence) {
		pm->ani.avc = 0;
		return;
	}
	if (n->slot == UF_PM_ANI_SLOT) {
		pm->ani.reported = n->bits;
	} else if (n->slot < UF_PM_SLOTS) {
		struct uf_pm_bin *b = &pm->bin[n->slot];

		b->reported = n->bits;
		if (n->expired && b->closing == n->bits)
			b->closing = 0;
		b->clearing = n->expired && n->bits;
		if (!n->bits && b->depth) {
			b->closing = b->queued[0];
			b->depth--;
			memmove(b->queued, b->queued + 1, b->depth);
		}
	}
}

static inline unsigned int uf_pm_upload(const struct uf_pm *pm, unsigned int seq,
					unsigned char *r, int ext)
{
	unsigned int i, n;
	unsigned char *me = r + (ext ? 2 : 0);

	for (i = 0; i < UF_PM_SLOTS; i++) {
		const struct uf_pm_control *c = &pm->snapshot[i];
		unsigned int parts = !ext && c->entity < 312 ? 2 : 1;

		if (!c->entity)
			continue;
		if (seq >= parts) {
			seq -= parts;
			continue;
		}
		uf_put16(me, c->entity);
		uf_put16(me + 2, c->id);
		if (c->entity >= 312) {
			uf_put16(me + 4, 0x4000);
			uf_put16(me + 6, c->threshold);
			n = 2;
		} else {
			uf_put16(me + 4, ext ? 0xfe00 : seq ? 0x0200 : 0xfc00);
			n = ext ? 28 : seq ? 4 : 24;
			memcpy(me + 6, c->values + seq * 24, n);
		}
		if (ext)
			uf_put16(r, n);
		return n + 8;
	}
	return 0;
}
#endif
