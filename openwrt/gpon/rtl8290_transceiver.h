/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL8290_TRANSCEIVER_H
#define UF_RTL8290_TRANSCEIVER_H

/* Optional owner of one inhibited supply and one volatile destination.
 * Include rtl8290_profile.h first. Serialize startup and shutdown under RTNL.
 * No board defaults, register addresses, permanent writes or TX release.
 */
#include "rtl9607c_supply_gpio.h"
#include "rtl8290_calibration.h"

struct uf_trx_config {
	void *ctx;
	/* Independent, immutable per-unit reference qualified for this revision.
	 * The owner pins both inputs until detach. Never use factory as reference. */
	const struct uf_europa *reference;
	unsigned int revision, settle_us;
	/* Observe the actual part and interlocks, then check board-specific
	 * limits before staging. All operations must be bounded by the owner. */
	int (*sense)(void *, struct uf_cal_sample *);
	int (*approve)(void *, const struct uf_europa *);
	int (*write)(void *, unsigned int, unsigned int, const unsigned char *, unsigned int);
	int (*read)(void *, unsigned int, unsigned int, unsigned char *, unsigned int);
	/* Invalidate even a partial transaction. Zero acknowledges the discard. */
	int (*discard)(void *);
};

struct uf_trx {
	struct uf_calibration cal;
	struct uf_supply_gpio *supply;
	struct uf_trx_config cfg;
	const struct uf_europa *source;
	u64 deadline, ready_ns;
	int shutdown_error;
	bool requested, halted, pending;
};

static inline bool uf_trx_bound(const struct uf_trx *t)
{
	return t && t->cal.self == &t->cal && t->supply && t->supply->owner == t;
}

static inline int uf_trx_match(const struct uf_trx *t, const struct uf_europa *p)
{
	const struct uf_europa *r = t->cfg.reference;

	if (!p || !r || p == r)
		return -EINVAL;
	if (memcmp(p->a0, r->a0, sizeof(p->a0)) || memcmp(p->a2, r->a2, sizeof(p->a2)) ||
	    memcmp(p->a4, r->a4, sizeof(p->a4)) || p->p0 != r->p0 ||
	    p->p1 != r->p1 || p->pavg != r->pavg ||
	    memcmp(p->laser, r->laser, sizeof(p->laser)) || memcmp(p->apd, r->apd, sizeof(p->apd)) ||
	    p->dac != r->dac || p->crossing != r->crossing || p->step != r->step ||
	    memcmp(p->rx, r->rx, sizeof(p->rx)))
		return -EUCLEAN;
	return 0;
}

static inline int uf_trx_sense(void *ctx, struct uf_cal_sample *sample)
{
	struct uf_trx *t = ctx;
	int rc;

	if (!uf_trx_bound(t) || !t->requested || t->halted || !t->deadline || t->shutdown_error)
		return -ENODEV;
	rc = uf_gpio_calibration_check(t->supply, t->deadline);
	if (!rc && t->supply->confirmed_ns < t->ready_ns)
		rc = -EAGAIN;
	if (!rc)
		rc = uf_trx_match(t, t->source);
	if (!rc)
		rc = t->cfg.sense(t->cfg.ctx, sample);
	/* Sensing the revision can itself outlast the deadline or lose power. */
	if (!rc)
		rc = uf_trx_match(t, t->source);
	return rc ?: uf_gpio_calibration_check(t->supply, t->deadline);
}

static inline int uf_trx_approve(void *ctx, const struct uf_europa *p)
{
	struct uf_trx *t = ctx;

	if (p != t->source || t->pending)
		return -ESTALE;
	return t->cfg.approve(t->cfg.ctx, p);
}

static inline int uf_trx_write(void *ctx, unsigned int win, unsigned int off,
			       const unsigned char *src, unsigned int len)
{
	struct uf_trx *t = ctx;

	/* An unacknowledged write may still have reached the destination. */
	t->pending = true;
	return t->cfg.write(t->cfg.ctx, win, off, src, len);
}

static inline int uf_trx_read(void *ctx, unsigned int win, unsigned int off,
			      unsigned char *dst, unsigned int len)
{
	struct uf_trx *t = ctx;

	return t->cfg.read(t->cfg.ctx, win, off, dst, len);
}

static inline int uf_trx_inhibited(void *ctx)
{
	struct uf_trx *t = ctx;

	return uf_gpio_inhibited(t->supply);
}

static inline void uf_trx_discard(void *ctx)
{
	struct uf_trx *t = ctx;
	int rc;

	/* Abort closes this attempt even if no byte was acknowledged. Never
	 * retry a failed discard, and never let it prevent supply cutoff. */
	if (!t->source && !t->pending)
		return;
	t->deadline = 0;
	t->source = NULL;
	rc = uf_gpio_result(t->cfg.discard(t->cfg.ctx));
	if (!t->shutdown_error)
		t->shutdown_error = rc;
	t->pending = false;
}

static inline int uf_trx_bind(struct uf_trx *t, struct uf_eu_target *target,
			      struct uf_supply_gpio *supply, const struct uf_cal_map *map,
			      const struct uf_trx_config *cfg)
{
	const struct uf_cal_ops ops = {
		.ctx = t, .sense = uf_trx_sense, .approve = uf_trx_approve,
		.write = uf_trx_write, .read = uf_trx_read,
		.inhibited = uf_trx_inhibited, .discard = uf_trx_discard,
	};
	int rc;

	if (!t || !supply || !supply->bound || !map || !cfg || !cfg->reference ||
	    !cfg->settle_us || cfg->revision != map->revision || !cfg->sense ||
	    !cfg->approve || !cfg->write || !cfg->read || !cfg->discard)
		return -EINVAL;
	if (t->supply || supply->owner || supply->startup_end_ns || supply->inhibit_error)
		return -EBUSY;
	rc = uf_gpio_validate(&supply->wiring);
	if (!rc)
		rc = uf_gpio_idle(&supply->wiring);
	if (!rc)
		rc = uf_cal_bind(&t->cal, target, map, &ops);
	if (!rc) {
		t->supply = supply;
		supply->owner = t;
		t->cfg = *cfg;
	}
	return rc;
}

/* Power callback for startup. Controller still enforces its own settling,
 * independent feedback, status reads and overall shutdown deadline. */
static inline int uf_trx_start(struct uf_trx *t, const struct uf_europa *p, u64 end)
{
	u64 delay, now;
	int rc;

	if (!uf_trx_bound(t))
		return -ENODEV;
	if (t->shutdown_error)
		return t->shutdown_error;
	if (t->requested || t->cal.active || t->cal.failed || t->pending)
		return -EBUSY;
	rc = uf_trx_match(t, p);
	if (rc)
		return rc;
	now = ktime_get_boottime_ns();
	delay = (u64)t->cfg.settle_us * NSEC_PER_USEC;
	if (end <= now || end - now <= delay)
		return -ETIMEDOUT;
	t->requested = true;
	t->halted = false;
	rc = uf_gpio_power(t->supply, true, end);
	if (rc)
		return rc;
	if (end - t->supply->confirmed_ns <= delay)
		return -ETIMEDOUT;
	t->source = p;
	t->deadline = end;
	t->ready_ns = t->supply->confirmed_ns + delay;
	return 0;
}

/* First step of the owner's halt callback, before waiting for DMA. */
static inline void uf_trx_halt(struct uf_trx *t)
{
	int rc;

	if (!uf_trx_bound(t))
		return;
	rc = uf_gpio_assert_inhibit(t->supply);
	if (!t->shutdown_error)
		t->shutdown_error = rc;
	t->halted = true;
	if (t->cal.active || t->pending)
		uf_cal_abort(&t->cal);
	t->source = NULL;
	t->deadline = t->ready_ns = 0;
}

/* Power-off callback. Always ask for cutoff, including if start failed
 * before the supply command or the preceding inhibit was not confirmed. */
static inline int uf_trx_stop(struct uf_trx *t)
{
	int rc;

	if (!uf_trx_bound(t))
		return -ENODEV;
	if (!t->halted)
		uf_trx_halt(t);
	rc = uf_gpio_power(t->supply, false, 0);
	if (!t->shutdown_error)
		t->shutdown_error = rc;
	t->requested = false;
	return t->shutdown_error;
}
#endif
