// SPDX-License-Identifier: GPL-2.0-only
/* Isolated guest only. No platform driver, bus binding or real regmap. */
#include <linux/module.h>
#include <linux/completion.h>
#include <linux/device.h>
#include <linux/etherdevice.h>
#include <linux/irq.h>
#include <linux/irq_sim.h>
#include <linux/interrupt.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_data.h"
#include "rtl9607c_gpon.h"
#include "rtl9607c_controller.h"
#include "rtl9607c_receiver.h"
static int fake_read(void *, unsigned int, unsigned int *);
static int fake_strobe(unsigned int);
static int ack_write(unsigned int, unsigned int);
static int irq_write(unsigned int, unsigned int);
static bool guest_key_owns(unsigned int);
static bool oam_remap, oam_early;
static void guest_dark_order(void);
static int guest_cut_done(void);
static int guest_key_read(unsigned int, unsigned int *);
static int guest_key_write(unsigned int, unsigned int);
#include "tables.h"
#include "rtl8290_profile.h"
#include "eu_nodes.h"

static struct device *root;
static struct uf_controller *ctl;
#include "guest_dma.h"
static struct net_device *wan, *gmac, *lan;
#include "guest_ingress.h"
#include "guest_shared.h"
static unsigned int acks, maps, bound_revision;
static struct {
	unsigned int writes, fail, status, words, applied, commits;
	bool testing, full, lose_id, late_full;
	struct uf_ploam_words payload;
} ack_bus;
static unsigned long long bound_epoch;
static const u16 *head, *head_next;
static struct {
	unsigned int stops, late;
} dark_order;
static unsigned int submissions, dequeues, frame, prepared;
static bool ack_fault_retired;
static DECLARE_COMPLETION(omcc_posted);
static bool deq_low;
static struct uf_auto_sn template;
/* The burst of the MAC, as the state change leaves it. */
static struct { u32 delay, setup, byte[12]; } mac_burst;
static int guest_uplink_read(unsigned int reg, unsigned int *value);
static int guest_uplink_route(unsigned int value);
static int guest_uplink_run(void);
static int guest_chip(u16 addr, char rw, u8 reg, int size, union i2c_smbus_data *value);
static bool chip_on(void);
/* The board that the owner of the line describes sends the first byte first. */
static bool wire_msb;
static bool activating;
static int activate(void);
static int service_recovery(unsigned int event);
static unsigned int fault;
static int stream_event(unsigned int event);
static int oam_service(void);
static int auto_begin(u64 session);
static bool guest_attach_only;
static void guest_plan_stop(void);
static int guest_status_finish(void);
static int guest_board_finish(void);
static int irq_faults(void);
static struct irq_domain *irq_domain;
enum guest_to1_fault {
	TO1_OK, TO1_WORD3, TO1_WORD6, TO1_WAIT_O3, TO1_WAIT_O4,
	TO1_AFTER_ID, TO1_O5_HOLD, TO1_O5_WRITE, TO1_O5_RESUME,
};
static struct {
	unsigned int irq, state, upstream, mask, ds_mask, us_mask, ds, us;
	unsigned int gate, latched, polarity;
	unsigned int steps, stops, early_stops, extras, sn_words, sn_writes, fail_at;
	unsigned int commit_fault, hold_checks;
	int halt_error; /* what the next halt must report */
	enum guest_to1_fault expire;
	unsigned int delta_reads;
	bool lost_irq, fail_ack;
	bool active, extra, testing, lose_clock, held, frame_override, fail_poweroff;
	struct uf_auto_sn sn;
} line;

#include "guest_signal.h"

static struct {
	unsigned int bad, at, senses, los_flip, tx_flip, samples;
	unsigned int rejected, changes, routes, threaded, polled;
} receiver;

static struct {
	struct uf_omci_frame reply;
	unsigned int sent, retries, extended;
	u64 cookie;
	bool testing, defer;
} management;

struct uf_gmac_tx_port *rtl9607c_gmac_data_port(struct net_device *dev)
{
	ASSERT_RTNL();		/* as in the real driver */
	return dev == gmac ? &guest_port : NULL;
}

/* The peer sees a frame only after the shared DMA implementation has
 * unmapped it. Dedicated tests below exercise delayed completions. */
int rtl9607c_gmac_data_submit(struct uf_gmac_tx_port *p, struct net_device *pon,
			      u32 generation, struct sk_buff *skb, bool more)
{
	struct uf_gmac_tx_ring *r = p->ring;
	struct uf_gmac_reap pass = {};
	struct uf_gmac_tx_desc *d;
	bool valid, data;
	u64 cookie;
	/* This peer returns the descriptor at once, so every frame rings. */
	int err = uf_gmac_data_send(p, pon, generation, skb, false);

	if (err)
		return err;
	spin_lock_bh(p->lock);
	if (WARN_ON(r->slot[r->tail].generation != generation)) {
		spin_unlock_bh(p->lock);
		return -EIO;
	}
	d = &r->desc[r->tail];
	WRITE_ONCE(d->opts1, d->opts1 & ~BIT(31));
	skb = uf_gmac_tx_reap(r, &cookie, &valid, &data, &pass);
	if (valid && data && !cookie)
		guest_data_done++;
	spin_unlock_bh(p->lock);
	if (!valid || !data || cookie) {
		kfree_skb(skb);
		return -EIO;
	}
	err = dev_queue_xmit(skb);
	return net_xmit_eval(err);
}

void rtl9607c_gmac_data_flush(struct uf_gmac_tx_port *p)
{
	uf_gmac_data_flush(p);
}

struct uf_gmac_omcc_rx *rtl9607c_gmac_prepare_rx(struct net_device *dev,
						u32 count, u32 stride, u32 shift, bool extended)
{
	ASSERT_RTNL();		/* as in the real driver */
	if (dev != gmac)
		return ERR_PTR(-ENODEV);
	return uf_gmac_rx_prepare(&guest_allocation, &guest_port, count, stride, shift, extended);
}

bool rtl9607c_gmac_rx_owned(struct net_device *dev)
{
	ASSERT_RTNL();		/* as in the real driver */
	return dev == gmac && uf_gmac_rx_owned(&guest_allocation, &guest_port);
}

int rtl9607c_gmac_reserve(struct net_device *dev, const struct uf_gmac_omcc_binding *binding)
{
	struct uf_controller *c = binding->owner;

	if (dev != gmac || c != ctl || !hw.managing || guest_open() || c->queues.accepting ||
	    binding->epoch != c->gtc.epoch || binding->gem != c->omcc.service.gem ||
	    binding->sid != 64 || binding->last_cookie != c->queues.last_cookie ||
	    guest_rx->owner != c || guest_rx->epoch != c->gtc.epoch ||
	    guest_rx->gem != c->omcc.service.gem || guest_poll(1, 0) != -ENOLINK ||
	    ack_bus.status != 0x100 || ack_bus.words || hw.port.present[64])
		return -EPROTO;
	return guest_bind(binding);
}

int rtl9607c_gmac_release(struct net_device *dev, struct uf_controller *c)
{
	if (dev != gmac || c != ctl || guest_open())
		return -EPROTO;
	return uf_gmac_port_release(&guest_port, c);
}

static unsigned int layout_fault, alarm_bits;
#include "guest_rx_ring.h"

/* Keep the injected assignments separate from the normal ACK sequence.
 * Each runs on a fresh O5 activation with the real FIFO and IRQ path. */
enum open_fault {
	OPEN_OK, RX_ADDRESS, RX_EARLY, RX_END, RX_LENGTH, RX_TAG2, RX_TAG3,
	RX_LAYOUT, RX_PENDING_ERROR, RX_LATCH, TX_SID, TX_GEM, TX_EPOCH,
	TX_COOKIE, TX_EXTENDED, MAP_RX, MAP_TX, PORT_FILTER, SHARED_RX, SHARED_TX,
	SHARED_TAG, RX_GATE, RX_MASK, RX_BUSY, RX_OBSERVE, OPEN_EXPIRED, WORD_EXPIRED,
	GATE_CLOSED, GATE_UNMASKED, GATE_LAYOUT, GATE_OBSERVE,
	GATE_PRIORITY, GATE_MULTI, GATE_WRITE, GATE_DROP, GATE_DRIFT,
	GATE_TX_BUSY, GATE_TX_MISSING, GATE_TX_ERROR, GATE_TX_DROP, GATE_TX_READ, GATE_TX_DRIFT,
	LIVE_TX, LIVE_SHARED, LIVE_GATE, LIVE_MASK, LIVE_TX_COUNT, LIVE_OBSERVE,
	LIVE_ROUTE, LIVE_TX_OFF, LIVE_TX_SENSE, LIVE_TX_CLOSING, LIVE_TX_DRAIN,
	REQUEST_FIRST, REQUEST_SECOND, REPLY_FIRST, REPLY_SECOND,
};
static struct {
	enum open_fault fault;
	bool after;
	unsigned int injected, commits, gates;
	unsigned int read_at, reads, sync;
} opening;

#include "guest_rx_gate.h"
static struct {
	bool admitted, busy, fail_read, missing;
	unsigned int opens, closes, commands;
	unsigned int refused, aborted, live, retained;
} tx_lab;
static int guest_tx_admit(struct uf_controller *c, bool enable);
static int guest_tx_sense(struct uf_controller *c, unsigned int *open, unsigned int *idle);
#include "guest_rx2.h"

/* Single-sample faults must not be hidden by a later successful read. */
enum guest_state_fault {
	STATE_OK, STATE_GATE, STATE_MASK, STATE_POSITIVE, STATE_ERROR,
	STATE_MISSING, STATE_INVALID,
};
static enum guest_state_fault state_fault;

static int guest_rx_state(struct uf_controller *c, struct uf_rx_state *s)
{
	enum guest_state_fault fault = state_fault;
	struct uf_rx_state observed;
	int rc;

	lockdep_assert_held(&guest_poller.lock);
	if (c != ctl || !irqs_disabled())
		return -EINVAL;
	state_fault = STATE_OK;
	rc = guest_rx2_ops.rx_state(c, &observed);
	if (rc)
		return rc;
	s->gate_open = observed.gate_open;
	if (fault != STATE_MISSING)
		s->irq_masked = observed.irq_masked;
	switch (fault) {
	case STATE_GATE: s->gate_open ^= 1; break;
	case STATE_MASK: s->irq_masked ^= 1; break;
	case STATE_POSITIVE: return 1;
	case STATE_ERROR: return -ENXIO;
	case STATE_INVALID: s->gate_open = 2; break;
	default: break;
	}
	return 0;
}

static void change_route(void)
{
	struct uf_gmac_rx_desc *d = &guest_rx->desc[guest_rx->count - 1];

	opening.injected++;
	switch (opening.fault) {
	case RX_ADDRESS: d->addr ^= 4; break;
	case RX_EARLY: d->opts1 &= ~BIT(31); break;
	case RX_END: d->opts1 &= ~BIT(30); break;
	case RX_LENGTH: d->opts1 ^= 4; break;
	case RX_TAG2: d->opts2 = 1; break;
	case RX_TAG3: d->opts3 = 1; break;
	case RX_LAYOUT: ring_lab.base ^= 4; break;
	case RX_PENDING_ERROR: rx_hw.fault = 1; break;
	case RX_LATCH: rx_hw.status |= GUEST_MGMT; break;
	case TX_SID: guest_tx.omcc.sid++; break;
	case TX_GEM: guest_tx.omcc.gem++; break;
	case TX_EPOCH: guest_tx.omcc.epoch++; break;
	case TX_COOKIE: guest_tx.omcc.last_cookie++; break;
	case TX_EXTENDED: guest_tx.omcc.extended = false; break;
	case MAP_RX: hw.rx[64] ^= 1; break;
	case MAP_TX: hw.tx[64] ^= 1; break;
	case PORT_FILTER: vsw.port_fault = 2; break;
	case SHARED_RX: shared.word[UF_GMAC_RX_BASE] ^= 4; break;
	case SHARED_TX: shared.word[UF_GMAC_TX_BASE] ^= 4; break;
	case SHARED_TAG: shared.word[UF_GMAC_TAG] ^= BIT(31); break;
	case RX_GATE: case LIVE_GATE: state_fault = STATE_GATE; break;
	case RX_MASK: case GATE_UNMASKED: case LIVE_MASK: state_fault = STATE_MASK; break;
	case RX_BUSY: ring_lab.threshold ^= 1; break;
	case RX_OBSERVE: case GATE_OBSERVE: case LIVE_OBSERVE: state_fault = STATE_ERROR; break;
	case GATE_CLOSED: /* Somebody else resets the GMAC. */
		gate_lab.io = LAB_GATE_IO;
		gate_lab.closes++;
		break;
	case GATE_LAYOUT: ring_lab.cpu ^= 4; break;
	case LIVE_SHARED: shared.word[UF_GMAC_IO] ^= BIT(5); break;
	case LIVE_ROUTE: gate_lab.changed = true; break;
	case LIVE_TX_OFF:
		tx_lab.admitted = sid_bus.enabled = false;
		tx_lab.closes++;
		sid_bus.closes++;
		break;
	/* One lost reading stops the session. The close then fails too. */
	case LIVE_TX_SENSE:
	case LIVE_TX_CLOSING:
	case LIVE_TX_DRAIN:
		pon.fault = PON_VALID_READ;
		break;
	case LIVE_TX_COUNT:
		spin_lock_irq(&ctl->queues.lock);
		ctl->queues.tx[0].deadline_ns = U64_MAX;
		ctl->queues.tx_count = 1;
		spin_unlock_irq(&ctl->queues.lock);
		break;
	case OPEN_EXPIRED:
	case WORD_EXPIRED: atomic64_set(&ctl->io.supervision_end_ns, 1); break;
	case LIVE_TX:
		spin_lock_bh(&guest_tx_lock);
		guest_tx.omcc.gem++;
		spin_unlock_bh(&guest_tx_lock);
		break;
	default: WARN_ON_ONCE(1);
	}
}

static int guest_publish_rx(struct uf_controller *c, const struct uf_rx_layout *layout)
{
	unsigned int i;

	rx_prepare.published++;
	if (c != ctl || guest_open() || guest_poller.enabled || guest_rx->running ||
	    layout->base != guest_rx->base || layout->count != 8 ||
	    layout->stride != 2048 || layout->shift != 2)
		return -EPROTO;
	for (i = 0; i < layout->count; i++) {
		struct uf_gmac_rx_desc *d = &guest_rx->desc[i];

		if (d->addr != guest_rx->buffers + i * layout->stride || d->opts2 || d->opts3 ||
		    d->opts1 != (BIT(31) | layout->stride | (i == 7 ? BIT(30) : 0)))
			return -EPROTO;
	}
	return guest_rx2_ops.rx_publish(c, layout);
}

static int guest_readback_rx(struct uf_controller *c, struct uf_rx_layout *out)
{
	int rc;

	ASSERT_RTNL();
	if (c != ctl)
		return -EINVAL;
	if (ring_lab.cursor_at && ++ring_lab.checks == ring_lab.cursor_at)
		ring_lab.size |= BIT(16);
	rc = guest_rx2_ops.rx_readback(c, out);
	if (rc)
		return rc;
	if (opening.read_at && ++opening.reads == opening.read_at) {
		opening.injected++;
		opening.sync = c->gtc.mib.sync;
		switch (opening.fault) {
		case REQUEST_FIRST: out->base ^= 4; break;
		case REQUEST_SECOND: out->count *= 2; break;
		case REPLY_FIRST: out->stride -= 4; break;
		case REPLY_SECOND: out->shift++; break;
		default: return -EINVAL;
		}
	}
	switch (layout_fault) {
	case 2: out->base ^= 4; break;
	case 3: out->count++; break;
	case 4: out->stride--; break;
	case 5: out->shift++; break;
	case 6: return -ENXIO;
	}
	return 0;
}

static int guest_fenced(struct uf_controller *c)
{
	int rc;

	fence_lab.reads = 0;
	fence_lab.checking = true;
	rc = guest_rx2_ops.rx_fenced(c);
	fence_lab.checking = false;
	/* Nothing really attached a poller. */
	if (fence_lab.mode == 2 || fence_lab.mode == 5 || fence_lab.mode == 6) {
		guest_poller.armed = guest_poller.enabled = false;
		guest_poller.interrupt = NULL;
	}
	if (!rc && fence_lab.reads != 2)
		return -EPROTO;
	return rc;
}

static int guest_fence_summary(char *buf, const struct kernel_param *param)
{
	if (fence_lab.mode || fence_lab.retained != 6 || !stop_lab.fences)
		return -EPROTO;
	return sysfs_emit(buf, "rxfence=v2 retained=%u confirmed=%u\n",
			  fence_lab.retained, stop_lab.fences);
}

static const struct kernel_param_ops guest_fence_ops = { .get = guest_fence_summary };
module_param_cb(rx_fence, &guest_fence_ops, NULL, 0400);

/* A gate and an observer that a board could supply instead of the PON
 * stream. Only the checks before a reservation use them. */
static int guest_tx_sense(struct uf_controller *c, unsigned int *open, unsigned int *idle)
{
	ASSERT_RTNL();
	if (c != ctl || irqs_disabled())
		return -EPROTO;
	if (tx_lab.fail_read) {
		tx_lab.fail_read = false;
		return -ENXIO;
	}
	*open = tx_lab.admitted;
	if (tx_lab.missing)
		tx_lab.missing = false;
	else
		*idle = !tx_lab.busy;
	return 0;
}

/* Only the upstream OMCC path. The adapter owns RX sequencing. Runs inside
 * a switch write, under the lock of its regmap. */
static int guest_tx_admit(struct uf_controller *c, bool enable)
{
	ASSERT_RTNL();
	if (c != ctl)
		return -EPROTO;
	if (!enable) {
		tx_lab.commands++;
		if (tx_lab.admitted && opening.fault == LIVE_TX_CLOSING)
			return -ENXIO;
		if (tx_lab.admitted && opening.fault == LIVE_TX_DRAIN)
			pon.fault = PON_DRAIN_STUCK;
		if (tx_lab.admitted && opening.fault == LIVE_TX_SENSE)
			pon.fault = PON_PAGES_HELD;
		if (tx_lab.admitted)
			tx_lab.closes++;
		tx_lab.admitted = false;
		if (!c->io.running || hw.managing || ack_bus.status == 0x101)
			return 0;
		if (guest_poller.enabled || !rx_hw.masked || ack_bus.status != 0x100 ||
		    ack_bus.applied || !line.active || hw.published || hw.reserved)
			return -EPROTO;
		hw.managing = true;
		ack_bus.applied++;
		return 0;
	}
	if (!line.active || hw.published || hw.reserved || !guest_open() ||
	    tx_lab.admitted || !rx_hw.masked || guest_poller.armed || !guest_poller.enabled ||
	    !hw.managing || ack_bus.status != 0x101 || !hw.alloc.present[0] ||
	    hw.alloc.values[0] != 42 || !hw.port.present[64] ||
	    hw.port.values[64] != 0x1ab || hw.tx[64] != 0x1ab ||
	    hw.rx[64] != (oam_early ? 0x14 : 4))
		return -EPROTO;
	if (guest_tx.omcc.owner != c || guest_tx.omcc.epoch != c->gtc.epoch || !c->fabric.owned)
		return -EPROTO;
	if (opening.fault == GATE_TX_DROP) {
		opening.injected++;
		return 0; /* The command arrives nowhere. */
	}
	tx_lab.admitted = true;
	tx_lab.opens++;
	hw.managing = false;
	if (opening.fault == GATE_TX_ERROR) {
		opening.injected++;
		return -ENXIO;
	}
	if (opening.fault == GATE_TX_READ) {
		opening.injected++;
		pon.fault = PON_VALID_READ;
	}
	if (opening.fault == GATE_TX_DRIFT) {
		opening.injected++;
		guest_tx.omcc.sid++;
	}
	return 0;
}

static int guest_sid_write(bool enable)
{
	int rc;

	if (enable && sid_bus.enabled) {
		sid_bus.bad++;
		return -EPROTO;
	}
	rc = guest_tx_admit(ctl, enable);
	if (rc == -EPROTO)
		sid_bus.bad++;
	/* A failed enable can still reach the bit, and a dropped one does
	 * not. The bit is all that anybody can read back. */
	if (enable && tx_lab.admitted) {
		sid_bus.opens++;
		sid_bus.enabled = true;
		pon.pages[64] = 3;
	} else if (!enable && !rc) {
		sid_bus.closes += sid_bus.enabled;
		sid_bus.enabled = false;
	}
	return rc;
}

static int gate_omcc(struct uf_controller *c, bool enable)
{
	int rc;

	if (!enable)
		return guest_rx2_ops.gate(c, false);
	if (opening.fault)
		opening.gates++;
	if (opening.fault >= GATE_PRIORITY && opening.fault <= GATE_DRIFT) {
		gate_lab.fault = opening.fault;
		opening.injected++;
	}
	if (!rx2_lab.refused_open && guest_rx2_preopen(c))
		return -EPROTO;
	/* Check the switch before the GMAC takes its regmap lock. */
	if (hw.managing && ack_bus.status == 0x101 && !tx_lab.admitted && uf_switch_check(table_map, true))
		return -EPROTO;
	if (opening.fault == GATE_TX_BUSY || opening.fault == GATE_TX_MISSING) {
		/* Let the check before the receive gate pass. It reads the
		 * valid bit twice, and the transmit gate reads it again. */
		pon.skip = 2;
		pon.fault = opening.fault == GATE_TX_BUSY ? PON_PAGES_ONCE : PON_PAGES_STUCK;
		opening.injected++;
	}
	rc = guest_rx2_ops.gate(c, true);
	if (rc == -ESTALE && gate_lab.fault == GATE_MULTI)
		gate_lab.fault = OPEN_OK;
	if (opening.fault == GATE_TX_BUSY || opening.fault == GATE_TX_MISSING) {
		if (!guest_pon_struck())
			return -EPROTO;
	}
	if (rc) {
		if (opening.fault >= GATE_TX_BUSY && opening.fault <= GATE_TX_DRIFT &&
		    !guest_open() && !guest_gate.uncertain && !tx_lab.admitted &&
		    !guest_rx2.tx.open && !guest_rx2.tx.closing && rx_hw.masked &&
		    guest_rx->running && gate_lab.io == (LAB_GATE_IO | UF_GATE_RX2))
			tx_lab.aborted++;
		if (opening.fault >= GATE_PRIORITY && opening.fault <= GATE_DRIFT &&
		    !guest_open() && !guest_gate.uncertain && !gate_lab.fault &&
		    /* Only these two reached the enable bit. */
		    guest_rx->running == (opening.fault == GATE_WRITE || opening.fault == GATE_DRIFT) &&
		    gate_lab.io == (LAB_GATE_IO | (guest_rx->running ? UF_GATE_RX2 : 0)))
			gate_lab.failed++;
		return rc;
	}
	if (opening.fault >= GATE_CLOSED && opening.fault <= GATE_OBSERVE)
		change_route();
	if (!opening.fault && !pon.live)
		return guest_tx_live_checks(c);
	return 0;
}

/* Synthetic frame with the archived 9607 OMCI reason and test SID 64. */
static const struct uf_gmac_rx mgmt_rx = { 0x30000030, 0x9ca00000, 0x10050000 };

int rtl9607c_gmac_submit(struct net_device *dev, const struct uf_gmac_omcc_tx *tx,
			  const u8 *wire, size_t len)
{
	struct uf_controller *c = tx->owner;
	u32 sid = tx->sid, gem = tx->gem;
	unsigned int kicks = guest_kicks;
	int err;

	if (dev != gmac || c != ctl || !guest_open() || !tx_lab.admitted || !c->omcc.active || !c->io.running ||
	    tx->epoch != c->gtc.epoch || sid != 64 || gem != 0x1ab || hw.managing ||
	    !hw.port.present[sid] || hw.port.values[sid] != gem || hw.tx[sid] != gem)
		return -ESTALE;
	if (!wire || len > sizeof(management.reply.bytes) ||
	    (tx->extended ? len < 14 || wire[3] != 11 : len != UF_OMCI_SIZE) ||
	    !tx->cookie || tx->cookie <= management.cookie)
		return -EPROTO;
	if (!management.sent && guest_check_request(tx, wire))
		return -EPROTO;
	err = uf_gmac_port_submit(&guest_port, tx, wire, len);
	if (err)
		return err;
	if (guest_kicks != kicks + 1)
		return -EPROTO;
	management.cookie = tx->cookie;
	management.reply = (struct uf_omci_frame){ .len = len };
	memcpy(management.reply.bytes, wire, len);
	if (tx->extended)
		management.extended++;
	else if (management.testing) {
		management.retries++;
		if (management.retries == UF_OMCC_DEPTH + 1)
			complete(&omcc_posted);
	} else
		management.sent++;
	return 0;
}

static int exchange_omci(u64 epoch, unsigned int revision, unsigned int gem,
			 const u8 *request, size_t len, struct uf_omci_frame *out)
{
	unsigned int sent = management.sent;
	int err;

	if (!line.active)
		return ctl->omci(ctl, epoch, revision, gem, request, len, out);
	memset(out, 0, sizeof(*out));
	if (epoch != guest_rx->epoch || revision != ctl->gtc.revision ||
	    gem != guest_rx->gem || len != UF_OMCI_SIZE) {
		err = guest_enqueue(epoch, revision, &mgmt_rx, gem, request, len);
	} else {
		if (guest_wait_poll(GUEST_ARMED) || guest_supply(guest_rx->head, &mgmt_rx, request) ||
		    guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_ARMED) || ctl->queues.rx_count != 1)
			return -EPROTO;
		err = 0;
	}
	if (!err)
		err = ctl->drain_omcc(ctl);
	if (!err && !management.defer && (guest_complete(management.cookie, &management.reply) ||
		     ctl->complete_omcc(ctl, management.cookie, true) != -ESTALE))
		return -EPROTO;
	if (management.sent != sent + !err)
		return -EPROTO;
	if (!err)
		*out = management.reply;
	return err;
}

/* Reuse a completed Get. The controller must return the cached response
 * without changing the MIB, even across ring wrap and backpressure.
 */
static int test_omcc_queues(u64 epoch, unsigned int revision, const u8 *wire,
			    const struct uf_omci_frame *expected)
{
	struct uf_omcc_queues *q = &ctl->queues;
	struct uf_gmac_omcc_rx *r = guest_rx;
	u64 first = management.cookie + 1;
	u64 held_deadline;
	unsigned int i, start, before = rx_hw.acks;

	/* Reject bad completions before they can consume a single RX slot. */
	{
		struct uf_gmac_rx wrong = mgmt_rx;

		if (guest_wait_poll(GUEST_ARMED) || !guest_poller.enabled ||
		    uf_omcc_start_irq(ctl) != -EBUSY || uf_omcc_retire_rx(ctl) != -EBUSY ||
		    guest_raise(GUEST_LAN) || rx_hw.acks != before || rx_hw.masked)
			return -EPROTO;
		wrong.opts3 ^= 1U << 22;
		if (guest_enqueue(epoch, revision, &wrong, 0x1ab, wire, 48) != -EACCES ||
		    guest_enqueue(epoch-1, revision, &mgmt_rx, 0x1ab, wire, 48) != -ESTALE ||
		    guest_enqueue(epoch, revision-1, &mgmt_rx, 0x1ab, wire, 48) != -ESTALE ||
		    guest_enqueue(epoch, revision, &mgmt_rx, 0x1ac, wire, 48) != -ESTALE ||
		    q->rx_count || q->tx_count)
			return -EPROTO;
		/* A bad length must not strand the valid request behind it.
		 * Complete one descriptor at each unmask, first silently and
		 * then with a pending latch but no second hardware IRQ. */
		wrong = mgmt_rx;
		wrong.opts1++;
		for (i = 1; i <= 2; i++) {
			u32 n = r->head;

			if (guest_supply(n, i == 1 ? &wrong : &mgmt_rx, wire))
				return -EPROTO;
			r->desc[n].opts1 |= BIT(31);
			rx_hw.race = i;
			if (guest_raise(GUEST_LAN | GUEST_MGMT) || guest_wait_poll(GUEST_ARMED) ||
			    rx_hw.race || rx_hw.status || rx_hw.acks - before != (i == 1 ? 1 : 3) ||
			    r->head != (n + 1) % r->count || q->rx_count != i - 1)
				return -EPROTO;
		}
	}
	management.testing = true;
	/* Complete the head last. A full revolution must not let the
	 * producer overwrite any CPU-owned slot, even with a zero budget. */
	start = r->head;
	for (i = 1; i < r->count; i++)
		if (guest_supply((start + i) % r->count, &mgmt_rx, wire))
			return -EPROTO;
	if (guest_poll(r->count, 0) || r->head != start ||
	    guest_supply(start, &mgmt_rx, wire) || guest_poll(0, 0) ||
	    guest_supply(start, &mgmt_rx, wire) != -EBUSY)
		return -EPROTO;
	rx_hw.masks = 0;
	if (guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_WAIT) ||
	    rx_hw.masks != 1 || r->held_revision != revision ||
	    q->rx_count != UF_OMCC_DEPTH || guest_raise(GUEST_LAN) ||
	    !rx_hw.masked || guest_supply(r->head, &mgmt_rx, wire) != -EBUSY)
		return -EPROTO;
	held_deadline = q->held_deadline_ns;
	if (!held_deadline || guest_poll(1, 0) != -ENOSPC ||
	    q->held_deadline_ns != held_deadline || rx_hw.masks != 1)
		return -EPROTO;
	/* Eight OMCI replies interleaved with seven LAN frames fill the
	 * sixteen-entry ring, including wrap and the reserved empty slot. */
	for (i = 0; i < UF_OMCC_DEPTH; i++) {
		if (ctl->drain_omcc(ctl) || memcmp(expected, &management.reply, sizeof(*expected)))
			return -EPROTO;
		if (!i && (guest_wait_poll(GUEST_ARMED) || rx_hw.masks != 2 ||
			   r->head != start || r->held_revision || q->rx_count != UF_OMCC_DEPTH ||
			   q->held_deadline_ns || q->rx[(q->rx_head + q->rx_count - 1) %
						      UF_OMCC_DEPTH].deadline_ns != held_deadline))
			return -EPROTO;
		if (i + 1 < UF_OMCC_DEPTH && guest_post(NULL, guest_lan))
			return -EPROTO;
	}
	if (!uf_gmac_tx_lan_full(&guest_tx) || guest_post(NULL, guest_lan) != -EBUSY ||
	    ctl->drain_omcc(ctl) != -ENOSPC || q->rx_count != 1 ||
	    ctl->complete_omcc(ctl, first + 1, true) != -ESTALE ||
	    guest_complete(first, expected) || guest_tx.pending != UF_OMCC_DEPTH - 1 ||
	    guest_post(NULL, guest_lan) != -EBUSY)
		return -EPROTO;
	/* No manual drain. Releasing RTNL lets the worker resume the RX
	 * that stalled behind the full reply queue. */
	rtnl_unlock();
	i = wait_for_completion_timeout(&omcc_posted, msecs_to_jiffies(2000));
	rtnl_lock();
	if (!i || q->rx_count || q->tx_count != UF_OMCC_DEPTH || !uf_gmac_tx_lan_full(&guest_tx) ||
	    guest_tx.pending != UF_OMCC_DEPTH ||
	    memcmp(expected, &management.reply, sizeof(*expected)))
		return -ETIMEDOUT;
	for (i = 1; i <= UF_OMCC_DEPTH; i++)
		if ((i < UF_OMCC_DEPTH && guest_complete(0, guest_lan)) ||
		    guest_complete(first + i, expected))
			return -EPROTO;
	management.testing = false;
	if (!guest_empty() || management.retries != UF_OMCC_DEPTH + 1 || ctl->drain_omcc(ctl) != -EAGAIN ||
	    q->tx_count || q->rx_count || memchr_inv(q->rx, 0, sizeof(q->rx)) ||
	    memchr_inv(q->tx, 0, sizeof(q->tx)) || ctl->gtc.revision != revision)
		return -EPROTO;
	pr_info("Guest OMCC queue wrap and backpressure verified.\n");
	return 0;
}

/* Inject a Linux interrupt on the guest-only simulated IRQ domain.
 * Release RTNL before synchronizing the threaded handler.
 */
static int deliver(unsigned int ds, unsigned int us)
{
	int err;

	line.ds = ds;
	line.us = us;
	if (!line.active || line.mask != 0x22 || line.ds_mask != 0x703 ||
	    line.us_mask != 0x300 || !ctl->io.running || line.gate != 0x400 || !ctl->io.routed)
		return -EINVAL;
	/* Leave a foreign link latch set. Only the GPON bit may be acknowledged. */
	line.latched = 0x401;
	if (guest_signal.epoch && !guest_signal.next)
		guest_signal_step(SIG_LOSS, line.latched);
	err = generic_handle_irq_safe(line.irq);
	rtnl_unlock();
	synchronize_irq(line.irq);
	rtnl_lock();
	return line.latched == 1 ? err : -EPROTO;
}
static const u8 create[48] = { 0x80, 10, 0x44, 10, 1, 12, 1, 0x45,
	6, 0xbc, 0x80, 1, 3, 0x80, 2, 0, 0, 0, 0x23, [43] = 40, 0x31, 3, 0x54, 0xb8 };

#include "guest_mib.h"

/* Reprovisioning and both withdrawal events use the same Create.
 * The held TX response is never valid as a request on the RX ring. */
static void withdrawal_retry(u8 *wire)
{
	memcpy(wire, create, sizeof(create));
	wire[1] = 12;
	uf_omci_finish(wire);
}

/* Delete a live CTP under RTNL. A retry of the old high-priority Create
 * returns its previous success without reopening the withdrawn service.
 */
static int reprovision(void)
{
	static const u8 del[48] = { 0, 11, 0x46, 10, 1, 12, 1, 0x45,
		[43] = 40, 0xaf, 0x92, 0x0e, 0xac };
	static const u8 deleted[48] = { 0, 11, 0x26, 10, 1, 12, 1, 0x45,
		[43] = 40, 0xc8, 0xfa, 0xe0, 0xa2 };
	struct uf_omci_frame reply;
	struct uf_stream old = ctl->stream;
	unsigned int n = maps;
	u8 next[48];

	if (!netif_running(ctl->net.pon) || !hw.published ||
	    rtnl_dereference(gmac->rx_handler_data) != ctl->net.pon ||
	    exchange_omci(bound_epoch, bound_revision, 0x1ab, del, 48, &reply) ||
	    memcmp(reply.bytes, deleted, 48) ||
	    exchange_omci(bound_epoch, bound_revision, 0x1ab, del, 48, &reply) ||
	    memcmp(reply.bytes, deleted, 48) ||
	    exchange_omci(bound_epoch, bound_revision, 0x1ab, create, 48, &reply) ||
	    reply.bytes[8] || ctl->gtc.path.created || maps != n + 1 ||
	    ctl->offer(ctl, &old) != -ESTALE || hw.published || hw.reserved ||
	    ctl->online || netif_running(ctl->net.pon) || rtnl_dereference(gmac->rx_handler))
		return -EPROTO;
	withdrawal_retry(next);
	/* Complete the reply before the IP test uses the same DMA ring. */
	if (exchange_omci(bound_epoch, bound_revision, 0x1ab, next, 48, &reply) ||
	    reply.bytes[8] || !ctl->gtc.path.created || maps != n + 2 ||
	    netif_running(ctl->net.pon))
		return -EPROTO;
	old.generation++;
	old.revision = bound_revision;
	return ctl->offer(ctl, &old);
}

static int interrupt_fault(const char *value, const struct kernel_param *kp)
{
	int err = param_set_uint(value, kp);

	if (!err && READ_ONCE(fault) == 9 && ctl)
		ctl->expire(ctl, 1);
	return err;
}

static const struct kernel_param_ops fault_ops = {
	.set = interrupt_fault, .get = param_get_uint,
};
module_param_cb(fault, &fault_ops, &fault, 0600);

static bool binding_retired(void)
{
	return !ctl->online && !hw.published && !hw.reserved && guest_vlan_clear() &&
		!ctl->net.bank.generation && !ctl->net.bank.blocked &&
		!netif_carrier_ok(ctl->net.pon) && !netif_running(ctl->net.pon) &&
		!rtnl_dereference(gmac->rx_handler) && !ctl->retry_generation &&
		ctl->io.running && ctl->omcc.active && ctl->fabric.owned;
}

#include "guest_data.h"

/* Same epoch and reused data SIDs throughout. A refused generation must
 * remain retired even when the next reading would have been correct. */
static int encryption_faults(struct uf_stream *offer)
{
	unsigned int start = hw.installs, removed = hw.removals;
	unsigned int i, at;
	int err;

	for (at = 1; at <= 4; at++) {
		for (i = 1; i <= 15; i++) {
			unsigned int installed = hw.installs, published = hw.publish_calls;
			int expected = i == 9 ? -ENODATA : i == 12 || i == 15 ? -EIO :
				       i == 13 ? -ENOLINK : -ESTALE;

			offer->generation++;
			hw.fault_at = at;
			hw.read_fault = i;
			err = ctl->offer(ctl, offer);
			if (at == 4 && !err)
				err = ctl->offer(ctl, offer);
			hw.fault_at = 0;
			if (err != expected || hw.observations != at || gem_lab.pass != 2 ||
			    hw.publish_calls != published + (at > 2) ||
			    hw.installs != installed + (at > 2) || !binding_retired() ||
			    ctl->offer(ctl, offer) != -ESTALE) {
				pr_err("GEM status test %u/%u failed at sample %u pass %u, result %d\n",
				       at, i, hw.observations, gem_lab.pass, err);
				return -EPROTO;
			}
			gem_lab.pairs++;
		}
	}
	/* Missing owner: no known value can pass. UNKNOWN stays possible
	 * for a diagnostic service with no proof of negotiated state. */
	ctl->net.read_encryption = NULL;
	offer->generation++;
	if (ctl->offer(ctl, offer) != -ENODATA || !binding_retired())
		return -EPROTO;
	offer->generation++;
	offer->encryption = UF_ENCRYPTION_UNKNOWN;
	if (ctl->offer(ctl, offer) || uf_onu_check_service(ctl->net.pon))
		return -EPROTO;
	offer->encryption = UF_ENCRYPTION_ACTIVE;
	if (ctl->offer(ctl, offer) != -ESTALE || !binding_retired())
		return -EPROTO;
	/* Exercise a positive active indication, then change only the
	 * virtual engine, leaving the offer and CAM untouched. */
	ctl->net.read_encryption = read_guest_encryption;
	hw.protection.state = UF_ENCRYPTION_ACTIVE;
	offer->generation++;
	if (ctl->offer(ctl, offer) || uf_onu_check_service(ctl->net.pon))
		return -EPROTO;
	hw.protection.state = UF_ENCRYPTION_CLEAR;
	if (uf_onu_check_service(ctl->net.pon) != -ESTALE ||
	    ctl->offer(ctl, offer) != -ESTALE || !binding_retired() ||
	    hw.installs != start + 32 || hw.removals != removed + 63)
		return -EPROTO;
	offer->encryption = UF_ENCRYPTION_CLEAR;
	return 0;
}

/* Before any table command, on both sides of the gated recheck, live and
 * on an idempotent refresh. The final read is always after quiescence. */
static int queue_faults(struct uf_stream *offer)
{
	unsigned int i, at, removed = hw.removals, start = hw.installs;

	for (at = 1; at <= 5; at++) {
		for (i = 1; i <= (at <= 3 ? 25 : 23); i++) {
			unsigned int calls = hw.calls, installed = hw.installs, published = hw.publish_calls;
			int expected = i == 19 ? -ENOLINK : i == 17 || i == 18 ? -EIO :
				       i >= 24 ? -EBUSY : -ESTALE;
			int err;

			offer->generation++;
			hw.queue_fault = i;
			hw.queue_at = at;
			err = ctl->offer(ctl, offer);
			if (at == 5 && !err)
				err = ctl->offer(ctl, offer);
			hw.queue_at = 0;
			if (err != expected || hw.queue_reads != at + 1 ||
			    (at == 1 && hw.calls != calls) ||
			    hw.publish_calls != published + (at >= 4) ||
			    hw.installs != installed + (at >= 4) || !binding_retired() ||
			    ctl->offer(ctl, offer) != -ESTALE) {
				pr_err("queue test %u/%u err %d reads %u calls %u installs %u\n",
				       at, i, err, hw.queue_reads, hw.calls - calls, hw.installs - installed);
				return -EPROTO;
			}
		}
	}
	for (i = 1; i <= 3; i++) {
		unsigned int calls = hw.calls;
		int err;

		offer->generation++;
		hw.lease_fault = i;
		err = ctl->offer(ctl, offer);
		hw.lease_fault = 0;
		if (err != -ESTALE || hw.queue_reads != 1 || hw.calls != calls ||
		    !binding_retired() || ctl->offer(ctl, offer) != -ESTALE)
			return -EPROTO;
	}
	return hw.installs == start + 46 && hw.removals == removed + 124 ? 0 : -EPROTO;
}

/* After binding the GMAC but before publish: corrupt four table words,
 * fail each CAM/direct access, five switch checks, four VLAN samples
 * and both passes over eight GMAC fields. Never call publish on error. */
static int gated_faults(struct uf_stream *offer)
{
	unsigned int i, published = hw.publish_calls, removed = hw.removals;

	for (i = 1; i <= 39; i++) {
		int expected = i <= 4 || i == 20 ? -ESTALE :
			       i >= 15 && i <= 19 ? -EACCES : -EIO;
		int err;

		offer->generation++;
		hw.gated_fault = i;
		hw.gated_reads = 0;
		err = ctl->offer(ctl, offer);
		if (err != expected || hw.queue_reads != 3 || hw.gated_fault ||
		    hw.publish_calls != published || hw.removals != removed + i ||
		    !binding_retired() || ctl->offer(ctl, offer) != -ESTALE) {
			pr_err("gated test %u err %d reads %u publish %u\n",
			       i, err, hw.queue_reads, hw.publish_calls - published);
			return -EPROTO;
		}
	}
	return 0;
}

/* Faults limited to an Ethernet offer must leave the OMCC available for
 * a fresh grant. None of the rejected generations can be replayed. */
static int binding_faults(void)
{
	struct uf_stream offer = ctl->stream;
	unsigned int samples;
	int err;

	if (!hw.published || offer.encryption != UF_ENCRYPTION_CLEAR || guest_qmap_faults(ctl) ||
	    guest_gem_checks(ctl))
		return -EPROTO;
	/* Live queues can be busy in either direction. An idle engine
	 * does not imply a closed gate, and vice versa. */
	for (unsigned int i = 0; i < 4; i++) {
		hw.queues.rx_idle = i & 1;
		hw.queues.tx_idle = i >> 1;
		if (uf_onu_check_service(ctl->net.pon) || hw.published != offer.generation)
			return -EPROTO;
	}
	/* Each SID and VLAN is legal elsewhere. Combining them here is not.
	 * Refuse without touching or replacing the valid active grant. */
	for (unsigned int i = 0; i < 4; i++) {
		struct uf_stream bad = offer;
		unsigned int calls = hw.calls;

		bad.generation++;
		if (i == 0)
			bad.rx_sid = 57;
		else if (i == 1)
			bad.tx_sid = 88;
		else if (i == 2)
			bad.vlans.native = 1;
		else
			bad.vlans.vid[0] = 303;
		if (ctl->offer(ctl, &bad) != -EACCES || hw.calls != calls ||
		    hw.published != offer.generation || !ctl->net.live(ctl, offer.generation) ||
		    !netif_running(ctl->net.pon))
			return -EPROTO;
	}
	offer.encryption = UF_ENCRYPTION_ACTIVE;
	if (ctl->offer(ctl, &offer) != -ESTALE || !binding_retired())
		return -EPROTO;
	offer.encryption = UF_ENCRYPTION_CLEAR;
	if (ctl->offer(ctl, &offer) != -ESTALE || encryption_faults(&offer) ||
	    queue_faults(&offer) || gated_faults(&offer))
		return -EPROTO;
	/* Fail between the two gates, including a lost completion on each
	 * side. The provider also quiesces after failed publication. */
	for (unsigned int i = 1; i <= 4; i++) {
		unsigned int stops = qhw.rx_stops, installed = hw.installs, opens = qhw.opens;
		int expected = i == 2 ? -ENOLINK : i == 4 ? -ESTALE : -ENXIO;

		offer.generation++;
		qhw.fault = i;
		err = ctl->offer(ctl, &offer);
		if (err != expected || qhw.fault || !guest_qmap_clean() ||
		    qhw.rx_stops != stops + 1 || qhw.opens != opens + (i == 3) ||
		    qhw.opens != qhw.closes || hw.installs != installed || !binding_retired() ||
		    ctl->offer(ctl, &offer) != -ESTALE) {
			pr_err("queue admission %u returned %d, stops %u, opens %u\n",
			       i, err, qhw.rx_stops - stops, qhw.opens - opens);
			return -EPROTO;
		}
	}
	samples = hw.samples;
	/* The first read after publish sees the wrong RX decoder. */
	offer.generation++;
	hw.drift = 1;
	err = ctl->offer(ctl, &offer);
	hw.drift = 0;
	if (err != -ESTALE || hw.samples != samples + 1 || !binding_retired() ||
	    ctl->offer(ctl, &offer) != -ESTALE)
		return -EPROTO;
	/* An identical offer must recheck both directions. */
	offer.generation++;
	if (ctl->offer(ctl, &offer))
		return -EPROTO;
	samples = hw.samples;
	hw.drift = 2;
	err = ctl->offer(ctl, &offer);
	hw.drift = 0;
	if (err != -ESTALE || hw.samples != samples + 2 || !binding_retired() ||
	    ctl->offer(ctl, &offer) != -ESTALE)
		return -EPROTO;
	/* A lost table completion must roll back before publish. */
	offer.generation++;
	vsw.lost = true;
	if (ctl->offer(ctl, &offer) != -EIO || !binding_retired() ||
	    ctl->offer(ctl, &offer) != -ESTALE)
		return -EPROTO;
	/* Drift only after publication, then on a repeated offer. */
	offer.generation++;
	vsw.after_publish = true;
	err = ctl->offer(ctl, &offer);
	vsw.after_publish = false;
	if (err != -ESTALE || !binding_retired() || ctl->offer(ctl, &offer) != -ESTALE)
		return -EPROTO;
	offer.generation++;
	if (ctl->offer(ctl, &offer) || !uf_vlan_claimed(ctl, 600))
		return -EPROTO;
	vsw.rows[600] &= ~BIT(5);
	if (ctl->offer(ctl, &offer) != -ESTALE || !binding_retired() ||
	    ctl->offer(ctl, &offer) != -ESTALE)
		return -EPROTO;
	offer.generation++;
	err = ctl->offer(ctl, &offer);
	return err ?: guest_data_cutover(offer);
}

/* Model the sleepable event from the controller separately from the
 * immediate interrupt-side invalidation tested via fault. Guest only.
 */
static int publish(const char *value, const struct kernel_param *kp)
{
	unsigned int next;
	int err;

	static const u16 withdraw[] = { 0x2a0a, 0x5ab0, 0xff00, 0, 0, 0 };

	if (kstrtouint(value, 10, &next) || next < 7 || next > 39)
		return -EINVAL;
	if (next == 39)
		return guest_uplink_run();
	if (next == 38) {
		rtnl_lock();
		guest_plan_stop();
		err = guest_cut_done() ?: guest_stop_faults() ?: guest_board_finish();
		rtnl_unlock();
		return err ?: guest_status_finish();
	}
	/* Event 21 tests retirement with two pending requests. deliver()
	 * drops RTNL to run the IRQ thread. Keep the separate RX worker
	 * from consuming the very backlog this test must retire. */
	if (next == 21)
		disable_delayed_work_sync(&ctl->queues.drain);
	rtnl_lock();
	if (next >= 28) {
		err = next == 31 ? binding_faults() : service_recovery(next);
		if (err)
			pr_err("service recovery event %u failed %d in O%u, revision %u, ACKs %u, replies %u, trip %u\n",
			       next, err, ctl->state.phase, ctl->gtc.revision, acks, management.sent,
			       ctl->io.last_trip);
		rtnl_unlock();
		return err;
	}
	if (next == 25) {
		/* A wrong GEM on the live TX stream must stop the whole
		 * session, even with progressing frames and a valid OMCC. */
		unsigned int samples;

		if (oam_service()) {
			rtnl_unlock();
			return -EPROTO;
		}
		samples = hw.samples;
		hw.drift = 2;
		line.frame_override = true;
		frame = (ctl->io.last_frame + 1) & UF_FRAME_MASK;
		rtnl_unlock();
		flush_delayed_work(&ctl->io.timer);
		rtnl_lock();
		line.frame_override = false;
		hw.drift = 0;
		err = hw.samples != samples + 2 || ctl->io.running || !line.held ||
		      !ctl->gtc.fault || ctl->online || hw.published || hw.reserved ||
		      netif_running(ctl->net.pon) || !guest_rx_idle() || ctl->fabric.owned ?
		      -EPROTO : 0;
		if (!err)
			err = guest_port_faults(false);
		if (!err) {
			/* A fresh O5 after the last data retirement. No customer
			 * service is offered during the two MIB uploads. */
			guest_mib.active = true;
			err = activate();
			guest_mib.active = false;
			if (err)
				pr_err("Guest OMCI activation failed %d at phase %u, revision %u\n",
				       err, ctl->state.phase, ctl->gtc.revision);
		}
		if (!err && (!ctl->io.running || !ctl->gtc.automatic || ctl->net.conduit != gmac))
			err = -EPROTO;
		line.fail_poweroff = !err;
		rtnl_unlock();
		return err;
	}
	if (next == 26) {
		err = ctl->net.conduit || ctl->io.running || ctl->gtc.automatic ||
		      ctl->io.requested || !line.held || !ctl->io.power_fault ||
		      line.fail_poweroff ? -EPROTO : guest_port_faults(true);
		rtnl_unlock();
		return err;
	}
	if (next == 27) {
		unsigned int stops = line.stops;

		err = !guest_gmac_reopen() && ctl->io.power_fault && auto_begin(ctl->gtc.epoch + 1) == -EIO &&
		      !ctl->net.conduit && !ctl->io.running && line.held &&
		      line.stops == stops ? 0 : -EPROTO;
		rtnl_unlock();
		return err;
	}
	if (next == 24) {
		err = uf_ctl_begin(ctl, 1);
		rtnl_unlock();
		return err == -EACCES && !ctl->gtc.epoch ? 0 : -EPROTO;
	}
	if (next == 23) {
		err = irq_faults();
		rtnl_unlock();
		return err;
	}
	if (next == 22) {
		err = reprovision();
		rtnl_unlock();
		return err;
	}
	if (next == 21) {
		/* A repeated message whose reply does not fit costs nothing.
		 * A new withdrawal without room for its ACK still closes the
		 * stream. The GMAC holds a frame here, so it cannot, and the
		 * session ends. A further call must not touch the queues.
		 */
		static const u16 unmanaged[] = { 0x2a0e, 0x001a, 0xb01e, 0x45ab, 0x9911, 0 };
		unsigned int writes = ack_bus.writes, rx = dequeues, extras = line.extras;
		struct uf_gmac_omcc_binding replacement = guest_tx.omcc;
		unsigned int admitted = ctl->queues.stats.rx;
		u8 retry[UF_OMCI_SIZE];

		withdrawal_retry(retry);
		replacement.epoch++;
		/* Admit the descriptor under RTNL before deliver() releases it.
		 * Otherwise the watchdog can find it just before withdrawal, or
		 * retirement can discard it before the watchdog runs. */
		if (ctl->queues.tx_count != 1 || management.retries != UF_OMCC_DEPTH + 1 ||
		    guest_tx.slot[guest_tx.tail].cookie != management.cookie ||
		    !(guest_tx.desc[guest_tx.tail].opts1 & BIT(31)) ||
		    guest_post(NULL, guest_lan) ||
		    ctl->enqueue_omcc(ctl, ctl->gtc.epoch, ctl->gtc.revision, &mgmt_rx, 0x1ab,
				      management.reply.bytes, UF_OMCI_SIZE) != -EOPNOTSUPP ||
		    guest_supply(guest_rx->head, &mgmt_rx, retry) || guest_poll(1, 1) ||
		    ctl->enqueue_omcc(ctl, ctl->gtc.epoch, ctl->gtc.revision, &mgmt_rx, 0x1ab,
				      retry, sizeof(retry)) ||
		    ctl->queues.rx_count != 2 || ctl->queues.stats.rx != admitted + 2) {
			pr_err("Guest could not stage two requests before withdrawal\n");
			err = -EPROTO;
			goto withdrawal_done;
		}
		head = withdraw;
		ack_bus.full = true;
		if (deliver(0x400, 0) || head || deq_low || !ctl->io.running || ctl->gtc.fault ||
		    !ctl->gtc.operational || dequeues != rx + 1 || ack_bus.writes != writes + 1 ||
		    ack_bus.words || ack_bus.applied || line.stops || line.extras != extras + 1 ||
		    ctl->queues.rx_count != 2 || ctl->queues.tx_count != 1) {
			pr_err("Guest repeated withdrawal: running %u, fault %u, rx %u, tx %u\n",
			       ctl->io.running, ctl->gtc.fault, ctl->queues.rx_count, ctl->queues.tx_count);
			err = -EPROTO;
			goto withdrawal_done;
		}
		writes++;
		rx++;
		line.extras = extras; /* The fixed count of the older tests. */
		head = unmanaged;
		pon.timeouts++;
		/* The GMAC does not return the reply in time. The stream stays
		 * closing until it does, then a new observation is enough. */
		pon.hold = true;
		ack_fault_retired = !ctl->online && !hw.reserved &&
			ctl->drain(ctl, 0) == -EINVAL && ctl->drain(ctl, 65) == -EINVAL &&
			!deliver(0x400, 0) && ctl->gtc.fault && !ctl->io.running && line.stops == 1 &&
			guest_rx_idle() && !guest_tx.omcc.owner && guest_tx.pending == 1 &&
			guest_rx2.tx.closing && uf_rx2_halt(&guest_rx2, ctl) == -ETIMEDOUT &&
			uf_gmac_tx_bind(&guest_tx, &replacement) == -EBUSY &&
			!guest_post(NULL, guest_lan) &&
			guest_complete(management.cookie, &management.reply) == -ECANCELED &&
			!uf_gmac_tx_bind(&guest_tx, &replacement) &&
			!guest_complete(0, guest_lan) && !guest_complete(0, guest_lan) &&
			!uf_gmac_tx_unbind(&guest_tx, ctl) && guest_empty() &&
			!uf_rx2_halt(&guest_rx2, ctl) && !guest_rx2.tx.closing &&
			!ctl->queues.accepting && !ctl->queues.rx_count && !ctl->queues.tx_count &&
			!memchr_inv(ctl->queues.rx, 0, sizeof(ctl->queues.rx)) &&
			!memchr_inv(ctl->queues.tx, 0, sizeof(ctl->queues.tx)) &&
			ctl->complete_omcc(ctl, management.cookie, true) == -ESTALE &&
			ctl->drain_omcc(ctl) == -ENOLINK &&
			ctl->drain(ctl, 8) == -ENOLINK && !head && !deq_low &&
			dequeues == rx + 1 && ack_bus.writes == writes + 1 &&
			!ack_bus.words && ack_bus.applied == 1 && ack_bus.commits == 7;
		pon.hold = false;
		if (!ack_fault_retired)
			pr_err("Guest full queue: fault %u, running %u, stops %u, trip %u, pending %u, closing %u, dequeues %u/%u, writes %u/%u, words %u, applied %u, commits %u, omcc %u, rx %u, tx %u\n",
			       ctl->gtc.fault, ctl->io.running, line.stops, ctl->io.last_trip, guest_tx.pending,
			       guest_rx2.tx.closing, dequeues, rx + 1, ack_bus.writes, writes + 1, ack_bus.words,
			       ack_bus.applied, ack_bus.commits, ctl->omcc.active, ctl->queues.rx_count,
			       ctl->queues.tx_count);
		err = ack_fault_retired ? 0 : -EIO;
withdrawal_done:
		enable_delayed_work(&ctl->queues.drain);
		rtnl_unlock();
		return err;
	}
	if (next != 19)
		WRITE_ONCE(fault, next);
	err = 0;
	if (next == 7 && (!ctl->gtc.epoch || ctl->gtc.fault) && ctl->net.refresh) {
		err = activate();
		if (err)
			pr_crit("guest activation failed %d in O%u at revision %u, cause %u trips %u\n",
				err, ctl->state.phase, ctl->gtc.revision, ctl->io.last_trip, ctl->io.trips);
	}
	if (next == 19 && ctl->net.begin) {
		struct uf_omci_frame out;
		u8 retry[48];

		/* Hold a cached response over withdrawal after the last data
		 * transfer. A busy OMCI head blocks the entire shared ring. */
		withdrawal_retry(retry);
		management.defer = true;
		if (exchange_omci(bound_epoch, bound_revision, 0x1ab, retry, sizeof(retry), &out) ||
		    out.bytes[8] || guest_tx.pending != 1 || guest_tx.data_pending) {
			rtnl_unlock();
			return -EPROTO;
		}
		/* No Ethernet withdrawal event is sent. Only a directed
		 * PLOAM deallocation can close the mapping here.
		 */
		head = withdraw;
		err = deliver(0x400, 0);
		if (!err && (bound_revision == ctl->gtc.revision || ctl->gtc.path.created ||
			     ctl->gtc.assignments.configured != 1 || acks != 7 ||
			     ctl->online || netif_running(ctl->net.pon)))
			err = -EPROTO;
	}
	if (!err)
		err = stream_event(next);
	if (err && next == 18)
		pr_crit("guest grant failed %d, revision %u expected %u, cause %u, trips %u\n",
			err, ctl->gtc.revision, bound_revision, ctl->io.last_trip, ctl->io.trips);
	rtnl_unlock();
	return err;
}

static const struct kernel_param_ops event_ops = { .set = publish };
module_param_cb(event, &event_ops, NULL, 0200);

static int fake_read(void *ctx, unsigned int reg, unsigned int *value)
{
	bool ready = fault >= 7;

	if (reg == UF_RX_DATA(6) && head && line.active && !line.extra) {
		line.extra = true;
		line.extras++;
		*value = 0x55;
		return 0;
	}
	if (reg >= UF_RX_DATA(0) && reg <= UF_RX_DATA(5) && !(reg & 3) && head) {
		*value = head[(reg - UF_RX_DATA(0)) / 4];
		return 0;
	}
	if (reg >= 0x705080 && reg < 0x7050b0) {
		*value = mac_burst.byte[(reg - 0x705080) / 4];
		return 0;
	}
	if (!guest_uplink_read(reg, value))
		return 0;
	switch (reg) {
	case 0x705044: *value = mac_burst.delay; break;
	case 0x705054: *value = mac_burst.setup; break;
	case 0xf021a0: *value = 0x80000040; break;
	case 0x1d000: *value = line.polarity; break;
	case 0x1d00c: *value = line.gate; break;
	case 0x1d010: *value = line.latched; break;
	case 0x700040: *value = line.mask; break;
	case 0x701004: *value = line.ds_mask; break;
	case 0x705004: *value = line.us_mask; break;
	case 0x701000:
		line.delta_reads++;
		*value = line.ds;
		line.ds = 0;
		guest_signal_irq(SIG_DOWN, *value);
		break;
	case 0x705000:
		line.delta_reads++;
		*value = line.us;
		line.us = 0;
		guest_signal_irq(SIG_UP, *value);
		break;
	case UF_MODEL: *value = fault == 1 ? 0 : UF_9607C_A; break;
	case UF_VERSION: *value = fault == 2 ? 0 : UF_GTC_V1; break;
	case UF_SDS0: *value = fault == 3 || ready ? UF_MODE_GPON : UF_MODE_OFF; break;
	case UF_RESET:
		*value = fault == 4 || ready ? UF_RST_DONE : fault == 5 ? UF_SOFT_RST : 0;
		break;
	case UF_DIG00: *value = ready ? 0x800 : 0x830; break;
	case UF_FORCE_BEN: *value = ready ? 0 : 1; break;
	case UF_DIG02: case UF_DIG03: case UF_DIG18:
		*value = reg == UF_DIG02 && receiver.tx_flip && ++receiver.samples == 2 ?
			 receiver.tx_flip : 0;
		break;
	case UF_UPSTREAM_ID:
		if (!ready)
			return -EIO;
		*value = fault == 12 || (fault == 20 && hw.reserved) ||
			 (ack_bus.lose_id && ack_bus.words == 6) ? 0x2b00 :
			 line.active ? line.upstream : 0x2a00;
		break;
	case 0x7050c0:
		*value = ack_bus.status | (ack_bus.full ||
			 (ack_bus.late_full && ack_bus.words == 6) ? 0x10 : 0);
		break;
	case UF_DS_STATUS: *value = alarm_bits; break;
	case UF_US_CONFIG: case UF_DIG1D: case UF_US_PROC: *value = 0; break;
	case UF_US_STATUS: *value = 0xa0; break;
	case UF_DS_CONFIG: *value = line.active ? 0x600 : 0x200; break;
	case UF_DS_PLOAM: *value = line.active ? 0x700 : 0x400; break;
	case UF_US_PLOAM: *value = line.active ? 3 : 2; break;
	case UF_RX_HEAD: *value = (head ? 0 : 0x20) | (dequeues && !deq_low); break;
	case UF_SUPERFRAME:
		if (line.active && !line.frame_override) {
			u64 now = ktime_get_ns();

			*value = div_u64(now, UF_FRAME_NS) & UF_FRAME_MASK;
			if (guest_signal.next == SIG_UP ||
			    (guest_signal.next >= SIG_O2 && guest_signal.next <= SIG_O5)) {
				guest_signal.frame_ns = now;
				guest_signal.last_frame = *value;
			}
		} else {
			*value = frame;
		}
		break;
	case UF_STATE: case UF_LOS:
		if (!ready)
			return -EIO;
		*value = reg == UF_STATE ? (fault == 13 ? 0x2a06 : 0x2a05) : 0;
		if (reg == UF_LOS && receiver.los_flip && ++receiver.samples == 2)
			*value = receiver.los_flip;
		if (reg == UF_STATE && activating)
			*value = ctl->state.serial.present ? (ctl->state.id << 8) | ctl->state.phase :
						 (UF_UNASSIGNED << 8) | UF_STANDBY;
		if (reg == UF_STATE && line.active)
			*value = line.state;
		break;
	default: return -EIO;
	}
	return fault == 6 ? -EIO : 0;
}

static unsigned long long lab_time(void *ctx)
{
	return 2000;
}

static int fake_strobe(unsigned int level)
{
	if (!head || !ctl->gtc.epoch || level != deq_low || (line.active && !line.extra))
		return -EINVAL;
	deq_low = !level;
	if (!level)
		return 0;
	head = head_next;
	head_next = NULL;
	line.extra = false;
	dequeues++;
	return 0;
}

static int prepare(void *ctx, unsigned long long session, const struct uf_auto_sn *sn)
{
	static const struct uf_ploam_words expected[] = {
		{ { 0xff01, 0x4c41, 0x425a, 0x0011, 0x2233, 6 } },
		{ { 0xff01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 6 } }
	};

	if (session != ctl->gtc.epoch || (prepared < 2 && session != prepared + 1) ||
	    !activating || ctl->state.phase != UF_STANDBY || head || deq_low ||
	    memcmp(&sn->payload, &expected[!!prepared], sizeof(sn->payload)))
		return -EINVAL;
	template = *sn;
	prepared++;
	return 0;
}

/* Compare against independent six-word fixtures, never a bus write. */
static int submit(void *ctx, const struct uf_grant_window *w,
		  const struct uf_ploam_words *msg, unsigned int start, unsigned int delay)
{
	static const struct uf_ploam_words expected[] = {
		{ { 0xff01, 0x4c41, 0x425a, 0x0011, 0x2233, 0x0e96 } },
		{ { 0x2a01, 0x4c41, 0x425a, 0x0011, 0x2233, 0x0006 } },
		{ { 0xff01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 0x0e96 } },
		{ { 0x2a01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 0x0006 } }
	};
	unsigned int ranging = submissions % 2;

	if (submissions >= ARRAY_SIZE(expected) || !activating || prepared != w->epoch ||
	    memcmp(&template.payload.data[1], &msg->data[1], 4 * sizeof(msg->data[0])) ||
	    w->epoch != submissions / 2 + 1 || w->ticket != ranging + 1 || w->frame != frame ||
	    lab_time(ctx) >= w->deadline || start != (ranging ? 64 : 32) ||
	    delay != (ranging ? 7 : 240) ||
	    memcmp(msg, &expected[submissions], sizeof(*msg)))
		return -EINVAL;
	submissions++;
	return 0;
}

/* Each provisioned session configures OMCC and repeats the allocation.
 * One withdrawal follows the second session. */
static unsigned int ack_index(void)
{
	if (acks == 6)
		return 2;
	return !!((acks > 6 ? acks - 7 : acks) % 3);
}

static int apply_assignment(void *ctx, unsigned long long session, const struct uf_change *c)
{
	unsigned int index = ack_index();
	unsigned int limit = 3 * prepared + (prepared >= 2);

	if (head || deq_low || acks >= limit || session != ctl->gtc.epoch ||
	    ack_bus.status != 0x100 || ack_bus.applied || ack_bus.words ||
	    c->id != (index ? 0x5ab : 0x1ab) || c->changed != ((acks > 6 ? acks - 7 : acks) % 3 != 2))
		return -EINVAL;
	/* A withdrawn Alloc-ID no longer answers before its ACK. */
	if (c->type == UF_ASSIGN_ALLOC && c->changed && !c->enable &&
	    (hw.published || hw.reserved || netif_running(ctl->net.pon)))
		return -EPROTO;
	ack_bus.applied++;
	return 0;
}

static int irq_write(unsigned int reg, unsigned int value)
{
	if (reg == 0x38)
		return guest_uplink_route(value);
	if (!line.active)
		return -EINVAL;
	if (reg == 0x705044 || reg == 0x705054 || (reg >= 0x705080 && reg < 0x7050b0)) {
		/* In O5 the delay alone follows the OLT between two bursts. */
		if (!line.held && (reg != 0x705044 || line.state != 0x2a05))
			return -EPROTO;
		if (reg == 0x705044)
			mac_burst.delay = value;
		else if (reg == 0x705054)
			mac_burst.setup = value;
		else
			mac_burst.byte[(reg - 0x705080) / 4] = value;
		return 0;
	}
	switch (reg) {
	case 0x1d00c:
		if (value && (value != 0x400 || line.gate || line.mask != 0x22))
			return -EINVAL;
		line.gate = value;
		break;
	case 0x1d010:
		if (value != 0x400 || line.gate != value)
			return -EINVAL;
		if (line.fail_ack)
			return -EIO;
		line.latched &= ~value;
		guest_signal_irq(SIG_ACK, line.latched);
		break;
	case UF_UPSTREAM_ID:
		if (!line.held || value != 0x2a00 || line.state != 0xff03)
			return -EPROTO;
		if (line.commit_fault == 1)
			return -EIO;
		if (line.commit_fault != 2)
			line.upstream = value;
		if (line.expire == TO1_AFTER_ID)
			ctl->gtc.expires = 1;
		break;
	case UF_STATE:
		/* Silenced by the OLT, and later allowed again. */
		if (line.held && line.upstream == 0xff00 &&
		    (line.state ^ value) == (UF_STOP ^ UF_STANDBY) &&
		    (value == 0xff07 || value == 0xff02)) {
			line.state = value;
			break;
		}
		if (!line.held || (value & 0xff00) != line.upstream ||
		    ((value & 15) != (line.state & 15) + 1 &&
		     !((line.state & 15) == UF_POPUP &&
		       ((value & 15) == UF_RANGING || (value & 15) == UF_OPERATION))))
			return -EPROTO;
		if (line.commit_fault == 3 && value == 0x2a04)
			return -EIO;
		if (line.commit_fault != 4 || value != 0x2a04)
			line.state = value;
		if (line.expire == TO1_O5_WRITE && value == 0x2a05)
			ctl->gtc.expires = 1;
		break;
	case 0x700040: line.mask = value; break;
	case 0x701004: line.ds_mask = value; break;
	case 0x705004: line.us_mask = value; break;
	default: return -ERANGE;
	}
	return 0;
}

static int ack_write(unsigned int reg, unsigned int value)
{
	static const struct uf_ploam_words expected[] = {
		{ { 0x2a09, 0x0e2a, 0x0e01, 0x1ab0, 0x1e45, 0xab99 } },
		{ { 0x2a09, 0x0a2a, 0x0a5a, 0xb001, 0, 0 } },
		{ { 0x2a09, 0x0a2a, 0x0a5a, 0xb0ff, 0, 0 } },
	};
	unsigned int index = ack_index();

	if (line.active && ((reg == 0x7050c0 && (value & ~1U) == 0x600) ||
			    (reg != 0x7050c0 && ack_bus.status == 0x600))) {
		if (++line.sn_writes == line.fail_at)
			return -EIO;
		if (reg == 0x7050c0 && value == 0x600) {
			ack_bus.status = value;
			line.sn_words = 0;
			return 0;
		}
		if (reg == 0x7050e0 + 4 * line.sn_words && line.sn_words < 6) {
			line.sn.payload.data[line.sn_words++] = wire_msb ? value : swab16(value);
			if ((line.sn_words == 3 && line.expire == TO1_WORD3) ||
			    (line.sn_words == 6 && line.expire == TO1_WORD6))
				ctl->gtc.expires = 1;
			return 0;
		}
		if (reg != 0x7050c0 || value != 0x601 || line.sn_words != 6)
			return -EPROTO;
		ack_bus.status = value;
		return line.testing ? 0 : prepare(ctl, ctl->gtc.epoch, &line.sn);
	}
	if (++ack_bus.writes == ack_bus.fail)
		return -EIO;
	if (reg == 0x7050c0 && value == 0x100) {
		/* Asking for room selects the queue as well. Nothing is lost
		 * unless a reply has been staged. */
		if (ack_bus.status == 0x100 && (ack_bus.words || ack_bus.applied))
			return -EPROTO;
		ack_bus.status = value;
		ack_bus.words = ack_bus.applied = 0;
		return 0;
	}
	if (ack_bus.status != 0x100 || !ack_bus.applied)
		return -EPROTO;
	if (reg == 0x7050e0 + 4 * ack_bus.words && ack_bus.words < 6) {
		ack_bus.payload.data[ack_bus.words++] = line.active && !wire_msb ? swab16(value) : value;
		if (opening.fault && !opening.after && opening.fault < GATE_CLOSED &&
		    ack_bus.words == (opening.fault == WORD_EXPIRED ? 3 : 6))
			change_route();
		return 0;
	}
	if (ack_bus.testing || reg != 0x7050c0 || value != 0x101 ||
	    ack_bus.words != 6 || memcmp(&ack_bus.payload, &expected[index], sizeof(ack_bus.payload)))
		return -EINVAL;
	ack_bus.status = value;
	if (opening.fault) {
		opening.commits++;
		if (opening.after)
			change_route();
		return 0;
	}
	ack_bus.commits++;
	acks++;
	return 0;
}

/* Exercise the real regmap transaction against the guest bus before
 * processing the first assignment. Each attempt has its own empty FIFO.
 */
static int ack_faults(void)
{
	const struct uf_change change = {
		.type = 14, .id = 0x1ab, .enable = 1, .changed = 1,
		.ack = { { 0x2a09, 0x0e2a, 0x0e01, 0x1ab0, 0x1e45, 0xab99 } }
	};
	unsigned int i;
	int err;

	for (i = 1; i <= 11; i++) {
		memset(&ack_bus, 0, sizeof(ack_bus));
		ack_bus.testing = true;
		ack_bus.fail = i <= 8 ? i : 0;
		ack_bus.full = i == 9;
		ack_bus.late_full = i == 10;
		ack_bus.lose_id = i == 11;
		err = ctl->gtc.configure(ctl, 1, &change);
		if (ack_bus.commits || (i <= 8 && (err != -EIO || ack_bus.writes != i)) ||
		    (i == 9 && (err != -ENOSPC || ack_bus.applied || ack_bus.words)) ||
		    (i == 10 && (err != -ENOSPC || ack_bus.writes != 7)) ||
		    (i == 11 && (err != -ENOLINK || ack_bus.writes != 7)))
			return -EPROTO;
	}
	memset(&ack_bus, 0, sizeof(ack_bus));
	if (ctl->gtc.configure(ctl, 2, &change) != -ENOLINK || ack_bus.writes)
		return -EPROTO;
	return 0;
}

static int map_path(void *ctx, unsigned long long session, unsigned int revision,
		    const struct uf_path *next)
{
	if (guest_mib.active)
		return guest_mib_map(next, session, revision);
	if (!next->assigned || next->alloc != 0x5ab || session != ctl->gtc.epoch ||
	    (!oam_remap && next->created != (maps % 2)) || (next->created &&
	    (next->ctp != 0x145 || next->gem != 0x6bc || next->upstream != 0x8002 ||
	     next->downstream != 0x23 || next->keyring || next->us_descriptor || next->ds_descriptor)))
		return -EINVAL;
	maps += !oam_remap;
	bound_revision = revision;
	bound_epoch = session;
	/* The guest's synthetic GEM device operates in clear mode by
	 * default. Neither an OMCI keyring nor an offer sets this state. */
	hw.protection = (struct uf_encryption_sample){
		.epoch = session, .revision = revision, .onu_id = ctl->state.id,
		.state = !next->created ? UF_ENCRYPTION_UNKNOWN :
			 uf_port_encrypted(&ctl->gtc.oam.ports, next->gem) ?
			 UF_ENCRYPTION_ACTIVE : UF_ENCRYPTION_CLEAR,
	};
	hw.staged = (struct uf_queue_sample){
		.epoch = session, .revision = revision,
		.layout = { .tcont = 0x8001, .ctp = next->ctp, .rx_sid = 53, .tx_sid = 87,
			.upstream = next->upstream, .downstream = next->downstream,
			.us_descriptor = next->us_descriptor, .ds_descriptor = next->ds_descriptor,
			.tcont_slot = 17,
			.traffic = uf_port_traffic(&ctl->gtc.oam.ports, next->gem, 2) },
	};
	return 0;
}

/* Synthetic NOR -> controller -> independent virtual banks. No real I/O. */
static struct uf_europa guest_profile;
static struct {
	u8 bank[UF_EU_PARTS][256];
	unsigned int writes, reads, aborts, samples, trip, bus_error, expire_at;
	unsigned int miscount, positive, unsupported, attempts, busy_at, unlocks, bytes;
	bool bad_unlock;
	bool corrupt, drift, ready;
	bool batch;		/* the four status bytes under one lock */
} eu;

#include "guest_lane.h"

static bool guest_line_on(void)
{
	return line.active || (lane.prepared && line.held);
}
static int eu_inhibited(void *ctx);
static struct uf_eu_target guest_target;
#include "guest_calibration.h"

static int eu_inhibited(void *ctx)
{
	if (lane.feedback == 5) {
		lane.feedback = 0;
		return -EBUSY;
	}
	if (lane.supply && lane.on_checks == 1 && lane.timing_fault >= 3) {
		unsigned int fault = lane.timing_fault;

		lane.timing_fault = 0;
		if (fault == 4)
			return -EPERM;
		ctl->io.start_deadline_ns = 1;
	}
	/* Inject before the supply check snapshots its absolute deadline. */
	if (lane.fault == 22 && lane.prepared && ctl->net.bank.cursor == 2048)
		ctl->io.start_deadline_ns = 1;
	if (ctl->io.running && ctl->state.phase == UF_RANGING &&
	    line.commit_fault >= 8 && 7 + ++line.hold_checks == line.commit_fault)
		return -EPERM;
	if (ctl->io.running && line.commit_fault == 13 && line.sn_words == 3)
		return -EPERM;
	return uf_cal_inhibited(ctx) ? -EBUSY : 0;
}

/* Exercise the kernel SMBus client path on a virtual adapter. No hardware
 * backend. Reject writes, wrong addresses and accesses while running. */
static struct i2c_adapter guest_bus;
static DEFINE_MUTEX(guest_segment);
#include "guest_status_bus.h"

static void guest_lock(struct i2c_adapter *bus, unsigned int flags)
{
	mutex_lock(&guest_segment);
}

static int guest_trylock(struct i2c_adapter *bus, unsigned int flags)
{
	if (bus != &guest_bus || flags != I2C_LOCK_SEGMENT ||
	    ++eu.attempts == eu.busy_at || !mutex_trylock(&guest_segment))
		return 0;
	eu.bytes = 0;
	eu.batch = true;
	return 1;
}

static void guest_unlock(struct i2c_adapter *bus, unsigned int flags)
{
	/* The dry run transfers nothing. A successful pass transfers four
	 * bytes under a single lock. Error paths may stop part way through. */
	if (eu.bytes && eu.bytes != 4 && !eu.trip && !eu.expire_at &&
	    !eu.bus_error && !eu.positive)
		eu.bad_unlock = true;
	eu.unlocks++;
	eu.batch = false;
	mutex_unlock(&guest_segment);
}

static u32 guest_functionality(struct i2c_adapter *adap)
{
	return eu.unsupported ? 0 : chip_on() ? I2C_FUNC_SMBUS_BYTE_DATA : I2C_FUNC_SMBUS_READ_BYTE_DATA;
}

static int guest_smbus(struct i2c_adapter *adap, u16 addr, unsigned short flags,
		       char rw, u8 reg, int size, union i2c_smbus_data *value)
{
	static const u8 order[] = { 0x83, 1, 1, 0x83 };

	if (chip_on())
		return guest_chip(addr, rw, reg, size, value);
	status_lab.transfers++;
#ifdef UF_EU_TRIES
	/* The router images ask again. Every fifth transfer gets lost here, and
	 * nothing below may notice. */
	if (mutex_is_locked(&guest_segment) && !(status_lab.transfers % 5)) {
		status_lab.lost++;
		return -EIO;
	}
	/* A broken byte stays broken, however often it is asked. */
	if (eu.samples && eu.samples == eu.bus_error)
		return -ENXIO;
	if (eu.samples && eu.samples == eu.positive)
		return 1;
#endif
	if (!mutex_is_locked(&guest_segment) || ++eu.bytes > 4 ||
	    !lane.supply || adap != &guest_bus || addr != 0x55 || flags || rw != I2C_SMBUS_READ ||
	    size != I2C_SMBUS_BYTE_DATA || reg != order[eu.samples % ARRAY_SIZE(order)] ||
	    !line.held || line.gate || ctl->io.running || ctl->io.routed)
		return -EPERM;
	if (++eu.samples == eu.trip)
		line.held = false;
	if (eu.samples == eu.expire_at)
		ctl->io.start_deadline_ns = 1;
	if (eu.samples == eu.bus_error)
		return -ENXIO;
	value->byte = reg == 0x83 ? 0xc0 : 0x80;
	return eu.samples == eu.positive ? 1 : 0;
}

static int guest_i2c_init(void)
{
	static const struct i2c_lock_operations locks = {
		.lock_bus = guest_lock, .trylock_bus = guest_trylock, .unlock_bus = guest_unlock,
	};
	static const struct i2c_algorithm algo = {
		.smbus_xfer = guest_smbus, .functionality = guest_functionality,
	};
	int err;

	guest_bus.owner = THIS_MODULE;
	guest_bus.lock_ops = &locks;
	guest_bus.algo = &algo;
	strscpy(guest_bus.name, "UF virtual optical bus", sizeof(guest_bus.name));
	err = guest_bus_register();
	if (!err)
		err = guest_client_init();
	if (err)
		pr_err("Guest status setup failed %d after %u refusals, %u releases\n",
		       err, status_lab.refused, status_lab.releases);
	return err;
}

/* Independent virtual inputs. The measured raw levels in this fixture
 * have no relationship to an actual board or to the alarm deltas. */
static int guest_receiver_sense(void *ctx, struct uf_receiver_feedback *s)
{
	if (ctx != &receiver)
		return -EINVAL;
	*s = (struct uf_receiver_feedback){
		.reference = lane.supply, .locked = lane.locked && !line.lose_clock,
		.signal = line.active, .alarm_clear = eu.ready, .inhibited = line.held,
	};
	if (receiver.at && ++receiver.senses == receiver.at) {
		switch (receiver.bad) {
		case 1: s->reference = 0; break;
		case 2: s->locked = 0; break;
		case 3: s->signal = 0; break;
		case 4: s->alarm_clear = 0; break;
		case 5: s->inhibited ^= 1; break;
		case 6: return -ENXIO;
		case 7: return 1;
		default: return -EINVAL;
		}
	}
	return 0;
}

static int qualify(struct uf_controller *c)
{
	static const struct uf_receiver_profile profile = {
		.qualified = 1, .los_online = 0, .interval_ns = 5ULL * NSEC_PER_SEC,
		.ctx = &receiver, .sense = guest_receiver_sense,
	};

	if (lane.fault == 13 && c->io.running)
		atomic64_set(&c->io.supervision_end_ns, 1);
	if (c != ctl || !lane.prepared)
		return -ENOLINK;
	return uf_receiver_qualify(c, &profile);
}

static int hold_line(struct uf_controller *c, const struct uf_activation *prev,
		     const struct uf_activation *next)
{
	bool popup = prev->phase == UF_POPUP;

	if (line.held != (prev->phase == UF_STANDBY || popup) || !line.active || !c->io.staged ||
	    (popup ? (next->phase != UF_RANGING && next->phase != UF_OPERATION) :
	     next->phase != prev->phase + 1 &&
	     (next->phase != prev->phase || prev->extended || !next->extended)) ||
	    line.state != ((prev->id << 8) | prev->phase) ||
	    (next->phase == UF_SERIAL && next->pre_delay != 7) ||
	    (next->phase >= UF_RANGING && ((!popup && !prev->requested) || next->id != 42)) ||
	    (next->phase == UF_OPERATION && next->eqd_bits != 0x12345))
		return -EPROTO;
	if (next->phase == UF_OPERATION && line.expire == TO1_O5_HOLD)
		c->gtc.expires = 1;
	return uf_gpio_assert_inhibit(&guest_gpio_supply);
}

static int resume_line(struct uf_controller *c)
{
	if (!line.held || line.state != ((c->state.id << 8) | c->state.phase) ||
	    line.upstream != (c->state.id << 8) || c->gtc.operational ||
	    (line.commit_fault == 5 && c->state.phase == UF_RANGING))
		return -EPROTO;
	/* 12 bytes, 4 of guard and 3 of delimiter. The delay carries 290
	 * bits of response time per 128, less 128 below the frame. */
	if (mac_burst.delay != (c->state.phase == UF_OPERATION ? 0x0001b445 : 0x00009800) ||
	    (!c->state.extended && (mac_burst.setup != 0x80c || mac_burst.byte[0] != 0xaa ||
				    mac_burst.byte[4] != 0xff || mac_burst.byte[5] != 0 ||
				    mac_burst.byte[9] != 0xb6 || mac_burst.byte[10] != 0xab ||
				    mac_burst.byte[11] != 0x31)))
		return -EPROTO;
	line.held = false;
	if (c->state.phase == UF_OPERATION) {
		if (line.expire == TO1_O5_RESUME)
			c->gtc.expires = 1;
	}
	line.steps++;
	return 0;
}

static void halt_line(struct uf_controller *c);
#include "guest_board.h"

/* A stopped session gives up its queues after the light, not before. */
static void guest_dark_order(void)
{
	if (!ctl->gtc.automatic || !ctl->gtc.fault)
		return;
	dark_order.stops++;
	dark_order.late += !line.held;
}

static void halt_line(struct uf_controller *c)
{
	int rc, expected;

	if (board_lab.halt) {
		board_lab.halt(c);
		board_lab.halts++;
		rc = guest_board.dma_error;
	} else {
		uf_trx_halt(&guest_trx);
		rc = uf_rx2_halt(&guest_rx2, c);
	}
	if (guest_signal.next == SIG_HELD)
		guest_signal_step(SIG_HELD, line.held);
	/* An injected fault must fail exactly here, and nothing else may. */
	switch (opening.fault) {
	case LIVE_TX_SENSE: case LIVE_TX_DRAIN: expected = -ETIMEDOUT; break;
	case LIVE_TX_CLOSING: expected = -ENXIO; break;
	case GATE_CLOSED: expected = -EIO; break;
	default: expected = pon.hold ? -ETIMEDOUT : line.halt_error; break;
	}
	/* A stream that did not come to rest stays closing. A ring that does
	 * not match its record leaves the gate uncertain. */
	if (rc != expected || guest_open() ||
	    guest_gate.uncertain != (expected == -EIO || expected == -ESTALE) ||
	    guest_rx2.tx.closing != (expected == -ENXIO || expected == -ETIMEDOUT)) {
		pr_err("Guest halt returned %d, expected %d\n", rc, expected);
		gate_lab.bad++;
	}
	gate_lab.changed = false;
	/* The controller has already stopped shared IRQ dispatch. */
	rx_hw.status &= ~GUEST_MGMT;
	hw.managing = false;
	line.stops++;
}

/* Synthetic credential and scheduler, only in the diskless guest. */
static unsigned int registration_batches;
static u64 registration_epoch;

static int guest_registration(void *ctx, u64 epoch, unsigned int id, u8 data[10])
{
	if (ctx != ctl || !line.active || !ctl->io.running || id != 42 ||
	    ctl->gtc.epoch != epoch || ctl->state.phase != UF_OPERATION || head)
		return -EPROTO;
	memcpy(data, "LAB-ONLY-1", 10);
	return 10;
}

static int guest_password_batch(void *ctx, u64 epoch, const struct uf_ploam_words *reply,
				unsigned int count)
{
	static const unsigned int expected[] = { 0x2a02, 0x4c41, 0x422d, 0x4f4e, 0x4c59, 0x2d31 };

	if (ctx != ctl || !line.active || !ctl->io.running || epoch != ctl->gtc.epoch ||
	    ctl->state.phase != UF_OPERATION || count != 3 || epoch <= registration_epoch ||
	    memcmp(expected, reply->data, sizeof(expected)))
		return -EPROTO;
	registration_epoch = epoch;
	registration_batches++;
	return 0;
}

/* No IRQ request, retry, new epoch or restaging on a stale calibration. */
static int test_prestart(const struct uf_scheduler *ops, u64 session)
{
	unsigned int stops = line.stops, i;
	u64 epoch = ctl->gtc.epoch;

	for (i = 0; i <= 12; i++) {
		if (ctl->attach(ctl, gmac, ops) || !line.held || eu.samples != 8 ||
		    ctl->io.monitor.stage || ctl->io.monitor.abort_stage)
			return -EPROTO;
		eu.ready = true;
		if (i) {
			int expected = i <= 8 ? -ENXIO : i == 9 ? -EIO : i == 12 ? -EINVAL : -EBUSY;

			if (i <= 8)
				eu.bus_error = 8 + i;
			else if (i == 9)
				eu.bank[UF_EU_A0][0] ^= 1;
			else if (i == 10)
				line.held = false;
			else if (i == 11)
				line.gate = 1;
			else
				line.polarity = 1;
			if (ctl->start(ctl, session) != expected ||
			    (i <= 8 && eu.samples != 8 + i) ||
			    (i == 9 && (eu.samples != 12 || eu.reads != 9)) ||
			    (i >= 10 && eu.samples != 8) || lane.supply || lane.prepared ||
			    line.gate != (i == 11) || line.polarity != (i == 12) ||
			    ctl->start(ctl, session) != -ENODEV || ctl->io.monitor.inhibited)
				return -EPROTO;
			eu.bus_error = 0;
			line.gate = line.polarity = 0;
		}
		ctl->detach(ctl);
		if (line.stops != stops + i + 1 || !line.held || eu.ready ||
		    eu.writes != UF_EU_PARTS || memchr_inv(eu.bank, 0, sizeof(eu.bank)) ||
		    ctl->gtc.epoch != epoch || ctl->io.running || ctl->io.requested ||
		    ctl->io.routed || line.gate || ctl->io.monitor.inhibited)
			return -EPROTO;
	}
	return 0;
}

/* Exercise the real delayed work while no IRQ exists. Force expiration
 * under RTNL instead of depending on the guest clock speed. */
static int startup_faults(const struct uf_scheduler *ops, u64 session)
{
	static const enum uf_trip reasons[] = {
		UF_TRIP_TIMEOUT, UF_TRIP_SUPPLY, UF_TRIP_INHIBIT,
		UF_TRIP_TIMEOUT, UF_TRIP_TIMEOUT, UF_TRIP_TIMEOUT,
	};
	unsigned int i, j, stops = line.stops, trips = ctl->io.trips;
	u64 epoch = ctl->gtc.epoch;

	for (i = 0; i < ARRAY_SIZE(reasons); i++) {
		int err;

		eu.expire_at = i == 4 ? 2 : i == 5 ? 10 : 0;
		err = ctl->attach(ctl, gmac, ops);
		if (i == 4) {
			if (err != -ETIMEDOUT || eu.samples != 2 || eu.writes ||
			    ctl->net.conduit || ctl->io.watching)
				return -EPROTO;
		} else {
			if (err || !ctl->io.watching || !ctl->io.start_deadline_ns ||
			    !lane.supply || !line.held || eu.samples != 8)
				return -EPROTO;
			eu.ready = true;
			if (i == 0 || i == 3)
				ctl->io.start_deadline_ns = 1;
			if (i == 1)
				lane.fault = 2;
			if (i == 2)
				line.held = false;
			if (i < 3) {
				for (j = 0; j < 8 && ctl->io.monitor.inhibited; j++) {
					rtnl_unlock();
					flush_delayed_work(&ctl->io.timer);
					rtnl_lock();
				}
			} else if (ctl->start(ctl, session) != -ETIMEDOUT) {
				return -EPROTO;
			}
			if (eu.samples != (i == 5 ? 10 : 8))
				return -EPROTO;
		}
		lane.fault = eu.expire_at = 0;
		if (ctl->io.last_trip != reasons[i] || ctl->io.trips != trips + i + 1 ||
		    ctl->io.trip_phase || lane.supply || lane.prepared || !line.held ||
		    ctl->io.monitor.inhibited || ctl->io.start_deadline_ns || ctl->io.power_fault ||
		    ctl->io.running || ctl->io.requested || ctl->io.routed || line.gate ||
		    ctl->gtc.epoch != epoch || ctl->start(ctl, session) != -ENODEV ||
		    memchr_inv(eu.bank, 0, sizeof(eu.bank)))
			return -EPROTO;
		ctl->detach(ctl);
		if (ctl->io.watching || delayed_work_pending(&ctl->io.timer) ||
		    line.stops != stops + i + 1)
			return -EPROTO;
	}
	return 0;
}

/* Each error occurs after a successful inhibited MAC reset. No epoch or
 * IRQ is allowed to escape, and the image must not be staged twice. */
static int postreset_faults(const struct uf_scheduler *ops, u64 session)
{
	u64 epoch = ctl->gtc.epoch;
	unsigned int trips = ctl->io.trips, stops = line.stops, i;
	unsigned int writes = vsw.writes;
	bool active = line.active;

	for (i = 0; i < 24; i++) {
		enum uf_trip reason = UF_TRIP_PROFILE;
		int err, expected = -EIO;

		if (ctl->attach(ctl, gmac, ops) || !line.held || eu.samples != 8)
			return -EPROTO;
		eu.ready = true;
		if (i < UF_EU_PARTS) {
			lane.fault = 8 + i;
		} else if (i < 12) {
			eu.bus_error = 17 + i - UF_EU_PARTS;
			expected = -ENXIO;
		} else if (i == 12) {
			lane.fault = 12;
			reason = UF_TRIP_ISOLATION;
			expected = -EACCES;
		} else if (i == 13) {
			eu.expire_at = 24;
			reason = UF_TRIP_TIMEOUT;
			expected = -ETIMEDOUT;
		} else if (i == 14) {
			eu.trip = 24;
			expected = -EBUSY;
		} else {
			lane.fault = i;
			if (i <= 21) {
				reason = UF_TRIP_ISOLATION;
				expected = i == 21 ? -EIO : -EACCES;
			} else if (i == 22) {
				reason = UF_TRIP_TIMEOUT;
				expected = -ETIMEDOUT;
			} else {
				line.active = true;
				reason = UF_TRIP_IRQ;
				expected = -EINVAL;
			}
		}
		err = ctl->start(ctl, session);
		line.active = active;
		isolation[2] &= ~BIT(5);
		if (err != expected || ctl->io.last_trip != reason || vsw.writes != writes ||
		    (i == 20 && (vsw.rows[4095] != BIT(5) || ctl->net.bank.cursor != 4095)) ||
		    ((i == 21 || i == 22) && ctl->net.bank.cursor != 2048) ||
		    (i == 23 && !line.polarity) ||
		    (eu.bus_error && eu.samples != eu.bus_error) || (i >= 13 && eu.samples != 24) ||
		    ctl->io.trips != trips + i + 1 || ctl->io.trip_phase || lane.writes != 3 ||
		    lane.supply || lane.prepared || !line.held || eu.ready || ctl->io.running ||
		    ctl->io.requested || ctl->io.routed || line.gate || ctl->gtc.epoch != epoch ||
		    atomic64_read(&ctl->io.supervision_end_ns) || eu.writes != UF_EU_PARTS ||
		    memchr_inv(eu.bank, 0, sizeof(eu.bank)) || line.stops != stops + i + 1) {
			pr_crit("postreset fault %u returned %d, cause %u, samples %u, VLAN %u, trips %u\n",
				i, err, ctl->io.last_trip, eu.samples, ctl->net.bank.cursor, ctl->io.trips);
			return -EPROTO;
		}
		vsw.port_fault = vsw.fail = line.polarity = 0;
		vsw.rows[4095] = vsw.lan[4095];
		lane.fault = eu.bus_error = eu.expire_at = eu.trip = 0;
		ctl->detach(ctl);
	}
	return 0;
}

/* Expire each owner cutoff independently of the controller's global
 * startup timer. No implicit release or reset retry on failure. */
static int lane_deadline_faults(const struct uf_scheduler *ops, u64 session)
{
	static const unsigned int writes[] = { 0, 0, 1, 2, 3 };
	unsigned int stops = line.stops, trips = ctl->io.trips, i;
	u64 epoch = ctl->gtc.epoch;

	BUILD_BUG_ON(ARRAY_SIZE(writes) != ARRAY_SIZE(guest_phase_end));
	for (i = 0; i < ARRAY_SIZE(writes); i++) {
		int err;

		if (ctl->attach(ctl, gmac, ops) || !line.held || eu.samples != 8)
			return -EPROTO;
		eu.ready = true;
		lane.expire = UF_WAIT_MODE + i;
		err = ctl->start(ctl, session);
		lane.expire = UF_IDLE;
		if (err != -ETIMEDOUT || !lane.expired || lane.writes != writes[i] ||
		    lane.reset != (i == 3 ? UF_SOFT_RST : 0) || ctl->io.last_trip != UF_TRIP_LANE ||
		    ctl->io.trips != trips + i + 1 || ctl->io.trip_phase || ctl->io.power_fault ||
		    !line.held || line.stops != stops + i + 1 || lane.supply || lane.prepared ||
		    eu.ready || ctl->io.monitor.inhibited || ctl->gtc.epoch != epoch ||
		    ctl->io.running || ctl->io.requested || ctl->io.routed || line.gate ||
		    ctl->start(ctl, session) != -ENODEV || lane.writes != writes[i]) {
			pr_crit("lane deadline %u returned %d, writes %u, cause %u\n",
				i, err, lane.writes, ctl->io.last_trip);
			return -EPROTO;
		}
		ctl->detach(ctl);
	}
	return 0;
}

static unsigned int lane_rejected[5];

static int lane_interlock_faults(const struct uf_scheduler *ops, u64 session)
{
	static const enum uf_reset_effect effects[] = {
		UF_UNTOUCHED, UF_ASSERT_UNCERTAIN, UF_RELEASE_UNCERTAIN,
		UF_COMPLETION_SEEN, UF_COMPLETION_SEEN,
	};
	static const enum uf_trip causes[] = {
		UF_TRIP_LANE, UF_TRIP_LANE, UF_TRIP_LANE, UF_TRIP_SUPPLY,
		UF_TRIP_INHIBIT, UF_TRIP_TIMEOUT, UF_TRIP_LANE, UF_TRIP_LANE,
	};
	static const int errors[] = {
		-EPERM, -EPERM, -EPERM, -ENOLINK, -EBUSY, -ETIMEDOUT, -EIO, -ENOLINK,
	};
	unsigned int i, j;
	u64 epoch = ctl->gtc.epoch;

	for (i = 0; i < ARRAY_SIZE(effects); i++) {
		for (j = i == 4 ? 7 : 0; j < (i == 4 ? 8 : 7); j++) {
			unsigned int stops = line.stops, trips = ctl->io.trips;
			unsigned int writes = min(i + 1, 3U);
			int err;

			if (ctl->attach(ctl, gmac, ops) || !line.held || eu.samples != 8)
				return -EPROTO;
			eu.ready = true;
			lane.stage = i == 4 ? 0 : i + 1;
			lane.inject = j + 1;
			err = ctl->start(ctl, session);
			lane.stage = lane.inject = 0;
			if (err != errors[j] || lane.fired != (i != 4) || lane.feedback ||
			    lane.writes != writes || lane.effect != effects[i] ||
			    lane.clock_effect != (i ? UF_CLOCK_RELEASED : UF_CLOCK_UNCERTAIN) ||
			    lane.reset != (i == 0 ? 0 : i == 1 ? UF_SOFT_RST : UF_RST_DONE) ||
			    lane.sampled != (i >= 3) || ctl->io.last_trip != causes[j] ||
			    ctl->io.trips != trips + 1 || ctl->io.trip_phase || ctl->io.power_fault ||
			    !line.held || line.stops != stops + 1 || lane.supply || lane.prepared ||
			    eu.ready || ctl->io.monitor.inhibited || ctl->gtc.epoch != epoch ||
			    ctl->io.running || ctl->io.requested || ctl->io.routed || line.gate ||
			    ctl->start(ctl, session) != -ENODEV || lane.writes != writes) {
				pr_crit("lane interlock %u/%u error %d cause %u writes %u clock %u reset %u\n",
					i, j, err, ctl->io.last_trip, lane.writes,
					lane.clock_effect, lane.effect);
				return -EPROTO;
			}
			ctl->detach(ctl);
			lane_rejected[i]++;
		}
	}
	return 0;
}

static int lane_summary(char *buf, const struct kernel_param *param)
{
	return sysfs_emit(buf, "laneguard=v1 clock=%u assert=%u release=%u final=%u state=%u\n",
			  lane_rejected[0], lane_rejected[1], lane_rejected[2],
			  lane_rejected[3], lane_rejected[4]);
}

static const struct kernel_param_ops lane_summary_ops = { .get = lane_summary };
module_param_cb(lane_guard, &lane_summary_ops, NULL, 0400);

/* Inject stale reservations after attach. No engine is running. The
 * refusal must leave those reservations with the previous owner. */
static int startup_busy(const struct uf_scheduler *ops, u64 session)
{
	unsigned int i, stops = line.stops, trips = ctl->io.trips;
	u64 epoch = ctl->gtc.epoch;

	for (i = 0; i < 7; i++) {
		int err, expected = !i ? -ENODEV : i == 4 ? -EAGAIN : -EBUSY;
		bool preserved;

		if (ctl->attach(ctl, gmac, ops) || !guest_empty() || guest_rx->owner ||
		    guest_poller.owner || guest_tx.omcc.owner || guest_tx.data.pon)
			return -EPROTO;
		eu.ready = true;
		lane.writes = 0;
		shared.reads = 0;
		switch (i) {
		case 0: guest_port.rx = NULL; break;
		case 1: guest_rx->owner = ctl; break;
		case 2: guest_poller.owner = ctl; break;
		case 3: guest_tx.data.pon = ctl->net.pon; break;
		case 4: guest_tx.data_pending = 1; break;
		case 5: guest_tx.omcc.owner = ctl; break;
		case 6: guest_tx.pending = 1; break;
		}
		/* Without its ring the gate cannot confirm a close, and with
		 * a descriptor in flight the stream is not at rest. */
		line.halt_error = !i ? -ESTALE : i == 6 ? -ETIMEDOUT : 0;
		err = ctl->start(ctl, session);
		line.halt_error = 0;
		preserved = guest_port.rx == (i ? guest_rx : NULL) &&
			guest_rx->owner == (i == 1 ? ctl : NULL) &&
			guest_poller.owner == (i == 2 ? ctl : NULL) &&
			guest_tx.data.pon == (i == 3 ? ctl->net.pon : NULL) &&
			guest_tx.data_pending == (i == 4) &&
			guest_tx.omcc.owner == (i == 5 ? ctl : NULL) &&
			guest_tx.pending == (i == 6);
		guest_port.rx = guest_rx;
		guest_rx->owner = guest_poller.owner = guest_tx.omcc.owner = NULL;
		guest_tx.data.pon = NULL;
		guest_tx.data_pending = guest_tx.pending = 0;
		if (uf_rx2_halt(&guest_rx2, ctl) || guest_rx2.tx.closing || guest_gate.uncertain)
			return -EPROTO;
		if (err != expected || !preserved || shared.reads != (i < 3 ? 0 : 16) ||
		    eu.samples != 16 || ctl->io.last_trip != UF_TRIP_DMA || ctl->io.trip_phase ||
		    ctl->io.trips != trips + i + 1 || line.stops != stops + i + 1 ||
		    !line.held || lane.supply || lane.writes || ctl->io.running || ctl->io.requested ||
		    ctl->io.power_fault || line.gate || ctl->gtc.epoch != epoch) {
			pr_crit("startup reservation %u returned %d, preserved %u\n", i, err, preserved);
			return -EPROTO;
		}
		ctl->detach(ctl);
	}
	return 0;
}

/* After attach, fail either read of each shared register before reset,
 * after it, and again after VLAN preflight. None may start an epoch. */
static int startup_dma_faults(const struct uf_scheduler *ops, u64 session)
{
	const unsigned int pass = 2 * UF_GMAC_FIELDS;
	unsigned int mode, i, trips = ctl->io.trips, stops = line.stops;
	unsigned int writes = vsw.writes;
	u64 epoch = ctl->gtc.epoch;
	bool active = line.active;

	BUILD_BUG_ON(UF_GMAC_FIELDS != 8);
	for (mode = 0; mode < 4; mode++) {
		for (i = 1; i <= 3 * pass; i++) {
			int err, expected = mode == 1 || mode == 2 ? -EIO : -ESTALE;

			if (ctl->attach(ctl, gmac, ops) || !line.held || eu.samples != 8)
				return -EPROTO;
			eu.ready = line.active = true;
			lane.writes = 0;
			shared.mode = mode;
			shared.reads = 0;
			shared.fault_at = i;
			err = ctl->start(ctl, session);
			shared.fault_at = 0;
			line.active = active;
			trips++;
			stops++;
			if (err != expected || shared.reads != i || ctl->io.last_trip != UF_TRIP_DMA ||
			    ctl->io.trips != trips || ctl->io.trip_phase || ctl->io.power_fault ||
			    line.stops != stops || lane.writes != (i <= pass ? 0 : 3) ||
			    eu.samples != (i <= pass ? 16 : 24) || eu.ready || lane.supply ||
			    !line.held || ctl->gtc.epoch != epoch || ctl->io.running || line.gate ||
			    ctl->io.requested || ctl->io.routed || ctl->io.monitor.inhibited ||
			    guest_poller.owner || guest_rx->owner || guest_tx.omcc.owner ||
			    guest_tx.data.pon || vsw.writes != writes || ctl->fabric.owned) {
				pr_crit("startup GMAC mode %u read %u returned %d after %u reads, cause %u\n",
					mode, i, err, shared.reads, ctl->io.last_trip);
				return -EPROTO;
			}
			ctl->detach(ctl);
		}
	}
	return 0;
}

/* Verify both device references, the bus lock and physical command counts
 * at every failure boundary. All devices in this test are virtual. */
static int guest_bus_checks(const struct uf_scheduler *ops, u64 session)
{
	struct i2c_client *client = guest_target.status_client;
	struct i2c_client *wrong;
	unsigned int adapter_refs, client_refs, i;
	u64 epoch = ctl->gtc.epoch;

	wrong = i2c_new_dummy_device(&guest_bus, 0x54);
	if (IS_ERR(wrong))
		return PTR_ERR(wrong);
	guest_target.status_client = wrong;
	i = lane.enables;
	if (ctl->attach(ctl, gmac, ops) != -ENODEV || lane.enables != i)
		goto bad_client;
	get_device(&wrong->dev);
	i2c_unregister_device(wrong);
	if (ctl->attach(ctl, gmac, ops) != -ENODEV || lane.enables != i) {
		guest_target.status_client = client;
		put_device(&wrong->dev);
		return -EPROTO;
	}
	guest_target.status_client = client;
	put_device(&wrong->dev);
	adapter_refs = kref_read(&guest_bus.dev.kobj.kref);
	client_refs = kref_read(&client->dev.kobj.kref);
	for (i = 0; i < 37; i++) {
		unsigned int enables = lane.enables, stops = line.stops, aborts = eu.aborts;
		unsigned int trips = ctl->io.trips;
		bool powered = i >= 3;
		int err, expected = i < 2 ? -ENODEV : i < 9 ? -EBUSY : -EIO;

		eu.attempts = eu.unlocks = eu.samples = 0;
		guest_target.status_bus = i == 0 ? &guest_bus : NULL;
		eu.unsupported = i == 1;
		eu.busy_at = i >= 2 && i < 9 ? i - 1 : 0;
		eu.miscount = i >= 9 && i < 13 ? i - 8 : 0;
		eu.positive = i >= 13 ? i - 12 : 0;
		err = ctl->attach(ctl, gmac, ops);
		if (!err) {
			if (ctl->io.monitor.status_bus != &guest_bus ||
			    ctl->io.monitor.status_client != client ||
			    kref_read(&guest_bus.dev.kobj.kref) != adapter_refs + 1 ||
			    kref_read(&client->dev.kobj.kref) != client_refs + 1)
				return -EPROTO;
			eu.ready = true;
			err = ctl->start(ctl, session);
		}
		ctl->detach(ctl);
		if (err != expected || ctl->io.last_trip != UF_TRIP_PROFILE ||
		    ctl->io.trips != trips + 1 || ctl->io.power_fault ||
		    ctl->io.running || ctl->io.watching || ctl->io.requested || ctl->io.routed ||
		    ctl->io.monitor.status_bus || ctl->io.monitor.status_client || ctl->net.conduit ||
		    kref_read(&guest_bus.dev.kobj.kref) != adapter_refs ||
		    kref_read(&client->dev.kobj.kref) != client_refs ||
		    ctl->gtc.epoch != epoch || lane.enables != enables + powered ||
		    line.stops != stops + powered || lane.supply || lane.prepared || !line.held ||
		    eu.aborts != aborts + ((i >= 3 && i <= 4) || (i >= 9 && i <= 20)) ||
		    memchr_inv(eu.bank, 0, sizeof(eu.bank)) || eu.bad_unlock ||
		    mutex_is_locked(&guest_segment) || eu.unlocks + !!eu.busy_at != eu.attempts ||
		    (!powered && eu.samples) ||
		    (eu.busy_at && (eu.attempts != eu.busy_at ||
				     eu.samples != (i > 2 ? 4 * (i - 3) : 0))) ||
		    (eu.miscount && (eu.reads || eu.writes != eu.miscount || eu.samples != 4)) ||
		    (eu.positive && eu.samples != eu.positive)) {
			pr_crit("Guest optical check %u failed: errno %d, tries %u, unlocks %u, bytes %u\n",
				i, err, eu.attempts, eu.unlocks, eu.samples);
			return -EPROTO;
		}
	}
	eu.positive = 0;
	pr_info("Guest rejected four I2C bindings, seven busy segments, four short stages and 24 invalid SMBus completions.\n");
	return 0;

bad_client:
	guest_target.status_client = client;
	i2c_unregister_device(wrong);
	return -EPROTO;
}

static int guest_supply_timings(const struct uf_scheduler *ops)
{
	static const int errors[] = { -EBUSY, -ENOLINK, -ETIMEDOUT, -EPERM };
	static const enum uf_trip reasons[] = {
		UF_TRIP_INHIBIT, UF_TRIP_SUPPLY, UF_TRIP_TIMEOUT, UF_TRIP_INHIBIT,
	};
	unsigned int i, enables = lane.enables, stops = line.stops, trips = ctl->io.trips;

	for (i = 0; i < 3; i++) {
		struct uf_optics invalid = *ops->optics;
		struct uf_scheduler copy = *ops;

		copy.optics = &invalid;
		if (!i)
			invalid.settle_us = 0;
		else if (i == 1)
			invalid.shutdown_timeout_us = 0;
		else
			invalid.settle_us = invalid.startup_timeout_ms * USEC_PER_MSEC;
		if (ctl->attach(ctl, gmac, &copy) != -EINVAL || lane.supply ||
		    lane.enables != enables || line.stops != stops || ctl->io.trips != trips ||
		    ctl->io.watching || ctl->io.monitor.inhibited || ctl->net.conduit)
			return -EPROTO;
	}
	for (i = 0; i < ARRAY_SIZE(errors); i++) {
		int err;

		lane.timing_fault = i + 1;
		err = ctl->attach(ctl, gmac, ops);
		if (err != errors[i] || lane.timing_fault || lane.supply ||
		    lane.enables != enables + i || line.stops != stops + i ||
		    ctl->io.trips != trips + i + 1 || ctl->io.last_trip != reasons[i] ||
		    ctl->io.watching || ctl->net.conduit || ctl->io.monitor.inhibited ||
		    ctl->io.power_fault || ctl->io.hold_required || ctl->io.start_deadline_ns ||
		    eu.samples || eu.aborts || eu.writes || eu.reads ||
		    (i && (!line.held || lane.off_checks != 2))) {
			pr_err("Guest supply case %u err=%d trip=%d stops=%u checks=%u/%u\n",
			       i, err, ctl->io.last_trip, line.stops, lane.on_checks, lane.off_checks);
			return -EPROTO;
		}
		line.held = true;
	}
	pr_info("Guest rejected three invalid timing limits and four supply faults before calibration.\n");
	return 0;
}

static unsigned int dirty_rx[3];

/* Only the fixture owns these artificial changes. Every rejected probe
 * must leave the exact changed byte and the original reservation alone. */
static int guest_rx2_residue(enum guest_rx2_boundary stage, const struct uf_scheduler *ops)
{
	struct uf_gmac_omcc_rx *r = guest_rx;
	struct uf_gmac_rx_desc *end = &r->desc[r->count - 1];
	unsigned int i, writes = ring_lab.writes, acks = rx_hw.acks;
	unsigned int enables = lane.enables, transfers = status_lab.transfers;
	u8 *points[] = {
		(u8 *)&r->head, (u8 *)&r->held_revision, (u8 *)&r->gem,
		(u8 *)&r->desc[0].opts1, (u8 *)&end->addr, (u8 *)&end->opts2,
		(u8 *)&end->opts3 + sizeof(end->opts3) - 1,
		r->data, r->data + r->stride, r->data + r->count * r->stride - 1,
	};
	struct uf_scheduler request;
	int rc;

	ASSERT_RTNL();
	if (ops) {
		request = *ops;
		request.management = NULL;
	}
	for (i = 0; i < ARRAY_SIZE(points); i++) {
		if (*points[i] || !guest_rx_idle())
			return -EPROTO;
		*points[i] = 0x5a;
		if (stage == RX2_BIND)
			rc = uf_rx2_bind(&guest_rx2, ctl, gmac, &guest_gate, &guest_route);
		else if (stage == RX2_RELEASE)
			rc = uf_rx2_unbind(&guest_rx2, ctl);
		else if (stage == RX2_ATTACH && ops)
			rc = uf_rx2_attach(&guest_rx2, &guest_status, ctl, &guest_management, &request);
		else
			return -EINVAL;
		if (rc != -EBUSY || *points[i] != 0x5a || ring_lab.writes != writes ||
		    rx_hw.acks != acks || lane.enables != enables || status_lab.transfers != transfers ||
		    ctl->net.conduit || lane.supply || ctl->io.watching ||
		    (stage == RX2_BIND ? guest_rx2.owner || guest_source.map :
		     !uf_rx2_bound(&guest_rx2, ctl) || !guest_source.map)) {
			pr_err("Guest RX2 residual byte at stage %u case %u returned %d\n", stage, i, rc);
			return -EPROTO;
		}
		*points[i] = 0;
		dirty_rx[stage]++;
	}
	return 0;
}

static int guest_rx2_clean_summary(char *buf, const struct kernel_param *kp)
{
	if (dirty_rx[RX2_BIND] != 10 || dirty_rx[RX2_ATTACH] != 10 || dirty_rx[RX2_RELEASE] != 10 ||
	    rx2_lab.cold != 8 || rx2_lab.replaced != 18 || rx2_lab.reused != 2 ||
	    rx2_lab.data_stale != 15)
		return -EPROTO;
	return sysfs_emit(buf, "rxclean=v2 bind=%u attach=%u release=%u cold=%u replaced=%u reused=%u stale=%u\n",
			  dirty_rx[RX2_BIND], dirty_rx[RX2_ATTACH], dirty_rx[RX2_RELEASE],
			  rx2_lab.cold, rx2_lab.replaced, rx2_lab.reused, rx2_lab.data_stale);
}

static const struct kernel_param_ops guest_rx2_clean_ops = { .get = guest_rx2_clean_summary };
module_param_cb(rx_clean, &guest_rx2_clean_ops, NULL, 0400);

static int guest_sid_summary(char *buf, const struct kernel_param *kp)
{
	if (sid_bus.bad || sid_bus.enabled || sid_bus.refused != 11 || !sid_bus.opens ||
	    sid_bus.closes != sid_bus.opens || !sid_bus.shared || sid_bus.collisions != 1 ||
	    sid_bus.opens != tx_lab.opens || sid_bus.dropped != 1 || !sid_bus.inactive ||
	    sid_bus.shared + sid_bus.inactive != qhw.opens + qhw.closes + sid_bus.dropped ||
	    tx_lab.admitted || tx_lab.busy || qhw.valid != GUEST_VALID)
		return -EPROTO;
	return sysfs_emit(buf, "sidgate=v3 refused=%u conflicts=%u opens=%u closed=%u "
			  "shared=%u inactive=%u dropped=%u\n",
			  sid_bus.refused, sid_bus.collisions, sid_bus.opens, sid_bus.closes,
			  sid_bus.shared, sid_bus.inactive, sid_bus.dropped);
}

static const struct kernel_param_ops guest_sid_ops = { .get = guest_sid_summary };
module_param_cb(sid_gate, &guest_sid_ops, NULL, 0400);

/* Neither an intact I2C claim nor an intact GMAC alone permits the
 * controller to start preparing the optics. Exercise both sides before
 * the first successful automatic session. */
static int guest_attach_checks(const struct uf_scheduler *ops)
{
	struct uf_status_claim copy = guest_status;
	unsigned int i, enables = lane.enables, tx = status_lab.transfers;
	unsigned int writes = ring_lab.writes, acks = rx_hw.acks;
	u8 *original = guest_rx->data;
	int rc;

	ASSERT_RTNL();
	for (i = 0; i < 36; i++) {
		struct uf_scheduler request = *ops;
		struct uf_status_claim *status = &guest_status;
		int expect = i < 4 ? -EINVAL : -ESTALE;

		request.management = NULL;
		storage_lab.calls = shared.reads = 0;
		switch (i) {
		case 1: request.optics = NULL; break;
		case 2: request.management = ops->management; break;
		case 3: status = NULL; break;
		case 4: status = &copy; break;
		case 5: guest_status.owner = NULL; break;
		case 6: guest_status.target = NULL; break;
		case 7: guest_target.status_client = NULL; break;
		case 8: guest_source.pending = GUEST_LAN; break;
		case 9: guest_rx->data++; break;
		case 10: rx_hw.status = GUEST_MGMT | GUEST_LAN; expect = -EBUSY; break;
		case 11: rx_hw.masked = false; expect = -EBUSY; break;
		case 12: guest_rx->running = true; expect = -EIO; break;
		case 13: gate_lab.changed = true; break;
		case 14: gate_lab.config &= ~UF_GMAC_CONFIG_SPLIT; break;
		case 15: guest_status.profile.bus_hz = 125000; expect = -ENODEV; break;
		case 16 ... 19: storage_lab.at = i - 15; break;
		case 20 ... 35:
			shared.fault_at = i - 19;
			shared.mode = 1;
			expect = -EIO;
			break;
		}
		rc = uf_rx2_attach(&guest_rx2, status, ctl, &guest_management, i ? &request : NULL);
		if (rc != expect || guest_status.owner != (i == 5 ? NULL : copy.owner) ||
		    ctl->net.conduit || lane.enables != enables || lane.supply ||
		    ctl->io.watching || status_lab.transfers != tx || ring_lab.writes != writes ||
		    rx_hw.acks != acks || rx_hw.masked != (i != 11) ||
		    rx_hw.status != (i == 10 ? (GUEST_MGMT | GUEST_LAN) : 0) ||
		    (storage_lab.at && guest_rx->data != original + 1) ||
		    (shared.fault_at && shared.reads != shared.fault_at)) {
			pr_err("Guest combined RX2 and status preflight %u returned %d, expected %d\n",
			       i, rc, expect);
			return -EPROTO;
		}
		guest_status = copy;
		guest_target.status_client = guest_status.client;
		guest_source.pending = GUEST_MGMT;
		guest_rx->data = original;
		rx_hw.status = 0;
		rx_hw.masked = true;
		guest_rx->running = gate_lab.changed = false;
		gate_lab.config = LAB_GATE_CONFIG;
		storage_lab.at = shared.fault_at = shared.mode = 0;
		if (!uf_rx2_bound(&guest_rx2, ctl))
			return -EPROTO;
		rx2_lab.blocked++;
	}
	return 0;
}

#include "guest_data_feedback.h"

#include "guest_plan.h"

/* Only the synthetic device owns these methods. The scheduler, flush
 * order and GEM confirmations come from the optional board adapter. */
static int guest_data_claim(void *ctx, const struct uf_pon_service *s)
{
	int rc = guest_pin_data(ctx, s);

	if (!rc) {
		qhw.direct = true;
		/* With a plan the entry of the T-CONT outlives the service. */
		hw.planned = guest_provision.ready;
		data_status.phases = 0;
		qhw.claims++;
		gem_lab.pass = 0;
	}
	return rc;
}

static int guest_data_drop(void *ctx, const struct uf_pon_service *s)
{
	if (ctx != ctl || !qhw.direct || guest_unpin_data(s))
		return -EPROTO;
	qhw.direct = false;
	qhw.drops++;
	if (qhw.fail_at) {
		qhw.aborted++;
	} else {
		if (!hw.observations || gem_lab.pass != 2 || data_status.phases != 7)
			return -EPROTO;
		data_status.cycles++;
		qhw.observed++;
		qhw.releases++;
		hw.removals++;
	}
	return 0;
}

static int guest_data_gem(void *ctx, struct uf_encryption_sample *v, u64 *stamp)
{
	if (!qhw.direct)
		return -EPROTO;
	if (gem_lab.pass == 2)
		gem_lab.pass = 0;
	if (!gem_lab.pass)
		hw.observations++;
	return guest_gem_sense(ctx, v, stamp);
}

/* Exercise the real reserve method before the first actual reservation.
 * The test restores the original method before trying any input. */
static typeof(ctl->net.reserve) guest_board_reserve;

static int guest_try_reserve(void *ctx, const struct uf_pon_service *s, struct uf_table_lease *l)
{
	struct uf_table_lease sentinel = { .tcont_slot = 66, .traffic = 77 };
	struct uf_pon_service changed = *s;
	unsigned int writes = qhw.writes;
	int rc;

	ctl->net.reserve = guest_board_reserve;
	changed.gem ^= 1;
	if (ctl->net.reserve(ctx, &changed, &sentinel) != -ESTALE || qhw.claims)
		return -EPROTO;
	qhw.stale++;
	busy_reservations = 1;
	if (ctl->net.reserve(ctx, s, &sentinel) != -EAGAIN || qhw.claims || busy_reservations)
		return -EPROTO;
	qhw.busy++;
	qhw.fail_at = qhw.reads + 1;
	rc = ctl->net.reserve(ctx, s, &sentinel);
	qhw.fail_at = 0;
	if (rc != -ENXIO || qhw.writes != writes || hw.reserved || qhw.direct ||
	    ctl->net.bank.blocked || qhw.claims != 1 || qhw.drops != 1 || qhw.aborted != 1 ||
	    sentinel.map || sentinel.tcont_slot != 66 || sentinel.traffic != 77)
		return -EPROTO;
	return ctl->net.reserve(ctx, s, l);
}

static int guest_data_attach(const struct uf_scheduler *ops)
{
	struct uf_scheduler request = *ops;
	struct uf_data_feedback feedback = guest_data_feedback;
	struct uf_qmap_pair pairs[ARRAY_SIZE(guest_pairs)];
	struct uf_queue_route planned;
	struct uf_rx2_profile profile = {
		.policy = UF_QMAP_GPON_EXCLUSIVE, .lower = gmac, .map = table_map,
		.pairs = pairs, .count = ARRAY_SIZE(pairs), .claim = guest_data_claim,
		.drop = guest_data_drop, .observe = guest_qmap_observe, .receive = guest_qmap_receive,
		.gem = guest_data_gem, .interval_ns = 5ULL * NSEC_PER_SEC,
		.drain = { .poll_us = GUEST_DRAIN_US, .timeout_us = 5000000 },
	};
	unsigned int i, enables = lane.enables, writes = qhw.writes, tx = status_lab.transfers;
	int rc;

	request.reserve = NULL;
	request.publish = NULL;
	request.read_queues = NULL;
	request.read_encryption = NULL;
	request.quiesce = NULL;
	request.release = NULL;
	if (!qhw.invalid) {
		struct uf_queue_route routes[ARRAY_SIZE(guest_routes)];
		struct uf_scheduler conflict = request;

		memcpy(routes, guest_routes, sizeof(routes));
		memcpy(pairs, guest_pairs, sizeof(pairs));
		routes[2].layout.tcont_slot = 1;
		pairs[2].local_us = 7;
		conflict.routes = routes;
		rc = uf_rx2_attach_queues(&guest_rx2, &guest_status, ctl, &guest_management, &conflict, &profile);
		if (rc != -EACCES || ctl->net.conduit || ctl->io.watching || guest_rx2.data ||
		    lane.enables != enables || tx != status_lab.transfers || qhw.writes != writes)
			return -EPROTO;
		sid_bus.collisions++;
		for (i = 0; i < 24; i++) {
			struct uf_rx2_profile p = profile;
			struct uf_scheduler candidate = request;
			struct uf_rx2_service service = guest_management;
			int expected = i < 21 ? -EINVAL : -ESTALE;

			memcpy(pairs, guest_pairs, sizeof(pairs));
			switch (i) {
			case 0: p.policy = UF_QMAP_UNQUALIFIED; break;
			case 1: p.claim = NULL; break;
			case 2: p.drop = NULL; break;
			case 3: p.observe = NULL; break;
			case 4: p.receive = NULL; break;
			case 5: p.gem = NULL; break;
			case 6: p.interval_ns = 0; break;
			case 7: p.pairs = NULL; break;
			case 8: p.count--; break;
			case 9: pairs[2].local_us = 32; break;
			case 10: pairs[2].selector_ds = 4; break;
			case 11: pairs[1].parked_us++; break;
			case 12: pairs[1].parked_ds--; break;
			case 13: service.sid = 88; break;
			case 14: candidate.reserve = ops->reserve; break;
			case 15: candidate.publish = ops->publish; break;
			case 16: candidate.read_queues = ops->read_queues; break;
			case 17: candidate.read_encryption = ops->read_encryption; break;
			case 18: candidate.quiesce = ops->quiesce; break;
			case 19: candidate.release = ops->release; break;
			case 20: candidate.management = &guest_rx2_ops; break;
			case 21: p.map = NULL; break;
			case 22: p.lower = ctl->net.pon; break;
			case 23: p.map = guest_rx2.map; break;
			}
			rc = uf_rx2_attach_queues(&guest_rx2, &guest_status, ctl, &service, &candidate, &p);
			if (rc != expected || ctl->net.conduit || ctl->io.watching || guest_rx2.data ||
			    lane.supply || lane.enables != enables || tx != status_lab.transfers ||
			    qhw.writes != writes || qhw.claims || hw.reserved) {
				pr_err("Guest queue preflight %u returned %d, expected %d\n", i, rc, expected);
				return -EPROTO;
			}
			qhw.invalid++;
		}
		for (i = 0; i < 4; i++) {
			struct uf_rx2_profile p = profile;
			struct uf_data_feedback bad = guest_data_feedback;

			p.observe = NULL;
			p.receive = NULL;
			p.data_feedback = &bad;
			switch (i) {
			case 0: p.observe = guest_qmap_observe; break;
			case 1: bad.stage = NULL; break;
			case 2: bad.interval_ns = 0; break;
			case 3: p.receive = guest_qmap_receive; break;
			}
			rc = uf_rx2_attach_queues(&guest_rx2, &guest_status, ctl, &guest_management, &request, &p);
			if (rc != -EINVAL || guest_rx2.data || ctl->net.conduit || ctl->io.watching ||
			    lane.enables != enables || tx != status_lab.transfers || qhw.writes != writes ||
			    data_status.stages) {
				pr_err("Guest data profile %u returned %d\n", i, rc);
				return -EPROTO;
			}
			data_status.bad_profiles++;
		}
		for (i = 0; i < 5; i++) {
			static const struct uf_qmap_drain invalid[] = {
				{ 0, 10 }, { 1, 0 }, { 10, 20 }, { 11, 20 }, { ~0U, ~0U },
			};
			struct uf_rx2_profile p = profile;

			p.drain = invalid[i];
			rc = uf_rx2_attach_queues(&guest_rx2, &guest_status, ctl, &guest_management, &request, &p);
			if (rc != -EINVAL || guest_rx2.data || ctl->net.conduit || ctl->io.watching ||
			    lane.enables != enables || tx != status_lab.transfers || qhw.writes != writes)
				return -EPROTO;
			drain_lab.rejected++;
		}
		/* A drain longer than the supervision allows, and a missing
		 * encryption reader, which is refused only for its map. */
		for (i = 0; i < 2; i++) {
			struct uf_rx2_profile p = profile;

			if (i) {
				p.gem = NULL;
				p.interval_ns = 0;
				p.map = NULL;
			} else {
				p.drain.timeout_us = 300000000;
			}
			rc = uf_rx2_attach_queues(&guest_rx2, &guest_status, ctl, &guest_management, &request, &p);
			if (rc != (i ? -ESTALE : -EINVAL) || guest_rx2.data || ctl->net.conduit ||
			    ctl->io.watching || lane.enables != enables || tx != status_lab.transfers ||
			    qhw.writes != writes)
				return -EPROTO;
		}
	}
	memcpy(pairs, guest_pairs, sizeof(pairs));
	profile.observe = NULL;
	profile.receive = NULL;
	profile.data_feedback = &feedback;
	rc = rx2_lab.planned ? guest_plan_init(&request, &planned, &profile, pairs) : 0;
	if (!rc)
		rc = guest_board_attach(&request, &profile);
	memset(&planned, 0xff, sizeof(planned));
	if (rc)
		return rc;
	memset(pairs, 0xff, sizeof(pairs));
	memset(&feedback, 0, sizeof(feedback));
	if (!guest_rx2.data || ctl->routes == guest_routes || request.reserve ||
	    ctl->net.reserve == ops->reserve || ctl->net.publish == ops->publish ||
	    ctl->net.read_queues == ops->read_queues || ctl->net.read_encryption == ops->read_encryption ||
	    ctl->net.quiesce == ops->quiesce || ctl->net.release == ops->release)
		return -EPROTO;
	if (!qhw.claims) {
		guest_board_reserve = ctl->net.reserve;
		ctl->net.reserve = guest_try_reserve;
	}
	guest_board_quiesce = ctl->net.quiesce;
	ctl->net.quiesce = guest_observe_stopped;
	return 0;
}

/* Inject the previous registration only while IRQ and NAPI are excluded.
 * Stale calls must return before entering any sleepable board method.
 * Use the actual live service, with no generation mismatch to mask a bug. */
static int guest_data_previous_irq(const struct uf_pon_service *s)
{
	struct uf_gem_measurement stale = { .end_ns = 19 };
	struct uf_gmac_irq_ref live = guest_rx2.registration;
	struct uf_table_lease lease = { .traffic = 77 };
	struct uf_queue_sample queues = { .generation = 71 };
	struct uf_encryption_sample gem = { .generation = 72 };
	unsigned int reads = qhw.reads, writes = qhw.writes, samples = hw.observations;
	unsigned long flags;
	bool denied;

	ASSERT_RTNL();
	spin_lock_irqsave(&guest_poller.lock, flags);
	guest_rx2.registration = previous_irq;
	denied = ctl->net.reserve(ctl, s, &lease) == -ESTALE &&
		 uf_rx2_measure_gem(&guest_rx2, ctl, &stale) == -ESTALE && stale.end_ns == 19 &&
		 ctl->net.read_queues(ctl, &queues) == -ESTALE &&
		 ctl->net.read_encryption(ctl, &gem) == -ESTALE &&
		 ctl->net.publish(ctl, s) == -ESTALE && ctl->net.quiesce(ctl, s) == -ESTALE;
	guest_rx2.registration = live;
	spin_unlock_irqrestore(&guest_poller.lock, flags);
	if (!denied || lease.traffic != 77 || lease.map || queues.generation != 71 ||
	    gem.generation != 72 || qhw.reads != reads || qhw.writes != writes ||
	    hw.observations != samples || !hw.published || !qhw.direct ||
	    !uf_rx2_bound(&guest_rx2, ctl))
		return -EPROTO;
	rx2_lab.data_stale += 5;
	return 0;
}

static struct uf_gem_measurement guest_windows[3];
static unsigned int guest_window_count;

/* Export only the completed test record. A read here cannot touch the
 * controller, schedule a transaction or retrieve a previous grant. */
static int guest_window_summary(char *buf, const struct kernel_param *kp)
{
	unsigned int i;
	int n = 0;

	if (guest_window_count != ARRAY_SIZE(guest_windows) || qhw.direct ||
	    qhw.observed != guest_window_count)
		return -EPROTO;
	for (i = 0; i < guest_window_count; i++) {
		const struct uf_gem_measurement *m = &guest_windows[i];
		const struct uf_encryption_sample *v = &m->sample;

		n += sysfs_emit_at(buf, n, "gemwindow=v1 start=%llu first=%llu last=%llu end=%llu "
				   "epoch=%llu revision=%u generation=%u onu_id=%u alloc_id=%u "
				   "gem=%u sid_rx=%u sid_tx=%u encrypted=%u\n",
				   m->start_ns, m->first_ns, m->last_ns, m->end_ns,
				   v->epoch, v->revision, v->generation, v->onu_id, v->alloc,
				   v->gem, v->rx_sid, v->tx_sid, v->state == UF_ENCRYPTION_ACTIVE);
	}
	return n;
}

static const struct kernel_param_ops guest_window_ops = { .get = guest_window_summary };
module_param_cb(gem_windows, &guest_window_ops, NULL, 0400);

static int guest_data_active(void)
{
	struct uf_gem_measurement m;
	struct uf_pon_service s;
	unsigned int writes = qhw.writes;

	if (!qhw.direct || !hw.observations || ctl->net.resolve(ctl, ctl->state.serial.bytes, &s))
		return -EPROTO;
	if (guest_data_previous_irq(&s) || guest_data_sense_checks())
		return -EPROTO;
	if (guest_window_count >= ARRAY_SIZE(guest_windows) ||
	    uf_rx2_measure_gem(&guest_rx2, ctl, &m) ||
	    m.sample.generation != s.generation || m.sample.state != s.encryption ||
	    m.start_ns > m.first_ns || m.first_ns > m.last_ns || m.last_ns > m.end_ns)
		return -EPROTO;
	guest_windows[guest_window_count++] = m;
	if (uf_rx2_before_stop(&guest_port, &guest_rx2.registration) != -EBUSY ||
	    !uf_rx2_bound(&guest_rx2, ctl))
		return -EPROTO;
	stop_lab.attached++;
	s.generation--;
	if (ctl->net.quiesce(ctl, &s) != -ESTALE || ctl->net.publish(ctl, &s) != -ESTALE ||
	    uf_rx2_unbind(&guest_rx2, ctl) != -EBUSY || qhw.writes != writes || !hw.published)
		return -EPROTO;
	qhw.stale += 2;
	return 0;
}

static int guest_data_summary(char *buf, const struct kernel_param *kp)
{
	if (qhw.invalid != 24 || qhw.stale != 7 || qhw.busy != 1 || qhw.aborted != 1 ||
	    qhw.claims != 4 || qhw.drops != 4 || qhw.observed != 3 || qhw.direct ||
	    hw.reserved || hw.published || !guest_qmap_clean() || ctl->net.bank.blocked ||
	    data_status.fault || data_status.bad_profiles != 4 || data_status.cycles != 3 ||
	    data_status.queue_faults != 48 || data_status.gem_faults != 48 ||
	    data_status.stopped != 45 || data_status.idle != 3 ||
	    data_status.live != 12 || data_status.lost != 36 || drain_lab.active ||
	    drain_lab.rejected != 5 || drain_lab.cycle != 3 || drain_lab.busy != 6 ||
	    drain_lab.idle != 7 || drain_lab.intervals != 10 || drain_lab.rebound != 1 ||
	    !guest_offers_refused || guest_offers_refused % 4)
		return -EPROTO;
	return sysfs_emit(buf, "queueowner=v1 invalid=24 stale=7 busy=1 aborted=1 claims=4 drops=4 gem=3\n"
			  "datafeedback=v3 profiles=%u queues=%u gem=%u cycles=%u "
			  "stopped=%u idle=%u live=%u lost=%u\n"
			  "queuedrain=v2 refused=%u cycles=%u busy=%u idle=%u waits=%u rebound=%u\n",
			  data_status.bad_profiles, data_status.queue_faults,
			  data_status.gem_faults, data_status.cycles, data_status.stopped,
			  data_status.idle, data_status.live, data_status.lost,
			  drain_lab.rejected, drain_lab.cycle, drain_lab.busy, drain_lab.idle,
			  drain_lab.intervals, drain_lab.rebound);
}

static const struct kernel_param_ops guest_data_ops = { .get = guest_data_summary };
module_param_cb(queue_owner, &guest_data_ops, NULL, 0400);

static int auto_begin(u64 session)
{
	static const struct uf_mib_profile profile = {
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "VM-TEST", .image = { { "TEST-A", 1, 1, 1 }, { "TEST-B", 0, 0, 1 } },
	};
	static const struct uf_queue_profile queue = { 0x8000, 0x8002, 0, 64 };
	static const struct uf_mib_profile other = {
		.present = 1, .unit = 255, .security = 1, .queues = 1, .version = "VM-TEST",
		.image = { { "TEST-A", 1, 1, 1 }, { "TEST-B", 0, 0, 1 } },
		.ethernet = 0x0101, .ethernet_type = 47, .queue = &queue,
	};
	struct uf_omcc_ops omcc;
	struct uf_optics optics = {
		.startup_timeout_ms = 300000, /* Guest clock allowance only. */
		.settle_us = 10, .shutdown_timeout_us = 300000000,
		.supervision_timeout_ms = 300000,
		.power = guest_power, .powered = guest_powered, .prepare_lane = guest_prepare_lane,
		.order = UF_TX_LSB_FIRST, .qualify = qualify, .hold = hold_line,
		.resume = resume_line, .halt = halt_line,
	};
	struct uf_scheduler hw_ops = {
		.routes = guest_routes, .route_count = ARRAY_SIZE(guest_routes), .read_queues = read_guest_queues,
		.data_timeout_ms = 300000,
		.optics = &optics, .management = &omcc, .inventory = &profile, .tcont = 0x8001, .apply = apply_assignment,
		.registration = { .load = guest_registration, .queue = guest_password_batch },
		.key_exchange = true,
		.map_path = map_path, .reserve = reserve_entries, .publish = start_entries,
		.read_encryption = read_guest_encryption,
		.quiesce = stop_entries, .release = release_entries,
	};
	int err;

	ctl->detach(ctl);
	guest_board_forget();
	if (!line.irq) {
		line.irq = irq_create_mapping(irq_domain, 0);
		if (!line.irq)
			return -EIO;
		ctl->switch_irq = line.irq;
		err = guest_status_bind();
		if (err)
			return err;
		err = guest_rx2_start();
		if (err) {
			pr_err("Guest GMAC RX2 binding failed %d at probe %u\n", err, rx2_lab.rejected);
			return err;
		}
		if (guest_raise(GUEST_LAN) || rx_hw.masks || rx_hw.acks)
			return -EPROTO;
	}
	err = uf_rx2_management(&guest_rx2, ctl, &guest_management, &guest_rx2_ops);
	if (err)
		return err;
	omcc = guest_rx2_ops;
	omcc.gate = gate_omcc;
	omcc.rx_pending = guest_pending;
	omcc.rx_mask = guest_mask;
	omcc.rx_ack = guest_ack;
	omcc.rx_state = guest_rx_state;
	omcc.rx_publish = guest_publish_rx;
	omcc.rx_readback = guest_readback_rx;
	omcc.rx_fenced = guest_fenced;
	if (ctl->io.power_fault) {
		optics.irq = line.irq;
		optics.calibration = &guest_target;
		return ctl->attach(ctl, gmac, &hw_ops);
	}
	if (ctl->start(ctl, session) != -ENODEV ||
	    ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	optics.irq = line.irq;
	if (line.gate || ctl->io.routed)
		return -EPROTO;
	ctl->switch_irq = line.irq;
	optics.startup_timeout_ms = 0;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL || lane.supply || ctl->io.watching)
		return -EPROTO;
	optics.startup_timeout_ms = 300000;
	/* Every subscriber queue belongs to a T-CONT that is not attached. */
	hw_ops.inventory = &other;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL || lane.supply || ctl->io.watching)
		return -EPROTO;
	hw_ops.inventory = &profile;
	optics.supervision_timeout_ms = 0;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL || lane.supply || ctl->io.watching)
		return -EPROTO;
	/* A pass can take as long as this limit. */
	optics.supervision_timeout_ms = 2 * jiffies_to_msecs(2);
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL || lane.supply || ctl->io.watching)
		return -EPROTO;
	optics.supervision_timeout_ms = 300000;
	optics.order = UF_TX_UNVERIFIED;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	optics.order = UF_TX_LSB_FIRST;
	omcc.sid = 128;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.sid = 64;
	omcc.rx_reason = 202;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_reason = UF_9607C_OMCI_REASON;
	omcc.completion_timeout_ms = 0;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.completion_timeout_ms = 300000;
	omcc.rx_timeout_ms = 0;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_timeout_ms = 300000;
	omcc.tx_dev = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.tx_dev = wan;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.tx_dev = gmac;
	omcc.rx_count = 0;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_count = UF_OMCC_DEPTH;
	omcc.rx_stride = 64;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EMSGSIZE)
		return -EPROTO;
	omcc.rx_stride = 2048;
	omcc.rx_shift = 4;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EBUSY)
		return -EPROTO;
	omcc.rx_shift = 2;
	guest_port.extended = false;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EOPNOTSUPP)
		return -EPROTO;
	guest_port.extended = true;
	omcc.rx_mask = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_mask = guest_mask;
	omcc.rx_ack = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_ack = guest_ack;
	omcc.rx_pending = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_pending = guest_pending;
	omcc.rx_fenced = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.rx_fenced = guest_fenced;
	omcc.rx_state = NULL;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL || lane.supply)
		return -EPROTO;
	omcc.rx_state = guest_rx_state;
	{
		struct uf_gmac_omcc_rx bad = *guest_rx;
		bool valid;

		guest_port.rx = &bad;
		bad.buffers = bad.base;
		valid = ctl->attach(ctl, gmac, &hw_ops) == -ERANGE;
		bad.buffers = U32_MAX - 63;
		valid = valid && ctl->attach(ctl, gmac, &hw_ops) == -ERANGE;
		bad = *guest_rx;
		bad.owner = ctl;
		valid = valid && ctl->attach(ctl, gmac, &hw_ops) == -ESTALE;
		guest_port.rx = guest_rx;
		if (!valid)
			return -EPROTO;
	}
	line.held = true;
	optics.calibration = &guest_target;
	if (!eu.aborts) {
		unsigned int stops = line.stops;

		if (guest_status_preflight(&hw_ops) || guest_attach_checks(&hw_ops) ||
		    guest_rx2_residue(RX2_ATTACH, &hw_ops))
			return -EPROTO;
		if (guest_return_checks() || guest_shared_checks(&hw_ops) || lane.supply || ctl->io.watching ||
		    line.stops != stops)
			return -EPROTO;
		pr_info("Guest rejected 64 shared GMAC read faults, a missing reader and seven DMA layout faults.\n");
		if (guest_supply_timings(&hw_ops))
			return -EPROTO;
		/* Other scenarios count stops relative to their own starting state. */
		line.stops = stops;

		/* Abort before staging, on reference loss, at all three writes,
		 * and after a positive lane poll with missing lock feedback. */
		for (lane.fault = 1; lane.fault <= 7; lane.fault++) {
			int expected = lane.fault == 3 || lane.fault == 7 ? -EPERM : -EIO;

			err = ctl->attach(ctl, gmac, &hw_ops);
			if (lane.fault >= 3 && !err) {
				eu.ready = true;
				err = ctl->start(ctl, session);
			}
			ctl->detach(ctl);
			if (err != expected || lane.supply || lane.prepared || line.gate ||
			    ctl->io.power_fault || !line.held || ctl->io.running ||
			    line.stops != stops + lane.fault ||
			    (lane.fault >= 4 && lane.fault <= 6 && lane.writes != lane.fault - 3))
				return -EPROTO;
		}
		lane.fault = 0;
		line.stops = stops;
		/* Drop the simulated inhibit during each of the two status passes.
		 * The next operation must halt, even after the last status byte.
		 */
		for (eu.trip = 1; eu.trip <= 8; eu.trip++) {
			if (ctl->attach(ctl, gmac, &hw_ops) != -EBUSY ||
			    eu.samples != eu.trip || eu.aborts != eu.trip ||
			    eu.writes != (eu.trip <= 4 ? 0 : UF_EU_PARTS) ||
			    memchr_inv(eu.bank, 0, sizeof(eu.bank)) ||
			    line.stops != stops + eu.trip || !line.held ||
			    ctl->net.conduit || ctl->start(ctl, session) != -ENODEV ||
			    ctl->io.running || line.gate || ctl->io.routed)
				return -EPROTO;
		}
		eu.trip = 0;
		eu.corrupt = true;
		if (ctl->attach(ctl, gmac, &hw_ops) != -EIO ||
		    eu.aborts != 9 || eu.reads != UF_EU_PARTS ||
		    memchr_inv(eu.bank, 0, sizeof(eu.bank)) ||
		    line.stops != stops + 9 || !line.held || ctl->net.conduit ||
		    ctl->start(ctl, session) != -ENODEV || ctl->io.running || line.gate)
			return -EPROTO;
		eu.corrupt = false;
		eu.drift = true;
		if (ctl->attach(ctl, gmac, &hw_ops) != -EIO ||
		    eu.aborts != 10 || eu.reads != 2 * UF_EU_PARTS ||
		    memchr_inv(eu.bank, 0, sizeof(eu.bank)) ||
		    line.stops != stops + 10 || !line.held || ctl->net.conduit ||
		    ctl->start(ctl, session) != -ENODEV || ctl->io.running || line.gate)
			return -EPROTO;
		eu.drift = false;
		if (guest_cal_faults(&hw_ops, session) ||
		    test_prestart(&hw_ops, session) || startup_faults(&hw_ops, session) ||
		    guest_bus_checks(&hw_ops, session) || postreset_faults(&hw_ops, session) ||
		    lane_deadline_faults(&hw_ops, session) || lane_interlock_faults(&hw_ops, session) ||
		    startup_busy(&hw_ops, session) || startup_dma_faults(&hw_ops, session))
			return -EPROTO;
		/* Keep the IRQ fault counters independent of the pre-attach halt. */
		line.stops = stops;
	}
	line.active = true;
	line.state = 0xff02;
	line.upstream = 0xff00;
	line.sn_writes = line.sn_words = line.steps = line.extras = 0;
	line.hold_checks = 0;
	line.lose_clock = false;
	ack_bus.status = 0;
	if (rx2_lab.direct) {
		/* No fault injection wrappers during the four recovery sessions. */
		hw_ops.management = NULL;
		err = rx2_lab.scheduler ? guest_data_attach(&hw_ops) :
			uf_rx2_attach(&guest_rx2, &guest_status, ctl, &guest_management, &hw_ops);
		if (!err && (hw_ops.management || ctl->omcc.ops.rx_pending != guest_rx2_ops.rx_pending ||
			     ctl->omcc.ops.rx_fenced != guest_rx2_ops.rx_fenced ||
			     ctl->omcc.ops.tx_dev != gmac || ctl->omcc.poller != &guest_poller ||
			     ctl->omcc.rx != guest_rx))
			return -EPROTO;
		if (!err)
			rx2_lab.attached++;
	} else {
		err = uf_status_attach(&guest_status, ctl, gmac, &hw_ops);
	}
	if (!err) {
		if (!status_lab.blocked && guest_status_busy())
			return -EPROTO;
		if (eu.reads != 2 * UF_EU_PARTS || !line.held || !guest_cal_banks())
			return -EPROTO;
		eu.ready = true;
	}
	if (!err && guest_attach_only)
		return 0;
	if (!err)
		err = ctl->start(ctl, session);
	if (!err && status_lab.blocked == 1 && guest_status_busy())
		return -EPROTO;
	if (!err && (ctl->start(ctl, session) != -EBUSY || !line.held || !lane.prepared ||
		     !ctl->io.watching || ctl->io.start_deadline_ns || ctl->io.trip_latched ||
		     !ctl->io.hold_required || eu.samples != 24 || !uf_supervision_current(ctl) ||
		     eu.reads != 6 * UF_EU_PARTS || eu.writes != UF_EU_PARTS || !guest_cal_banks()))
		err = -EPROTO;
	return err;
}

/* Seed one pending software slot, then exercise the actual failure path
 * with local IRQs off. The third case has no completion at all.
 */
static int omcc_faults(void)
{
	struct uf_omcc_queues *q = &ctl->queues;
	unsigned int i, stops = line.stops;

	line.commit_fault = 0;
	if (guest_full_stop())
		return -EPROTO;
	for (i = 0; i < 15; i++) {
		bool damaged = i == 4 || i == 5;
		unsigned long flags;
		u64 cookie;
		int err;

		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		spin_lock_irqsave(&q->lock, flags);
		q->accepting = true;
		q->epoch = ctl->gtc.epoch;
		q->rx_revision = ctl->gtc.revision;
		q->rx_timeout_ns = 300000ULL * NSEC_PER_MSEC;
		q->sid = 64;
		q->gem = 0x1ab;
		q->reason = UF_9607C_OMCI_REASON;
		q->tx_count = i < 4;
		cookie = ++q->last_cookie;
		q->tx[0].cookie = cookie;
		q->tx[0].epoch = ctl->gtc.epoch;
		q->tx[0].deadline_ns = i && i < 4 ? 1 : U64_MAX;
		if (i == 11) {
			q->rx_count = 1;
			q->rx[0].deadline_ns = 1;
		} else if (i == 12) {
			q->held_deadline_ns = 1;
		}
		spin_unlock_irqrestore(&q->lock, flags);
		if (i < 2) {
			err = guest_failed_completion(cookie, !i);
			if (err != (i ? -ETIMEDOUT : -EIO) || !ctl->io.running ||
			    ctl->complete_omcc(ctl, cookie, true) != err)
				return -EPROTO;
		} else if (i == 3) {
			u8 frame[UF_OMCI_SIZE] = { 0 };

			/* A fresh RX must see an expired TX before the timer runs. */
			local_irq_save(flags);
			err = ctl->enqueue_omcc(ctl, ctl->gtc.epoch, ctl->gtc.revision,
						&mgmt_rx, 0x1ab, frame, sizeof(frame));
			local_irq_restore(flags);
			if (err != -ETIMEDOUT || q->rx_count || q->failure != err ||
			    !ctl->io.running)
				return -EPROTO;
		} else if (i == 11) {
			/* Refuse the expired head even before a periodic check. */
			if (ctl->drain_omcc(ctl) != -ETIMEDOUT || q->rx_count != 1 ||
			    ctl->drain_omcc(ctl) != -ETIMEDOUT || q->stats.expired != 1)
				return -EPROTO;
		} else if ((i >= 4 && i <= 10) || i >= 13) {
			struct uf_gmac_omcc_rx *r = guest_rx;
			u8 frame[UF_OMCI_SIZE] = { 1 };

			/* A damaged ring must stay quarantined until halt fences it. */
			r->owner = ctl;
			r->epoch = q->epoch;
			r->gem = q->gem;
			guest_ring_arm();
			if (guest_supply(0, &mgmt_rx, frame))
				return -EPROTO;
			/* The ring has not run yet. Refuse a stale event without
			 * consuming it. */
			rx_hw.status = GUEST_MGMT;
			if (uf_omcc_start_irq(ctl) != -EBUSY || guest_poller.enabled ||
			    rx_hw.status != GUEST_MGMT || !rx_hw.masked)
				return -EPROTO;
			rx_hw.status = 0;
			if (uf_omcc_start_irq(ctl))
				return -EPROTO;
			/* These isolated poller tests inject a preexisting open
			 * stream without running the management assignment path. */
			/* Keep the supplied frame invisible during the initial poll. */
			r->desc->opts1 |= BIT(31);
			guest_ring_run(0);
			guest_gate.admitted = true;
			ctl->omcc.active = true;
			uf_omcc_rx_ready(ctl);
			if (guest_wait_poll(GUEST_ARMED))
				return -EPROTO;
			if (i == 4)
				r->desc->addr ^= 4;
			if (i == 5)
				r->desc->opts1 ^= BIT(30);
			if (i <= 8)
				r->desc->opts1 &= ~BIT(31);
			rx_hw.fault = i >= 13 ? i - 7 : i > 5 ? i - 5 : 0;
			if (guest_raise(GUEST_LAN | GUEST_MGMT) || guest_wait_poll(GUEST_ERROR) ||
			    q->failure != -EIO || q->rx_count || r->head ||
			    !!(r->desc->opts1 & BIT(31)) != (i > 8) || r->data[2] != 1)
				return -EPROTO;
			rx_hw.fault = 0;
		}
		rtnl_unlock();
		if (i == 2 || i == 12)
			flush_delayed_work(&ctl->io.timer);
		else
			flush_delayed_work(&q->drain);
		rtnl_lock();
		/* The hidden frame of the later cases now arrives late. A ring
		 * with a damaged descriptor stays out of service instead. */
		if (guest_rx->running && i > 8)
			WRITE_ONCE(guest_rx->desc->opts1, guest_rx->desc->opts1 & ~BIT(31));
		if (guest_rx->owner || guest_rx_idle() == damaged ||
		    (damaged && uf_gmac_omcc_rx_intact(guest_rx) >= 0) ||
		    guest_rx->running != ((i >= 4 && i <= 10) || i >= 13) ||
		    guest_full_stop() || !guest_rx_idle())
			return -EPROTO;
		if (guest_poller.owner || guest_poller.enabled || !rx_hw.masked ||
		    guest_raise(GUEST_LAN) || !line.held || ctl->io.running || !ctl->gtc.fault || q->failure ||
		    q->accepting || q->tx_count || q->rx_count || q->held_deadline_ns ||
		    q->rx_timeout_ns || q->rx_revision || !bitmap_empty(q->stale, UF_OMCC_MAX_RX) ||
		    q->stats.expired != (i < 11 ? 0 : min(i - 10, 2U)) || line.stops != stops + i + 1 ||
		    ctl->complete_omcc(ctl, cookie, true) != -ESTALE)
			return -EPROTO;
	}
	return 0;
}

#include "guest_activation.h"
#include "guest_keys.h"
#include "guest_oam.h"
#include "guest_cut.h"
#include "guest_session.h"
#include "guest_uplink.h"

/* Inject before arm, before publication and after readback. Once a slot
 * has been armed, a refusal must preserve its mapping until a new fence.
 * No IRQ is acknowledged by preparation, even when copper also fires. */
static int guest_rx_prepare_faults(void)
{
	unsigned int pass, mode, i, writes, acks = rx_hw.acks, masks = rx_hw.masks;
	int err, expected;

	ASSERT_RTNL();
	if (!guest_rx_idle() || rx_hw.status || !rx_hw.masked || guest_poller.owner)
		return -EPROTO;
	for (pass = 1; pass <= 3; pass++) {
		for (mode = 1; mode <= (pass == 1 ? 3 : 4); mode++) {
			writes = rx_prepare.published;
			rx_prepare.at = pass;
			rx_prepare.fault = mode;
			rx_prepare.reads = 0;
			err = uf_omcc_arm_rx(ctl);
			rx_prepare.at = 0;
			expected = mode == 1 ? -EBUSY : mode == 2 ? -ENXIO :
				   mode == 3 ? -EIO : -ESTALE;
			if (err != expected || rx_prepare.reads != pass ||
			    rx_prepare.published != writes + (pass == 3) ||
			    guest_poller.enabled || guest_poller.owner || !rx_hw.masked ||
			    rx_hw.status != (mode == 1 ? GUEST_MGMT : 0) ||
			    rx_hw.acks != acks || rx_hw.masks != masks)
				goto fail;
			if (mode == 1 && (guest_raise(GUEST_LAN) ||
			    rx_hw.status != GUEST_MGMT || rx_hw.acks != acks))
				goto fail;
			if (pass == 1) {
				if (!guest_rx_idle())
					goto fail;
			} else {
				rx_hw.masked = false;
				err = uf_omcc_retire_rx(ctl);
				rx_hw.masked = true;
				if (err != -EBUSY || guest_rx->owner != ctl ||
				    !(guest_rx->desc[0].opts1 & BIT(31)) ||
				    uf_omcc_arm_rx(ctl) != -EBUSY || uf_omcc_retire_rx(ctl) ||
				    !guest_rx_idle())
					goto fail;
			}
			if (rx_hw.status != (mode == 1 ? GUEST_MGMT : 0))
				goto fail;
			rx_hw.status = 0; /* Synthetic source owner resets the latch. */
		}
	}
	for (mode = 0; mode < 4; mode++) {
		for (i = 1; i <= 3 * 2 * UF_GMAC_FIELDS; i++) {
			pass = 1 + (i - 1) / (2 * UF_GMAC_FIELDS);
			writes = rx_prepare.published;
			shared.mode = mode;
			shared.reads = 0;
			shared.fault_at = i;
			err = uf_omcc_arm_rx(ctl);
			shared.fault_at = 0;
			expected = mode == 1 || mode == 2 ? -EIO : -ESTALE;
			if (err != expected || shared.reads != i ||
			    rx_prepare.published != writes + (pass == 3) ||
			    rx_hw.acks != acks || rx_hw.masks != masks || guest_poller.owner ||
			    (pass == 1 ? !guest_rx_idle() : guest_rx->owner != ctl) ||
			    uf_omcc_retire_rx(ctl) || !guest_rx_idle())
				goto fail;
		}
	}
	shared.mode = 0;
	return 0;
fail:
	pr_err("Guest RX preparation pass=%u mode=%u err=%d reads=%u published=%u\n",
	       pass, mode, err, shared.reads, rx_prepare.published - writes);
	return -EPROTO;
}

static int watchdog_faults(void)
{
	static const unsigned int losses[] = { 0, 0, 0, 1, 2, 3 };
	static const int fences[] = { -EBUSY, -EBUSY, -ENXIO, -EIO, -EBUSY, -EBUSY };
	unsigned int i;

	/* None of these sessions gets as far as enabling the ring. */
	if (guest_full_stop())
		return -EPROTO;

	/* A complete pass must renew the deadline. A late pass, including
	 * expiry inside qualify(), cannot recover an expired session. */
	for (i = 0; i < 2; i++) {
		s64 end;

		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		end = atomic64_read(&ctl->io.supervision_end_ns);
		guest_tick();
		if (!ctl->io.running || atomic64_read(&ctl->io.supervision_end_ns) <= end)
			return -EPROTO;
		if (i)
			lane.fault = 13;
		else
			atomic64_set(&ctl->io.supervision_end_ns, 1);
		guest_tick();
		lane.fault = 0;
		if (ctl->io.running || ctl->online || lane.supply || !line.held || line.gate ||
		    ctl->io.last_trip != UF_TRIP_WATCHDOG || ctl->io.trip_phase != UF_STANDBY ||
		    atomic64_read(&ctl->io.supervision_end_ns) || !guest_rx_idle())
			return -EPROTO;
	}
	for (i = 0; i < ARRAY_SIZE(losses); i++) {
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		/* An unconfirmed fence must leave the entire coherent allocation
		 * and the association intact, even if the NAPI poller has stopped. */
		ctl->omcc.service.epoch = ctl->gtc.epoch;
		if (!i && (guest_ring_faults() || guest_rx_prepare_faults()))
			return -EPROTO;
		layout_fault = i + 1;
		if (uf_omcc_arm_rx(ctl) != (i == 0 ? -ETIMEDOUT : i == 5 ? -ENXIO : -EIO) ||
		    uf_omcc_arm_rx(ctl) != -EBUSY)
			return -EPROTO;
		layout_fault = 0;
		guest_rx->data[0] = 0xad;
		guest_rx->desc[0].opts1 = BIT(31);
		if (!i && guest_rx2_retention())
			return -EPROTO;
		rx_hw.masked = false;
		if (uf_omcc_retire_rx(ctl) != -EBUSY || guest_rx->owner != ctl ||
		    guest_rx->data[0] != 0xad || guest_rx->desc[0].opts1 != BIT(31) ||
		    PTR_ERR(uf_gmac_port_prepare_rx(&guest_port, 8, 2048, 2, true)) != -EBUSY)
			return -EPROTO;
		rx_hw.masked = true;
		/* A poller that came back is seen without a second reading. */
		fence_lab.mode = i + 1;
		if (uf_omcc_retire_rx(ctl) != fences[i] ||
		    fence_lab.reads != (i == 1 || i >= 4 ? 1 : 2) || guest_rx->owner != ctl ||
		    guest_rx->data[0] != 0xad || guest_rx->desc[0].opts1 != BIT(31) ||
		    PTR_ERR(uf_gmac_port_prepare_rx(&guest_port, 8, 2048, 2, true)) != -EBUSY)
			return -EPROTO;
		fence_lab.mode = 0;
		fence_lab.retained++;
		/* Even a successful fence cannot overrule inconsistent hardware. */
		state_fault = STATE_GATE + i;
		if (uf_omcc_retire_rx(ctl) >= 0 || state_fault || guest_rx->owner != ctl ||
		    guest_rx->data[0] != 0xad || guest_rx->desc[0].opts1 != BIT(31) ||
		    PTR_ERR(uf_gmac_port_prepare_rx(&guest_port, 8, 2048, 2, true)) != -EBUSY)
			return -EPROTO;
		if (uf_omcc_retire_rx(ctl) || !guest_rx_idle())
			return -EPROTO;
		line.frame_override = true;
		ctl->io.last_frame = UF_FRAME_MASK;
		frame = 0;
		rtnl_unlock();
		flush_delayed_work(&ctl->io.timer);
		rtnl_lock();
		if (!ctl->io.running || ctl->io.last_frame)
			return -EPROTO;
		/* An OLT may start its counter again once. */
		if (i == 1) {
			frame = UF_FRAME_MASK;
			rtnl_unlock();
			flush_delayed_work(&ctl->io.timer);
			rtnl_lock();
			if (!ctl->io.running || !ctl->io.jumped)
				return -EPROTO;
		}
		/* Stuck counter, backwards counter, then LAN cross-connect. */
		frame = i == 0 ? 0 : i == 1 ? UF_FRAME_MASK - 1 : 42;
		if (i == 2)
			isolation[2] |= BIT(5);
		alarm_bits = losses[i];
		rtnl_unlock();
		flush_delayed_work(&ctl->io.timer);
		rtnl_lock();
		isolation[2] &= ~BIT(5);
		alarm_bits = 0;
		line.frame_override = false;
		if (ctl->io.running || !line.held || !ctl->gtc.fault || line.gate ||
		    ctl->io.trip_phase != UF_STANDBY ||
		    ctl->io.last_trip != (i < 2 ? UF_TRIP_FRAME :
					  i == 2 ? UF_TRIP_ISOLATION : UF_TRIP_SIGNAL) ||
		    ctl->online || !guest_rx_idle() || ctl->fabric.owned)
			return -EPROTO;
	}
	/* Independent supply feedback fails while the lane, O2 state and
	 * clock still agree. Nothing may touch SMBus after startup. */
	if (auto_begin(ctl->gtc.epoch + 1))
		return -EIO;
	lane.fault = 2;
	if (qualify(ctl))
		return -EPROTO;
	rtnl_unlock();
	flush_delayed_work(&ctl->io.timer);
	rtnl_lock();
	lane.fault = 0;
	if (ctl->io.running || lane.supply || !line.held || !ctl->gtc.fault ||
	    ctl->io.last_trip != UF_TRIP_SUPPLY || ctl->io.trip_phase != UF_STANDBY ||
	    eu.samples != 24 || ctl->online || ctl->fabric.owned || !guest_rx_idle())
		return -EPROTO;
	return 0;
}

static int irq_faults(void)
{
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 assigned[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	unsigned int i;

	if (!ack_fault_retired || line.stops != 1 || line.extras != 9 || !line.irq ||
	    guest_open() || ctl->omcc.active || management.sent != 15)
		return -EINVAL;
	line.testing = true;
	for (i = 1; i <= 13; i++) {
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		line.fail_at = i <= 8 ? i : 0;
		line.lose_clock = i == 12;
		if (i == 13)
			ctl->gtc.expires = 1;
		head = i <= 8 ? overhead : NULL;
		/* An alarm that is over counts if nobody looked for long. */
		if (i == 9)
			ctl->io.light_ns = 1;
		if (deliver(i == 9 ? 1 : 0x400, i == 10 ? 0x200 : i == 11 ? 0x100 : 0) ||
		    line.sn_writes != line.fail_at || head || line.mask || line.ds_mask ||
		    line.us_mask || line.gate || ctl->io.routed || !ctl->gtc.fault || ctl->io.running || ctl->io.staged ||
		    line.steps || line.stops != i + 1 || ack_bus.commits != 7 ||
		    ctl->drain(ctl, 1) != -ENOLINK)
			return -EPROTO;
	}
	for (i = 1; i <= 12; i++) {
		unsigned int stops;

		line.commit_fault = i;
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		stops = line.stops;
		head = overhead;
		if (deliver(0x400, 0) || !ctl->io.running || !ctl->io.staged ||
		    line.held || line.state != 0xff03 || line.steps != 1)
			return -EPROTO;
		head = assigned;
		if (i == 6 || i == 7) {
			/* Without the request of this phase the assignment
			 * waits. The next copy arrives with it. */
			if (deliver(i == 6 ? 0x400 : 0x600, 0) || head || !ctl->io.running ||
			    ctl->gtc.fault || ctl->state.phase != UF_SERIAL || line.held ||
			    line.steps != 1)
				return -EPROTO;
			head = assigned;
			if (deliver(i == 6 ? 0x500 : 0x700, 0) || head || !ctl->io.running ||
			    ctl->state.phase != UF_RANGING || line.steps != 2)
				return -EPROTO;
			continue;
		}
		/* 8..12 lose the inhibit at successive boundaries around the
		 * ID writes and the entry of the default Alloc-ID. */
		if (deliver(0x500, 0) || !line.held || ctl->io.running || !ctl->gtc.fault || ctl->gtc.operational ||
		    line.steps != 1 || line.stops != stops + 1 || line.mask || line.ds_mask ||
		    line.us_mask || line.gate || ctl->io.routed || ctl->io.staged || ctl->online)
			return -EPROTO;
		if (i >= 8 && (line.hold_checks != i - 7 ||
		    line.upstream != (i <= 9 ? 0xff00 : 0x2a00) ||
		    line.state != (i <= 11 ? 0xff03 : 0x2a04)))
			return -EPROTO;
		head = NULL;
	}
	line.commit_fault = 13;
	if (auto_begin(ctl->gtc.epoch + 1))
		return -EIO;
	i = line.stops;
	head = overhead;
	if (deliver(0x400, 0) || head || !line.held || ctl->io.running ||
	    !ctl->gtc.fault || ctl->io.staged || line.steps || line.sn_words != 3 ||
	    line.sn_writes != 4 || line.stops != i + 1 || ack_bus.status != 0x600)
		return -EPROTO;
	if (omcc_faults() || activation_faults() || route_faults() || preopen_faults() ||
	    key_exchange() || oam_reports() || olt_orders() || session_restarts()) {
		pr_err("Guest activation check failed at epoch %llu, O%u, TO1 %u, route %u, stops %u\n",
		       ctl->gtc.epoch, ctl->state.phase, ctl->io.to1_expired,
		       ctl->io.irq_faults, line.stops);
		return -EPROTO;
	}
	if (receiver_faults())
		return -EPROTO;
	return watchdog_faults();
}

/* Exercise a short Get and the longest legal extended PDU through
 * coherent RX, the software queue and streaming TX. A second identical
 * TCI must return the cached result. A damaged MIC must not post. */
static int guest_extended(void)
{
	u8 expected[] = {
		0xfe,0xdc,0x29,11,1,1,0,0,0,8,0,0x40,0,0,0,0,0,0xb4,0x32,0x70,0x18,0xe4 };
	struct uf_gmac_rx meta = mgmt_rx;
	unsigned int i, before = guest_kicks, schedulers = ctl->gtc.profile.schedulers;
	u8 *wire = kzalloc(UF_OMCI_MAX, GFP_KERNEL);
	int err = -EPROTO;

	if (!wire)
		return -ENOMEM;
	wire[0] = 0xfe;
	wire[2] = 0x49;
	wire[3] = 11;
	wire[4] = wire[5] = 1;
	wire[10] = 0x40;
	for (i = 0; i < 4; i++) {
		unsigned int len = i ? UF_OMCI_MAX : 16, crc;
		const u8 *r = management.reply.bytes;

		/* Change both the scheduler count and the trailing request byte
		 * on retry. The original response must still be sent verbatim. */
		if (i == 1) {
			wire[10] = expected[11] = 0x02;
			expected[17] = schedulers;
		} else if (i == 2) {
			ctl->gtc.profile.schedulers = schedulers ^ 1;
			wire[len - 5] ^= 1;
		}
		wire[1] = i ? 0xdd : 0xdc;
		uf_put16(wire + 8, len - 14);
		crc = uf_omci_crc_n(wire, len - 4);
		uf_put16(wire + len - 4, crc >> 16);
		uf_put16(wire + len - 2, crc);
		if (i == 3)
			wire[len - 1] ^= 1;
		meta.opts1 = 0x30000000 | len;
		if (guest_supply_len(guest_rx->head, &meta, wire, len) ||
		    guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_ARMED) || ctl->queues.rx_count != (i < 3) ||
		    ctl->drain_omcc(ctl) != (i == 3 ? -EAGAIN : 0))
			goto out;
		if (i == 3)
			break;
		if (management.reply.len != sizeof(expected) ||
		    (!i && memcmp(r, expected, sizeof(expected))) ||
		    uf_be16(r) != uf_be16(wire) || memcmp(r + 2, expected + 2, 16) ||
		    uf_omci_crc_n(r, 18) != ((u32)uf_be16(r+18) << 16 | uf_be16(r+20)) ||
		    guest_complete_len(management.cookie, r, sizeof(expected)))
			goto out;
	}
	if (management.extended == 3 && guest_kicks == before + 3 && guest_empty() &&
	    !ctl->queues.rx_count && !ctl->queues.tx_count)
		err = 0;
out:
	ctl->gtc.profile.schedulers = schedulers;
	kfree_sensitive(wire);
	return err;
}

/* Accept intact 48 and 52 byte frames. Damaged or cleared MICs and
 * frames trapped for a different reason must stay out of the queue. */
static int guest_framing(void)
{
	struct uf_omcc_queues *q = &ctl->queues;
	const u8 *r = management.reply.bytes;
	unsigned int i, before = guest_kicks;

	for (i = 0; i < 5; i++) {
		u8 wire[64] = { 0, 0x70 + i, 0x49, 10, 0, 2, 0, 0, 0x80 };
		unsigned int len = i == 1 ? UF_OMCI_SIZE + 4 : i == 3 ? sizeof(wire) : UF_OMCI_SIZE;
		struct uf_gmac_rx meta = mgmt_rx;
		u32 n = guest_rx->head;

		uf_omci_finish(wire);
		if (i == 4)
			memset(wire + 44, 0, 4);
		else if (i == 1)
			memset(wire + UF_OMCI_SIZE, 0xa5, 4);
		else if (i == 2)
			wire[47] ^= 1;
		meta.opts1 = 0x30000000 | len;
		if (i == 3)
			meta.opts2 = 0x9940000a;
		if (guest_supply_len(n, &meta, wire, len) || guest_raise(GUEST_MGMT) ||
		    guest_wait_poll(GUEST_ARMED) || guest_rx->head != (n + 1) % guest_rx->count ||
		    q->rx_count != (i < 2) || ctl->drain_omcc(ctl) != (i < 2 ? 0 : -EAGAIN)) {
			pr_err("Guest framing %u left %u frames, head %u\n", i, q->rx_count, guest_rx->head);
			return -EPROTO;
		}
		if (i < 2 && (r[1] != wire[1] || r[2] != 0x29 || r[8] ||
			      uf_omci_crc(r) != ((u32)uf_be16(r + 44) << 16 | uf_be16(r + 46)) ||
			      guest_complete(management.cookie, &management.reply)))
			return -EPROTO;
	}
	return guest_kicks == before + 2 && guest_empty() && !q->rx_count && !q->tx_count ? 0 : -EPROTO;
}

/* Two synthetic OLTs. One starts with Reset and one audits first.
 * Query both before and after provisioning on the actual OMCC path.
 */
static int discovery(unsigned int session, unsigned int revision)
{
	struct uf_omci_frame reply;
	u8 req[48] = { 0, 1, 0x49, 10, 0, 2, 0, 0, 0x80 };
	u8 *r = reply.bytes;
	unsigned int i;

	for (i = 0; i < 3; i++) {
		req[1] = revision * 10 + i;
		if (revision == 2) {
			if (!i && session == 1) {
				req[2] = 0x4f;
				req[8] = 0;
			} else if (i == 1) {
				req[2] = 0x4d;
				req[8] = 0;
			} else if (i == 2) {
				req[2] = 0x4e;
				req[9] = 3;
			}
		} else if (i) {
			req[2] = i == 1 ? 0x4d : 0x4e;
			req[8] = 0;
			req[9] = i == 1 ? 0 : 4;
		}
		uf_omci_finish(req);
		if (exchange_omci(session, revision, 0x1ab, req, sizeof(req), &reply) ||
		    uf_be16(r) != req[1] || r[2] != req[2] - 0x20 || ctl->gtc.revision != revision ||
		    uf_omci_crc(r) != (uf_be16(r + 44) << 16 | uf_be16(r + 46)))
			return -EPROTO;
		if (line.active && !i && revision == 2 &&
		    test_omcc_queues(session, revision, req, &reply))
			return -EPROTO;
		if (!i && (r[8] || (req[2] == 0x49 &&
				   (uf_be16(r + 9) != 0x8000 || r[11] != revision - 2))))
			return -EPROTO;
		if (i == 1 && uf_be16(r + 8) != (revision == 2 ? 4 : 5) + (line.active ? 6 : 0))
			return -EPROTO;
		if (i == 2 && (revision == 2 ?
		    (uf_be16(r + 8) != 262 || uf_be16(r + 10) != 0x8001 || uf_be16(r + 14) != 0x5ab) :
		    (uf_be16(r + 8) != 268 || uf_be16(r + 10) != 0x145 || uf_be16(r + 14) != 0x6bc)))
			return -EPROTO;
	}
	return 0;
}

/* A Set advances the service revision while seven new writes wait in
 * software and one is stalled in DMA. None may acquire the new revision.
 * Use an uncached TCI to distinguish these from a retry of the Set. */
static int provision_tcont(unsigned int session, const u8 *wire, struct uf_omci_frame *reply)
{
	struct uf_omcc_queues *q = &ctl->queues;
	u8 pending[UF_OMCI_SIZE];
	u32 i, start, stale;

	if (!line.active)
		return exchange_omci(session, 2, 0x1ab, wire, UF_OMCI_SIZE, reply);
	memcpy(pending, create, sizeof(pending));
	pending[1] = 11;
	uf_omci_finish(pending);
	for (i = 0; i < UF_OMCC_DEPTH; i++)
		if (guest_supply((guest_rx->head + i) % guest_rx->count, &mgmt_rx, i ? pending : wire))
			return -EPROTO;
	if (guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_ARMED) || q->rx_count != UF_OMCC_DEPTH)
		return -EPROTO;
	/* Leave a whole revolution behind the full queue. The later Creates
	 * would be valid under revision 3, but arrived during revision 2. */
	start = guest_rx->head;
	stale = q->stats.stale;
	for (i = 0; i < guest_rx->count; i++)
		if (guest_supply((start + i) % guest_rx->count, &mgmt_rx, pending))
			return -EPROTO;
	if (guest_raise(GUEST_MGMT) || guest_wait_poll(GUEST_WAIT) ||
	    guest_rx->held_revision != 2 || !q->held_deadline_ns || ctl->drain_omcc(ctl) ||
	    guest_wait_poll(GUEST_ARMED) || ctl->gtc.revision != 3 ||
	    guest_rx->head != start || q->stats.stale != stale + guest_rx->count ||
	    !bitmap_empty(q->stale, UF_OMCC_MAX_RX) || q->held_deadline_ns ||
	    guest_rx->held_revision || q->rx_count != UF_OMCC_DEPTH - 1)
		return -EPROTO;
	for (i = 1; i < UF_OMCC_DEPTH; i++)
		if (ctl->drain_omcc(ctl) != -ESTALE || q->stats.stale != stale + guest_rx->count + i)
			return -EPROTO;
	if (q->rx_count || q->tx_count != 1 || guest_complete(management.cookie, &management.reply))
		return -EPROTO;
	*reply = management.reply;
	/* A completion behind an empty slot precedes the next Create.
	 * Keep the gap open until the first fresh Get/Set at revision 4. */
	return guest_supply((guest_rx->head + 2) % guest_rx->count, &mgmt_rx, pending);
}

static int provision(unsigned int session)
{
	static const u16 omcc[] = { 0x2a0e, 0x011a, 0xb01e, 0x45ab, 0x9911, 0 };
	static const u16 assign[] = { 0x2a0a, 0x5ab0, 0x0100, 0, 0, 0 };
	/* Independent I.363.5 vectors from bit-reversed zlib CRC32. */
	static const u8 tcont[48] = { 0, 9, 0x48, 10, 1, 6, 0x80, 1, 0x80, 0, 5, 0xab,
		[43] = 40, 0x5e, 0x7d, 0xa3, 0xff };
	static const u8 set_reply[48] = { 0, 9, 0x28, 10, 1, 6, 0x80, 1,
		[43] = 40, 0x20, 0x2a, 0xfd, 0x5c };
	static const u8 create_reply[48] = { 0x80, 10, 0x24, 10, 1, 12, 1, 0x45,
		[43] = 40, 0x7d, 0, 0x56, 0xce };
	struct uf_omci_frame reply;
	unsigned int i;

	unsigned int old_acks = acks, old_maps = maps, old_reg = registration_batches;

	if (session == 1 && ack_faults())
		return -EIO;
	if (line.active) {
		static const u16 request[] = { 0x2a09, 0, 0, 0, 0, 0 };

		head = request;
		if (deliver(0x400, 0) || head || registration_batches != old_reg + 1 ||
		    ctl->gtc.fault || !ctl->gtc.operational || ctl->gtc.revision)
			return -EPROTO;
		pr_info("Guest O5 registration batch verified.\n");
	}
	/* Stated before the port exists, and applied when it does. */
	oam_early = line.active && session == 3;
	if (oam_early) {
		static const u16 encrypted[] = { 0x2a08, 0x031a, 0xb000, 0, 0, 0 };

		oam_bus_open();
		if (!oam_answered(encrypted) || ctl->omcc.active)
			return -EPROTO;
		key_bus.active = false;
	}
	for (i = 0; i < 3; i++) {
		head = i ? assign : omcc;
		if (line.active ? deliver(0x400, 0) || head : ctl->drain(ctl, 1) != 1)
			return -EIO;
		if (!ctl->gtc.operational || ctl->gtc.fault || ctl->online)
			return -ENOLINK;
	}
	oam_early = false;
	/* The inventory pins the counters of its 84 frames, so the odd ones
	 * follow it. */
	if (guest_mib.active)
		return acks == old_acks + 3 && session == ctl->gtc.epoch ?
		       guest_mib_run() ?: guest_framing() : -EPROTO;
	if (session > 2) {
		/* Reuse the original transaction IDs after loss. A cached
		 * success must never substitute for a fresh MIB operation. */
		if (acks != old_acks + 3 || ctl->gtc.revision != 2 ||
		    ctl->gtc.path.chosen || ctl->gtc.path.created || ctl->gtc.mib.sync ||
		    exchange_omci(session, 2, 0x1ab, tcont, sizeof(tcont), &reply) ||
		    memcmp(reply.bytes, set_reply, 48) ||
		    exchange_omci(session, 3, 0x1ab, create, sizeof(create), &reply) ||
		    memcmp(reply.bytes, create_reply, 48) || maps != old_maps + 2 ||
		    ctl->gtc.revision != 4 || ctl->gtc.mib.sync != 2)
			return -EPROTO;
		return 0;
	}
	if (line.active) {
		u8 damaged[48];

		memcpy(damaged, tcont, sizeof(damaged));
		damaged[47] ^= 1;
		if (!guest_open() || !ctl->omcc.active ||
		    ctl->omci(ctl, session, 2, 0x1ab, tcont, 48, &reply) != -ENOLINK ||
		    ctl->receive_omcc(ctl, session - 1, 2, 64, 0x1ab, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 63, 0x1ab, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 64, 0x1ac, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 64, 0x1ab, damaged, 48) != -EBADMSG ||
		    management.sent || maps != 2 || oam_management())
			return -EPROTO;
	}
	if (ctl->gtc.revision != 2 || acks != session * 3 || discovery(session, 2) ||
	    (line.active && guest_extended()) ||
	    exchange_omci(session, 2, 0x1ab, tcont, 40, &reply) != -EMSGSIZE ||
	    provision_tcont(session, tcont, &reply) ||
	    memcmp(reply.bytes, set_reply, 48) ||
	    exchange_omci(session, 2, 0x1ab, create, 48, &reply) != -ESTALE ||
	    exchange_omci(session, 3, 0x1ab, create, 48, &reply) ||
	    memcmp(reply.bytes, create_reply, 48) ||
	    (line.active && bitmap_weight(ctl->queues.stale, UF_OMCC_MAX_RX) != 1) ||
	    exchange_omci(session, 4, 0x1ab, tcont, 48, &reply) ||
	    memcmp(reply.bytes, set_reply, 48) ||
	    (line.active && !bitmap_empty(ctl->queues.stale, UF_OMCC_MAX_RX)) ||
	    exchange_omci(session, 4, 0x1ab, create, 48, &reply) ||
	    memcmp(reply.bytes, create_reply, 48) ||
	    discovery(session, 4) || maps != 2 * session || ctl->gtc.revision != 4 ||
	    ack_bus.commits != 3 * session)
		return -EPROTO;
	if (line.active) {
		struct uf_stream conflict = {
			.epoch = session, .revision = 4, .generation = ctl->stream.generation + 1,
			.rx_sid = 64, .tx_sid = 87,
		};

		if (ctl->offer(ctl, &conflict) != -EACCES)
			return -EPROTO;
		conflict.rx_sid = 53;
		conflict.tx_sid = 64;
		if (ctl->offer(ctl, &conflict) != -EACCES || ctl->online || hw.published)
			return -EPROTO;
		conflict.tx_sid = 87;
		if (ctl->offer(ctl, &conflict) != -EINVAL)
			return -EPROTO;
		conflict.vlans.count = 1;
		conflict.vlans.vid[0] = 4084;
		if (ctl->offer(ctl, &conflict) != -EINVAL || ctl->online || hw.published)
			return -EPROTO;
		conflict.vlans.vid[0] = 600;
		conflict.encryption = UF_ENCRYPTION_ACTIVE + 1;
		if (ctl->offer(ctl, &conflict) != -EINVAL || ctl->online || hw.published)
			return -EPROTO;
	}
	return 0;
}

static int activate(void)
{
	static const u16 packets[][6] = {
		{ 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 },
		{ 0xff03, 0x2a4c, 0x4142, 0x5a00, 0x1122, 0x3300 },
		{ 0x2a04, 0, 0x0123, 0x4500, 0, 0 }
	};
	static const u16 replacement[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	struct uf_grant_window windows[] = {
		{ 1, 1, 1000, 5000, UF_FRAME_MASK, { 15,0xe4,0,0,32,0,44,0x7b } },
		{ 1, 2, 1000, 5000, 0, { 2,0xa4,0,0,64,0,76,0xaf } }
	};
	unsigned int i;
	unsigned int session = ctl->gtc.epoch + 1;
	unsigned int before = prepared, rx = dequeues;
	int err;

	activating = true;
	err = session >= 2 ? auto_begin(session) : uf_ctl_begin(ctl, session);
	if (!err && guest_signal.next == SIG_O2)
		guest_signal_step(SIG_O2, ctl->state.phase);
	if (err || uf_ctl_begin(ctl, session) != -ESTALE) {
		activating = false;
		return -EPROTO;
	}
	for (i = 0; i < ARRAY_SIZE(packets); i++) {
		head = session >= 2 && i == 1 ? replacement : packets[i];
		if (line.active) {
			unsigned int ds = 0x400 | (i ? 0x80U << i : 0);

			err = line.lost_irq ? polled_activation(ds) : deliver(ds, 0);
			if (!err && guest_signal.next == SIG_O3 + i)
				guest_signal_step(SIG_O3 + i, ctl->state.phase);
			if (err || head || ctl->gtc.fault || line.steps != i + 1 ||
			    uf_channel_grant(&ctl->gtc, &ctl->state, &windows[0], 0) != -ENOLINK) {
				err = -EPROTO;
				break;
			}
			continue;
		}
		err = ctl->drain(ctl, 1) == 1 ? 0 : -EIO;
		if (err || i == ARRAY_SIZE(windows))
			break;
		frame = windows[i].frame;
		windows[i].epoch = session;
		err = uf_channel_grant(&ctl->gtc, &ctl->state, &windows[i], i ? 0 : 233);
		if (err)
			break;
		if (uf_channel_grant(&ctl->gtc, &ctl->state, &windows[i], 0) != -ESTALE) {
			err = -EPROTO;
			break;
		}
	}
	activating = false;
	if (err || prepared != before + 1 || submissions != 2 || dequeues != rx + 3 ||
	    (line.active && (line.sn_writes != 8 || line.extras != 3 || line.steps != 3 ||
			     ctl->gtc.expires || !ctl->gtc.operational)) ||
	    ctl->state.phase != UF_OPERATION)
		return -EIO;
	return provision(session);
}

/* Withhold the shared IRQ. Exercise both a silent completion and a
 * latched management event alongside an unrelated LAN event. */
static int missed_rx_irq(bool latched)
{
	struct uf_omcc_queues *q = &ctl->queues;
	struct uf_omci_frame expected = management.reply;
	unsigned int sent = management.sent, before = q->stats.recovered;
	unsigned int acks = rx_hw.acks, masks = rx_hw.masks, i;
	u32 start = guest_rx->head;

	if (guest_wait_poll(GUEST_ARMED) || rx_hw.status || q->rx_count || q->tx_count ||
	    guest_supply(start, &mgmt_rx, create))
		return -EPROTO;
	rx_hw.status = GUEST_LAN | (latched ? GUEST_MGMT : 0);
	for (i = 0; i < 8 && management.sent == sent && ctl->io.running; i++) {
		rtnl_unlock();
		/* The real checks are at least one jiffy apart. Two forced
		 * ones can land in the same downstream frame, which is a
		 * stalled counter to the driver. */
		usleep_range(2 * UF_FRAME_NS / 1000, 1000);
		flush_delayed_work(&ctl->io.timer);
		flush_delayed_work(&q->drain);
		rtnl_lock();
	}
	if (!ctl->io.running)
		pr_err("Guest missed IRQ %u stopped after %u: trip %u, head %u/%u, status %u\n",
		       latched, i, ctl->io.last_trip, guest_rx->head, start, rx_hw.status);
	if (guest_wait_poll(GUEST_ARMED) || rx_hw.status != GUEST_LAN ||
	    rx_hw.acks != acks + latched || rx_hw.masks != masks + 1 ||
	    q->stats.recovered != before + 1 || q->rx_count || q->held_deadline_ns ||
	    guest_rx->head != (start + 1) % guest_rx->count || guest_raise(GUEST_LAN) ||
	    management.sent != sent + 1 || q->tx_count != 1 ||
	    memcmp(&expected, &management.reply, sizeof(expected)) ||
	    guest_complete(management.cookie, &expected) || q->tx_count ||
	    ctl->gtc.revision != 4 || ctl->gtc.mib.sync != 2 || !ctl->online)
		return -EPROTO;
	return 0;
}

/* Drive the normal controller back to O5 after LOS or supply loss. The
 * virtual board supplies a newly qualified lane on each attachment.
 * No production callback reconnects a board without that evidence. */
static int service_recovery(unsigned int event)
{
	static struct uf_stream previous;
	static u64 late;
	unsigned int early_stops = line.early_stops;
	struct uf_stream offer;
	struct uf_omci_frame reply;
	u64 epoch = ctl->gtc.epoch;
	unsigned int returned = pon.returned;
	int err;

	if ((event == 29 || event == 32 || event == 34 || event == 36) &&
	    in_delay(ctl->stream.generation))
		return -EPROTO;
	if (event == 34) {
		u32 before = ctl->io.last_frame;
		unsigned int i;

		/* Neither the active VLAN nor the isolation registers have
		 * changed. Only the rotating audit can see this extra path. */
		previous = ctl->stream;
		if (!ctl->online || !hw.published || !uf_vlan_claimed(ctl, 600) ||
		    data_post(previous.generation, 87, 600)) {
			pr_err("Guest isolation test could not stage pending data\n");
			return -EPROTO;
		}
		ctl->net.bank.cursor = 4064;
		vsw.rows[4084] |= BIT(5);
		/* The watchdog uses rtnl_trylock. A flushed invocation can
		 * merely requeue itself. Force that case once under RTNL and
		 * verify it did not advance the audit. Then wait only for the
		 * first actual pass. Never retry a completed frame or scan. */
		flush_delayed_work(&ctl->io.timer);
		if (!ctl->io.running || ctl->io.last_frame != before ||
		    ctl->net.bank.cursor != 4064 || line.early_stops != early_stops) {
			pr_err("Guest isolation audit advanced while RTNL held\n");
			return -EPROTO;
		}
		for (i = 0; i < 8 && ctl->io.running && ctl->io.last_frame == before &&
		     ctl->net.bank.cursor == 4064; i++)
			guest_tick();
		if (line.early_stops != early_stops + 1 || ctl->io.running ||
		    ctl->io.last_trip != UF_TRIP_ISOLATION ||
		    ctl->io.trip_phase != UF_OPERATION || ctl->online || hw.published ||
		    hw.reserved || ctl->net.bank.generation || ctl->net.bank.blocked ||
		    lane.supply || !line.held || ctl->fabric.owned ||
		    vsw.rows[4084] != (vsw.lan[4084] | BIT(5)) ||
		    vsw.rows[600] != vsw.lan[600]) {
			pr_err("Guest isolation halt failed ticks=%u running=%d cursor=%u trip=%u stops=%u\n",
			       i, ctl->io.running, ctl->net.bank.cursor, ctl->io.last_trip,
			       line.early_stops - early_stops);
			return -EPROTO;
		}
		if (uf_vlan_preflight(&ctl->net.bank) != -EACCES ||
		    guest_tx.data_pending || pon.returned != returned + 1 || guest_tx.data.pon) {
			pr_err("Guest isolation fence or preflight failed\n");
			return -EPROTO;
		}
		vsw.rows[4084] = vsw.lan[4084];
		err = guest_vlan_clear() ? in_outage() : -EPROTO;
		if (err)
			pr_err("Guest isolation VLAN or inactive ingress failed\n");
		return err;
	}
	if (event == 29 || event == 32 || event == 36) {
		previous = ctl->stream;
		management.defer = true;
		if (!ctl->online || !hw.published || ctl->state.phase != UF_OPERATION ||
		    exchange_omci(epoch, 4, 0x1ab, create, sizeof(create), &reply) ||
		    ctl->queues.tx_count != 1 || guest_tx.pending != 1 ||
		    data_post(previous.generation, 87, 600) ||
		    guest_supply(guest_rx->head, &mgmt_rx, create))
			return -EPROTO;
		late = management.cookie;
		/* One descriptor is complete without an interrupt, and the GMAC
		 * still owns the reply until the stream is drained. For supply
		 * loss the only warning comes from independent feedback. No GTC
		 * alarm is generated. */
		if (event == 29) {
			if (guest_signal.epoch || guest_signal.next)
				return -EPROTO;
			guest_signal.epoch = previous.epoch;
			guest_signal.generation = previous.generation;
			guest_signal.delta_before = line.delta_reads;
			/* No pass saw the line in order recently, so no glitch. */
			ctl->io.light_ns = 1;
			err = deliver(1, 0);
		} else {
			unsigned int i;

			if (event == 36) {
				/* Keep RTNL held until both admission paths have
				 * rejected work, before teardown can run. */
				if (!ctl->net.live(ctl, previous.generation))
					return -EPROTO;
				atomic64_set(&ctl->io.supervision_end_ns, 1);
				if (ctl->net.live(ctl, previous.generation) ||
				    data_post(previous.generation, 87, 600) != -ENOLINK ||
				    ctl->enqueue_omcc(ctl, previous.epoch, previous.revision,
						      &mgmt_rx, 0x1ab, create, sizeof(create)) != -ETIMEDOUT ||
				    ctl->queues.rx_count || guest_tx.data_pending != 1 ||
				    !ctl->io.running || atomic64_read(&ctl->io.supervision_end_ns) != -1)
					return -EPROTO;
			} else {
				lane.fault = 2;
				if (qualify(ctl))
					return -EPROTO;
			}
			for (i = 0; i < 8 && ctl->io.running; i++) {
				rtnl_unlock();
				flush_delayed_work(&ctl->io.timer);
				rtnl_lock();
			}
			lane.fault = 0;
			err = ctl->io.last_trip == (event == 36 ? UF_TRIP_WATCHDOG : UF_TRIP_SUPPLY) &&
			      eu.samples == 24 && !atomic64_read(&ctl->io.supervision_end_ns) ? 0 : -EPROTO;
		}
		if (err || line.early_stops != early_stops + 1 ||
		    !line.held || lane.supply || ctl->io.running ||
		    ctl->io.trip_phase != UF_OPERATION || ctl->io.power_fault ||
		    ctl->online || hw.published || hw.reserved || netif_running(ctl->net.pon) ||
		    ctl->state.phase != UF_INITIAL || ctl->state.serial.present ||
		    ctl->gtc.revision || ctl->gtc.assignments.configured || ctl->gtc.path.created ||
		    ctl->gtc.path_format || ctl->stream.encryption ||
		    ctl->gtc.mib.sync || memchr_inv(ctl->gtc.retry, 0, sizeof(ctl->gtc.retry)) ||
		    ctl->queues.accepting || ctl->queues.rx_count || ctl->queues.tx_count ||
		    guest_poller.owner || !guest_rx_idle() || uf_switch_check(table_map, false) ||
		    guest_tx.omcc.owner || guest_tx.pending ||
		    guest_raise(GUEST_LAN | GUEST_MGMT) || rx_hw.status != GUEST_MGMT ||
		    /* The drain ends both streams of the direct scheduler. A
		     * board with its own data gate can leave a frame behind. */
		    pon.returned != returned + 1 + (event == 36) ||
		    guest_tx.data_pending != (event != 36) || guest_tx.data.pon) {
			pr_err("Guest outage %u: trip %u, tx %u/%u, returned %u, status %u\n",
			       event, ctl->io.last_trip, guest_tx.pending, guest_tx.data_pending,
			       pon.returned - returned, rx_hw.status);
			return -EPROTO;
		}
		if (event == 29) {
			if (line.latched != 1 || ctl->io.last_trip != UF_TRIP_SIGNAL)
				return -EPROTO;
			guest_signal_step(SIG_STOPPED, line.delta_reads - guest_signal.delta_before);
		}
		return in_outage();
	}

	/* Hold one revoked data descriptor across the userspace outage
	 * sample. Do not let it count as a completion after reactivation.
	 * After the direct scheduler nothing is left to hold. */
	if (event == 30 || event == 33 || event == 35 || event == 37) {
		if (uf_gmac_data_idle(&guest_port) != (event <= 33 ? -EAGAIN : 0) || in_before_restart())
			return -EPROTO;
		if (event == 33) {
			/* Model a confirmed stop of the synthetic engine. Only
			 * the old PON mapping may be present at this point. */
			u32 n = guest_tx.tail;

			if (guest_tx.omcc.owner || guest_tx.pending || guest_tx.data.pon ||
			    ctl->io.running || !guest_rx_idle() ||
			    guest_tx.head != (n + 1) % guest_tx.count ||
			    guest_tx.slot[n].generation != previous.generation ||
			    !(guest_tx.desc[n].opts1 & BIT(31)))
				return -EPROTO;
			uf_gmac_tx_discard_fenced(&guest_tx);
		} else if (event == 30 && data_return(previous.generation, false, false)) {
			return -EPROTO;
		}
	}
	if (ctl->io.running || !ctl->gtc.fault || !line.held || lane.supply ||
	    hw.published || hw.reserved || !guest_rx_idle() || !guest_empty()) {
		pr_err("Guest not at rest before recovery %u: ring %d, tx %u/%u\n",
		       event, guest_rx_idle(), guest_tx.pending, guest_tx.data_pending);
		return -EPROTO;
	}
	if (event != 28 && guest_rx2_kept(event != 35))
		return -EPROTO;
	line.testing = false;
	ack_bus.full = false;
	management.defer = false;
	line.lost_irq = event == 28;
	rx2_lab.direct = event != 28;
	rx2_lab.scheduler = event == 33 || event == 35 || event == 37;
	rx2_lab.planned = event == 37;
	if (event == 30)
		guest_signal_step(SIG_RETURN, line.held && !lane.supply);
	err = activate();
	rx2_lab.scheduler = false;
	rx2_lab.direct = false;
	line.lost_irq = false;
	if (err) {
		pr_err("Guest RX2 recovery activation %u failed %d, status=%u\n",
		       event, err, rx_hw.status);
		return err;
	}
	offer = (struct uf_stream){
		.epoch = bound_epoch, .revision = bound_revision,
		.generation = ctl->stream.generation + 1, .rx_sid = 53, .tx_sid = 87,
		.encryption = UF_ENCRYPTION_CLEAR,
		.vlans = { .count = 1, .vid = { 600 } },
	};
	err = rx2_lab.planned ? guest_plan_offered(&offer) : ctl->offer(ctl, &offer);
	rx2_lab.planned = false;
	if (bound_epoch != epoch + 1 || bound_revision != 4 || registration_epoch != bound_epoch ||
	    err || !hw.published || !ctl->online || !guest_open() || !guest_poller.armed) {
		pr_err("Guest recovery %u offer returned %d, published %u, open %d, armed %d\n",
		       event, err, hw.published, guest_open(), guest_poller.armed);
		return -EPROTO;
	}
	if (event == 30)
		guest_signal_step(SIG_SERVICE, ctl->stream.generation);
	if (event >= 33 && guest_data_active())
		return -EPROTO;
	if (event == 28 && (missed_rx_irq(false) || missed_rx_irq(true)))
		return -EPROTO;
	if (event != 28 && (guest_rx2_resumed() || in_recovered(previous.generation, offer.generation)))
		return -EPROTO;
	if (event == 30 || event == 33 || event == 37) {
		ctl->expire(ctl, previous.generation);
		if (!late || management.cookie <= late || ctl->complete_omcc(ctl, late, true) != -ESTALE ||
		    ctl->offer(ctl, &previous) != -ESTALE ||
		    guest_enqueue(previous.epoch, previous.revision, &mgmt_rx, 0x1ab,
				  create, sizeof(create)) != -ESTALE ||
		    !ctl->net.live(ctl, offer.generation) || ctl->queues.rx_count || ctl->queues.tx_count)
			return -EPROTO;
	}
	return 0;
}

/* Guest-only controller and Ethernet peer, independent of the tag codec.
 * The peer echoes only experimental Ethernet frames with the expected
 * outbound stream 87 or 88. Reprovisioning also changes the RX stream.
 */
static unsigned int epoch(unsigned int event)
{
	if (event == 8 || event == 10)
		return 1;
	if (event == 11)
		return 2;
	if (event >= 12 && event <= 15)
		return 3;
	if (event == 20)
		return 8;
	if (event == 18)
		return 9;
	return event >= 16 && event <= 17 ? event - 10 : 0;
}

/* Run the actual delayed work outside RTNL. Do not rely on QEMU timing. */
static int check_restore(struct uf_stream stream)
{
	unsigned int calls = hw.calls, i, j;

	stream.generation -= 2;
	for (i = 0; i < 3; i++, stream.generation++) {
		busy_reservations = i == 0 ? 4 : i == 1 ? 1 : 2;
		if (ctl->offer(ctl, &stream) != -EINPROGRESS ||
		    ctl->offer(ctl, &stream) != -EINPROGRESS ||
		    ctl->retry_count != 1 || ctl->retry_generation != stream.generation ||
		    hw.calls != calls || hw.reserved || hw.published || netif_running(ctl->net.pon))
			return -EPROTO;
		if (i == 1)
			ctl->expire(ctl, stream.generation);
		for (j = 0; j < 20 && ctl->retry_generation; j++) {
			rtnl_unlock();
			flush_delayed_work(&ctl->restore);
			rtnl_lock();
		}
		if (ctl->retry_generation || ctl->retry_count || busy_reservations)
			return -EPROTO;
		if (i < 2 && (ctl->online || hw.calls != calls || hw.reserved || hw.published ||
			      netif_running(ctl->net.pon) || ctl->offer(ctl, &stream) != -ESTALE))
			return -EPROTO;
	}
	return hw.published == stream.generation - 1 && netif_running(ctl->net.pon) ? 0 : -EPROTO;
}

static int stream_event(unsigned int event)
{
	bool remap = event == 11 || event == 17;
	struct uf_stream stream = {
		.epoch = bound_epoch, .revision = bound_revision, .generation = epoch(event),
		.encryption = UF_ENCRYPTION_CLEAR, /* Synthetic scheduler observation. */
		.vlans = { .native = 1, .count = 4, .vid = { 202, 303, 600, 4083 } },
		.rx_sid = remap || event == 15 ? 57 : 53,
		.tx_sid = event == 10 ? 128 : (remap ? 88 : 87)
	};
	int err;

	if (!stream.generation)
		return ctl->net.refresh(ctl->net.pon);
	/* Stage the simulated route independently of the offered SIDs. */
	hw.staged.layout.rx_sid = remap ? 57 : 53;
	hw.staged.layout.tx_sid = remap ? 88 : 87;
	if (event == 16)
		return check_restore(stream);
	err = ctl->offer(ctl, &stream);
	if (err)
		return err;
	if (event == 18 && uf_onu_check_service(ctl->net.pon))
		return -EPROTO;
	if (event == 11 || event == 18) {
		/* Deliver an interrupt and an offer from the previous service.
		 * Both are stale. The current mapping must remain active.
		 */
		ctl->expire(ctl, stream.generation - 1);
		stream.generation--;
		if (ctl->offer(ctl, &stream) != -ESTALE ||
		    !ctl->net.live(ctl, stream.generation + 1))
			return -EPROTO;
		stream.generation += 2;
		stream.epoch--;
		if (ctl->offer(ctl, &stream) != -ESTALE ||
		    !ctl->net.live(ctl, stream.generation - 1))
			return -EPROTO;
	}
	return 0;
}

/* The second endpoint runs a separate Linux IP stack. Only cross the
 * switch tag boundary here. Neither endpoint emulates ARP or IP.
 */
static void to_wan(const struct sk_buff *skb)
{
	struct sk_buff *rx;
	u8 *p;

	if (!netif_running(wan) || !READ_ONCE(hw.published))
		return;
	rx = netdev_alloc_skb_ip_align(wan, skb->len - 8);
	if (!rx) {
		dev_core_stats_rx_dropped_inc(wan);
		return;
	}
	p = skb_put(rx, skb->len - 8);
	memcpy(p, skb->data, 12);
	memcpy(p + 12, skb->data + 20, skb->len - 20);
	rx->protocol = eth_type_trans(rx, wan);
	/* Linux accounts a backlog drop itself in enqueue_to_backlog(). */
	dev_sw_netstats_rx_add(wan, skb->len - 8);
	netif_rx(rx);
}

static netdev_tx_t from_wan(struct sk_buff *skb, struct net_device *dev)
{
	unsigned int event = READ_ONCE(fault);
	bool remap = event == 11 || event == 17;
	u8 incoming[] = { 0x88, 0x99, 4, 204, remap ? 0x0e : 0x0d, 0x45, 0, 1 };
	struct sk_buff *rx;
	u8 *p;

	if (skb->len < ETH_HLEN || skb_linearize(skb) || !netif_running(gmac) ||
	    !READ_ONCE(hw.published))
		goto out;
	if (is_multicast_ether_addr(skb->data)) {
		incoming[3] = 202;
		incoming[7] = 0;
	}
	rx = netdev_alloc_skb_ip_align(gmac, skb->len + 8);
	if (!rx)
		goto out;
	p = skb_put(rx, skb->len + 8);
	memcpy(p, skb->data, 12);
	memcpy(p + 12, incoming, 8);
	memcpy(p + 20, skb->data + 12, skb->len - 12);
	if (!in_enqueue(rx))
		goto out;
	dev_sw_netstats_tx_add(dev, 1, skb->len);
	consume_skb(skb);
	return NETDEV_TX_OK;
out:
	dev_core_stats_tx_dropped_inc(dev);
	kfree_skb(skb);
	return NETDEV_TX_OK;
}

/* The diskless guest has a second isolated peer for ordinary, untagged
 * LAN traffic. Its packets must pass the same RX ring as PON traffic.
 * In the other direction we model the Ethernet link, not a DMA engine. */
static netdev_tx_t lan_link(struct sk_buff *skb, struct net_device *dev)
{
	struct net_device *dst = dev == lan ? gmac : lan;
	struct sk_buff *rx;

	if (!dst || !netif_running(dst) || skb->len < ETH_HLEN || skb->len > ETH_FRAME_LEN ||
	    skb_linearize(skb) ||
	    (skb->protocol != htons(ETH_P_IP) && skb->protocol != htons(ETH_P_ARP)) ||
	    get_unaligned_be16(skb->data + 12) != ntohs(skb->protocol))
		goto drop;
	rx = netdev_alloc_skb_ip_align(dst, max_t(unsigned int, skb->len, ETH_ZLEN + UF_TAG_LEN));
	if (!rx)
		goto drop;
	skb_put_data(rx, skb->data, skb->len);
	if (dst == gmac) {
		if (!in_enqueue(rx))
			goto drop;
	} else {
		rx->protocol = eth_type_trans(rx, dst);
		netif_rx(rx);
	}
	consume_skb(skb);
	return NETDEV_TX_OK;
drop:
	dev_core_stats_tx_dropped_inc(dev);
	kfree_skb(skb);
	return NETDEV_TX_OK;
}

static netdev_tx_t reply(struct sk_buff *skb, struct net_device *dev)
{
	unsigned int event = READ_ONCE(fault);
	bool remap = event == 11 || event == 17;
	const u8 tag[] = { 0x88, 0x99, 4, 0x20, 0, 0xb2, 0, remap ? 88 : 87 };
	const u8 incoming[] = { 0x88, 0x99, 4, 204, remap ? 0x0e : 0x0d, 0x45, 0, 1 };
	struct sk_buff *rx;
	unsigned int payload;
	u8 *p;

	if (skb_headlen(skb) >= ETH_HLEN &&
	    (get_unaligned_be16(skb->data + 12) == ETH_P_IP ||
	     get_unaligned_be16(skb->data + 12) == ETH_P_ARP))
		return lan_link(skb, dev);
	if (!READ_ONCE(hw.published) ||
	    skb->len < ETH_ZLEN + 8 || skb_linearize(skb) || skb_cow_head(skb, 0))
		goto out;
	p = skb->data;
	if (memcmp(p + 12, tag, sizeof(tag)))
		goto out;
	payload = p[20] == 0x81 && !p[21] ? 26 : 22;
	if (p[payload-2] != 0x88 || p[payload-1] != 0xb5) {
		to_wan(skb);
		goto out;
	}
	/* A real GMAC RX descriptor owns a fresh skb. Do not reuse the
	 * qdisc, protocol or socket state of the outgoing packet. */
	rx = netdev_alloc_skb_ip_align(dev, skb->len);
	if (WARN_ON_ONCE(!rx))
		goto out;
	p = skb_put(rx, skb->len);
	memcpy(p, skb->data, skb->len);
	memcpy(p + 12, incoming, sizeof(incoming));
	if (p[payload] == 2)
		p[17] = 0x85;
	if (p[payload] == 3)
		p[17] = 0x43;
	if (payload == 26 && p[payload] == 4)
		put_unaligned_be16(301, p + 22);
	if (payload == 26 && p[payload] == 5)
		put_unaligned_be16(ETH_P_8021Q, p + 24);
	if (payload == 26 && p[payload] == 6)
		put_unaligned_be16(ETH_P_8021AD, p + 20);
	if (payload == 26 && p[payload] == 8)
		p[15] = 229; /* management trap on the wrong ring */
	if (payload == 26 && p[payload] == 9)
		p[19] = 0; /* reason 204 without CPU destination */
	if (payload == 26 && p[payload] == 10)
		rx->pfmemalloc = 1;
	if (payload == 26 && p[payload] == 11)
		put_unaligned_be16(0x88b5, p + 20); /* oversize native frame */
	memcpy(p, p + 6, 6);
	ether_addr_copy(p + 6, dev->dev_addr);
	if (payload == 26 && p[payload] == 7) {
		/* A frame injected on the lower interface lacks a descriptor. */
		rx->protocol = eth_type_trans(rx, dev);
		netif_rx(rx);
	} else {
		WARN_ON_ONCE(!in_enqueue(rx));
	}
out:
	kfree_skb(skb);
	return NETDEV_TX_OK;
}

static int test_eu_block(void *mismatch, unsigned int offset, unsigned char *block)
{
	memset(block, 0xff, UF_EU_BLOCK);
	if (offset == 0x44000 || offset == 0x1fe0000)
		memcpy(block, eu_dir, sizeof(eu_dir));
	if (offset == 0x45000 || offset == 0x1fe1000) {
		if (mismatch && offset == 0x1fe1000)
			memcpy(block, eu_other, sizeof(eu_other));
		else
			memcpy(block, eu_file, sizeof(eu_file));
	}
	return 0;
}

static int test_eu_changed(void *ctx, unsigned int offset, unsigned char *block)
{
	unsigned int *visits = ctx;

	/* Both fragments are valid. Replace the second partition's inode
	 * between passes so its new contents would match the first copy. */
	if (offset == 0x1fe1000 && ++*visits == 1)
		return test_eu_block(ctx, offset, block);
	return test_eu_block(NULL, offset, block);
}

static int test_eu_profile(void)
{
	unsigned int visits = 0;
	struct uf_eu_work *work = kvzalloc(sizeof(*work), GFP_KERNEL);
	struct uf_europa out;
	int err;

	if (!work)
		return -ENOMEM;
	err = uf_europa_load(NULL, test_eu_block, work, &out);
	if (!err)
		guest_profile = out;
	if (!err && (out.a0[0] != 7 || out.a2[0] != 8 || out.a4[0] != 9 ||
		     out.p0 != 'x' || out.p1 != 'y' || out.pavg != 'z' ||
		     uf_europa_load(work, test_eu_block, work, &out) != -EUCLEAN ||
		     memchr_inv(&out, 0, sizeof(out))))
		err = -EINVAL;
	if (!err && (uf_europa_load(&visits, test_eu_changed, work, &out) != -EAGAIN ||
		     visits != 2 || memchr_inv(&out, 0, sizeof(out))))
		err = -EINVAL;
	kvfree_sensitive(work, sizeof(*work));
	return err;
}

static int __init lab_init(void)
{
	static const struct net_device_ops dummy_ops = { .ndo_start_xmit = reply, .ndo_stop = guest_gmac_stop };
	static const struct net_device_ops lan_ops = { .ndo_start_xmit = lan_link };
	static const struct net_device_ops wan_ops = {
		.ndo_start_xmit = from_wan, .ndo_get_stats64 = dev_get_tstats64,
	};
	static const u8 reserved[] = { 2, 0, 0, 0, 0, 42 };
	struct net_device *peer;
	int err = -ENOMEM;

	static const struct uf_scheduler scheduler = {
		.routes = guest_routes, .route_count = ARRAY_SIZE(guest_routes), .read_queues = read_guest_queues,
		.data_timeout_ms = 300000,
		.tcont = 0x8001, .now = lab_time, .prepare = prepare, .submit = submit,
		.apply = apply_assignment, .map_path = map_path,
		.reserve = reserve_entries, .publish = start_entries,
		.read_encryption = read_guest_encryption,
		.quiesce = stop_entries, .release = release_entries,
	};

	root = root_device_register("uf-virtual-rtl9607c");
	if (IS_ERR(root))
		return PTR_ERR(root);
	spin_lock_init(&guest_poller.lock);
	err = guest_rx2_init();
	if (!err)
		err = guest_gpio_init();
	if (!err)
		err = guest_lane_init();
	if (!err)
		err = guest_cal_init();
	if (!err)
		err = guest_i2c_init();
	if (!err)
		err = test_eu_profile();
	if (!err)
		err = test_tables(root);
	if (err) {
		root_device_unregister(root);
		return err;
	}
	err = -ENOMEM;
	peer = devm_alloc_etherdev(&rx2_dev->dev, 0);
	if (peer) {
		gmac = peer;
		guest_port.ndev = peer;
		guest_port.kick = guest_kick;
		guest_shared_init();
		peer->sysfs_groups[0] = &guest_gmac_group;
		guest_port.extended = true;
		SET_NETDEV_DEV(peer, &rx2_dev->dev);
		strscpy(peer->name, "ufpeer0", IFNAMSIZ);
		peer->netdev_ops = &dummy_ops;
		peer->max_mtu = 1508;
		peer->mtu = 1508;
		peer->priv_flags |= IFF_NO_QUEUE;
		eth_hw_addr_set(peer, reserved);
		err = devm_register_netdev(&rx2_dev->dev, peer);
		if (!err)
			err = in_init();
	}
	if (!err) {
		wan = devm_alloc_etherdev(root, 0);
		if (!wan) {
			root_device_unregister(root);
			return -ENOMEM;
		}
		SET_NETDEV_DEV(wan, root);
		strscpy(wan->name, "ufwan0", IFNAMSIZ);
		wan->netdev_ops = &wan_ops;
		wan->pcpu_stat_type = NETDEV_PCPU_STAT_TSTATS;
		wan->priv_flags |= IFF_NO_QUEUE;
		eth_hw_addr_random(wan);
		err = devm_register_netdev(root, wan);
	}
	if (!err) {
		lan = devm_alloc_etherdev(root, 0);
		if (!lan) {
			root_device_unregister(root);
			return -ENOMEM;
		}
		SET_NETDEV_DEV(lan, root);
		strscpy(lan->name, "uflan0", IFNAMSIZ);
		lan->netdev_ops = &lan_ops;
		lan->priv_flags |= IFF_NO_QUEUE;
		eth_hw_addr_random(lan);
		err = devm_register_netdev(root, lan);
	}
	if (!err)
		err = rtl9607c_controller_register(root, table_map, &ctl);
	if (!err) {
		struct uf_scheduler incomplete = scheduler;

		BUILD_BUG_ON(ARRAY_SIZE(guest_pairs) != ARRAY_SIZE(guest_routes));
		guest_qmap = (struct uf_qmap){
			.owner = ctl, .lower = peer, .map = table_map,
			.policy = UF_QMAP_GPON_EXCLUSIVE, .routes = guest_routes,
			.pairs = guest_pairs, .count = ARRAY_SIZE(guest_pairs),
			.observe = guest_qmap_observe, .receive = guest_qmap_receive,
		};
		ctl->factory = &guest_profile;

		incomplete.submit = NULL;
		rtnl_lock();
		if (ctl->attach(ctl, peer, &incomplete) != -EINVAL)
			err = -EPROTO;
		incomplete = scheduler;
		incomplete.read_queues = NULL;
		if (ctl->attach(ctl, peer, &incomplete) != -EINVAL)
			err = -EPROTO;
		incomplete = scheduler;
		incomplete.route_count = 0;
		if (ctl->attach(ctl, peer, &incomplete) != -EINVAL)
			err = -EPROTO;
		incomplete = scheduler;
		incomplete.data_timeout_ms = 0;
		if (test_switch() || guest_vlan_test(ctl) || ctl->drain(ctl, 1) != -ENOLINK ||
		    ctl->attach(ctl, peer, &incomplete) != -EINVAL ||
		    ctl->attach(ctl, peer, &scheduler) ||
		    ctl->attach(ctl, peer, &scheduler) != -EBUSY ||
		    ctl->drain(ctl, 1) != -ENOLINK)
			err = -EPROTO;
		rtnl_unlock();
	}
	if (err)
		root_device_unregister(root);
	return err;
}

static void __exit lab_exit(void)
{
	/* Event 28 starts the service. Events 30, 33, 35 and 37 each
	 * register again and provision a T-CONT and a GEM. */
	const unsigned int sessions = 5;
	/* Starting at irq_faults(): two missed IRQs, three pending
	 * responses across outages and one shared-ring cutover. */
	const unsigned int replies = 17 + 2 * sessions + 2 + 3 + 1;

	rtnl_lock();
	ctl->detach(ctl);
	WARN_ON(ctl->net.conduit || ctl->online || !ctl->gtc.fault ||
		ctl->drain(ctl, 1) != -ENOLINK);
	WARN_ON(stop_lab.released != 3 || rx2_lab.requested || guest_rx2.owner || guest_source.map ||
		guest_rx->running);
	WARN_ON(guest_status.self || guest_target.status_client);
	if (rx2_lab.requested)
		guest_rx2_free();
	rtnl_unlock();
	tasklet_kill(&tx_return.task);
	if (line.irq)
		irq_dispose_mapping(line.irq);
	root_device_unregister(root);
	ctl = NULL;
	if (WARN_ON(hw.published || hw.reserved || !guest_vlan_clear() ||
		    !guest_qmap_complete() || !ack_fault_retired || guest_open() ||
		    !guest_mib.complete || ack_bus.commits != 7 + 3 * (sessions + 1) ||
		    registration_batches != 2 + sessions || management.sent != replies + 40 ||
		    management.extended != 3 + 44))
		pr_err("Guest teardown: ACKs %u, registrations %u, replies %u, installs %u, removals %u\n",
		       ack_bus.commits, registration_batches, management.sent,
		       hw.installs, hw.removals);
}

module_init(lab_init);
module_exit(lab_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Virtual UF-WIFI GPON interface test");
