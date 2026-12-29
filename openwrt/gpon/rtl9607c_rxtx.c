// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C GTC receive interrupt and automatic PLOAMu transport.
 * The MAC, not a CPU timer, owns the OLT's individual burst windows.
 * No laser override, pin, SerDes, unfiltered grant or raw-send interface.
 */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/math64.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/swab.h>
#include "rtl9607c_controller.h"
#include "rtl9607c_dma.h"
#include "rtl9607c_mac.h"

#define TOP_MASK        0x700040
#define DS_DELTA        0x701000
#define DS_MASK         0x701004
#define US_DELTA        0x705000
#define US_MASK         0x705004
#define DS_REQUEST      BIT(10)
#define DS_RANGE        BIT(9)
#define DS_SERIAL       BIT(8)
#define DS_EVENTS       (DS_REQUEST | DS_RANGE | DS_SERIAL | UF_DS_LOSS)
#define US_ALARMS       (BIT(9) | BIT(8)) /* SD mismatch or excessive duration */
#define TOP_GTC         (BIT(5) | BIT(1))
#define TX_IND          0x7050c0
#define TX_DATA(i)      (0x7050e0 + 4U * (i))
#define TX_SN           (6U << 8)
#define TX_PUBLISH      BIT(0)
#define RX_BUDGET       32
#define EVENT_PASSES 4

static int port_read(struct uf_controller *c, unsigned int reg, unsigned int *value)
{
	return uf_word(c, c->gtc.read, reg, value);
}

/* Also called under GMAC and OMCC spinlocks. Zero is disarmed, -1 is
 * expired. A late worker must never reopen a session a reader rejected. */
bool uf_supervision_at(struct uf_controller *c, u64 now)
{
	atomic64_t *deadline = &c->io.supervision_end_ns;
	s64 end;

	do {
		end = atomic64_read(deadline);
		if (end <= 0)
			return false;
		if (now < end)
			return true;
	} while (atomic64_cmpxchg(deadline, end, -1) != end);
	return false;
}

bool uf_supervision_current(struct uf_controller *c)
{
	return uf_supervision_at(c, ktime_get_boottime_ns());
}

/* Called without RTNL. An expired limit already stops data and OMCI. Do
 * not leave the light on until whoever holds RTNL is done. Removing the
 * supply, the readback and the record remain with uf_rxtx_halt(). */
static void uf_optics_cut(struct uf_controller *c)
{
	if (smp_load_acquire(&c->io.running) && !uf_supervision_current(c) && c->io.line.cut)
		c->io.line.cut(c->io.line.cut_ctx);
}

/* Detach cancels the workers while holding RTNL, so never block on it.
 * Wait a bounded time, and only while the caller is still wanted. */
bool uf_rtnl_poll(struct uf_controller *c, const bool *wanted)
{
	ktime_t end = ktime_add_ms(ktime_get(), 20);

	while (!rtnl_trylock()) {
		uf_optics_cut(c);
		if (!READ_ONCE(*wanted) || ktime_after(ktime_get(), end))
			return false;
		usleep_range(200, 500);
	}
	return true;
}

static s64 supervision_end(struct uf_controller *c, u64 now)
{
	return now + (u64)c->io.line.supervision_timeout_ms * NSEC_PER_MSEC;
}

/* RTNL serializes the whole attempt. Preserve the first trip across
 * cleanup and reattachment, including a subsequent shutdown failure. */
int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err)
{
	ASSERT_RTNL();
	if (!c->io.trip_latched) {
		if (reason == UF_TRIP_OMCC && c->io.running && !uf_supervision_current(c))
			reason = UF_TRIP_WATCHDOG;
		c->io.trip_latched = true;
		c->io.last_trip = reason;
		c->io.trip_phase = c->io.running ? c->state.phase : 0;
		if (c->io.trips != U32_MAX)
			c->io.trips++;
		if (reason == UF_TRIP_ACTIVATION && c->io.to1_expired != U32_MAX)
			c->io.to1_expired++;
		if (reason == UF_TRIP_IRQ && c->io.irq_faults != U32_MAX)
			c->io.irq_faults++;
	}
	return err < 0 ? err : -EIO;
}

/* The owner must bound each operation independently. A delayed worker
 * cannot preempt an in-flight operation or serve as a hardware cutoff. */
int uf_optics_supply(void *ctx)
{
	struct uf_controller *c = ctx;
	u64 end = c->io.start_deadline_ns;
	int err;

	ASSERT_RTNL();
	if (!c->io.monitor.inhibited || (!end && !c->io.running))
		return -ENODEV;
	if (end && ktime_get_boottime_ns() >= end)
		return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	err = c->io.line.powered(c, true);
	if (err)
		return uf_guard_trip(c, UF_TRIP_SUPPLY, err);
	if (end && ktime_get_boottime_ns() >= end)
		return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	return 0;
}

/* The GTC clock is distinct from the supply watchdog's boot-time clock.
 * A directed POPUP keeps the O6 deadline through the O5 proposal. A
 * broadcast replaces it with TO1 before ranging again. */
static int check_deadlines(struct uf_controller *c)
{
	u64 end = c->gtc.expires;

	if (c->io.running && !uf_supervision_current(c))
		return uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
	if (end && c->gtc.now(c) >= end) {
		bool first = !c->io.trip_latched;
		int err;

		if (!c->gtc.expires_to2)
			return uf_guard_trip(c, UF_TRIP_ACTIVATION, -ETIMEDOUT);
		err = uf_guard_trip(c, UF_TRIP_SIGNAL, -ETIMEDOUT);
		if (first && c->io.running)
			c->io.trip_phase = UF_POPUP;
		return err;
	}
	return 0;
}

/* A lost signal also fails qualify(). Record the real cause first. */
static int check_light(struct uf_controller *c)
{
	unsigned int ds;
	int err = port_read(c, UF_DS_STATUS, &ds);

	if (!err && (ds & UF_DS_LOSS))
		err = uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	return err;
}

static int qualify_line(struct uf_controller *c)
{
	int err = uf_optics_supply(c);

	if (!err)
		err = c->io.line.qualify(c);
	return err ? uf_guard_trip(c, UF_TRIP_QUALIFY, err) : check_deadlines(c);
}

/* A successful hold request is not a readback. The board's independent
 * interlock must stay asserted across the entire protected interval.
 * Never start an I2C transaction on the interrupt path. */
static int check_hold(void *ctx)
{
	struct uf_controller *c = ctx;
	const struct uf_eu_target *t = &c->io.monitor;
	int rc;

	if (!c->io.hold_required || !t->inhibited)
		return -ENOLINK;
	rc = t->inhibited(t->ctx);
	if (rc)
		return uf_guard_trip(c, UF_TRIP_INHIBIT, rc);
	rc = uf_optics_supply(c);
	return rc ? rc : check_deadlines(c);
}

/* No bus transaction or staging during settling. The minimum starts
 * after confirming the supply. Recheck both independent signals after
 * each sleep, including the last one, without moving the global limit.
 * The owner still needs an asynchronous electrical interlock. */
int uf_optics_settle(struct uf_controller *c)
{
	u64 since, now, end = c->io.start_deadline_ns;
	u64 duration = (u64)c->io.line.settle_us * NSEC_PER_USEC;
	int err;

	ASSERT_RTNL();
	err = check_hold(c);
	if (err)
		return err;
	since = now = ktime_get_boottime_ns();
	if (!duration || since >= end || duration >= end - since)
		return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	while (now - since < duration) {
		u32 ns = min_t(u64, duration - (now - since), NSEC_PER_MSEC);
		u32 us = DIV_ROUND_UP(ns, NSEC_PER_USEC);
		u64 prior = now;

		usleep_range(us, us + 1);
		err = check_hold(c);
		if (err)
			return err;
		now = ktime_get_boottime_ns();
		if (now <= prior || now >= end)
			return uf_guard_trip(c, UF_TRIP_TIMEOUT, -ETIMEDOUT);
	}
	return 0;
}

int uf_rxtx_check(struct uf_controller *c)
{
	struct uf_channel_sample s;
	unsigned int id;
	int err;

	ASSERT_RTNL();
	if (!c->io.running || !c->gtc.automatic || !c->net.conduit ||
	    c->gtc.fault || c->io.epoch != c->gtc.epoch || !c->state.serial.present)
		return -ENOLINK;
	err = check_deadlines(c);
	if (err)
		return err;
	err = uf_omcc_health(c);
	if (err)
		return uf_guard_trip(c, UF_TRIP_OMCC, err);
	err = check_light(c);
	if (err)
		return err;
	err = qualify_line(c);
	if (!err)
		err = uf_channel_stable(c, c->gtc.read, &s);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &id);
	if (err)
		return err;
	if (s.alarms)
		return uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	if (!s.auto_ready || s.state != c->state.phase || s.id != c->state.id ||
	    ((id >> 8) & 255) != c->state.id)
		return -ENOLINK;
	c->io.sample_frame = s.frame;
	return c->io.hold_required ? check_hold(c) : check_deadlines(c);
}

/* Closing pon0 can meet a data descriptor still owned by the GMAC. Only
 * a confirmed O6 hold permits a short wait. Recheck on waking even if
 * the next observation is idle. TO2 and supervision use different clocks. */
bool uf_rxtx_popup_wait(struct uf_controller *c, u64 poll_ns)
{
	u64 now;

	ASSERT_RTNL();
	if (c->state.phase != UF_POPUP || !c->io.recovering || !c->io.running ||
	    c->io.trip_latched || c->io.olt_disabled || c->gtc.operational ||
	    !c->gtc.epoch || c->gtc.epoch != c->io.epoch || !c->gtc.expires || !c->gtc.now ||
	    check_hold(c))
		return false;
	now = c->gtc.now(c);
	return now < c->gtc.expires && poll_ns < c->gtc.expires - now;
}

/* A 16-bit FIFO slot is not a host-endian byte array. Require the PHY
 * owner to identify its actual bus ordering. Never try both on a line.
 */
int uf_rxtx_word(struct uf_controller *c, unsigned int offset, unsigned int word)
{
	ASSERT_RTNL();
	if (offset >= UF_PLOAM_WORDS || word > 0xffff)
		return -ERANGE;
	if (c->gtc.automatic) {
		if (!c->io.running || c->io.epoch != c->gtc.epoch || c->gtc.fault)
			return -ENOLINK;
		if (!uf_supervision_current(c))
			return uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
		if (c->io.line.order == UF_TX_LSB_FIRST)
			word = swab16(word);
		else if (c->io.line.order != UF_TX_MSB_FIRST)
			return -EINVAL;
	}
	return regmap_write(c->map, TX_DATA(offset), word);
}

static int sn_selected(struct uf_controller *c)
{
	unsigned int ind;
	int err = uf_rxtx_check(c);

	if (!err)
		err = port_read(c, TX_IND, &ind);
	if (err)
		return err;
	return (ind & 0x701) == TX_SN ? check_deadlines(c) : -ESTALE;
}

/* Entered only on validated Upstream_Overhead while still in O2.
 * This programs the automatic SN slot. It must not put an SN in the
 * normal or urgent queue, or issue a second reply to a captured grant.
 */
int uf_rxtx_prepare(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn)
{
	struct uf_controller *c = ctx;
	const struct uf_ploam_words *p = &sn->payload;
	unsigned int i;
	int err;

	ASSERT_RTNL();
	if (epoch != c->io.epoch || !epoch || c->io.staged || c->io.olt_disabled || !c->gtc.expires ||
	    c->state.phase != UF_STANDBY || c->state.id != UF_UNASSIGNED)
		return -ESTALE;
	if (p->data[0] != 0xff01 || (p->data[5] & ~3U) != 4 || (p->data[5] & 3) == 3)
		return -EPROTO;
	for (i = 0; i < 4; i++)
		if (p->data[i+1] != uf_be16(c->state.serial.bytes + 2*i))
			return -EPROTO;
	err = uf_rxtx_check(c);
	if (!err)
		err = regmap_write(c->map, TX_IND, TX_SN);
	if (!err)
		err = sn_selected(c);
	for (i = 0; !err && i < UF_PLOAM_WORDS; i++) {
		err = check_hold(c);
		if (!err)
			err = uf_rxtx_word(c, i, p->data[i]);
	}
	if (!err)
		err = sn_selected(c);
	if (!err)
		err = check_hold(c);
	if (!err)
		err = regmap_write(c->map, TX_IND, TX_SN | TX_PUBLISH);
	if (err)
		return uf_channel_fail(&c->gtc, err);
	c->io.staged = true;
	return 0;
}

/* An order of the OLT ends the session. The parser has already left the
 * phase, so record the one in which the order arrived. */
static int olt_order(struct uf_controller *c, const struct uf_activation *old,
		     enum uf_trip reason)
{
	bool first = !c->io.trip_latched;
	int err = uf_guard_trip(c, reason, -EPROTO);

	if (first && c->io.last_trip == reason)
		c->io.trip_phase = old->phase;
	return err;
}

static int mac_read(void *ctx, unsigned int reg, unsigned int *value)
{
	return port_read(ctx, reg, value);
}

static int mac_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_controller *c = ctx;

	return regmap_update_bits(c->map, reg, mask, value);
}

static int mac_hold(void *ctx)
{
	return check_hold(ctx);
}

/* In O5 the light stays on. Each write only needs the line as it was. */
static int mac_live(void *ctx)
{
	return uf_rxtx_check(ctx);
}

/* The OLT follows the length of the fiber as it warms up. The factory writes
 * the delay between two bursts. Blocking the laser would cost more than ten
 * frames, and an OLT may give up an ONU after four. */
static int commit_delay(struct uf_controller *c, const struct uf_activation *old)
{
	static const struct uf_mac_ops ops = {
		.read = mac_read, .update = mac_update, .hold = mac_live,
	};
	int err = uf_mac_timing(c, &ops, old, &c->state);

	return err ?: uf_rxtx_check(c);
}

/* O7: the OLT silenced this serial number. The receiver keeps running with
 * the block asserted, because only the OLT can lift the order. The session
 * then goes on in O2 as after a start. The MAC has no ONU-ID in both. */
static int commit_silence(struct uf_controller *c, unsigned int from, unsigned int to)
{
	unsigned int ds, us;
	int err;

	if (!c->io.hold_required || c->io.staged || c->omcc.active || c->gtc.expires)
		return -EPROTO;
	err = check_hold(c);
	if (!err)
		err = port_read(c, UF_STATE, &ds);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &us);
	if (err)
		return err;
	if ((ds & 0xff0f) != (UF_UNASSIGNED << 8 | from) || (us & 0xff00) != UF_UNASSIGNED << 8)
		return -ESTALE;
	err = regmap_update_bits(c->map, UF_STATE, 0xff0f, UF_UNASSIGNED << 8 | to);
	return err ?: uf_rxtx_check(c);
}

/* Reconcile the two hardware identifiers while the PHY holds output.
 * Only the downstream parser can propose a new ID, and only in response
 * to the matching OLT assignment. No public setter for ONU-ID or O5.
 * A failed bus transaction must leave the hold asserted until halt().
 */
static int commit_phase(struct uf_controller *c, const struct uf_activation *old)
{
	const struct uf_activation *next = &c->state;
	bool popup = old->phase == UF_POPUP;
	struct uf_mac_burst validated;
	static const struct uf_mac_ops ops = {
		.read = mac_read, .update = mac_update, .hold = mac_hold,
	};
	unsigned int before, after, us, ds;
	int err;

	if (old->phase == UF_STOP && next->phase == UF_STANDBY)
		return commit_silence(c, UF_STOP, UF_STANDBY);
	/* Everything goes dark first. The session returns only to listen. */
	if (next->phase == UF_STOP)
		return olt_order(c, old, UF_TRIP_DISABLED);
	if (old->phase >= UF_RANGING && next->phase == UF_STANDBY)
		return olt_order(c, old, UF_TRIP_DEACTIVATED);
	if (!c->io.staged || (old->phase != UF_OPERATION && !c->gtc.expires) ||
	    next->phase < UF_SERIAL || next->phase > UF_OPERATION ||
	    (popup ? !c->io.recovering || !c->io.hold_required ||
		     (next->phase != UF_RANGING && next->phase != UF_OPERATION) :
		     next->phase < old->phase || next->phase > old->phase + 1) ||
	    (old->id != next->id &&
	     (old->phase != UF_SERIAL || next->phase != UF_RANGING ||
	      old->id != UF_UNASSIGNED || next->id >= UF_SN_ALLOC)) ||
	    (next->phase >= UF_RANGING && next->id >= UF_SN_ALLOC) ||
	    (!popup && old->phase != next->phase && old->phase >= UF_SERIAL && !old->requested))
		return -EPROTO;
	err = uf_mac_header(next, &validated);
	if (err)
		return err;
	if (old->phase == UF_OPERATION && next->phase == UF_OPERATION && !c->io.hold_required)
		return commit_delay(c, old);
	before = (old->id << 8) | old->phase;
	after = (next->id << 8) | next->phase;
	uf_channel_flag(&c->gtc.operational, 0);
	err = qualify_line(c);
	if (!err && c->io.hold_required)
		err = check_hold(c);
	if (!err)
		err = c->io.line.hold(c, old, next);
	if (!err) {
		c->io.hold_required = true;
		err = check_hold(c);
	}
	if (!err)
		err = port_read(c, UF_STATE, &ds);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &us);
	if (err)
		return err;
	if ((ds & 0xff0f) != before || (us & 0xff00) != (before & 0xff00))
		return -ESTALE;
	if (old->id != next->id) {
		err = check_hold(c);
		if (!err)
			err = regmap_update_bits(c->map, UF_UPSTREAM_ID, 0xff00, next->id << 8);
		if (!err)
			err = port_read(c, UF_UPSTREAM_ID, &us);
		if (err || (us & 0xff00) != (after & 0xff00))
			return err ? err : -EIO;
		/* The grants for ranging and for OMCI name the ONU-ID as
		 * their Alloc-ID. The MAC answers only what is in its table. */
		err = check_hold(c);
		if (!err)
			err = uf_tables_alloc(c->map, c->omcc.ops.tcont_slot, next->id);
		if (err)
			return err;
	}
	/* The state needs the burst header and the delay in place. Without
	 * them no OLT can find the reply. */
	err = uf_mac_timing(c, &ops, old, next);
	if (!err)
		err = check_hold(c);
	if (!err && before != after)
		err = regmap_update_bits(c->map, UF_STATE, 0xff0f, after);
	if (!err)
		err = uf_rxtx_check(c);
	if (!err && c->io.recovering) {
		struct uf_channel_sample fresh;

		err = uf_channel_stable(c, c->gtc.read, &fresh);
		if (!err && (fresh.lom || !fresh.auto_ready || fresh.state != next->phase ||
			     fresh.id != next->id || !fresh.normal_empty || !fresh.urgent_empty))
			err = -ENOLINK;
		if (!err)
			err = check_hold(c);
	}
	if (!err)
		err = c->io.line.resume(c);
	if (!err) {
		c->io.hold_required = false;
		err = uf_rxtx_check(c);
	}
	if (!err && popup) {
		/* The pre-loss frame cannot prove post-recovery progress. */
		c->io.last_frame = c->io.sample_frame;
		c->io.recheck_frame = true;
	}
	if (!err && next->phase == UF_OPERATION) {
		if (old->phase == UF_RANGING || popup) {
			c->gtc.expires = 0;
			c->gtc.expires_to2 = 0;
			c->gtc.report = (struct uf_o5_report){ .began = c->gtc.now(c->gtc.ctx) };
			if (c->io.activations != U32_MAX)
				c->io.activations++;
		}
		if (c->io.recovering) {
			err = uf_ctl_popup_restore(c);
			if (err)
				return uf_guard_trip(c, UF_TRIP_OMCC, err);
			c->io.recovering = false;
		} else
			uf_channel_flag(&c->gtc.operational, 1);
	}
	return err;
}

static int drain_events(struct uf_controller *c)
{
	struct uf_activation old;
	unsigned int head, n, consumed, retries = 0;
	int err;

	for (n = 0; n < RX_BUDGET; n++) {
		err = port_read(c, UF_RX_HEAD, &head);
		if (!err && (head & BIT(5)) && c->state.phase == UF_POPUP)
			c->gtc.popup_fresh = 1;
		if (err || (head & BIT(5)))
			return err;
		consumed = c->io.consumed;
		old = c->state;
		err = c->drain(c, 1);
		if (err != 1) {
			if (err == -ETIMEDOUT && c->gtc.expires && check_deadlines(c))
				return err;
			/* Foreign, repeated or unsupported messages must not pin
			 * a FIFO. A bus error with the same errno is never a
			 * parser skip. */
			if (!c->gtc.fault && consumed != c->io.consumed && uf_channel_ignored(err))
				continue;
			/* An edge during the read took nothing from the FIFO. */
			if (!c->gtc.fault && consumed == c->io.consumed && err == -EAGAIN &&
			    retries++ < 3)
				continue;
			return err < 0 ? err : -EIO;
		}
		if (old.phase != c->state.phase || old.eqd_bits != c->state.eqd_bits ||
		    old.extended != c->state.extended ||
		    old.preamble_before != c->state.preamble_before ||
		    old.preamble_after != c->state.preamble_after) {
			/* Re-sample request history before the next message. */
			err = commit_phase(c, &old);
			c->io.backlog = !err;
			return err;
		}
	}
	c->io.backlog = true;
	return 0;
}

/* G.984.3 10.2.5.3. Inhibit before touching any route. TO2 starts
 * once and includes the cost of closing the old service. Never treat
 * recovery of light alone as permission to return to operation. */
static int enter_popup(struct uf_controller *c)
{
	struct uf_activation next = c->state;
	u64 now = c->gtc.now(c), observed = ktime_get_boottime_ns();
	u64 limit = UF_TO2_US * 1000ULL;
	unsigned int ds, us, head, id = next.id << 8;
	int err;

	if (!c->io.running || !c->io.staged || c->io.olt_disabled || c->io.trip_latched ||
	    c->io.hold_required || c->io.recovering || c->io.epoch != c->gtc.epoch ||
	    !c->gtc.automatic || c->gtc.fault || !c->gtc.operational || c->gtc.expires ||
	    next.phase != UF_OPERATION || next.id >= UF_SN_ALLOC ||
	    !c->io.light_ns || observed < c->io.light_ns ||
	    observed - c->io.light_ns >= limit || now > ~0ULL - limit)
		return uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	uf_activation_sync(&next, 0);
	uf_channel_flag(&c->gtc.operational, 0);
	err = c->io.line.hold(c, &c->state, &next);
	if (err)
		return uf_guard_trip(c, UF_TRIP_INHIBIT, err);
	c->io.hold_required = c->io.recovering = true;
	c->state = next;
	c->gtc.granted = UF_INITIAL;
	/* An interrupt may be late. Charge all time since the last good
	 * observation to TO2, even when the loss has already cleared. */
	c->gtc.expires = now + (limit - (observed - c->io.light_ns));
	c->gtc.expires_to2 = 1;
	err = check_hold(c);
	if (!err)
		err = port_read(c, UF_STATE, &ds);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &us);
	if (!err && ((ds & 0xff0f) != (id | UF_OPERATION) || (us & 0xff00) != id))
		err = -ESTALE;
	if (!err)
		err = regmap_update_bits(c->map, UF_STATE, 0xff0f, id | UF_POPUP);
	if (!err)
		err = port_read(c, UF_STATE, &ds);
	if (!err && (ds & 0xff0f) != (id | UF_POPUP))
		err = -ESTALE;
	if (!err)
		err = port_read(c, UF_RX_HEAD, &head);
	c->gtc.popup_fresh = !err && (head & BIT(5));
	if (!err)
		err = uf_ctl_popup_pause(c);
	if (!err)
		err = check_hold(c);
	return err ? uf_guard_trip(c, UF_TRIP_SIGNAL, err) : 0;
}

/* While waiting, no data, PLOAMu or OMCI work can reopen the line.
 * The GTC parser accepts only O6 events and checks both samples. */
static int popup_events(struct uf_controller *c)
{
	unsigned int ds;
	int err = check_hold(c);

	if (!err)
		err = port_read(c, UF_DS_STATUS, &ds);
	if (err || (ds & (UF_DS_LOSS | UF_DS_LOM)))
		return err;
	err = uf_rxtx_check(c);
	if (!err)
		err = drain_events(c);
	return err;
}

/* An alarm whose level is clear again was a disturbance. The service only
 * survives it if the line was seen in order shortly before, because this
 * thread can be late and the fiber could have been moved meanwhile. */
static int check_glitch(struct uf_controller *c)
{
	int err = check_light(c);

	if (err)
		return err;
	if (!c->io.light_ns || ktime_get_boottime_ns() - c->io.light_ns > UF_TO2_US * NSEC_PER_USEC)
		return uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	if (c->io.glitches != U32_MAX)
		c->io.glitches++;
	return 0;
}

/* The deltas are read-to-clear, exactly once per pass. Request history
 * is evidence of a received request only. Never turn it into a software
 * grant or a TX completion. The bit of the other phase is old history: a
 * transition takes longer than the OLT needs for its next request.
 */
static int receive_events(struct uf_controller *c)
{
	bool backlog = c->io.backlog;
	unsigned int ds, us;
	int err;

	c->io.backlog = false;
	if (c->state.phase == UF_OPERATION) {
		err = port_read(c, UF_DS_STATUS, &ds);
		if (!err && (ds & UF_DS_LOSS))
			err = enter_popup(c);
		if (err)
			return err;
	}
	err = c->state.phase == UF_POPUP ? check_hold(c) : uf_rxtx_check(c);
	if (!err)
		err = port_read(c, US_DELTA, &us);
	if (!err)
		err = port_read(c, DS_DELTA, &ds);
	if (err)
		return err;
	/* Light outside its burst or for too long is no loss of signal. */
	if (us & US_ALARMS)
		return uf_guard_trip(c, UF_TRIP_BURST, -ENOLINK);
	if (c->state.phase == UF_POPUP)
		return popup_events(c);
	if (c->state.phase == UF_OPERATION && (ds & UF_DS_LOSS)) {
		err = enter_popup(c);
		return err ?: popup_events(c);
	}
	if (ds & UF_DS_LOSS) {
		err = check_glitch(c);
		if (err)
			return err;
	}
	if (c->state.phase == UF_SERIAL || c->state.phase == UF_RANGING) {
		unsigned int required = c->state.phase == UF_SERIAL ? DS_SERIAL : DS_RANGE;

		/* A new arrival closes the previous batch, even with a backlog. */
		if (ds & DS_REQUEST)
			c->state.fresh = 0;
		if (ds & required) {
			if (!c->io.staged)
				return -EPROTO;
			/* The first request and an Extended_Burst_Length of the
			 * same batch have no known order. Accept both. */
			c->state.fresh = !c->state.requested && c->state.phase == UF_SERIAL;
			c->state.requested = 1;
			c->gtc.granted = c->state.phase;
		}
	}
	err = (ds & DS_REQUEST) || backlog ? drain_events(c) : 0;
	/* RX_BUDGET may split the batch. The parser consumes fresh on the
	 * first extension in this batch, even if O3 already had one. */
	if (err || !c->io.backlog || c->state.phase != UF_SERIAL)
		c->state.fresh = 0;
	return err;
}

static int check_mask(struct uf_controller *c, unsigned int reg, unsigned int mask)
{
	unsigned int check;
	int err = port_read(c, reg, &check);

	return err ? err : check == mask ? 0 : -EIO;
}

static int set_mask(struct uf_controller *c, unsigned int reg, unsigned int mask, bool enable)
{
	unsigned int check;
	int err = regmap_update_bits(c->map, reg, mask, enable ? mask : 0);

	if (err)
		return err;
	if (enable)
		return check_mask(c, reg, mask);
	/* A foreign bit can be the very reason for stopping. Preserve it. */
	err = port_read(c, reg, &check);
	return err ? err : (check & mask) ? -EIO : 0;
}

/* RTNL serializes the periodic sample and the threaded IRQ. Acknowledge
 * only a positively identified GPON latch. Leave the read-to-clear
 * history alone on a foreign event or an inconsistent route. */
static int dispatch_gtc(struct uf_controller *c, bool periodic)
{
	unsigned int pass = 0;
	int pending, err;

	ASSERT_RTNL();
	if (!c->io.routed || !c->io.requested || !c->io.owns_masks)
		return uf_guard_trip(c, UF_TRIP_IRQ, -ENOLINK);
	err = check_mask(c, TOP_MASK, TOP_GTC);
	if (!err)
		err = check_mask(c, DS_MASK, DS_EVENTS);
	if (!err)
		err = check_mask(c, US_MASK, US_ALARMS);
	if (err)
		return uf_guard_trip(c, UF_TRIP_IRQ, err);
	pending = uf_irq_pending(c);
	if (pending < 0)
		return uf_guard_trip(c, UF_TRIP_IRQ, pending);
	if (!pending && !c->io.backlog && c->state.phase != UF_POPUP)
		return 0;
	err = pending ? uf_irq_ack(c) : 0;
	if (err)
		return uf_guard_trip(c, UF_TRIP_IRQ, err);
	/* A message left behind by a transition raises no new event. */
	do {
		err = receive_events(c);
	} while (!err && c->io.backlog && ++pass < EVENT_PASSES);
	if (!err && c->state.phase != UF_POPUP)
		c->io.light_ns = ktime_get_boottime_ns();
	if (!err && periodic && c->io.polled != U32_MAX)
		c->io.polled++;
	return err;
}

void uf_optics_shutdown(struct uf_controller *c, u64 started_ns)
{
	const struct uf_optics *line = &c->io.line;
	const struct uf_eu_target *t = &c->io.monitor;
	u64 limit = (u64)line->shutdown_timeout_us * NSEC_PER_USEC;
	int err;

	if (!c->io.monitor.inhibited)
		return;
	line->halt(c);
	/* Always attempt power removal, even if inhibition is uncertain. */
	err = t->inhibited(t->ctx);
	err |= line->power(c, false);
	err |= line->powered(c, false);
	err |= t->inhibited(t->ctx);
	/* Never skip removal or its readback on timeout. A late success
	 * cannot authorize reuse, even when both final samples are off. */
	err |= line->powered(c, false);
	if (!limit || ktime_get_boottime_ns() - started_ns > limit)
		err = -ETIMEDOUT;
	if (err) {
		uf_guard_trip(c, UF_TRIP_SHUTDOWN, err);
		c->io.power_fault = true;
		netdev_err(c->net.pon, "Optical shutdown unconfirmed, reattach blocked\n");
	}
	uf_eu_unpin(&c->io.monitor);
	c->io.monitor = (struct uf_eu_target){};
	c->io.start_deadline_ns = 0;
	c->io.hold_required = false;
}

/* Stop production before any sleeping cleanup. The owner is responsible
 * for a hardware interlock independent of Linux interrupt latency.
 */
static void uf_rxtx_halt(struct uf_controller *c)
{
	u64 started_ns = ktime_get_boottime_ns();
	int mask_err;

	if (!c->io.running) {
		/* A staged device can be detached before its first start. */
		uf_optics_shutdown(c, started_ns);
		return;
	}
	if (!uf_supervision_current(c))
		uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
	/* The channel saw an alarm that no check recorded. Name the cause. */
	if (c->gtc.fault && !c->io.trip_latched)
		check_light(c);
	WRITE_ONCE(c->io.running, false);
	c->io.backlog = false;
	atomic64_set(&c->io.supervision_end_ns, 0);
	uf_channel_flag(&c->gtc.fault, 1);
	uf_channel_flag(&c->gtc.operational, 0);
	c->expire(c, c->stream.generation);
	c->omcc.active = false;
	mask_err = uf_omcc_mask_irq(c);
	uf_optics_shutdown(c, started_ns);
	uf_omcc_drain_irq(c);
	if (mask_err)
		netdev_err(c->net.pon, "Management RX interrupt shutdown unconfirmed\n");
	if (uf_switch_close(c->map, &c->fabric))
		netdev_err(c->net.pon, "Switch port isolation shutdown unconfirmed\n");
	if (uf_omcc_retire_rx(c))
		netdev_err(c->net.pon, "Management RX ring quarantined\n");
	/* The route is inhibited. Late TX completions stay with the GMAC. */
	rtl9607c_gmac_release(c->omcc.ops.tx_dev, c);
	uf_omcc_flush(c);
	if (c->io.requested)
		disable_irq_nosync(c->io.line.irq);
	if (c->io.routed) {
		if (uf_irq_route(c, false))
			netdev_err(c->net.pon, "Switch GPON interrupt shutdown unconfirmed\n");
		c->io.routed = false;
	}
	if (c->io.owns_masks) {
		int err = set_mask(c, TOP_MASK, TOP_GTC, false);

		err |= set_mask(c, DS_MASK, DS_EVENTS, false);
		err |= set_mask(c, US_MASK, US_ALARMS, false);
		if (err)
			netdev_err(c->net.pon, "GPON interrupt shutdown unconfirmed\n");
		c->io.owns_masks = false;
	}
	if (netif_running(c->net.pon))
		dev_close(c->net.pon);
	c->io.staged = false;
	if (c->io.trip_latched && c->io.last_trip == UF_TRIP_DMA &&
	    c->io.dma_stage && c->io.dma_step && net_ratelimit())
		netdev_info(c->net.pon, "GPON DMA %s check %s failed: %d\n",
			    c->io.dma_stage, c->io.dma_step, c->io.dma_error);
	/* Report only after shutdown. The parser has already cleared the
	 * assignments. Enqueue is a local observation, not proof of delivery. */
	if (c->io.trip_latched && c->io.last_trip == UF_TRIP_DEACTIVATED &&
	    c->io.trip_phase == UF_OPERATION && net_ratelimit()) {
		const struct uf_o5_report *r = &c->gtc.report;

		if (r->stopped >= r->began && r->stopped &&
		    (!r->configs || (r->first_config >= r->began && r->first_config <= r->stopped)))
			netdev_info(c->net.pon,
				    "GPON O5 stop=%s ms=%llu config=%u first_ms=%llu alloc=%u mode=%u ignored=%u other=%u asked=%u answered=%u ack=%u pending=%u reason=%d\n",
				    r->broadcast ? "broadcast" : "direct",
				    div_u64(r->stopped - r->began, NSEC_PER_MSEC), r->configs,
				    r->configs ? div_u64(r->first_config - r->began, NSEC_PER_MSEC) : 0ULL,
				    r->allocs, r->modes, r->ignored_modes, r->others,
				    r->asked, r->answered, r->acks, r->pending,
				    r->reason > 16 ? -1 : (int)r->reason);
	}
	uf_ctl_clear_session(c);
}

/* Compare only periodic samples. Two reads on the IRQ path may quite
 * legitimately land in the same frame. Account for 30-bit rollover. */
static int check_progress(struct uf_controller *c)
{
	atomic64_t *deadline = &c->io.supervision_end_ns;
	s64 end = atomic64_read(deadline);
	u64 now;
	unsigned int advance;
	int err;

	if (c->state.phase == UF_OPERATION) {
		unsigned int ds;

		err = port_read(c, UF_DS_STATUS, &ds);
		if (!err && (ds & UF_DS_LOSS))
			err = enter_popup(c);
		if (err)
			return err;
	}
	if (c->state.phase == UF_POPUP) {
		err = check_hold(c);
		/* Keep the independent supervision deadline unchanged in O6. */
		return err ?: dispatch_gtc(c, true);
	}
	err = uf_rxtx_check(c);

	if (err)
		return err;
	advance = (c->io.sample_frame - c->io.last_frame) & UF_FRAME_MASK;
	/* An OLT may restart its counter once. It must run from there on. */
	if (!advance || (advance > UF_FRAME_MASK / 2 && c->io.jumped))
		return uf_guard_trip(c, UF_TRIP_FRAME, -ENOLINK);
	c->io.jumped = advance > UF_FRAME_MASK / 2;
	c->io.last_frame = c->io.sample_frame;
	c->io.recheck_frame = false;
	err = dispatch_gtc(c, true);
	if (!err && (c->state.phase == UF_POPUP || c->io.recheck_frame))
		return c->state.phase == UF_POPUP ? check_hold(c) : 0;
	if (!err)
		err = uf_check_paths(c, true);
	if (err)
		return err;
	/* Neither packet traffic nor IRQs renew the last full observation. */
	now = ktime_get_boottime_ns();
	if (end <= 0 || now >= end ||
	    atomic64_cmpxchg(deadline, end, supervision_end(c, now)) != end)
		return uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
	c->io.light_ns = now;
	return 0;
}

static void next_check(struct uf_controller *c)
{
	/* Often enough to tell a disturbance from a loss, see check_glitch(). */
	unsigned long delay = msecs_to_jiffies(50);
	u64 end = c->io.start_deadline_ns;

	if (end) {
		u64 now = ktime_get_boottime_ns();

		delay = end <= now ? 0 : min_t(u64, delay, nsecs_to_jiffies64(end - now));
	} else if (c->io.running && c->gtc.expires) {
		u64 now = c->gtc.now(c);

		end = c->gtc.expires;
		delay = end <= now ? 0 : min_t(u64, delay, nsecs_to_jiffies64(end - now));
	}
	if (c->io.running)
		delay = c->io.backlog || c->io.recheck_frame || c->state.phase == UF_POPUP ? 0 :
			min(delay, msecs_to_jiffies(c->io.line.supervision_timeout_ms / 2));
	mod_delayed_work(system_wq, &c->io.timer, max(1UL, delay));
}

static void watchdog(struct work_struct *work)
{
	struct uf_controller *c = container_of(to_delayed_work(work),
					      struct uf_controller, io.timer);

	if (!uf_rtnl_poll(c, &c->io.watching)) {
		if (READ_ONCE(c->io.watching))
			schedule_delayed_work(&c->io.timer, 1);
		return;
	}
	if (c->io.running || c->io.start_deadline_ns) {
		if (c->io.running ? check_progress(c) : check_hold(c))
			uf_rxtx_halt(c);
		else
			next_check(c);
	}
	rtnl_unlock();
}

/* Attach owns the work item before an IRQ exists. Detach cancels it
 * synchronously even if start was never called or failed halfway. */
void uf_optics_watch(struct uf_controller *c)
{
	ASSERT_RTNL();
	INIT_DELAYED_WORK(&c->io.timer, watchdog);
	WRITE_ONCE(c->io.watching, true);
	next_check(c);
}

static irqreturn_t uf_rxtx_irq(int irq, void *arg)
{
	struct uf_controller *c = arg;

	/* Detach holds RTNL while waiting for this thread. Do not block
	 * unconditionally on RTNL or it could never synchronize the IRQ.
	 */
	while (READ_ONCE(c->io.running)) {
		if (rtnl_trylock()) {
			if (c->io.running && dispatch_gtc(c, false))
				uf_rxtx_halt(c);
			if (c->io.running && (c->io.backlog || c->io.recheck_frame ||
					      c->state.phase == UF_POPUP))
				mod_delayed_work(system_wq, &c->io.timer, 1);
			rtnl_unlock();
			break;
		}
		uf_optics_cut(c);
		usleep_range(100, 200);
	}
	return IRQ_HANDLED;
}

void uf_rxtx_stop(struct uf_controller *c)
{
	ASSERT_RTNL();
	uf_rxtx_halt(c);
	if (c->io.requested) {
		free_irq(c->io.line.irq, c);
		c->io.requested = false;
	}
	if (c->io.watching) {
		WRITE_ONCE(c->io.watching, false);
		cancel_delayed_work_sync(&c->io.timer);
	}
}

/* A reset must not disturb the shared Ethernet rings. Repeat the two
 * live passes on both sides of prepare_lane and after the VLAN walk.
 * A previous PON transfer cannot be reclaimed just to start a new epoch. */
static int check_start_dma(struct uf_controller *c)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_gmac_tx_port *p = rtl9607c_gmac_data_port(c->net.conduit);
	int err;

	ASSERT_RTNL();
	if (!p || p->ndev != c->net.conduit || m->ops.tx_dev != p->ndev ||
	    !m->rx || p->rx != m->rx || &p->poller != m->poller)
		return uf_guard_trip(c, UF_TRIP_DMA, -ENODEV);
	if (p->poller.owner || p->poller.enabled || m->rx->owner)
		return uf_guard_trip(c, UF_TRIP_DMA, -EBUSY);
	if (!uf_omcc_rx_bound(c))
		return uf_guard_trip(c, UF_TRIP_DMA, -ESTALE);
	err = uf_gmac_data_idle(p);
	if (!err) {
		spin_lock_bh(p->lock);
		if (p->ring->omcc.owner || p->ring->pending)
			err = -EBUSY;
		spin_unlock_bh(p->lock);
	}
	return err ? uf_guard_trip(c, UF_TRIP_DMA, err) : 0;
}

/* A lane reset can disturb the module or switch after staging. Verify
 * both sides of that reset while the transmitter is still inhibited. */
static int check_start_profile(struct uf_controller *c)
{
	int err = uf_switch_check(c->map, false);

	if (err)
		return uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	err = uf_optics_recheck(c);
	if (!err)
		err = check_start_dma(c);
	return err ? err : check_hold(c);
}

/* The controls are differences from the approved values in the sample
 * that stopped activation. An incomplete sample has no reliable bits. */
static void uf_report_activation(struct uf_controller *c, const struct uf_start_check *s)
{
	if (strcmp(s->step, "controls")) {
		netdev_info(c->net.pon, "GPON activation stopped at %s\n", s->step);
		return;
	}
	netdev_info(c->net.pon,
		    "GPON activation state=%u unassigned=%u alarms=%x clk=%02x burst=%u opt=%04x iface=%u ds=%03x dp=%03x us=%04x up=%02x proc=%x\n",
		    s->state, s->unassigned, s->alarms, s->clock, s->burst, s->optical,
		    s->iface, s->ds_config, s->ds_ploam, s->us_config, s->us_ploam, s->proc);
}

/* Only an in-kernel owner of a calibrated, synchronized O2 line can
 * call this operation. Probe and profile edits cannot start this path.
 */
int uf_rxtx_start(struct uf_controller *c, unsigned long long epoch)
{
	static const unsigned int masks[] = { TOP_MASK, DS_MASK, US_MASK };
	const char *signal_check = NULL;
	const struct uf_start_check *activation = NULL;
	unsigned int i, value;
	int err;

	ASSERT_RTNL();
	if (!c->gtc.automatic || !c->net.conduit || !c->net.pon || !c->io.line.irq)
		return -ENODEV;
	if (c->io.requested || c->io.running)
		return -EBUSY;
	if (!c->io.monitor.inhibited || !c->io.watching || !c->io.start_deadline_ns)
		return -ENODEV;
	err = check_hold(c);
	if (err)
		goto fail;
	err = uf_irq_idle(c);
	if (err)
		goto fail;
	err = check_start_profile(c);
	if (!err) {
		signal_check = "lane";
		err = c->io.line.prepare_lane(c);
		if (err)
			err = uf_guard_trip(c, UF_TRIP_LANE, err);
	}
	if (!err)
		err = check_hold(c);
	if (!err)
		err = uf_tables_clear(c->map, check_hold, c);
	if (!err)
		err = check_start_profile(c);
	if (!err) {
		err = uf_vlan_preflight_guarded(&c->net.bank, check_hold, c);
		if (err)
			err = uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	}
	if (!err) {
		signal_check = "downstream";
		err = check_light(c);
	}
	if (!err) {
		signal_check = "receiver";
		err = qualify_line(c);
	}
	if (!err)
		err = check_hold(c);
	if (!err) {
		err = uf_switch_check(c->map, false);
		if (err)
			err = uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	}
	if (!err) {
		err = uf_irq_idle(c);
		if (err)
			err = uf_guard_trip(c, UF_TRIP_IRQ, err);
	}
	if (!err)
		err = check_start_dma(c);
	if (!err)
		err = check_hold(c);
	if (!err) {
		signal_check = "activation";
		c->gtc.startup.step = NULL;
		err = uf_ctl_begin(c, epoch);
		if (err == -ENOLINK || err == -EAGAIN) {
			activation = &c->gtc.startup;
			err = uf_guard_trip(c, UF_TRIP_SIGNAL, err);
		}
	}
	if (err)
		goto fail;
	c->io.epoch = epoch;
	atomic64_set(&c->io.supervision_end_ns, supervision_end(c, ktime_get_boottime_ns()));
	c->io.backlog = false;
	/* A reader without RTNL sees the new limit once it sees running. */
	smp_store_release(&c->io.running, true);
	signal_check = "initial";
	err = uf_rxtx_check(c);
	if (!err)
		c->io.last_frame = c->io.sample_frame;
	if (!err)
		signal_check = "interrupt";
	for (i = 0; !err && i < ARRAY_SIZE(masks); i++) {
		err = port_read(c, masks[i], &value);
		if (!err && value)
			err = -EBUSY;
	}
	if (!err)
		err = port_read(c, US_DELTA, &value);
	if (!err && (value & US_ALARMS))
		err = uf_guard_trip(c, UF_TRIP_BURST, -ENOLINK);
	if (!err)
		err = port_read(c, DS_DELTA, &value);
	if (!err && (value & UF_DS_LOSS))
		err = uf_guard_trip(c, UF_TRIP_SIGNAL, -ENOLINK);
	/* Requests to other ONUs may be latched too. The read discards them. */
	if (err)
		goto fail;
	c->io.light_ns = ktime_get_boottime_ns();
	c->io.jumped = false;
	if (c->io.olt_disabled) {
		c->state.phase = UF_STOP;
		err = commit_silence(c, UF_STANDBY, UF_STOP);
		if (err)
			goto fail;
	}
	err = check_hold(c);
	if (err)
		goto fail;
	err = request_threaded_irq(c->io.line.irq, NULL, uf_rxtx_irq, IRQF_ONESHOT,
				   "uf-wifi-gtc", c);
	if (err)
		goto fail;
	c->io.requested = true;
	err = check_hold(c);
	if (err)
		goto fail;
	c->io.owns_masks = true;
	err = set_mask(c, DS_MASK, DS_EVENTS, true);
	if (!err)
		err = set_mask(c, US_MASK, US_ALARMS, true);
	if (!err)
		err = set_mask(c, TOP_MASK, TOP_GTC, true);
	if (!err)
		err = check_hold(c);
	if (!err) {
		c->io.routed = true;
		err = uf_irq_route(c, true);
	}
	if (!err)
		err = check_hold(c);
	if (err)
		goto fail;
	c->io.start_deadline_ns = 0;
	next_check(c);
	return 0;
fail:
	/* Remember the failing check across shutdown. A later reading of the
	 * powered-down receiver cannot explain the original trip. */
	if (!c->io.trip_latched || c->io.last_trip != UF_TRIP_SIGNAL)
		signal_check = NULL;
	uf_rxtx_stop(c);
	if (signal_check && net_ratelimit()) {
		netdev_info(c->net.pon, "GPON startup signal check failed at %s: %d\n", signal_check, err);
		if (activation && activation->step)
			uf_report_activation(c, activation);
	}
	return err;
}
