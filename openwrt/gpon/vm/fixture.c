// SPDX-License-Identifier: GPL-2.0-only
/* Isolated guest only. No platform driver, bus binding or real regmap. */
#include <linux/module.h>
#include <linux/device.h>
#include <linux/etherdevice.h>
#include <linux/irq.h>
#include <linux/irq_sim.h>
#include <linux/interrupt.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_data.h"
#include "rtl9607c_gpon.h"
#include "rtl9607c_controller.h"
static int fake_read(void *, unsigned int, unsigned int *);
static int fake_strobe(unsigned int);
static int ack_write(unsigned int, unsigned int);
static int irq_write(unsigned int, unsigned int);
#include "tables.h"

static struct device *root;
static struct uf_controller *ctl;
static struct net_device *wan, *gmac;
static unsigned int acks, maps, bound_revision;
static struct {
	unsigned int writes, fail, status, words, applied, commits;
	bool testing, full, lose_id, late_full;
	struct uf_ploam_words payload;
} ack_bus;
static unsigned long long bound_epoch;
static const u16 *head;
static unsigned int submissions, dequeues, frame, prepared;
static bool ack_fault_retired;
static bool deq_low;
static struct uf_auto_sn template;
static bool activating;
static int activate(void);
static unsigned int fault;
static int stream_event(unsigned int event);
static int auto_begin(u64 session);
static int irq_faults(void);
static struct irq_domain *irq_domain;
static struct {
	unsigned int irq, state, upstream, mask, ds_mask, us_mask, ds, us;
	unsigned int gate, latched, polarity;
	unsigned int steps, stops, extras, sn_words, sn_writes, fail_at;
	unsigned int commit_fault;
	bool active, extra, testing, lose_clock, held;
	struct uf_auto_sn sn;
} line;

static struct {
	struct uf_omci_frame reply;
	unsigned int sent;
	bool open;
} management;

static int gate_omcc(struct uf_controller *c, bool enable)
{
	if (c != ctl || !line.active || hw.published || hw.reserved)
		return -EPROTO;
	if (!enable) {
		if (hw.managing || ack_bus.status != 0x100 || ack_bus.applied)
			return -EPROTO;
		management.open = false;
		hw.managing = true;
		ack_bus.applied++;
		return 0;
	}
	if (!hw.managing || ack_bus.status != 0x101 || !hw.alloc.present[0] ||
	    hw.alloc.values[0] != 42 || !hw.port.present[64] ||
	    hw.port.values[64] != 0x1ab || hw.tx[64] != 0x1ab || hw.rx[64] != 4)
		return -EPROTO;
	hw.managing = false;
	management.open = true;
	return 0;
}

static int submit_omcc(struct uf_controller *c, u64 epoch, unsigned int sid,
		       unsigned int gem, const struct uf_omci_frame *reply)
{
	if (c != ctl || !management.open || !c->omcc.active || !c->io.running ||
	    epoch != c->gtc.epoch || sid != 64 || gem != 0x1ab || hw.managing ||
	    !hw.port.present[sid] || hw.port.values[sid] != gem || hw.tx[sid] != gem)
		return -ESTALE;
	management.reply = *reply;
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
	err = ctl->receive_omcc(ctl, epoch, revision, 64, gem, request, len);
	if (management.sent != sent + !err)
		return -EPROTO;
	if (!err)
		*out = management.reply;
	return err;
}

/* Inject a Linux interrupt on the guest-only simulated IRQ domain.
 * Release RTNL before synchronizing the threaded handler.
 */
static int deliver(unsigned int ds, unsigned int us)
{
	int err;

	line.ds = ds;
	line.us = us;
	if (!line.active || line.mask != 0x22 || line.ds_mask != 0x70b ||
	    line.us_mask != 0x300 || !ctl->io.running || line.gate != 0x400 || !ctl->io.routed)
		return -EINVAL;
	/* Leave a foreign link latch set. Only the GPON bit may be acknowledged. */
	line.latched = 0x401;
	err = generic_handle_irq_safe(line.irq);
	rtnl_unlock();
	synchronize_irq(line.irq);
	rtnl_lock();
	return line.latched == 1 ? err : -EPROTO;
}
static const u8 create[48] = { 0x80, 10, 0x44, 10, 1, 12, 1, 0x45,
	6, 0xbc, 0x80, 1, 3, 0x80, 2, 0, 0, 0, 0x23, [43] = 40, 0x31, 3, 0x54, 0xb8 };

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
	memcpy(next, create, 48);
	next[1] = 12;
	uf_omci_finish(next);
	if (exchange_omci(bound_epoch, bound_revision, 0x1ab, next, 48, &reply) ||
	    reply.bytes[8] || !ctl->gtc.path.created || maps != n + 2 ||
	    netif_running(ctl->net.pon))
		return -EPROTO;
	old.revision = bound_revision;
	old.generation++;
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

/* Model the sleepable event from the controller separately from the
 * immediate interrupt-side invalidation tested via fault. Guest only.
 */
static int publish(const char *value, const struct kernel_param *kp)
{
	unsigned int next;
	int err;

	static const u16 withdraw[] = { 0x2a0a, 0x5ab0, 0xff00, 0, 0, 0 };

	if (kstrtouint(value, 10, &next) || next < 7 || next > 24)
		return -EINVAL;
	rtnl_lock();
	if (next == 24) {
		err = ctl->net.begin(ctl->net.pon, 1);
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
		/* A full queue after a real dequeue must poison the epoch.
		 * The repeated call must not consume or enqueue anything.
		 */
		unsigned int writes = ack_bus.writes, rx = dequeues;

		head = withdraw;
		ack_bus.full = true;
		ack_fault_retired = !ctl->online && !hw.reserved &&
			ctl->drain(ctl, 0) == -EINVAL && ctl->drain(ctl, 65) == -EINVAL &&
			!deliver(0x400, 0) && ctl->gtc.fault && !ctl->io.running && line.stops == 1 &&
			ctl->drain(ctl, 8) == -ENOLINK && !head && !deq_low &&
			dequeues == rx + 1 && ack_bus.writes == writes + 1 &&
			!ack_bus.words && !ack_bus.applied && ack_bus.commits == 7;
		rtnl_unlock();
		return ack_fault_retired ? 0 : -EIO;
	}
	if (next != 19)
		WRITE_ONCE(fault, next);
	err = 0;
	if (next == 7 && (!ctl->gtc.epoch || ctl->gtc.fault) && ctl->net.refresh) {
		err = activate();
		if (err)
			pr_err("guest activation failed %d in O%u at revision %u\n",
			       err, ctl->state.phase, ctl->gtc.revision);
	}
	if (next == 19 && ctl->net.receive) {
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
	switch (reg) {
	case 0xf021a0: *value = 0x80000040; break;
	case 0x1d000: *value = line.polarity; break;
	case 0x1d00c: *value = line.gate; break;
	case 0x1d010: *value = line.latched; break;
	case 0x700040: *value = line.mask; break;
	case 0x701004: *value = line.ds_mask; break;
	case 0x705004: *value = line.us_mask; break;
	case 0x701000: *value = line.ds; line.ds = 0; break;
	case 0x705000: *value = line.us; line.us = 0; break;
	case UF_MODEL: *value = fault == 1 ? 0 : UF_9607C_A; break;
	case UF_VERSION: *value = fault == 2 ? 0 : UF_GTC_V1; break;
	case UF_SDS0: *value = fault == 3 || ready ? UF_MODE_GPON : UF_MODE_OFF; break;
	case UF_RESET:
		*value = fault == 4 || ready ? UF_RST_DONE : fault == 5 ? UF_SOFT_RST : 0;
		break;
	case UF_DIG00: *value = ready ? 0x800 : 0x830; break;
	case UF_FORCE_BEN: *value = ready ? 0 : 1; break;
	case UF_DIG02: case UF_DIG03: case UF_DIG18: *value = 0; break;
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
	case UF_DS_STATUS: case UF_US_CONFIG: case UF_DIG1D: case UF_US_PROC: *value = 0; break;
	case UF_US_STATUS: *value = 0xa0; break;
	case UF_DS_CONFIG: *value = line.active ? 0x600 : 0x200; break;
	case UF_DS_PLOAM: *value = line.active ? 0x700 : 0x400; break;
	case UF_US_PLOAM: *value = line.active ? 3 : 2; break;
	case UF_RX_HEAD: *value = (head ? 0 : 0x20) | (dequeues && !deq_low); break;
	case UF_SUPERFRAME: *value = frame; break;
	case UF_STATE: case UF_LOS:
		if (!ready)
			return -EIO;
		*value = reg == UF_STATE ? (fault == 13 ? 0x2a06 : 0x2a05) : 0;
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
	head = NULL;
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

	if (prepared >= ARRAY_SIZE(expected) || session != prepared + 1 ||
	    !activating || ctl->state.phase != UF_STANDBY || head || deq_low ||
	    memcmp(&sn->payload, &expected[prepared], sizeof(sn->payload)))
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

static int apply_assignment(void *ctx, unsigned long long session, const struct uf_change *c)
{
	unsigned int index = acks == 6 ? 2 : acks % 3 ? 1 : 0;

	if (head || deq_low || acks > 6 || session != ctl->gtc.epoch ||
	    ack_bus.status != 0x100 || ack_bus.applied || ack_bus.words ||
	    c->id != (index ? 0x5ab : 0x1ab) || c->changed != (acks % 3 != 2))
		return -EINVAL;
	ack_bus.applied++;
	return 0;
}

static int irq_write(unsigned int reg, unsigned int value)
{
	if (!line.active)
		return -EINVAL;
	switch (reg) {
	case 0x1d00c:
		if (value && (value != 0x400 || line.gate || line.mask != 0x22))
			return -EINVAL;
		line.gate = value;
		break;
	case 0x1d010:
		if (value != 0x400 || line.gate != value)
			return -EINVAL;
		line.latched &= ~value;
		break;
	case UF_UPSTREAM_ID:
		if (!line.held || value != 0x2a00 || line.state != 0xff03)
			return -EPROTO;
		if (line.commit_fault == 1)
			return -EIO;
		if (line.commit_fault != 2)
			line.upstream = value;
		break;
	case UF_STATE:
		if (!line.held || (value & 0xff00) != line.upstream ||
		    (value & 15) != (line.state & 15) + 1)
			return -EPROTO;
		if (line.commit_fault == 3 && value == 0x2a04)
			return -EIO;
		if (line.commit_fault != 4 || value != 0x2a04)
			line.state = value;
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
	unsigned int index = acks == 6 ? 2 : acks % 3 ? 1 : 0;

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
			line.sn.payload.data[line.sn_words++] = swab16(value);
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
		if (ack_bus.status == 0x100)
			return -EPROTO;
		ack_bus.status = value;
		ack_bus.words = ack_bus.applied = 0;
		return 0;
	}
	if (ack_bus.status != 0x100 || !ack_bus.applied)
		return -EPROTO;
	if (reg == 0x7050e0 + 4 * ack_bus.words && ack_bus.words < 6) {
		ack_bus.payload.data[ack_bus.words++] = line.active ? swab16(value) : value;
		return 0;
	}
	if (ack_bus.testing || reg != 0x7050c0 || value != 0x101 ||
	    ack_bus.words != 6 || memcmp(&ack_bus.payload, &expected[index], sizeof(ack_bus.payload)))
		return -EINVAL;
	ack_bus.status = value;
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
	if (!next->assigned || next->alloc != 0x5ab || session != ctl->gtc.epoch ||
	    next->created != (maps % 2) || (next->created &&
	    (next->ctp != 0x145 || next->gem != 0x6bc || next->upstream != 0x8002 ||
	     next->downstream != 0x23 || next->keyring || next->us_descriptor || next->ds_descriptor)))
		return -EINVAL;
	maps++;
	bound_revision = revision;
	bound_epoch = session;
	return 0;
}

static int qualify(struct uf_controller *c)
{
	return line.active && !line.lose_clock && c == ctl ? 0 : -ENOLINK;
}

static int hold_line(struct uf_controller *c, const struct uf_activation *prev,
		     const struct uf_activation *next)
{
	if (line.held || !line.active || !c->io.staged || next->phase != prev->phase + 1 ||
	    line.state != ((prev->id << 8) | prev->phase) ||
	    (next->phase == UF_SERIAL && next->pre_delay != 7) ||
	    (next->phase >= UF_RANGING && (!prev->requested || next->id != 42)) ||
	    (next->phase == UF_OPERATION && next->eqd_bits != 0x12345))
		return -EPROTO;
	line.held = true;
	return 0;
}

static int resume_line(struct uf_controller *c)
{
	if (!line.held || line.state != ((c->state.id << 8) | c->state.phase) ||
	    line.upstream != (c->state.id << 8) || c->gtc.operational ||
	    (line.commit_fault == 5 && c->state.phase == UF_RANGING))
		return -EPROTO;
	line.held = false;
	if (c->state.phase == UF_OPERATION) {
		hw.alloc.present[0] = true;
		hw.alloc.values[0] = c->state.id;
	}
	line.steps++;
	return 0;
}

static void halt_line(struct uf_controller *c)
{
	management.open = false;
	hw.managing = false;
	line.held = true;
	line.stops++;
}

/* Synthetic credential and scheduler, only in the diskless guest. */
static unsigned int registration_batches;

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
	    ctl->state.phase != UF_OPERATION || count != 3 || registration_batches ||
	    memcmp(expected, reply->data, sizeof(expected)))
		return -EPROTO;
	registration_batches++;
	return 0;
}

static int auto_begin(u64 session)
{
	struct uf_omcc_ops omcc = { .sid = 64, .tcont_slot = 0, .gate = gate_omcc,
				    .submit = submit_omcc };
	struct uf_optics optics = {
		.order = UF_TX_LSB_FIRST, .qualify = qualify, .hold = hold_line,
		.resume = resume_line, .halt = halt_line,
	};
	struct uf_scheduler hw_ops = {
		.optics = &optics, .management = &omcc, .tcont = 0x8001, .apply = apply_assignment,
		.registration = { .load = guest_registration, .queue = guest_password_batch },
		.map_path = map_path, .reserve = reserve_entries, .publish = start_entries,
		.quiesce = stop_entries, .release = release_entries,
	};
	int err;

	ctl->detach(ctl);
	if (!line.irq) {
		irq_domain = devm_irq_domain_create_sim(root, NULL, 1);
		if (IS_ERR(irq_domain))
			return PTR_ERR(irq_domain);
		line.irq = irq_create_mapping(irq_domain, 0);
		if (!line.irq)
			return -EIO;
	}
	if (ctl->start(ctl, session) != -ENODEV ||
	    ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	optics.irq = line.irq;
	if (line.gate || ctl->io.routed)
		return -EPROTO;
	ctl->switch_irq = line.irq;
	optics.order = UF_TX_UNVERIFIED;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	optics.order = UF_TX_LSB_FIRST;
	omcc.sid = 128;
	if (ctl->attach(ctl, gmac, &hw_ops) != -EINVAL)
		return -EPROTO;
	omcc.sid = 64;
	line.active = true;
	line.state = 0xff02;
	line.upstream = 0xff00;
	line.held = false;
	line.sn_writes = line.sn_words = line.steps = line.extras = 0;
	line.lose_clock = false;
	ack_bus.status = 0;
	err = ctl->attach(ctl, gmac, &hw_ops);
	if (!err) {
		line.gate = 1;
		if (ctl->start(ctl, session) != -EBUSY || line.gate != 1 || ctl->io.running)
			return -EPROTO;
		line.gate = 0;
		line.polarity = 1;
		if (ctl->start(ctl, session) != -EINVAL || ctl->io.running)
			return -EPROTO;
		line.polarity = 0;
	}
	if (!err)
		err = ctl->start(ctl, session);
	if (!err && ctl->start(ctl, session) != -EBUSY)
		err = -EPROTO;
	return err;
}

static int irq_faults(void)
{
	static const u16 overhead[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	static const u16 assigned[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	unsigned int i;

	if (!ack_fault_retired || line.stops != 1 || line.extras != 9 || !line.irq ||
	    management.open || ctl->omcc.active || management.sent != 14)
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
		if (deliver(i == 9 ? 1 : 0x400, i == 10 ? 0x200 : i == 11 ? 0x100 : 0) ||
		    line.sn_writes != line.fail_at || head || line.mask || line.ds_mask ||
		    line.us_mask || line.gate || ctl->io.routed || !ctl->gtc.fault || ctl->io.running || ctl->io.staged ||
		    line.steps || line.stops != i + 1 || ack_bus.commits != 7 ||
		    ctl->drain(ctl, 1) != -ENOLINK)
			return -EPROTO;
	}
	for (i = 1; i <= 7; i++) {
		line.commit_fault = i;
		if (auto_begin(ctl->gtc.epoch + 1))
			return -EIO;
		head = overhead;
		if (deliver(0x400, 0) || !ctl->io.running || !ctl->io.staged ||
		    line.held || line.state != 0xff03 || line.steps != 1)
			return -EPROTO;
		/* Last two cases lack a request or have ambiguous history. */
		head = assigned;
		if (deliver(i == 6 ? 0x400 : i == 7 ? 0x700 : 0x500, 0) ||
		    !line.held || ctl->io.running || !ctl->gtc.fault || ctl->gtc.operational ||
		    line.steps != 1 || line.stops != i + 14 || line.mask || line.ds_mask ||
		    line.us_mask || line.gate || ctl->io.routed || ctl->io.staged || ctl->online)
			return -EPROTO;
		head = NULL;
	}
	return 0;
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
		if (!i && (r[8] || (req[2] == 0x49 &&
				   (uf_be16(r + 9) != 0x8000 || r[11] != revision - 2))))
			return -EPROTO;
		if (i == 1 && uf_be16(r + 8) != (revision == 2 ? 4 : 5))
			return -EPROTO;
		if (i == 2 && (revision == 2 ?
		    (uf_be16(r + 8) != 262 || uf_be16(r + 10) != 0x8001 || uf_be16(r + 14) != 0xffff) :
		    (uf_be16(r + 8) != 268 || uf_be16(r + 10) != 0x145 || uf_be16(r + 14) != 0x6bc)))
			return -EPROTO;
	}
	return 0;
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

	if (session == 1 && ack_faults())
		return -EIO;
	if (line.active) {
		static const u16 request[] = { 0x2a09, 0, 0, 0, 0, 0 };

		head = request;
		if (deliver(0x400, 0) || head || registration_batches != 1 ||
		    ctl->gtc.fault || !ctl->gtc.operational || ctl->gtc.revision)
			return -EPROTO;
		pr_info("Guest O5 registration batch verified.\n");
	}
	for (i = 0; i < 3; i++) {
		head = i ? assign : omcc;
		if (line.active ? deliver(0x400, 0) || head : ctl->drain(ctl, 1) != 1)
			return -EIO;
		if (!ctl->gtc.operational || ctl->gtc.fault || ctl->online)
			return -ENOLINK;
	}
	if (line.active) {
		u8 damaged[48];

		memcpy(damaged, tcont, sizeof(damaged));
		damaged[47] ^= 1;
		if (!management.open || !ctl->omcc.active ||
		    ctl->omci(ctl, session, 2, 0x1ab, tcont, 48, &reply) != -ENOLINK ||
		    ctl->receive_omcc(ctl, session - 1, 2, 64, 0x1ab, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 63, 0x1ab, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 64, 0x1ac, tcont, 48) != -ESTALE ||
		    ctl->receive_omcc(ctl, session, 2, 64, 0x1ab, damaged, 48) != -EBADMSG ||
		    management.sent || maps != 2)
			return -EPROTO;
	}
	if (ctl->gtc.revision != 2 || acks != session * 3 || discovery(session, 2) ||
	    exchange_omci(session, 2, 0x1ab, tcont, 40, &reply) != -EMSGSIZE ||
	    exchange_omci(session, 2, 0x1ab, tcont, 48, &reply) ||
	    memcmp(reply.bytes, set_reply, 48) ||
	    exchange_omci(session, 2, 0x1ab, create, 48, &reply) != -ESTALE ||
	    exchange_omci(session, 3, 0x1ab, create, 48, &reply) ||
	    memcmp(reply.bytes, create_reply, 48) ||
	    exchange_omci(session, 4, 0x1ab, tcont, 48, &reply) ||
	    memcmp(reply.bytes, set_reply, 48) ||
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
	int err;

	activating = true;
	err = session == 2 ? auto_begin(session) : ctl->net.begin(ctl->net.pon, session);
	if (err || ctl->net.begin(ctl->net.pon, session) != -ESTALE) {
		activating = false;
		return -EPROTO;
	}
	for (i = 0; i < ARRAY_SIZE(packets); i++) {
		head = session == 2 && i == 1 ? replacement : packets[i];
		if (line.active) {
			err = deliver(0x400 | (i ? 0x80U << i : 0), 0);
			if (err || head || ctl->gtc.fault || line.steps != i + 1 ||
			    ctl->net.grant(&ctl->gtc, &ctl->state, &windows[0], 0) != -ENOLINK) {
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
		err = ctl->net.grant(&ctl->gtc, &ctl->state, &windows[i], i ? 0 : 233);
		if (err)
			break;
		if (ctl->net.grant(&ctl->gtc, &ctl->state, &windows[i], 0) != -ESTALE) {
			err = -EPROTO;
			break;
		}
	}
	activating = false;
	if (err || prepared != session || submissions != 2 || dequeues != 6 * session - 3 ||
	    (line.active && (line.sn_writes != 8 || line.extras != 3 || line.steps != 3)) ||
	    ctl->state.phase != UF_OPERATION)
		return -EIO;
	return provision(session);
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
		return 6;
	if (event == 18)
		return 7;
	return event >= 16 && event <= 17 ? event - 12 : 0;
}

static int stream_event(unsigned int event)
{
	bool remap = event == 11 || event == 17;
	struct uf_stream stream = {
		.epoch = bound_epoch, .revision = bound_revision, .generation = epoch(event),
		.rx_sid = remap || event == 15 ? 57 : 53,
		.tx_sid = event == 10 ? 128 : (remap ? 88 : 87)
	};
	int err;

	if (!stream.generation)
		return ctl->net.refresh(ctl->net.pon);
	err = ctl->offer(ctl, &stream);
	if (err)
		return err;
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
	if (!rx)
		return;
	p = skb_put(rx, skb->len - 8);
	memcpy(p, skb->data, 12);
	memcpy(p + 12, skb->data + 20, skb->len - 20);
	rx->protocol = eth_type_trans(rx, wan);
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
	rx->protocol = eth_type_trans(rx, gmac);
	netif_rx(rx);
out:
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
	if (!rx)
		goto out;
	p = skb_put(rx, skb->len);
	memcpy(p, skb->data, skb->len);
	memcpy(p + 12, incoming, sizeof(incoming));
	if (p[payload] == 2)
		p[17] = 0x85;
	if (p[payload] == 3)
		p[17] = 0x43;
	memcpy(p, p + 6, 6);
	ether_addr_copy(p + 6, dev->dev_addr);
	rx->protocol = eth_type_trans(rx, dev);
	netif_rx(rx);
out:
	kfree_skb(skb);
	return NETDEV_TX_OK;
}

static int __init lab_init(void)
{
	static const struct net_device_ops dummy_ops = { .ndo_start_xmit = reply };
	static const struct net_device_ops wan_ops = { .ndo_start_xmit = from_wan };
	static const u8 reserved[] = { 2, 0, 0, 0, 0, 42 };
	struct net_device *peer;
	int err = -ENOMEM;

	static const struct uf_scheduler scheduler = {
		.tcont = 0x8001, .now = lab_time, .prepare = prepare, .submit = submit,
		.apply = apply_assignment, .map_path = map_path,
		.reserve = reserve_entries, .publish = start_entries,
		.quiesce = stop_entries, .release = release_entries,
	};

	root = root_device_register("uf-virtual-rtl9607c");
	if (IS_ERR(root))
		return PTR_ERR(root);
	err = test_tables(root);
	if (err) {
		root_device_unregister(root);
		return err;
	}
	err = -ENOMEM;
	peer = devm_alloc_etherdev(root, 0);
	if (peer) {
		gmac = peer;
		SET_NETDEV_DEV(peer, root);
		strscpy(peer->name, "ufpeer0", IFNAMSIZ);
		peer->netdev_ops = &dummy_ops;
		peer->max_mtu = 1508;
		peer->mtu = 1508;
		peer->priv_flags |= IFF_NO_QUEUE;
		eth_hw_addr_set(peer, reserved);
		err = devm_register_netdev(root, peer);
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
		wan->priv_flags |= IFF_NO_QUEUE;
		eth_hw_addr_random(wan);
		err = devm_register_netdev(root, wan);
	}
	if (!err)
		err = rtl9607c_controller_register(root, table_map, &ctl);
	if (!err) {
		struct uf_scheduler incomplete = scheduler;

		incomplete.submit = NULL;
		rtnl_lock();
		if (ctl->drain(ctl, 1) != -ENOLINK ||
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
	rtnl_lock();
	ctl->detach(ctl);
	WARN_ON(ctl->net.conduit || ctl->online || !ctl->gtc.fault ||
		ctl->drain(ctl, 1) != -ENOLINK);
	rtnl_unlock();
	if (line.irq)
		irq_dispose_mapping(line.irq);
	root_device_unregister(root);
	ctl = NULL;
	WARN_ON(hw.published || hw.reserved || hw.installs != 7 || hw.removals != 8 ||
		ack_bus.commits != 7 || !ack_fault_retired || management.open || management.sent != 14);
}

module_init(lab_init);
module_exit(lab_exit);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Virtual UF-WIFI GPON interface test");
