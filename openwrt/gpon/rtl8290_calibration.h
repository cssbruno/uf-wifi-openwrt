/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL8290_CALIBRATION_H
#define UF_RTL8290_CALIBRATION_H

/* Optional adapter for a qualified byte-preserving, volatile staging area.
 * Window numbers are owner-local handles, never bus addresses. There is no
 * default device, register layout, commit, erase or TX-enable operation.
 * Include rtl8290_profile.h first. Serialize the target through shutdown.
 */
#define UF_CAL_WINDOWS 8
#define UF_CAL_SPANS 24

struct uf_cal_window {
	unsigned int size, page, limit;
};

struct uf_cal_span {
	unsigned int part, first, length, window, offset;
};

struct uf_cal_map {
	unsigned int revision, windows, count;
	struct uf_cal_window window[UF_CAL_WINDOWS];
	struct uf_cal_span span[UF_CAL_SPANS];
};

struct uf_cal_sample {
	unsigned int revision, powered, inhibited;
};

struct uf_cal_ops {
	void *ctx;
	/* The owner must enforce the startup deadline, independently sense
	 * the revision and both interlocks, and validate all input values. */
	int (*sense)(void *, struct uf_cal_sample *);
	int (*approve)(void *, const struct uf_europa *);
	/* Exact byte counts. Read the independent destination, never a cache. */
	int (*write)(void *, unsigned int, unsigned int, const unsigned char *, unsigned int);
	int (*read)(void *, unsigned int, unsigned int, unsigned char *, unsigned int);
	/* Fast independent feedback also works before power-on. Discard
	 * invalidates the volatile destination without enabling emission. */
	int (*inhibited)(void *);
	void (*discard)(void *);
};

struct uf_calibration {
	const struct uf_calibration *self;
	struct uf_cal_map map;
	struct uf_cal_ops ops;
	unsigned int written, scan;
	int active, failed;
	unsigned char expected[640];
};

static inline unsigned int uf_cal_start(unsigned int part)
{
	static const unsigned int first[] = { 0, 256, 512, 637, 640 };

	return first[part];
}

static inline unsigned int uf_cal_size(unsigned int part)
{
	return uf_cal_start(part + 1) - uf_cal_start(part);
}

/* Require exact, ordered coverage, disjoint destinations and bounded
 * arithmetic before asking the owner for any device observation. */
static inline int uf_cal_valid(const struct uf_cal_map *m)
{
	unsigned int part = 0, first = 0, i, j;

	if (!m || !m->revision || !m->windows || m->windows > UF_CAL_WINDOWS ||
	    !m->count || m->count > UF_CAL_SPANS)
		return 0;
	for (i = 0; i < m->windows; i++) {
		const struct uf_cal_window *w = m->window + i;

		if (!w->size || w->size > 65536 || !w->page || w->page > w->size ||
		    !w->limit || w->limit > w->size)
			return 0;
	}
	for (i = 0; i < m->count; i++) {
		const struct uf_cal_span *s = m->span + i;
		unsigned int size;

		if (part >= UF_EU_PARTS || s->part != part || s->first != first ||
		    !s->length || s->length > uf_cal_size(part) - first || s->window >= m->windows)
			return 0;
		size = m->window[s->window].size;
		if (s->offset >= size || s->length > size - s->offset)
			return 0;
		for (j = 0; j < i; j++) {
			const struct uf_cal_span *q = m->span + j;

			if (s->window == q->window && s->offset < q->offset + q->length &&
			    q->offset < s->offset + s->length)
				return 0;
		}
		first += s->length;
		if (first == uf_cal_size(part)) {
			first = 0;
			part++;
		}
	}
	return part == UF_EU_PARTS;
}

static inline int uf_cal_setup(struct uf_calibration *c, const struct uf_cal_map *m,
			       const struct uf_cal_ops *ops)
{
	if (!c || !uf_cal_valid(m) || !ops || !ops->sense || !ops->approve ||
	    !ops->write || !ops->read)
		return -EINVAL;
	if (c->self)
		return -EBUSY;
	c->map = *m;
	c->ops = *ops;
	c->active = c->failed = 0;
	c->written = c->scan = 0;
	c->self = c;
	return 0;
}

static inline void uf_cal_wipe(struct uf_calibration *c)
{
#ifdef __KERNEL__
	memzero_explicit(c->expected, sizeof(c->expected));
#else
	volatile unsigned char *p = c->expected;
	unsigned int n = sizeof(c->expected);

	while (n--)
		*p++ = 0;
#endif
}

/* The owner clears the volatile destination on abort or shutdown and only
 * then retires the transaction. A failed chunk is never retried in place. */
static inline void uf_cal_retire(struct uf_calibration *c)
{
	if (c && c->self == c) {
		uf_cal_wipe(c);
		c->active = c->failed = 0;
		c->written = c->scan = 0;
	}
}

static inline int uf_cal_fail(struct uf_calibration *c, int error)
{
	c->failed = 1;
	uf_cal_wipe(c);
	return error < 0 ? error : -EIO;
}

static inline int uf_cal_guard(struct uf_calibration *c)
{
	struct uf_cal_sample sample = { 0 };
	int rc = c->ops.sense(c->ops.ctx, &sample);

	if (rc)
		return rc < 0 ? rc : -EIO;
	if (sample.revision != c->map.revision)
		return -ESTALE;
	if (sample.inhibited != 1 || sample.powered != 1)
		return -EPERM;
	return 0;
}

static inline int uf_cal_begin(struct uf_calibration *c, const struct uf_europa *p)
{
	int rc;

	if (!c || c->self != c || !p)
		return -EINVAL;
	if (c->active || c->failed)
		return -EBUSY;
	c->active = 1;
	rc = uf_cal_guard(c);
	if (rc)
		return uf_cal_fail(c, rc);
	memcpy(c->expected, p->a0, sizeof(p->a0));
	memcpy(c->expected + 256, p->a2, sizeof(p->a2));
	memcpy(c->expected + 512, p->a4, sizeof(p->a4));
	c->expected[637] = p->p0;
	c->expected[638] = p->p1;
	c->expected[639] = p->pavg;
	rc = c->ops.approve(c->ops.ctx, p);
	if (!rc)
		rc = uf_cal_guard(c);
	return rc ? uf_cal_fail(c, rc) : 0;
}

static inline int uf_cal_transfer(struct uf_calibration *c, enum uf_eu_part part,
				  const unsigned char *src, unsigned char *dst, unsigned int len)
{
	unsigned int i, expected, done = 0;

	if (!c || c->self != c || !c->active || c->failed)
		return -ENODEV;
	expected = c->scan < UF_EU_PARTS ? c->scan : 2 * UF_EU_PARTS - 1 - c->scan;
	if ((unsigned int)part >= UF_EU_PARTS || len != uf_cal_size(part) || !!src == !!dst ||
	    (src && (c->written != (unsigned int)part ||
		     memcmp(src, c->expected + uf_cal_start(part), len))) ||
	    (dst && (c->written != UF_EU_PARTS || expected != (unsigned int)part)))
		return uf_cal_fail(c, -EPROTO);
	for (i = 0; i < c->map.count; i++) {
		const struct uf_cal_span *s = c->map.span + i;
		const struct uf_cal_window *w;
		unsigned int pos = 0;

		if (s->part != (unsigned int)part)
			continue;
		w = c->map.window + s->window;
		while (pos < s->length) {
			unsigned int offset = s->offset + pos;
			unsigned int bytes = w->page - offset % w->page;
			int rc = uf_cal_guard(c);

			if (rc)
				return uf_cal_fail(c, rc);
			if (bytes > w->limit)
				bytes = w->limit;
			if (bytes > s->length - pos)
				bytes = s->length - pos;
			if (src)
				rc = c->ops.write(c->ops.ctx, s->window, offset,
						  c->expected + uf_cal_start(part) + done, bytes);
			else
				rc = c->ops.read(c->ops.ctx, s->window, offset, dst + done, bytes);
			if (rc < 0 || (unsigned int)rc != bytes)
				return uf_cal_fail(c, rc);
			rc = uf_cal_guard(c);
			if (rc)
				return uf_cal_fail(c, rc);
			pos += bytes;
			done += bytes;
		}
	}
	if (done != len)
		return uf_cal_fail(c, -EIO);
	if (src) {
		if (++c->written == UF_EU_PARTS)
			uf_cal_wipe(c);
	} else {
		c->scan = (c->scan + 1) % (2 * UF_EU_PARTS);
	}
	return len;
}

static inline int uf_cal_inhibited(void *ctx)
{
	struct uf_calibration *c = ctx;
	int rc;

	if (!c || c->self != c || !c->ops.inhibited)
		return -ENODEV;
	rc = c->ops.inhibited(c->ops.ctx);
	return rc > 0 ? -EIO : rc;
}

static inline int uf_cal_validate(void *ctx, const struct uf_europa *p)
{
	return uf_cal_begin(ctx, p);
}

static inline int uf_cal_stage(void *ctx, enum uf_eu_part part, const unsigned char *src,
			       unsigned int len)
{
	return uf_cal_transfer(ctx, part, src, NULL, len);
}

static inline int uf_cal_readback(void *ctx, enum uf_eu_part part, unsigned char *dst,
				  unsigned int len)
{
	return uf_cal_transfer(ctx, part, NULL, dst, len);
}

static inline void uf_cal_abort(void *ctx)
{
	struct uf_calibration *c = ctx;

	if (c && c->self == c && c->ops.discard) {
		c->ops.discard(c->ops.ctx);
		uf_cal_retire(c);
	}
}

/* Bind zero-initialized storage before reserving the status client. The
 * owner pins the callbacks, context and target until controller detach.
 * Halt must invalidate the destination and retire even after a successful
 * stage. The controller never retains the stage operation after attach. */
static inline int uf_cal_bind(struct uf_calibration *c, struct uf_eu_target *target,
			      const struct uf_cal_map *m, const struct uf_cal_ops *ops)
{
	int rc;

	if (!target || !ops || !ops->discard || !ops->inhibited)
		return -EINVAL;
	if (target->ctx || target->inhibited || target->validate || target->stage ||
	    target->readback || target->abort_stage || target->power_ctx || target->power_ok)
		return -EBUSY;
#ifdef __KERNEL__
	if (target->status_client || target->status_bus)
		return -EBUSY;
#else
	if (target->read_status)
		return -EBUSY;
#endif
	rc = uf_cal_setup(c, m, ops);
	if (rc)
		return rc;
	*target = (struct uf_eu_target){
		.ctx = c, .validate = uf_cal_validate, .inhibited = uf_cal_inhibited,
		.stage = uf_cal_stage, .readback = uf_cal_readback, .abort_stage = uf_cal_abort,
	};
	return 0;
}
#endif
