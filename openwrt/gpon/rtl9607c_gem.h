/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_GEM_H
#define UF_RTL9607C_GEM_H

#include "rtl9607c_qmap.h"

/* Optional read_encryption() backend. The PHY owner supplies the live
 * data engine indication, not a capability or a configured policy. Each
 * observation identifies the complete route and timestamps the sample
 * in CLOCK_BOOTTIME ns. It gets no expected values. No key material,
 * indirect CAM transactions, programming operations or user parameters.
 * Pin the exclusive scheduler and status source through release. */
struct uf_gem_source {
	struct uf_qmap *scheduler;
	void *ctx;
	int (*observe)(void *, struct uf_encryption_sample *, u64 *);
	u64 interval_ns;
};

struct uf_gem_window {
	struct uf_gem_source source;
	struct uf_qmap route;
	u64 start;
};

/* Publish the complete interval or nothing. All four times use the
 * observation clock, CLOCK_BOOTTIME, scoped to a single boot. */
struct uf_gem_measurement {
	struct uf_encryption_sample sample;
	u64 start_ns, first_ns, last_ns, end_ns;
};

static inline int uf_gem_current(struct uf_controller *c, const struct uf_gem_window *w)
{
	const struct uf_qmap *q = w->source.scheduler;
	const struct uf_pon_service *s = &w->route.held;
	struct uf_qmap_pair pair;
	u64 now;
	int err = uf_qmap_binding(q, c);

	if (err)
		return err;
	if (q->blocked || q->stopped || c->net.bank.blocked || q->map != w->route.map ||
	    q->lower != w->route.lower || q->live != w->route.live ||
	    q->observe != w->route.observe || q->receive != w->route.receive ||
	    q->routes != w->route.routes || q->pairs != w->route.pairs ||
	    q->count != w->route.count || !uf_service_equal(&q->held, s) ||
	    c->net.bank.generation != s->generation ||
	    !uf_vlans_equal(&c->net.bank.grant, &s->vlans))
		return -ESTALE;
	if (!c->net.live(c, s->generation))
		return -ENOLINK;
	err = uf_qmap_select(q, s, &pair);
	if (err)
		return err;
	if (pair.local_us != w->route.pair.local_us || pair.selector_ds != w->route.pair.selector_ds ||
	    q->pair.local_us != pair.local_us || q->pair.selector_ds != pair.selector_ds)
		return -ESTALE;
	now = ktime_get_boottime_ns();
	return now < w->start || now - w->start >= w->source.interval_ns ? -ETIMEDOUT : 0;
}

static inline int uf_gem_observe(struct uf_controller *c, const struct uf_gem_window *w,
				 struct uf_encryption_sample *out, u64 *observed_ns)
{
	const struct uf_pon_service *s = &w->route.held;
	struct uf_encryption_sample v;
	u64 before, stamp = 0, after;
	int err;

	/* Zero is valid for IDs, SIDs and GEM. Require a fresh value for
	 * every field on each pass, even if the first observation matched. */
	memset(&v, 0xff, sizeof(v));
	v.epoch = v.revision = v.generation = 0;
	before = ktime_get_boottime_ns();
	err = w->source.observe(w->source.ctx, &v, &stamp);
	after = ktime_get_boottime_ns();
	if (err)
		return uf_qmap_status(err);
	if (!stamp || before < *observed_ns || stamp < before || stamp > after)
		return -EIO;
	err = uf_gem_current(c, w);
	if (err)
		return err;
	if (v.epoch != s->epoch || v.revision != s->revision || v.generation != s->generation ||
	    v.onu_id != s->onu_id || v.alloc != s->alloc || v.gem != s->gem ||
	    v.rx_sid != s->rx_sid || v.tx_sid != s->tx_sid)
		return -ESTALE;
	if (v.state == UF_ENCRYPTION_UNKNOWN)
		return -ENODATA;
	if (v.state != UF_ENCRYPTION_CLEAR && v.state != UF_ENCRYPTION_ACTIVE)
		return -ESTALE;
	*out = v;
	*observed_ns = stamp;
	return 0;
}

/* The two direct words are safe to read on a published path. They
 * identify a decoder and GEM, never the engine's encryption state. */
static inline int uf_gem_word(struct regmap *map, unsigned int reg,
			     unsigned int mask, unsigned int expected)
{
	unsigned int word = ~0U;
	int err = regmap_read(map, reg, &word);

	if (err)
		return uf_qmap_status(err);
	return word != ~0U && (word & mask) == expected ? 0 : -ESTALE;
}

static inline int uf_gem_measure(const struct uf_gem_source *source, struct uf_controller *c,
				 struct uf_gem_measurement *out)
{
	struct uf_gem_window w;
	struct uf_gem_measurement m;
	struct uf_encryption_sample first, last;
	const struct uf_pon_service *s = &w.route.held;
	enum uf_qmap_phase phase;
	unsigned int rx, tx;
	int err;

	ASSERT_RTNL();
	if (!source || !source->scheduler || !source->observe || !source->interval_ns ||
	    !c || !out)
		return -EINVAL;
	w.source = *source;
	w.route = *source->scheduler;
	w.start = ktime_get_boottime_ns();
	m.start_ns = m.first_ns = w.start;
	err = uf_gem_current(c, &w);
	if (err)
		return err;
	phase = w.route.live ? UF_QMAP_LIVE : UF_QMAP_GATED;
	rx = 0x701400U + 4 * s->rx_sid;
	tx = 0x706400U + 4 * s->tx_sid;
	err = uf_qmap_sample(&w.route, phase, NULL);
	if (!err)
		err = uf_gem_current(c, &w);
	if (!err)
		err = uf_gem_observe(c, &w, &first, &m.first_ns);
	if (!err)
		err = uf_gem_word(w.route.map, rx, 31, s->queues.traffic);
	if (!err)
		err = uf_gem_word(w.route.map, tx, 4095, s->gem);
	if (!err)
		err = uf_gem_current(c, &w);
	if (!err)
		err = uf_gem_word(w.route.map, tx, 4095, s->gem);
	if (!err)
		err = uf_gem_word(w.route.map, rx, 31, s->queues.traffic);
	if (!err)
		err = uf_gem_current(c, &w);
	if (!err) {
		m.last_ns = m.first_ns;
		err = uf_gem_observe(c, &w, &last, &m.last_ns);
	}
	if (!err && first.state != last.state)
		err = -ESTALE;
	if (!err)
		err = uf_qmap_sample(&w.route, phase, NULL);
	if (!err)
		err = uf_gem_current(c, &w);
	if (err)
		return err;
	m.end_ns = ktime_get_boottime_ns();
	if (m.end_ns < m.last_ns || m.end_ns - w.start >= w.source.interval_ns)
		return -ETIMEDOUT;
	m.sample = last;
	*out = m;
	return 0;
}

static inline int uf_gem_read(const struct uf_gem_source *source, struct uf_controller *c,
			      struct uf_encryption_sample *out)
{
	struct uf_gem_measurement m;
	int err;

	if (!out)
		return -EINVAL;
	err = uf_gem_measure(source, c, &m);
	if (err)
		return err;
	/* Only the ONU consumer compares the observed state with the offer. */
	*out = m.sample;
	return 0;
}

#endif
