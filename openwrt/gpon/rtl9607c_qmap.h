/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_QMAP_H
#define UF_RTL9607C_QMAP_H

#ifdef __KERNEL__
#include <linux/delay.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"
#endif
#include "rtl9607c_queues.h"

/* Switch-relative GPON registers. See docs/driver/DATA-PATH.md for the register list,
 * packed array addressing and GPON scheduler groups. No EPON mirroring. */
#define UF_QMAP_US      0xf02108U
#define UF_QMAP_VALID   0xf02188U
#define UF_QMAP_MEMBERS 0xf025e4U
#define UF_QMAP_TCONT   0xf02664U
#define UF_QMAP_DS      0xf0a0e4U

enum uf_qmap_policy {
	UF_QMAP_UNQUALIFIED,
	/* Owner has exclusive, inactive data SIDs, an uncached 32-bit
	 * switch map with safe masked updates and isolated TX validity.
	 * Scheduler membership is provisioned separately and immutable. */
	UF_QMAP_GPON_EXCLUSIVE,
};

/* One row per authorized route, in the same order. OMCI entity
 * pointers are never interpreted as hardware queue numbers. */
struct uf_qmap_pair {
	unsigned int local_us, selector_ds;
	unsigned int parked_us, parked_ds;
};

/* Zero/zero preserves immediate shutdown checks. The owner qualifies
 * both values, including the time for the two gate commands. */
struct uf_qmap_drain {
	unsigned int poll_us, timeout_us;
};

static inline bool uf_qmap_drain_valid(const struct uf_qmap_drain *d)
{
	return (!d->timeout_us && !d->poll_us) ||
	       (d->poll_us && 2ULL * d->poll_us < d->timeout_us);
}

struct uf_qmap {
	enum uf_qmap_policy policy;
	struct uf_controller *owner;
	struct net_device *lower;
	struct regmap *map;
	const struct uf_queue_route *routes;
	const struct uf_qmap_pair *pairs;
	unsigned int count;
	/* Independent staging, generation and engine observations. The
	 * receive callback controls the reserved downstream path only. */
	int (*observe)(void *, struct uf_queue_sample *);
	int (*receive)(void *, bool);
	int (*claim)(void *, const struct uf_pon_service *);
	int (*drop)(void *, const struct uf_pon_service *);
	/* Optional. Discard what the closed physical queue still holds. Runs
	 * once per stop, after both directions are confirmed closed. */
	int (*flush)(void *, unsigned int);
	struct uf_pon_service held;
	struct uf_qmap_pair pair;
	struct uf_qmap_drain drain;
	bool planned;	/* see struct uf_table_lease */
	bool live, stopped, blocked, pinned;
};

static inline int uf_qmap_status(int rc)
{
	/* The caller alone may return retryable contention before reserve. */
	return rc > 0 || rc == -EAGAIN ? -EIO : rc;
}

static inline int uf_qmap_binding(const struct uf_qmap *q, const struct uf_controller *c)
{
	ASSERT_RTNL();
	if (!q || !c || q->owner != c || q->policy != UF_QMAP_GPON_EXCLUSIVE ||
	    !q->lower || q->lower != c->net.conduit || q->lower == c->net.pon ||
	    !q->map || q->map != c->map || q->map != c->net.bank.map ||
	    !q->observe || !q->receive || !c->net.live)
		return -ENODEV;
	return 0;
}

static inline bool uf_qmap_pair_valid(unsigned int slot, const struct uf_qmap_pair *p)
{
	/* Physical queue 127 has special handling in the reference SDK.
	 * There are three downstream queues, although the field has two bits. */
	return p && p->local_us < 32 && p->selector_ds < UF_PON_DS_QUEUES && p->parked_us < 128 &&
	       p->parked_ds < UF_PON_DS_QUEUES && !(slot >= 24 && p->local_us == 31);
}

/* Check even the routes not selected in this session. A shared field
 * has one parked value. Membership in each group of eight is static. */
static inline bool uf_qmap_profile_valid(const struct uf_queue_route *routes,
					const struct uf_qmap_pair *pairs, unsigned int count,
					unsigned int tcont, unsigned int tconts,
					unsigned int reserved_sid)
{
	unsigned int i, j;

	if (!pairs || !uf_queue_routes_valid(routes, count, tcont, tconts, reserved_sid))
		return false;
	for (i = 0; i < count; i++) {
		const struct uf_queue_layout *a = &routes[i].layout;

		if (!uf_qmap_pair_valid(a->tcont_slot, &pairs[i]))
			return false;
		for (j = 0; j < i; j++) {
			const struct uf_queue_layout *b = &routes[j].layout;

			if ((a->rx_sid == b->rx_sid && pairs[i].parked_ds != pairs[j].parked_ds) ||
			    (a->tx_sid == b->tx_sid && pairs[i].parked_us != pairs[j].parked_us) ||
			    (a->tcont_slot != b->tcont_slot && a->tcont_slot / 8 == b->tcont_slot / 8 &&
			     pairs[i].local_us == pairs[j].local_us))
				return false;
		}
	}
	return true;
}

static inline int uf_qmap_select(const struct uf_qmap *q, const struct uf_pon_service *s,
				 struct uf_qmap_pair *out)
{
	const struct uf_controller *c = q->owner;
	const struct uf_qmap_pair *match = NULL;
	unsigned int i;

	if (!s || !s->epoch || !s->revision || !s->generation || s->lower != q->lower ||
	    s->onu_id > 253 || s->alloc > 4095 || (s->alloc < 256 && s->alloc != s->onu_id) ||
	    s->gem > 4095 || s->rx_sid != s->queues.rx_sid || s->tx_sid != s->queues.tx_sid ||
	    !q->pairs || !q->routes || q->routes != c->routes || q->count != c->route_count ||
	    !uf_queue_layout_equal(&c->queues_bound, &s->queues) || !uf_vlans_valid(&s->vlans))
		return -ESTALE;
	/* Controller validated the complete route array at attachment. */
	if (s->rx_sid > UF_MAX_SID || s->tx_sid > UF_MAX_SID || s->queues.tcont_slot >= 32 ||
	    (s->queues.traffic & ~0x11U) != 2 ||
	    (c->gtc.automatic && (s->rx_sid == c->omcc.ops.sid || s->tx_sid == c->omcc.ops.sid ||
	     (s->queues.tcont_slot == c->omcc.ops.tcont_slot) != (s->alloc == s->onu_id))))
		return -EACCES;
	for (i = 0; i < q->count; i++) {
		struct uf_queue_layout route = q->routes[i].layout;

		/* The OLT may have changed the decoder of this port. The
		 * controller's bound layout, checked above, carries that. */
		route.traffic = (route.traffic & ~UF_TRAFFIC_DECRYPT) |
				(s->queues.traffic & UF_TRAFFIC_DECRYPT);
		if (!uf_queue_layout_equal(&s->queues, &route) ||
		    !uf_vlans_equal(&s->vlans, &q->routes[i].vlans))
			continue;
		if (match)
			return -EACCES;
		match = &q->pairs[i];
	}
	if (!uf_qmap_pair_valid(s->queues.tcont_slot, match))
		return -EACCES;
	*out = *match;
	return 0;
}

/* Four 7-bit selectors per word, with the high nibble left alone.
 * Downstream packs sixteen 2-bit selectors. Validity packs 32 SIDs. */
struct uf_qmap_field {
	unsigned int reg, shift, mask;
};

static inline struct uf_qmap_field uf_qmap_field(unsigned int base, unsigned int sid,
						unsigned int width)
{
	unsigned int n = 32 / width, shift = (sid % n) * width;

	return (struct uf_qmap_field){ base + 4 * (sid / n), shift, ((1U << width) - 1) << shift };
}

static inline int uf_qmap_check(struct regmap *map, struct uf_qmap_field field, unsigned int want)
{
	/* A successful read with no output must disagree even for a zero
	 * selector. A packed register may legitimately be all ones. */
	unsigned int val = ~(want << field.shift);
	int rc = regmap_read(map, field.reg, &val);

	if (rc)
		return uf_qmap_status(rc);
	return (val & field.mask) == (want << field.shift) ? 0 : -ESTALE;
}

static inline int uf_qmap_write(struct uf_qmap *q, struct uf_qmap_field field, unsigned int next)
{
	int rc = regmap_update_bits(q->map, field.reg, field.mask, next << field.shift);

	if (rc)
		return uf_qmap_status(rc);
	return uf_qmap_check(q->map, field, next);
}

/* Exactly one scheduler in this group of eight must own the queue.
 * Never set shared T-CONT enables or edit membership to fit an offer. */
static inline int uf_qmap_membership(struct regmap *map, unsigned int slot, unsigned int local)
{
	unsigned int group = slot & ~7U;
	unsigned int i, bits;
	int rc = uf_qmap_check(map, uf_qmap_field(UF_QMAP_TCONT, slot, 1), 1);

	if (rc)
		return rc;
	for (i = group; i < group + 8; i++) {
		bits = i == slot ? 0 : 1U << local;
		rc = regmap_read(map, UF_QMAP_MEMBERS + 4 * i, &bits);
		if (rc)
			return uf_qmap_status(rc);
		if (!!(bits & (1U << local)) != (i == slot))
			return -ESTALE;
	}
	return 0;
}

/* Optional upstream management gate. The owner must separately establish
 * that this SID's validity bit gates only OMCC TX, that the selector and
 * membership are immutable, and that this packed word supports masked
 * updates. No values are inferred from the data or Ethernet profile. */
enum uf_omcc_sid_policy {
	UF_OMCC_SID_UNVERIFIED,
	UF_OMCC_SID_EXCLUSIVE,
};

struct uf_omcc_sid {
	enum uf_omcc_sid_policy policy;
	struct regmap *map;
	unsigned int sid, tcont_slot, local_us;
};

static inline bool uf_omcc_sid_valid(const struct uf_omcc_sid *p, const struct uf_controller *c)
{
	return p && c && p->policy == UF_OMCC_SID_EXCLUSIVE && p->map &&
	       p->map == c->map && p->map == c->net.bank.map &&
	       p->sid <= UF_MAX_SID && p->tcont_slot < 32 && p->local_us < 32 &&
	       !(p->tcont_slot >= 24 && p->local_us == 31);
}

static inline unsigned int uf_omcc_sid_queue(const struct uf_omcc_sid *p)
{
	return 32 * (p->tcont_slot / 8) + p->local_us;
}

/* An inactive selector may be unavailable during power-down. Validate
 * the complete route just before opening and while TX is admitted. */
static inline int uf_omcc_sid_path(const struct uf_omcc_sid *p, struct uf_controller *c,
				   bool enabled, bool route)
{
	int rc = 0;

	ASSERT_RTNL();
	if (!uf_omcc_sid_valid(p, c))
		return -ESTALE;
	if (route) {
		if (!c->gtc.automatic || c->omcc.ops.sid != p->sid ||
		    c->omcc.ops.tcont_slot != p->tcont_slot)
			return -ESTALE;
		rc = uf_qmap_membership(p->map, p->tcont_slot, p->local_us);
		if (!rc)
			rc = uf_qmap_check(p->map, uf_qmap_field(UF_QMAP_US, p->sid, 7),
					    uf_omcc_sid_queue(p));
	}
	return rc ?: uf_qmap_check(p->map, uf_qmap_field(UF_QMAP_VALID, p->sid, 1), enabled);
}

static inline int uf_omcc_sid_command(const struct uf_omcc_sid *p, struct uf_controller *c,
				      bool open)
{
	struct uf_qmap_field f;
	int rc;

	ASSERT_RTNL();
	if (!uf_omcc_sid_valid(p, c))
		return -ESTALE;
	if (open) {
		rc = uf_omcc_sid_path(p, c, false, true);
		if (rc)
			return rc;
	}
	/* A close always targets the originally reserved bit. Neither an
	 * expired assignment nor a changed selector can redirect shutdown. */
	f = uf_qmap_field(UF_QMAP_VALID, p->sid, 1);
	rc = regmap_write_bits(p->map, f.reg, f.mask, open ? f.mask : 0);
	if (rc)
		return uf_qmap_status(rc);
	return uf_omcc_sid_path(p, c, open, open);
}

/* The admission bit itself, as 0 or 1. */
static inline int uf_pon_sid_valid(struct regmap *map, unsigned int sid)
{
	struct uf_qmap_field f = uf_qmap_field(UF_QMAP_VALID, sid, 1);
	int rc = uf_qmap_check(map, f, 0);

	/* A packed word of all ones is legal. Read twice instead, so that a
	 * read without a result cannot pass for either state. */
	if (rc != -ESTALE)
		return rc;
	rc = uf_qmap_check(map, f, 1);
	return rc ?: 1;
}

static inline unsigned int uf_qmap_upstream(const struct uf_qmap *q)
{
	return 32 * (q->held.queues.tcont_slot / 8) + q->pair.local_us;
}

/* The two mappings are installed US first and restored DS first.
 * The receive path must acknowledge admission before enabling TX. */
enum uf_qmap_phase {
	UF_QMAP_PARKED, UF_QMAP_US_MAPPED, UF_QMAP_GATED, UF_QMAP_DRAINING, UF_QMAP_RX_ONLY, UF_QMAP_LIVE,
};

/* Read the independent observation first, then verify the actual
 * hardware path. Only expose complete, matching snapshots. */
static inline int uf_qmap_sample(struct uf_qmap *q, enum uf_qmap_phase phase,
				struct uf_queue_sample *out)
{
	const struct uf_pon_service *s = &q->held;
	bool us = phase >= UF_QMAP_US_MAPPED, ds = phase >= UF_QMAP_GATED;
	bool rx = phase >= UF_QMAP_RX_ONLY, tx = phase == UF_QMAP_LIVE;
	struct uf_queue_sample v;
	int rc;

	memset(&v, 0xff, sizeof(v));
	v.epoch = v.revision = v.generation = 0;
	rc = q->observe(q->owner, &v);
	if (rc)
		return uf_qmap_status(rc);
	if (v.epoch != s->epoch || v.revision != s->revision || v.generation != s->generation ||
	    !uf_queue_layout_equal(&s->queues, &v.layout) || v.rx_enabled != rx ||
	    v.tx_enabled != tx || v.rx_idle > 1 || v.tx_idle > 1)
		return -ESTALE;
	/* Only the private drain loop can consume closed-but-busy
	 * observations. Still check all twelve switch reads on each pass. */
	if (phase != UF_QMAP_DRAINING && ((!rx && !v.rx_idle) || (!tx && !v.tx_idle)))
		return -EBUSY;
	rc = uf_qmap_check(q->map, uf_qmap_field(UF_QMAP_VALID, s->tx_sid, 1), tx);
	if (!rc)
		rc = uf_qmap_membership(q->map, s->queues.tcont_slot, q->pair.local_us);
	if (!rc)
		rc = uf_qmap_check(q->map, uf_qmap_field(UF_QMAP_US, s->tx_sid, 7),
				   us ? uf_qmap_upstream(q) : q->pair.parked_us);
	if (!rc)
		rc = uf_qmap_check(q->map, uf_qmap_field(UF_QMAP_DS, s->rx_sid, 2),
				   ds ? q->pair.selector_ds : q->pair.parked_ds);
	if (!rc && out)
		*out = v;
	return rc;
}

static inline int uf_qmap_block(struct uf_qmap *q, int rc)
{
	q->blocked = true;
	q->owner->net.bank.blocked = true;
	return rc;
}

static inline int uf_qmap_reserve(struct uf_qmap *q, struct uf_controller *c,
				 const struct uf_pon_service *s, struct uf_table_lease *lease)
{
	int rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (!lease || q->blocked || c->net.bank.blocked || q->held.generation)
		return -EBUSY;
	if (!uf_qmap_drain_valid(&q->drain))
		return -EINVAL;
	rc = uf_qmap_select(q, s, &q->pair);
	if (rc)
		return rc;
	if (!c->net.live(c, s->generation))
		return -ENOLINK;
	q->held = *s;
	rc = uf_qmap_sample(q, UF_QMAP_PARKED, NULL);
	if (rc || !c->net.live(c, s->generation)) {
		q->held = (struct uf_pon_service){};
		return rc ?: -ENOLINK;
	}
	/* A reported error may follow a completed write. The caller does
	 * not call release after a failed reserve. Retain uncertain state. */
	rc = uf_qmap_write(q, uf_qmap_field(UF_QMAP_US, s->tx_sid, 7), uf_qmap_upstream(q));
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_US_MAPPED, NULL);
	if (!rc && !c->net.live(c, s->generation))
		rc = -ENOLINK;
	if (!rc)
		rc = uf_qmap_write(q, uf_qmap_field(UF_QMAP_DS, s->rx_sid, 2), q->pair.selector_ds);
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_GATED, NULL);
	if (!rc && !c->net.live(c, s->generation))
		rc = -ENOLINK;
	if (rc)
		return uf_qmap_block(q, rc);
	*lease = (struct uf_table_lease){
		q->map, s->queues.tcont_slot, s->queues.traffic, q->planned
	};
	return 0;
}

static inline int uf_qmap_read(struct uf_qmap *q, struct uf_controller *c,
			      struct uf_queue_sample *out)
{
	int rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (!out || q->blocked || !q->held.generation)
		return -ENOLINK;
	return uf_qmap_sample(q, q->live ? UF_QMAP_LIVE : UF_QMAP_GATED, out);
}

/* The entire remaining drain must fit inside supervision. In O6 each
 * sleep must also fit inside the recovery window with output inhibited.
 * A normal O5 revision clears operational before closing the service. */
static inline bool uf_qmap_wait_allowed(struct uf_controller *c, u64 now, u64 remaining,
					u64 poll_ns)
{
	u64 checked;
	s64 end;

	if (c->io.power_fault || c->net.bank.blocked)
		return false;
	if (!c->io.running)
		return !c->io.hold_required && !c->io.monitor.inhibited;
	end = atomic64_read(&c->io.supervision_end_ns);
	if (!c->gtc.automatic || c->gtc.fault || end <= 0 || (u64)end <= now ||
	    (u64)end - now <= remaining)
		return false;
	if (c->state.phase == UF_OPERATION)
		return true;
	if (c->state.phase != UF_POPUP || !uf_rxtx_popup_wait(c, poll_ns))
		return false;
	/* The inhibit and supply readbacks also consume the drain budget. */
	checked = ktime_get_boottime_ns();
	return checked >= now && remaining > poll_ns && checked - now < remaining - poll_ns;
}

static inline int uf_qmap_drain_check(struct uf_qmap *q, struct uf_controller *c,
				      const struct uf_pon_service *s, u64 start, u64 now,
				      u64 limit, bool waited)
{
	if (now < start || now - start >= limit)
		return -ETIMEDOUT;
	if (uf_qmap_binding(q, c) || !uf_service_equal(&q->held, s) ||
	    q->blocked || q->live || q->stopped)
		return -ESTALE;
	if (waited && !uf_qmap_wait_allowed(c, now, limit - (now - start), 0))
		return -ECANCELED;
	return 0;
}

static inline int uf_qmap_drain_idle(struct uf_qmap *q, struct uf_controller *c,
				      const struct uf_pon_service *s, u64 start)
{
	const struct uf_qmap_drain d = q->drain;
	const u64 step = (u64)d.poll_us * NSEC_PER_USEC;
	const u64 limit = (u64)d.timeout_us * NSEC_PER_USEC;
	u64 now = ktime_get_boottime_ns(), last;
	bool waited = false, idle = false;
	struct uf_queue_sample v;
	int rc;

	ASSERT_RTNL();
	for (;;) {
		rc = uf_qmap_drain_check(q, c, s, start, now, limit, waited);
		if (rc)
			return rc;
		/* A callback returning -EBUSY is an error, not an idle bit.
		 * A re-opened gate, stale route or I/O fault ends the drain. */
		rc = uf_qmap_sample(q, UF_QMAP_DRAINING, &v);
		if (rc)
			return rc;
		last = now;
		now = ktime_get_boottime_ns();
		if (now < last)
			return -ETIMEDOUT;
		rc = uf_qmap_drain_check(q, c, s, start, now, limit, waited);
		if (rc)
			return rc;
		/* No extra delay for a path already at rest. Once busy,
		 * require two spaced idle readings, restarting on a rebound. */
		if (v.rx_idle && v.tx_idle && (!waited || idle))
			return 0;
		idle = v.rx_idle && v.tx_idle;
		if (limit - (now - start) <= step)
			return -ETIMEDOUT;
		if (!uf_qmap_wait_allowed(c, now, limit - (now - start), step))
			return -ECANCELED;
		last = now;
		usleep_range(d.poll_us, d.poll_us);
		now = ktime_get_boottime_ns();
		if (now < last || now - last < step)
			return -ETIMEDOUT;
		waited = true;
	}
}

/* Always attempt both shutdowns. An observation of closed admission
 * alone never releases a scheduler or its CAM and VLAN ownership. */
static inline int uf_qmap_stop(struct uf_qmap *q, struct uf_controller *c,
			      const struct uf_pon_service *s)
{
	u64 start = 0;
	int tx, rx, rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (!uf_service_equal(&q->held, s))
		return -ESTALE;
	/* The provider also quiesces after a failed publish. Never replay
	 * an uncertain command or repeat a confirmed fallback shutdown. */
	if (q->blocked)
		return -EIO;
	if (q->stopped) {
		rc = uf_qmap_sample(q, UF_QMAP_GATED, NULL);
		return rc ? uf_qmap_block(q, rc) : 0;
	}
	if (q->drain.timeout_us)
		start = ktime_get_boottime_ns();
	tx = uf_qmap_write(q, uf_qmap_field(UF_QMAP_VALID, s->tx_sid, 1), 0);
	rx = uf_qmap_status(q->receive(c, false));
	q->live = false;
	rc = tx ?: rx;
	if (!rc && !uf_qmap_drain_valid(&q->drain))
		rc = -EINVAL;
	if (!rc && q->flush)
		rc = uf_qmap_status(q->flush(c, uf_qmap_upstream(q)));
	if (!rc)
		rc = q->drain.timeout_us ? uf_qmap_drain_idle(q, c, s, start) :
					   uf_qmap_sample(q, UF_QMAP_GATED, NULL);
	if (rc)
		return uf_qmap_block(q, rc);
	q->stopped = true;
	return 0;
}

static inline int uf_qmap_publish(struct uf_qmap *q, struct uf_controller *c,
				 const struct uf_pon_service *s)
{
	int rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (q->blocked || c->net.bank.blocked || q->stopped || q->live ||
	    !uf_service_equal(&q->held, s))
		return -ESTALE;
	if (!c->net.live(c, s->generation))
		return -ENOLINK;
	rc = uf_qmap_sample(q, UF_QMAP_GATED, NULL);
	if (rc || !c->net.live(c, s->generation))
		return rc ?: -ENOLINK;
	rc = uf_qmap_status(q->receive(c, true));
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_RX_ONLY, NULL);
	if (!rc && !c->net.live(c, s->generation))
		rc = -ENOLINK;
	if (!rc)
		rc = uf_qmap_write(q, uf_qmap_field(UF_QMAP_VALID, s->tx_sid, 1), 1);
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_LIVE, NULL);
	if (!rc && !c->net.live(c, s->generation))
		rc = -ENOLINK;
	if (rc) {
		uf_qmap_stop(q, c, s);
		return rc;
	}
	q->live = true;
	return 0;
}

/* Return only the two fields we leased, after the controller has
 * retired its tables. A failed or foreign release must leave them pinned. */
static inline int uf_qmap_release(struct uf_qmap *q, struct uf_controller *c,
				 const struct uf_pon_service *s, bool quarantine)
{
	int rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (!uf_service_equal(&q->held, s))
		return -ESTALE;
	if (quarantine || q->blocked || c->net.bank.blocked || !q->stopped || q->live ||
	    c->net.bank.generation || c->net.live(c, s->generation))
		return uf_qmap_block(q, -EBUSY);
	rc = uf_qmap_sample(q, UF_QMAP_GATED, NULL);
	if (!rc)
		rc = uf_qmap_write(q, uf_qmap_field(UF_QMAP_DS, s->rx_sid, 2), q->pair.parked_ds);
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_US_MAPPED, NULL);
	if (!rc)
		rc = uf_qmap_write(q, uf_qmap_field(UF_QMAP_US, s->tx_sid, 7), q->pair.parked_us);
	if (!rc)
		rc = uf_qmap_sample(q, UF_QMAP_PARKED, NULL);
	if (rc)
		return uf_qmap_block(q, rc);
	q->stopped = false;
	q->held = (struct uf_pon_service){};
	return 0;
}

/* Optional board arbitration around the register transaction. A claim
 * pins the staging area even before the first write. Only a refusal
 * explicitly reported as contention permits retry without cleanup. */
static inline int uf_qmap_drop(struct uf_qmap *q, const struct uf_pon_service *s)
{
	int rc = uf_qmap_status(q->drop(q->owner, s));

	if (rc)
		return uf_qmap_block(q, rc);
	q->pinned = false;
	return 0;
}

static inline int uf_qmap_acquire(struct uf_qmap *q, struct uf_controller *c,
				   const struct uf_pon_service *s, struct uf_table_lease *lease,
				   bool (*valid)(struct uf_qmap *, const struct uf_pon_service *))
{
	struct uf_qmap_pair pair;
	int rc = uf_qmap_binding(q, c);

	if (rc)
		return rc;
	if (!q->claim || !q->drop || !valid || !s || !lease || !uf_qmap_drain_valid(&q->drain))
		return -EINVAL;
	if (q->pinned || q->held.generation || q->blocked || c->net.bank.blocked)
		return -EBUSY;
	rc = uf_qmap_select(q, s, &pair);
	if (rc || !valid(q, s))
		return rc ?: -ESTALE;
	q->pinned = true;
	rc = q->claim(c, s);
	if (rc == -EAGAIN) {
		q->pinned = false;
		return rc;
	}
	if (rc)
		return uf_qmap_block(q, uf_qmap_status(rc));
	rc = valid(q, s) ? uf_qmap_reserve(q, c, s, lease) : -ESTALE;
	/* A failed reserve has no subsequent release from the provider. */
	if (rc && !q->blocked)
		return uf_qmap_drop(q, s) ?: rc;
	return rc;
}

static inline int uf_qmap_return(struct uf_qmap *q, struct uf_controller *c,
				 const struct uf_pon_service *s, bool quarantine)
{
	int rc;

	if (!q || !q->pinned || !q->drop || q->blocked)
		return -ESTALE;
	rc = uf_qmap_release(q, c, s, quarantine);
	return rc ?: uf_qmap_drop(q, s);
}

#endif
