// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C GTC receive interrupt and automatic PLOAMu transport.
 * The MAC, not a CPU timer, owns the OLT's individual burst windows.
 * No laser override, pin, SerDes, unfiltered grant or raw-send interface.
 */
#include <linux/delay.h>
#include <linux/interrupt.h>
#include <linux/jiffies.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/swab.h>
#include "rtl9607c_controller.h"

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

static int port_read(struct uf_controller *c, unsigned int reg, unsigned int *value)
{
	return uf_word(c, c->gtc.read, reg, value);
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
	if (c->gtc.expires && c->gtc.now(c) >= c->gtc.expires)
		return -ETIMEDOUT;
	err = c->io.line.qualify(c);
	if (!err)
		err = uf_channel_sample(c, c->gtc.read, &s);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &id);
	if (err)
		return err;
	if (!s.auto_ready || s.state != c->state.phase || s.id != c->state.id ||
	    ((id >> 8) & 255) != c->state.id)
		return -ENOLINK;
	return 0;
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
	return (ind & 0x701) == TX_SN ? 0 : -ESTALE;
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
	if (epoch != c->io.epoch || !epoch || c->io.staged ||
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
	for (i = 0; !err && i < UF_PLOAM_WORDS; i++)
		err = uf_rxtx_word(c, i, p->data[i]);
	if (!err)
		err = sn_selected(c);
	if (!err)
		err = regmap_write(c->map, TX_IND, TX_SN | TX_PUBLISH);
	if (err)
		return uf_channel_fail(&c->gtc, err);
	c->io.staged = true;
	return 0;
}

/* Reconcile the two hardware identifiers while the PHY holds output.
 * Only the downstream parser can propose a new ID, and only in response
 * to the matching OLT assignment. No public setter for ONU-ID or O5.
 * A failed bus transaction must leave the hold asserted until halt().
 */
static int commit_phase(struct uf_controller *c, const struct uf_activation *old)
{
	const struct uf_activation *next = &c->state;
	unsigned int before, after, us, ds;
	int err;

	if (!c->io.staged || next->phase < UF_SERIAL || next->phase > UF_OPERATION ||
	    next->phase < old->phase || next->phase > old->phase + 1 ||
	    (old->id != next->id &&
	     (old->phase != UF_SERIAL || next->phase != UF_RANGING ||
	      old->id != UF_UNASSIGNED || next->id >= UF_SN_ALLOC)) ||
	    (next->phase >= UF_RANGING && next->id >= UF_SN_ALLOC) ||
	    (old->phase != next->phase && old->phase >= UF_SERIAL && !old->requested))
		return -EPROTO;
	before = (old->id << 8) | old->phase;
	after = (next->id << 8) | next->phase;
	uf_channel_flag(&c->gtc.operational, 0);
	err = c->io.line.qualify(c);
	if (!err)
		err = c->io.line.hold(c, old, next);
	if (!err)
		err = port_read(c, UF_STATE, &ds);
	if (!err)
		err = port_read(c, UF_UPSTREAM_ID, &us);
	if (err)
		return err;
	if ((ds & 0xff0f) != before || (us & 0xff00) != (before & 0xff00))
		return -ESTALE;
	if (old->id != next->id) {
		err = regmap_update_bits(c->map, UF_UPSTREAM_ID, 0xff00, next->id << 8);
		if (!err)
			err = port_read(c, UF_UPSTREAM_ID, &us);
		if (err || (us & 0xff00) != (after & 0xff00))
			return err ? err : -EIO;
	}
	if (before != after)
		err = regmap_update_bits(c->map, UF_STATE, 0xff0f, after);
	if (!err)
		err = uf_rxtx_check(c);
	if (!err)
		err = c->io.line.resume(c);
	if (!err)
		err = uf_rxtx_check(c);
	if (!err && next->phase == UF_OPERATION)
		uf_channel_flag(&c->gtc.operational, 1);
	return err;
}

/* The deltas are read-to-clear, exactly once per pass. Request history
 * is evidence of a received request only. Never turn it into a software
 * grant or a TX completion. Reject an ambiguous activation history.
 */
static int receive_events(struct uf_controller *c)
{
	struct uf_activation old;
	unsigned int ds, us, head, n, consumed;
	int err;

	err = uf_rxtx_check(c);
	if (!err)
		err = port_read(c, US_DELTA, &us);
	if (!err)
		err = port_read(c, DS_DELTA, &ds);
	if (err)
		return err;
	if ((us & US_ALARMS) || (ds & UF_DS_LOSS))
		return -ENOLINK;
	if (c->state.phase == UF_SERIAL || c->state.phase == UF_RANGING) {
		unsigned int required = c->state.phase == UF_SERIAL ? DS_SERIAL : DS_RANGE;

		if (ds & required) {
			if (!c->io.staged || (ds & (DS_SERIAL | DS_RANGE)) != required)
				return -EPROTO;
			c->state.requested = 1;
			c->gtc.granted = c->state.phase;
		}
	}
	if (!(ds & DS_REQUEST))
		return 0;
	for (n = 0; n < RX_BUDGET; n++) {
		err = port_read(c, UF_RX_HEAD, &head);
		if (err || (head & BIT(5)))
			return err;
		consumed = c->io.consumed;
		old = c->state;
		err = c->drain(c, 1);
		if (err != 1) {
			/* Foreign or unsupported messages must not pin a FIFO.
			 * A bus error with the same errno is never a parser skip.
			 */
			if (!c->gtc.fault && consumed != c->io.consumed &&
			    (err == -ENOENT || (err == -EOPNOTSUPP && old.phase == UF_OPERATION)))
				continue;
			return err < 0 ? err : -EIO;
		}
		if (old.phase != c->state.phase || old.eqd_bits != c->state.eqd_bits ||
		    old.extended != c->state.extended ||
		    old.preamble_before != c->state.preamble_before ||
		    old.preamble_after != c->state.preamble_after) {
			/* Re-sample request history on the next level interrupt. */
			return commit_phase(c, &old);
		}
	}
	return 0;
}

static int set_mask(struct uf_controller *c, unsigned int reg, unsigned int mask)
{
	unsigned int check;
	int err = regmap_write(c->map, reg, mask);

	if (!err)
		err = port_read(c, reg, &check);
	return err ? err : check == mask ? 0 : -EIO;
}

/* Stop production before any sleeping cleanup. The owner is responsible
 * for a hardware interlock independent of Linux interrupt latency.
 */
static void uf_rxtx_halt(struct uf_controller *c)
{
	if (!c->io.running)
		return;
	WRITE_ONCE(c->io.running, false);
	uf_channel_flag(&c->gtc.fault, 1);
	uf_channel_flag(&c->gtc.operational, 0);
	c->expire(c, c->stream.generation);
	c->omcc.active = false;
	c->io.line.halt(c);
	if (c->io.requested)
		disable_irq_nosync(c->io.line.irq);
	if (c->io.routed) {
		if (uf_irq_route(c, false))
			netdev_err(c->net.pon, "Switch GPON interrupt shutdown unconfirmed\n");
		c->io.routed = false;
	}
	if (c->io.owns_masks) {
		int err = set_mask(c, TOP_MASK, 0);

		err |= set_mask(c, DS_MASK, 0);
		err |= set_mask(c, US_MASK, 0);
		if (err)
			netdev_err(c->net.pon, "GPON interrupt shutdown unconfirmed\n");
		c->io.owns_masks = false;
	}
	if (netif_running(c->net.pon))
		dev_close(c->net.pon);
	c->io.staged = false;
}

static void watchdog(struct work_struct *work)
{
	struct uf_controller *c = container_of(to_delayed_work(work),
					      struct uf_controller, io.timer);

	if (!rtnl_trylock()) {
		if (READ_ONCE(c->io.running))
			schedule_delayed_work(&c->io.timer, 1);
		return;
	}
	if (c->io.running) {
		if (uf_rxtx_check(c))
			uf_rxtx_halt(c);
		else
			schedule_delayed_work(&c->io.timer, msecs_to_jiffies(100));
	}
	rtnl_unlock();
}

static irqreturn_t uf_rxtx_irq(int irq, void *arg)
{
	struct uf_controller *c = arg;

	/* Detach holds RTNL while waiting for this thread. Do not block
	 * unconditionally on RTNL or it could never synchronize the IRQ.
	 */
	while (READ_ONCE(c->io.running)) {
		if (rtnl_trylock()) {
			if (c->io.running) {
				int pending = uf_irq_pending(c);

				/* Acknowledge the source latch first so an event
				 * during the FIFO pass can assert the level again.
				 */
				if (pending < 0 || (pending &&
				    (uf_irq_ack(c) || receive_events(c))))
					uf_rxtx_halt(c);
			}
			rtnl_unlock();
			break;
		}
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
		cancel_delayed_work_sync(&c->io.timer);
		c->io.requested = false;
	}
}

/* Only an in-kernel owner of a calibrated, synchronized O2 line can
 * call this operation. Probe and profile edits cannot start this path.
 */
int uf_rxtx_start(struct uf_controller *c, unsigned long long epoch)
{
	static const unsigned int masks[] = { TOP_MASK, DS_MASK, US_MASK };
	unsigned int i, value;
	int err;

	ASSERT_RTNL();
	if (!c->gtc.automatic || !c->net.conduit || !c->net.pon || !c->io.line.irq)
		return -ENODEV;
	if (c->io.requested || c->io.running)
		return -EBUSY;
	err = uf_irq_idle(c);
	if (err)
		return err;
	err = c->io.line.qualify(c);
	if (!err)
		err = c->net.begin(c->net.pon, epoch);
	if (err)
		return err;
	c->io.epoch = epoch;
	WRITE_ONCE(c->io.running, true);
	err = uf_rxtx_check(c);
	for (i = 0; !err && i < ARRAY_SIZE(masks); i++) {
		err = port_read(c, masks[i], &value);
		if (!err && value)
			err = -EBUSY;
	}
	if (!err)
		err = port_read(c, US_DELTA, &value);
	if (!err && (value & US_ALARMS))
		err = -ENOLINK;
	if (!err)
		err = port_read(c, DS_DELTA, &value);
	if (!err && (value & (UF_DS_LOSS | DS_RANGE | DS_SERIAL)))
		err = -ESTALE;
	if (err)
		goto fail;
	INIT_DELAYED_WORK(&c->io.timer, watchdog);
	err = request_threaded_irq(c->io.line.irq, NULL, uf_rxtx_irq, IRQF_ONESHOT,
				   "uf-wifi-gtc", c);
	if (err)
		goto fail;
	c->io.requested = true;
	c->io.owns_masks = true;
	err = set_mask(c, DS_MASK, DS_EVENTS);
	if (!err)
		err = set_mask(c, US_MASK, US_ALARMS);
	if (!err)
		err = set_mask(c, TOP_MASK, TOP_GTC);
	if (!err) {
		c->io.routed = true;
		err = uf_irq_route(c, true);
	}
	if (err)
		goto fail;
	schedule_delayed_work(&c->io.timer, msecs_to_jiffies(100));
	return 0;
fail:
	uf_rxtx_stop(c);
	return err;
}
