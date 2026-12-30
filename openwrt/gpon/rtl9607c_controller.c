// SPDX-License-Identifier: GPL-2.0-only
/* Native RTL9607C controller. Registering this object never starts the
 * SerDes or claims a queue. The receiver can only consume messages after
 * the scheduler has obtained the lane and started a synchronized epoch.
 */
#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/random.h>
#include <linux/ktime.h>
#include <linux/math64.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"
#include "rtl9607c_dma.h"

static_assert(UF_9607C_OMCI_MAX == UF_OMCI_MAX);
static_assert(UF_9607C_OMCI_EXTRA == UF_OMCI_EXTRA);
static_assert(UF_9607C_OMCI_BYTES == UF_OMCI_SIZE);
static_assert(UF_DECRYPT == UF_TRAFFIC_DECRYPT);

#define UF_ACK_QUEUE 0x7050c0U
#define UF_ACK_URGENT 0x100U
#define UF_ACK_FULL 0x10U
#define UF_ACK_ENQUEUE 1U

/* Fixed, read-only NOR window confirmed by both SPI and boot ROM
 * checksums on the UF-WIFI rev. A. Never expose raw bytes to userspace.
 */
int uf_read_saved_profile(struct device *dev, unsigned char records[2][64])
{
#ifdef CONFIG_MIPS
	unsigned int i;

	if (!of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_property_read_bool(dev->of_node, "ubnt,gpon-read-only"))
		return -ENODEV;
	for (i = 0; i < 2; i++) {
		void __iomem *rom = ioremap(0x15fa0000U + i * 0x10000U, 64);
		unsigned char confirm[64];

		if (!rom)
			return -ENODEV;
		memcpy_fromio(records[i], rom, 64);
		memcpy_fromio(confirm, rom, 64);
		iounmap(rom);
		if (memcmp(records[i], confirm, 64))
			return -EIO;
	}
	return 0;
#else
	return -ENODEV;
#endif
}

static int uf_ctl_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_controller *c = ctx;

	return regmap_read(c->map, reg, value);
}

#ifdef CONFIG_MIPS
/* The controller has no flash writer. Only fixed blocks in the two NOR
 * partitions checked against this board's backup are mapped. No user
 * input can select a partition, offset, length or device.
 */
static int uf_eu_block(void *ctx, unsigned int offset, unsigned char *block)
{
	void __iomem *rom;
	unsigned char *confirm = ctx;

	if (offset % UF_EU_BLOCK ||
	    !((offset >= 0x44000 && offset < 0x80000) ||
	      (offset >= 0x1fe0000 && offset < 0x1ff0000)))
		return -ERANGE;
	rom = ioremap(0x14000000U + offset, UF_EU_BLOCK);
	if (!rom)
		return -ENODEV;
	memcpy_fromio(block, rom, UF_EU_BLOCK);
	memcpy_fromio(confirm, rom, UF_EU_BLOCK);
	iounmap(rom);
	return memcmp(block, confirm, UF_EU_BLOCK) ? -EIO : 0;
}

static int uf_eu_read(struct uf_europa *out)
{
	struct uf_eu_work *work = kvzalloc(sizeof(*work), GFP_KERNEL);
	unsigned char *confirm = kmalloc(UF_EU_BLOCK, GFP_KERNEL);
	int rc = work && confirm ? uf_europa_load(confirm, uf_eu_block, work, out) : -ENOMEM;

	kvfree_sensitive(work, sizeof(*work));
	kfree_sensitive(confirm);
	return rc;
}

static void uf_eu_release(void *p)
{
	kfree_sensitive(p);
}

static int uf_eu_probe(struct device *dev, struct uf_controller *c)
{
	struct uf_europa *profile;
	struct uf_startup s;
	int rc;

	if (!of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_property_read_bool(dev->of_node, "ubnt,gpon-read-only") ||
	    uf_startup_read(c, uf_ctl_read, &s) || s.mode != UF_MODE_OFF ||
	    s.rst_done || s.soft_rst)
		return -ENODEV;

	profile = kzalloc(sizeof(*profile), GFP_KERNEL);
	if (!profile)
		return -ENOMEM;
	rc = uf_ctl_profile(profile);
	if (rc) {
		kfree_sensitive(profile);
		return rc;
	}
	rc = devm_add_action_or_reset(dev, uf_eu_release, profile);
	if (rc)
		return rc;
	c->factory = profile;
	return 1;
}
#endif

/* Process context. Both copies of this unit's profile, from the flash. */
int uf_ctl_profile(struct uf_europa *out)
{
#ifdef CONFIG_MIPS
	if (of_machine_is_compatible("ubnt,uf-wifi"))
		return uf_eu_read(out);
#endif
	return -ENODEV;
}

static unsigned long long uf_ctl_time(void *ctx)
{
	return ktime_get_ns();
}

/* PLM_DEQ is a strobe. Do not echo status bits or coalesce the two
 * writes. The caller faults the entire epoch on an uncertain completion.
 */
static int uf_ctl_dequeue(void *ctx, unsigned long long epoch, unsigned int high)
{
	struct uf_controller *c = ctx;
	int err;

	ASSERT_RTNL();
	if (!c->net.conduit || !epoch || epoch != c->gtc.epoch || c->gtc.fault ||
	    high != c->dequeue_low)
		return -EPROTO;
	err = regmap_write(c->map, UF_RX_HEAD, high);
	if (!err && high)
		c->io.consumed++;
	if (!err)
		c->dequeue_low = !high;
	return err;
}

static int uf_ack_ready(struct uf_controller *c, unsigned long long epoch, unsigned int id)
{
	struct uf_channel_sample sample;
	unsigned int status;
	int err;

	if (!c->net.conduit || !epoch || epoch != c->gtc.epoch || c->gtc.fault ||
	    c->state.phase != UF_OPERATION || id != c->state.id)
		return -ENOLINK;
	err = c->gtc.automatic ? uf_rxtx_check(c) : 0;
	if (!err)
		err = uf_check_assignment(c, uf_ctl_read, id);
	if (!err)
		err = uf_channel_stable(c, uf_ctl_read, &sample);
	if (err)
		return err;
	if (!uf_tx_allowed(&c->gtc, &sample) || sample.state != UF_OPERATION || sample.id != id)
		return -ENOLINK;
	err = uf_word(c, uf_ctl_read, UF_ACK_QUEUE, &status);
	if (err)
		return err;
	if ((status & 0x701U) != UF_ACK_URGENT)
		return -ESTALE;
	return status & UF_ACK_FULL ? -ENOSPC : 0;
}

/* Drain only CPU-owned copies. The physical owner must fence DMA first. */
void uf_omcc_flush(struct uf_controller *c)
{
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;

	ASSERT_RTNL();
	spin_lock_irqsave(&q->lock, flags);
	q->accepting = false;
	q->inband_active = false;
	q->inband_check = q->inband_reported = 0;
	q->rx2_check = q->rx2_reported = 0;
	WRITE_ONCE(q->awaiting_rx, false);
	q->epoch = 0;
	q->rx_revision = q->prior_revision = 0;
	memset(q->prior_tci, 0, sizeof(q->prior_tci));
	q->rx_timeout_ns = q->held_deadline_ns = 0;
	bitmap_zero(q->stale, UF_OMCC_MAX_RX);
	bitmap_zero(q->preopen, UF_OMCC_MAX_RX);
	q->sid = q->gem = q->reason = 0;
	while (q->rx_count) {
		kfree_sensitive(q->rx[q->rx_head].long_wire);
		q->rx_head = (q->rx_head + 1) % UF_OMCC_DEPTH;
		q->rx_count--;
	}
	q->rx_head = 0;
	memzero_explicit(q->rx, sizeof(q->rx));
	/* POPUP retains the MIB. Commit only a notification reclaimed
	 * before the fence. An unconfirmed alarm remains reportable. */
	uf_pm_confirm(&c->gtc.mib.pm, q->notice_done);
	c->gtc.mib.pm.pending.cookie = 0;
	q->notice_done = 0;
	q->tx_head = 0;
	WRITE_ONCE(q->tx_count, 0);
	q->failure = 0;
	memzero_explicit(q->tx, sizeof(q->tx));
	spin_unlock_irqrestore(&q->lock, flags);
	/* A submission failure may call flush from the worker itself. */
	cancel_delayed_work(&q->drain);
	uf_download_clear(&c->gtc.download, c->gtc.profile.management);
	/* Never reuse an old completion cookie after a new assignment. */
}

static void uf_omcc_count(u32 *value)
{
	if (*value != U32_MAX)
		(*value)++;
}

/* TX is ordered. A held DMA request can predate any CPU copy, including
 * one queued directly during a stall. Check all eight RX slots. */
static int uf_omcc_status_locked(struct uf_omcc_queues *q)
{
	struct uf_controller *c = container_of(q, struct uf_controller, queues);
	unsigned int i;
	u64 now;

	lockdep_assert_held(&q->lock);
	/* Only automatic sessions publish the management queue. Disarming
	 * supervision also closes admission during asynchronous teardown. */
	if (!q->failure && q->accepting && !uf_supervision_current(c))
		q->failure = -ETIMEDOUT;
	if (q->failure || (!q->tx_count && !q->rx_count && !q->held_deadline_ns))
		return q->failure;
	now = ktime_get_ns();
	if (q->tx_count && now >= q->tx[q->tx_head].deadline_ns)
		q->failure = -ETIMEDOUT;
	for (i = 0; i < q->rx_count; i++)
		if (now >= q->rx[(q->rx_head + i) % UF_OMCC_DEPTH].deadline_ns)
			break;
	if (i < q->rx_count || (q->held_deadline_ns && now >= q->held_deadline_ns)) {
		uf_omcc_count(&q->stats.expired);
		q->failure = -ETIMEDOUT;
	}
	return q->failure;
}

/* Allow observations of the committed MIB across data path revisions.
 * The parser still checks support, masks, sequence and snapshot lifetime. */
static bool uf_omcc_read_request(const u8 *wire)
{
	switch (wire[2]) {
	case 0x49: /* Get */
	case 0x4b: case 0x4c: /* Get All Alarms, Next */
	case 0x4d: case 0x4e: /* MIB Upload, Next */
	case 0x5a: /* Get Next */
	case 0x5c: /* Get Current Data */
		return true;
	default:
		return false;
	}
}

static unsigned int uf_omcc_priority(const u8 *wire)
{
	return wire[3] == 11 ? 2 : wire[0] >> 7;
}

/* A self-test can emit an acknowledgement followed by a Test Result.
 * Keep the RX slot intact until both have room in the ordered ring. */
static unsigned int uf_omcc_replies(const u8 *wire)
{
	return wire[2] == 0x14 ? 0 : wire[2] == 0x52 ? 2 : 1;
}

static bool uf_omcc_tx_room(const struct uf_omcc_queues *q)
{
	const struct uf_omcc_packet *head = &q->rx[q->rx_head];

	return q->tx_count + uf_omcc_replies(head->long_wire ?: head->frame.bytes) <= UF_OMCC_DEPTH;
}

static bool uf_omcc_request(const struct uf_controller *c, const u8 *wire)
{
	/* Only a valid Start can precede an unacknowledged section. NAPI
	 * need not inspect the mutable transfer state owned by RTNL. */
	return (wire[2] & 0xe0) == 0x40 ||
		(wire[2] == 0x14 && !c->queues.awaiting_rx && uf_be16(wire + 4) == 7 &&
		 uf_image_sink(&c->gtc.profile));
}

/* Both NAPI paths have checked their own hardware metadata before copying. */
static int uf_omcc_copy_locked(struct uf_controller *c, u64 epoch, unsigned int revision,
			       unsigned int gem, const u8 *wire, size_t len, u64 deadline, bool prior)
{
	struct uf_omcc_queues *q = &c->queues;
	struct uf_omcc_packet *slot;
	u32 current_revision = READ_ONCE(c->gtc.revision);
	int err = 0;

	lockdep_assert_held(&q->lock);
	if (!q->accepting)
		err = -ENOLINK;
	else if (uf_omcc_status_locked(q)) {
		/* An RX interrupt can precede the next watchdog tick. */
		err = q->failure;
		schedule_delayed_work(&q->drain, 0);
	} else if (epoch != q->epoch || gem != q->gem || revision != q->rx_revision ||
		   revision > current_revision || (revision != current_revision && q->awaiting_rx))
		err = -ESTALE;
	if (!err) {
		/* Check the PDU, excluding any extra GMAC bytes, before taking
		 * a slot or qualifying the first frame after cutover. */
		len = uf_omci_received(wire, len);
		err = wire[3] == 11 && !c->gtc.profile.extended ? -EOPNOTSUPP :
		      uf_omci_integrity(wire, len);
		/* A reflected reply or an autonomous notification cannot
		 * establish the downstream request path or consume a TX slot. */
		if (!err && !uf_omcc_request(c, wire))
			err = -EOPNOTSUPP;
		/* RTNL can still be committing a Set. Copies keep the queue's
		 * earlier revision until the worker rechecks them. For old DMA
		 * slots filter uncached writes without reading the live cache. */
		if (!err && prior && (!q->prior_revision || q->prior_revision >= revision ||
		    (!uf_omcc_read_request(wire) &&
		     q->prior_tci[uf_omcc_priority(wire)] != uf_be16(wire))))
			err = -ESTALE;
	}
	if (!err && q->rx_count == UF_OMCC_DEPTH)
		err = -ENOSPC;
	if (!err) {
		slot = &q->rx[(q->rx_head + q->rx_count) % UF_OMCC_DEPTH];
		if (len > sizeof(slot->frame.bytes)) {
			slot->long_wire = kmemdup(wire, len, GFP_ATOMIC);
			if (!slot->long_wire)
				return -ENOMEM;
		} else {
			memcpy(slot->frame.bytes, wire, len);
		}
		slot->frame.len = len;
		slot->deadline_ns = deadline ?: ktime_get_ns() + q->rx_timeout_ns;
		slot->epoch = epoch;
		slot->revision = prior ? q->prior_revision : revision;
		slot->sid = q->sid;
		slot->gem = gem;
		q->rx_count++;
		uf_omcc_count(&q->stats.rx);
		if (q->rx_count == 1)
			schedule_delayed_work(&q->drain, 0);
	}
	return err;
}

static int uf_omcc_enqueue_locked(struct uf_controller *c, u64 epoch, unsigned int revision,
				  const struct uf_gmac_rx *desc, unsigned int gem, const u8 *wire,
				  size_t len, u64 deadline, bool prior)
{
	struct uf_omcc_queues *q = &c->queues;
	int err = uf_gmac_mgmt_rx_size(desc, q->reason, q->sid, len, len >= 14 && wire[3] == 11);

	return err ?: uf_omcc_copy_locked(c, epoch, revision, gem, wire, len, deadline, prior);
}

/* RX1 has the switch tag after byte 12, not in the descriptor. Require
 * the reserved PON trap, a complete request and the full G.988 MIC.
 * The device identifier and declared length determine the MIC offset.
 * The caller holds the GMAC binding lock until the copy completes. */
static int uf_omcc_inband(struct uf_controller *c, u64 epoch, u32 revision, u32 sid,
			   u32 gem, const u8 *frame, size_t len)
{
	struct uf_omcc_queues *q = &c->queues;
	u8 local[UF_OMCI_SIZE], *wire = local;
	size_t size = UF_OMCI_SIZE;
	unsigned long flags;
	u32 stage = 1;
	int err = -EACCES;

	if (!frame || len < 12 + UF_TAG_LEN || !uf_gmac_from_pon(frame + 12, UF_TAG_LEN))
		return -EINVAL;
	spin_lock_irqsave(&q->lock, flags);
	if (!q->accepting || q->failure || epoch != q->epoch || revision != q->rx_revision ||
	    !revision || gem != q->gem || sid != q->sid || sid != UF_OMCC_SID ||
	    !uf_gmac_mgmt_reason(q->reason) || !READ_ONCE(c->gtc.operational) ||
	    READ_ONCE(c->gtc.fault) || !READ_ONCE(c->io.running) ||
	    !uf_supervision_current(c) || q->held_deadline_ns) {
		err = -ENOLINK;
		goto out;
	}
	if (frame[15] != q->reason)
		goto record;
	stage = 2;
	if ((((frame[16] & 31U) << 2) | (frame[17] >> 6)) != sid)
		goto record;
	stage = 3;
	if (frame[3] == 11)
		size = 14U + uf_be16(frame + 8);
	if (size > UF_OMCI_MAX || len < size + UF_TAG_LEN ||
	    (len != size + UF_TAG_LEN && len != 60 && len != 64 && len != 68))
		goto record;
	stage = 4;
	if (!uf_omcc_request(c, frame) ||
	    (frame[3] == 11 ? !c->gtc.profile.extended :
	     frame[3] != 10 || uf_be16(frame + 42 + UF_TAG_LEN) != 40))
		goto record;
	/* Keep the baseline path allocation-free. The two-byte length is
	 * bounded above before any allocation or copy from the DMA buffer. */
	if (size > sizeof(local)) {
		wire = kmalloc(size, GFP_ATOMIC);
		if (!wire) {
			err = -ENOMEM;
			goto record;
		}
	}
	memcpy(wire, frame, 12);
	memcpy(wire + 12, frame + 12 + UF_TAG_LEN, size - 12);
	stage = 5;
	err = uf_omcc_copy_locked(c, epoch, revision, gem, wire, size, 0, false);
	if (err == -EBADMSG)
		goto wipe;
	/* RX1 releases the frame on refusal. Unlike a held RX2 descriptor,
	 * this request cannot be retried locally or counted by the RX2 poller. */
	if (err == -ENOSPC)
		uf_omcc_count(&q->stats.stalled);
	stage = 6;
	if (!err) {
		stage = 7;
		q->inband_active = true;
		WRITE_ONCE(q->awaiting_rx, false);
	}
wipe:
	if (wire != local)
		kfree_sensitive(wire);
	else
		memzero_explicit(local, sizeof(local));
record:
	if (stage > (q->inband_check >> 16))
		WRITE_ONCE(q->inband_check, (stage << 16) | len);
out:
	spin_unlock_irqrestore(&q->lock, flags);
	return err;
}

int uf_omcc_enqueue(struct uf_controller *c, u64 epoch, unsigned int revision,
		    const struct uf_gmac_rx *desc, unsigned int gem, const u8 *wire, size_t len)
{
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	int err;

	if (!wire || len < 14 || len > UF_OMCI_MAX + UF_OMCI_EXTRA)
		return -EMSGSIZE;
	spin_lock_irqsave(&q->lock, flags);
	/* A software copy cannot qualify an unproven DMA ring. */
	err = q->awaiting_rx || q->inband_active ? -EAGAIN :
	      revision != READ_ONCE(c->gtc.revision) ? -ESTALE :
	      uf_omcc_enqueue_locked(c, epoch, revision, desc, gem, wire, len, 0, false);
	spin_unlock_irqrestore(&q->lock, flags);
	return err;
}

/* A successful command is not proof that the device acted on it.
 * Sample the dedicated gate and mask under the same lock as the ISR.
 * During shutdown only the mask is known until gate closure. */
enum uf_rx_phase { UF_RX_CLOSED, UF_RX_OPEN, UF_RX_STOPPING };

static struct uf_rx_storage uf_rx_storage_of(struct uf_gmac_omcc_rx *r)
{
	return (struct uf_rx_storage){
		.ring = r, .desc = r->desc, .data = r->data, .buffers = lower_32_bits(r->buffers),
		.layout = { .base = lower_32_bits(r->base), .count = r->count,
			    .stride = r->stride, .shift = r->shift },
	};
}

/* Valid dimensions alone do not identify an allocation. In particular
 * a new stride can be legal yet extend beyond the original buffers.
 * The binding stays immutable until IRQ dispatch and NAPI are drained. */
bool uf_rx_storage_matches(const struct uf_rx_storage *s, const struct uf_gmac_omcc_rx *r)
{
	return r && r == s->ring && r->desc == s->desc && r->data == s->data &&
		r->base == s->layout.base && r->buffers == s->buffers &&
		r->stride == s->layout.stride && r->shift == s->layout.shift &&
		r->count == s->layout.count;
}

bool uf_omcc_rx_bound(const struct uf_controller *c)
{
	return uf_rx_storage_matches(&c->omcc.storage, c->omcc.rx);
}

static int uf_rx_observe_locked(struct uf_controller *c, enum uf_rx_phase phase, bool masked)
{
	struct uf_rx_state state = { U32_MAX, U32_MAX };
	int err;

	lockdep_assert_held(&c->omcc.poller->lock);
	err = c->omcc.ops.rx_state(c, &state);
	if (err)
		return err < 0 ? err : -EIO;
	if (state.gate_open > 1 || state.irq_masked != masked)
		return -EIO;
	if (phase == UF_RX_CLOSED && state.gate_open)
		return -EBUSY;
	if (phase == UF_RX_OPEN && !state.gate_open)
		return -ENOLINK;
	return 0;
}

/* A closed gate does not imply an empty interrupt latch. A ring that
 * never ran must not have an event, and nobody may clear one for it. A
 * running ring latches the frames that the worker dropped. The first
 * rearm of this session acknowledges that. */
static int uf_rx_quiet_locked(struct uf_controller *c)
{
	int err = uf_rx_observe_locked(c, UF_RX_CLOSED, true);

	if (err)
		return err;
	err = c->omcc.ops.rx_pending(c);
	if (err > 1)
		return -EIO;
	return err == 1 ? (c->omcc.rx->running ? 0 : -EBUSY) : err;
}

/* The owner's fence can sleep. Check the poller again after it returns
 * and require a fresh snapshot before touching either allocation. */
static int uf_rx_fence(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	struct uf_controller *owner;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	if (!p || p->owner || p->enabled)
		return -EBUSY;
	if (!uf_omcc_rx_bound(c))
		return -ESTALE;
	owner = c->omcc.rx->owner;
	err = c->omcc.ops.rx_fenced(c);
	if (err)
		return err < 0 ? err : -EIO;
	if (p != c->omcc.poller || !uf_omcc_rx_bound(c) || c->omcc.rx->owner != owner)
		return -ESTALE;
	spin_lock_irqsave(&p->lock, flags);
	err = p->owner || p->enabled ? -EBUSY : uf_rx_observe_locked(c, UF_RX_CLOSED, true);
	spin_unlock_irqrestore(&p->lock, flags);
	if (!err && (p != c->omcc.poller || !uf_omcc_rx_bound(c) || c->omcc.rx->owner != owner))
		return -ESTALE;
	return err;
}

int uf_omcc_retire_rx(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	int err;

	ASSERT_RTNL();
	if (!r && !c->omcc.storage.ring)
		return 0;
	if (!uf_omcc_rx_bound(c))
		return -ESTALE;
	if (!r->owner)
		return r->epoch ? -ESTALE : 0;
	if (r->owner != c)
		return -ESTALE;
	err = uf_rx_fence(c);
	if (err)
		return err;
	dma_rmb();
	return uf_gmac_omcc_rx_retire(r, c);
}

static bool uf_rx_current(const struct uf_controller *c)
{
	const struct uf_gmac_omcc_rx *r = c->omcc.rx;

	return uf_omcc_rx_bound(c) && r->owner == c && r->epoch && r->epoch == c->gtc.epoch &&
		r->epoch == c->omcc.service.epoch && r->gem == c->omcc.service.gem;
}

/* RTNL pins the device, but a reset or a stale completion may have
 * changed the shared layout since optical startup. Check both shared
 * rings, including disjoint DMA spans, before inspecting the source.
 * Never hold the IRQ lock over register walks or descriptor scans. */
static int uf_rx_prepare_check(struct uf_controller *c, bool armed)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_gmac_tx_port *port = rtl9607c_gmac_data_port(m->ops.tx_dev);
	struct uf_omcc_poller *p = m->poller;
	struct uf_gmac_omcc_rx *r = m->rx;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	if (!port || port->ndev != c->net.conduit || port->ndev != m->ops.tx_dev ||
	    port->rx != r || &port->poller != p)
		return -ENODEV;
	err = uf_gmac_check_shared(port);
	if (err)
		return err;
	spin_lock_irqsave(&p->lock, flags);
	if (p->enabled || p->owner || p->interrupt || p->armed)
		err = -EBUSY;
	else
		err = uf_rx_quiet_locked(c);
	spin_unlock_irqrestore(&p->lock, flags);
	if (err)
		return err;
	if (!c->io.running || c->queues.accepting || m->active ||
	    !c->gtc.epoch || m->service.epoch != c->gtc.epoch ||
	    !uf_omcc_rx_bound(c) || r != m->rx || port->rx != r || p != m->poller ||
	    r->held_revision || (r->head && !r->running))
		return -ESTALE;
	if (!armed)
		return r->owner || r->epoch || r->gem ? -EBUSY : 0;
	return uf_rx_current(c) ? uf_gmac_omcc_rx_ready(r) : -ESTALE;
}

int uf_omcc_confirm_rx(struct uf_controller *c)
{
	const struct uf_rx_layout *expected = &c->omcc.storage.layout;
	unsigned int pass;
	int err;

	ASSERT_RTNL();
	if (!uf_rx_current(c))
		return -ESTALE;
	for (pass = 0; pass < 2; pass++) {
		/* Never let a short second read inherit an earlier value.
		 * Count and stride are nonzero. Base and shift may be zero. */
		struct uf_rx_layout actual = { .base = ~expected->base, .shift = ~expected->shift };

		err = c->omcc.ops.rx_readback(c, &actual);
		if (err)
			return err < 0 ? err : -EIO;
		if (!uf_rx_current(c))
			return -ESTALE;
		if (actual.base != expected->base || actual.count != expected->count ||
		    actual.stride != expected->stride || actual.shift != expected->shift)
			return -EIO;
	}
	return 0;
}

/* Called with the stream gated, the old poller drained and RTNL held.
 * Preserve ownership on any publication error until a confirmed fence.
 * The registers are written once per GMAC start. Later sessions continue
 * at the ring's current place, after dropping what arrived in between. */
int uf_omcc_arm_rx(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_rx_layout layout;
	unsigned int i;
	int err;

	ASSERT_RTNL();
	if (!c->io.running || !uf_omcc_rx_bound(c) ||
	    !c->gtc.epoch || c->gtc.epoch != c->omcc.service.epoch)
		return -ENOLINK;
	if (r->owner || r->epoch || (r->head && !r->running) || r->held_revision ||
	    c->omcc.active || c->queues.accepting)
		return -EBUSY;
	err = uf_rx_fence(c);
	if (!err)
		err = uf_rx_prepare_check(c, false);
	if (!err && r->running)
		err = uf_gmac_omcc_rx_resume(r);
	if (err)
		return err;
	r->owner = c;
	r->epoch = c->omcc.service.epoch;
	r->gem = c->omcc.service.gem;
	for (i = 0; !r->running && i < r->count; i++)
		uf_gmac_rx_arm(&r->desc[i], r->buffers + i * r->stride,
			       r->stride, i == r->count - 1);
	layout = c->omcc.storage.layout;
	dma_wmb();
	err = uf_rx_prepare_check(c, true);
	if (!err && !r->running)
		err = c->omcc.ops.rx_publish(c, &layout);
	if (err)
		return err < 0 ? err : -EIO;
	err = uf_omcc_confirm_rx(c);
	return err ?: uf_rx_prepare_check(c, true);
}

/* The descriptor carries no service revision. Mark every completion
 * visible at cutover, including ones beyond a gap or a stalled head.
 * A pre-open mark always wins, even after a later data path change. */
static void uf_omcc_mark_stale_locked(struct uf_omcc_queues *q, const struct uf_gmac_omcc_rx *r,
				      bool opening)
{
	u32 i;

	lockdep_assert_held(&q->lock);
	for (i = 0; i < r->count; i++)
		if (!(READ_ONCE(r->desc[i].opts1) & BIT(31))) {
			__set_bit(i, q->stale);
			if (opening)
				__set_bit(i, q->preopen);
		}
}

/* Track hardware progress only. A held descriptor may advance on a
 * later poll. Pre-open completions and old assignments are not evidence. */
static void uf_omcc_rx2_progress(struct uf_omcc_queues *q, u32 opts, int rc)
{
	u32 stage;

	lockdep_assert_held(&q->lock);
	if (rc == -ESTALE || rc == -ENOLINK)
		return;
	if ((opts & 0xb9200000U) != 0x30000000U)
		stage = 1;
	else if (rc == -EACCES)
		stage = 2;
	else if (rc == -EMSGSIZE)
		stage = 3;
	else if (rc == -EOPNOTSUPP)
		stage = 4;
	else if (rc == -EBADMSG)
		stage = 5;
	else
		stage = rc ? 6 : 7;
	if (stage > (q->rx2_check >> 16))
		WRITE_ONCE(q->rx2_check, (stage << 16) | (opts & 0xfffU));
}

/* One serialized poller. Count both accepted and dropped frames against
 * budget. Report the first drop, unless a stall or fault takes priority.
 * -ENOSPC leaves the descriptor with the CPU until rx_ready(). A changed
 * address or end marker makes further DMA unsafe. Fence via the worker.
 */
static int uf_omcc_poll(struct uf_controller *c, unsigned int budget, unsigned int *done)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	int dropped = 0;

	*done = 0;
	if (!r)
		return -ENOLINK;
	while (*done < budget) {
		u32 offset;
		struct uf_gmac_rx_desc *d;
		bool last, prior;
		struct uf_gmac_rx meta;
		u32 revision;
		int rc;

		spin_lock_irqsave(&q->lock, flags);
		if (!q->accepting || q->failure) {
			rc = q->failure ?: -ENOLINK;
			spin_unlock_irqrestore(&q->lock, flags);
			return rc;
		}
		if (!uf_omcc_rx_bound(c) || r->owner != c || r->head >= r->count)
			goto bad_ring;
		offset = r->head * r->stride;
		d = &r->desc[r->head];
		last = r->head == r->count - 1;
		rc = uf_gmac_rx_done(&meta, d, r->buffers + offset, r->stride - r->shift);
		if (rc == -EAGAIN) {
			spin_unlock_irqrestore(&q->lock, flags);
			break;
		}
		if (rc == -EIO || !!(READ_ONCE(d->opts1) & BIT(30)) != last)
			goto bad_ring;
		prior = __test_and_clear_bit(r->head, q->stale);
		revision = prior ? q->rx_revision : (r->held_revision ?: q->rx_revision);
		if (__test_and_clear_bit(r->head, q->preopen))
			rc = -ESTALE;
		else if (rc >= 0) {
			rc = uf_omcc_enqueue_locked(c, r->epoch, revision, &meta, r->gem,
						    r->data + offset + r->shift, rc, q->held_deadline_ns,
						    prior);
			/* The first post-cutover completion matched the mapping,
			 * EOR, tag, source, session and OMCI integrity checks. */
			if (!rc && q->awaiting_rx)
				WRITE_ONCE(q->awaiting_rx, false);
		}
		if (!prior)
			uf_omcc_rx2_progress(q, READ_ONCE(d->opts1), rc);
		if (rc == -ENOSPC || q->failure) {
			if (prior)
				__set_bit(r->head, q->stale);
			if (rc == -ENOSPC && !r->held_revision) {
				uf_omcc_count(&q->stats.stalled);
				r->held_revision = revision;
				if (!q->held_deadline_ns)
					q->held_deadline_ns = ktime_get_ns() + q->rx_timeout_ns;
			}
			spin_unlock_irqrestore(&q->lock, flags);
			return rc;
		}
		if (rc == -ESTALE)
			uf_omcc_count(&q->stats.stale);
		if (rc && !dropped)
			dropped = rc;
		r->held_revision = 0;
		q->held_deadline_ns = 0;
		memzero_explicit(r->data + offset, r->stride);
		uf_gmac_rx_arm(d, r->buffers + offset, r->stride, last);
		r->head = last ? 0 : r->head + 1;
		spin_unlock_irqrestore(&q->lock, flags);
		(*done)++;
	}
	return dropped;
bad_ring:
	q->failure = -EIO;
	schedule_delayed_work(&q->drain, 0);
	spin_unlock_irqrestore(&q->lock, flags);
	return -EIO;
}

/* IRQ, NAPI completion and a space notification share this lock. None
 * of them may take RTNL. A bus fault is terminal for the binding, even
 * if a later read succeeds. Leave cleanup to the RTNL worker. */
static void uf_rx_irq_fault(struct uf_omcc_poller *p)
{
	struct uf_controller *c = p->owner;
	struct uf_omcc_queues *q = &c->queues;

	lockdep_assert_held(&p->lock);
	p->armed = false;
	p->failed = true;
	c->omcc.ops.rx_mask(c, true);
	spin_lock(&q->lock);
	if (!q->failure)
		q->failure = -EIO;
	schedule_delayed_work(&q->drain, 0);
	spin_unlock(&q->lock);
}

static void uf_rx_schedule_locked(struct uf_omcc_poller *p, bool ack)
{
	struct uf_controller *c = p->owner;

	lockdep_assert_held(&p->lock);
	if (!p->enabled || p->failed)
		return;
	p->armed = false;
	p->waiting = false;
	if (c->omcc.ops.rx_mask(c, true) || uf_rx_observe_locked(c, UF_RX_OPEN, true) ||
	    (ack && c->omcc.ops.rx_ack(c))) {
		uf_rx_irq_fault(p);
		return;
	}
	if (napi_schedule_prep(&p->napi))
		__napi_schedule(&p->napi);
}

static bool uf_omcc_irq_locked(struct uf_omcc_poller *p)
{
	int pending = p->owner->omcc.ops.rx_pending(p->owner);

	lockdep_assert_held(&p->lock);
	if (!pending)
		return false;
	if (pending != 1)
		uf_rx_irq_fault(p);
	else
		uf_rx_schedule_locked(p, true);
	return true;
}

/* After the periodic route and ring checks, recover a missed interrupt
 * through the normal masked NAPI path. Never clear a shared LAN event.
 * Take the GMAC lock before the queue lock, as in uf_rx_irq_fault(). */
static int uf_omcc_watch_rx(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	bool ready = false;
	int pending, err = 0;

	ASSERT_RTNL();
	if (!p)
		return -ENOLINK;
	spin_lock_irqsave(&p->lock, flags);
	if (p->owner != c || !p->enabled || p->failed) {
		err = -EIO;
		goto out;
	}
	if (!p->armed || p->waiting)
		goto out;
	spin_lock(&q->lock);
	if (!uf_omcc_rx_bound(c) || !q->accepting || q->epoch != r->epoch ||
	    q->rx_revision != c->gtc.revision || r->head >= r->count)
		err = -ESTALE;
	else if (uf_omcc_status_locked(q))
		err = q->failure;
	else if (!(READ_ONCE(r->desc[r->head].opts1) & BIT(31))) {
		ready = true;
		if (!q->held_deadline_ns)
			q->held_deadline_ns = ktime_get_ns() + q->rx_timeout_ns;
	}
	spin_unlock(&q->lock);
	if (ready) {
		pending = c->omcc.ops.rx_pending(c);
		if (pending != 0 && pending != 1)
			uf_rx_irq_fault(p);
		else
			uf_rx_schedule_locked(p, pending == 1);
		if (p->failed)
			err = -EIO;
		else {
			spin_lock(&q->lock);
			uf_omcc_count(&q->stats.recovered);
			spin_unlock(&q->lock);
		}
	}
out:
	spin_unlock_irqrestore(&p->lock, flags);
	return err;
}

/* A completion can land between the last empty poll and unmask. Check
 * both the latch and the next descriptor, including a device that does
 * not latch events while masked. Limit empty repeats on a stuck latch. */
static void uf_rx_rearm_locked(struct uf_omcc_poller *p, unsigned int done)
{
	struct uf_controller *c = p->owner;
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	int pending;
	bool ready;

	lockdep_assert_held(&p->lock);
	if (!uf_omcc_rx_bound(c) || r->head >= r->count ||
	    c->omcc.ops.rx_mask(c, false) || uf_rx_observe_locked(c, UF_RX_OPEN, false)) {
		uf_rx_irq_fault(p);
		return;
	}
	p->armed = true;
	pending = c->omcc.ops.rx_pending(c);
	ready = !(READ_ONCE(r->desc[r->head].opts1) & BIT(31));
	if ((pending != 0 && pending != 1) || (pending && !ready && !done && p->replay)) {
		uf_rx_irq_fault(p);
		return;
	}
	p->replay = pending && !ready && !done;
	if (pending || ready)
		uf_rx_schedule_locked(p, pending);
}

/* Budget exhaustion asks NAPI for another pass, including the exact
 * boundary case. While stalled leave the source masked. Only a dequeue
 * can supply the space needed by this same CPU-owned descriptor. */
static int uf_omcc_napi(struct napi_struct *napi, int budget)
{
	struct uf_omcc_poller *p = container_of(napi, struct uf_omcc_poller, napi);
	unsigned long flags;
	unsigned int done;
	int rc;

	if (budget <= 0)
		return 0;
	rc = uf_omcc_poll(p->owner, budget, &done);
	if (done == budget)
		return budget;
	spin_lock_irqsave(&p->lock, flags);
	if (napi_complete_done(napi, done) && p->enabled && !p->failed) {
		if (rc == -ENOSPC)
			p->waiting = true;
		else if (rc == -EIO || rc == -ENOLINK || rc == -ETIMEDOUT)
			p->failed = true;
		else
			uf_rx_rearm_locked(p, done);
	}
	spin_unlock_irqrestore(&p->lock, flags);
	return done;
}

/* No source is unmasked until Configure_Port-ID has been acknowledged
 * and the controller is accepting requests. Refuse a stale interrupt
 * rather than clearing somebody else's completion on attachment. */
int uf_omcc_start_irq(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	struct uf_omcc_ops *ops = &c->omcc.ops;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	if (!p || !uf_omcc_rx_bound(c) || c->omcc.rx->owner != c || !netif_running(ops->tx_dev))
		return -ENOLINK;
	if (p->enabled || p->owner)
		return -EBUSY;
	spin_lock_irqsave(&p->lock, flags);
	err = ops->rx_mask(c, true);
	if (!err)
		err = uf_rx_quiet_locked(c);
	spin_unlock_irqrestore(&p->lock, flags);
	if (err)
		return err < 0 ? err : -EBUSY;
	netif_napi_add_weight(ops->tx_dev, &p->napi, uf_omcc_napi, UF_OMCC_DEPTH);
	napi_enable(&p->napi);
	spin_lock_irqsave(&p->lock, flags);
	p->owner = c;
	p->interrupt = uf_omcc_irq_locked;
	p->armed = p->waiting = p->failed = p->replay = false;
	WRITE_ONCE(p->enabled, true);
	spin_unlock_irqrestore(&p->lock, flags);
	return 0;
}

/* Stop admission and rearming without waiting for NAPI. On line failure
 * the optical interlock must run before the potentially sleeping drain.
 * RTNL keeps this poller attached across both steps. */
int uf_omcc_mask_irq(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	spin_lock_irqsave(&c->queues.lock, flags);
	c->queues.accepting = false;
	spin_unlock_irqrestore(&c->queues.lock, flags);
	if (!p || !p->owner)
		return 0;
	if (p->owner != c)
		return -ESTALE;
	spin_lock_irqsave(&p->lock, flags);
	WRITE_ONCE(p->enabled, false);
	p->armed = false;
	err = c->omcc.ops.rx_mask(c, true);
	if (!err)
		err = uf_rx_observe_locked(c, UF_RX_STOPPING, true);
	p->interrupt = NULL;
	spin_unlock_irqrestore(&p->lock, flags);
	return err;
}

void uf_omcc_drain_irq(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	unsigned long flags;

	ASSERT_RTNL();
	if (!p || p->owner != c)
		return;
	napi_disable(&p->napi);
	netif_napi_del(&p->napi);
	spin_lock_irqsave(&p->lock, flags);
	memset(&p->napi, 0, sizeof(p->napi));
	p->owner = NULL;
	spin_unlock_irqrestore(&p->lock, flags);
}

void uf_omcc_rx_ready(struct uf_controller *c)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	unsigned long flags;

	ASSERT_RTNL();
	spin_lock_irqsave(&p->lock, flags);
	/* Mark a concurrent NAPI pass missed even if it has not yet
	 * reported its wait. The dequeue already made space for it. */
	if (p->owner == c && c->omcc.active)
		uf_rx_schedule_locked(p, false);
	spin_unlock_irqrestore(&p->lock, flags);
}

int uf_omcc_drain_one(struct uf_controller *c)
{
	struct uf_omcc_queues *q = &c->queues;
	struct uf_omcc_packet packet;
	const u8 *wire;
	unsigned long flags;
	bool wake;
	int err;

	ASSERT_RTNL();
	spin_lock_irqsave(&q->lock, flags);
	if (uf_omcc_status_locked(q) || !q->rx_count) {
		err = q->failure ?: (q->accepting ? -EAGAIN : -ENOLINK);
		if (q->failure)
			schedule_delayed_work(&q->drain, 0);
		spin_unlock_irqrestore(&q->lock, flags);
		return err;
	}
	/* Preserve a pending request until TX completion frees capacity. */
	wire = q->rx[q->rx_head].long_wire ?: q->rx[q->rx_head].frame.bytes;
	if (!uf_omcc_tx_room(q) || U64_MAX - q->last_cookie < uf_omcc_replies(wire)) {
		err = !uf_omcc_tx_room(q) ? -ENOSPC : -EOVERFLOW;
		if (err == -EOVERFLOW)
			q->failure = err;
		spin_unlock_irqrestore(&q->lock, flags);
		return err;
	}
	packet = q->rx[q->rx_head];
	memzero_explicit(&q->rx[q->rx_head], sizeof(packet));
	q->rx_head = (q->rx_head + 1) % UF_OMCC_DEPTH;
	wake = q->rx_count == UF_OMCC_DEPTH && c->omcc.rx && c->omcc.rx->held_revision;
	q->rx_count--;
	wire = packet.long_wire ?: packet.frame.bytes;
	if (packet.revision && packet.revision < q->rx_revision &&
	    packet.epoch == q->epoch && packet.sid == q->sid && packet.gem == q->gem) {
		const struct uf_omci_retry *last = &c->gtc.retry[uf_omcc_priority(wire)];

		/* Both this check and dispatch run under RTNL. A different
		 * transaction may have evicted the reply since admission. */
		if (uf_omcc_read_request(wire) ||
		    (last->valid && uf_be16(last->reply.bytes) == uf_be16(wire)))
			packet.revision = q->rx_revision;
	}
	spin_unlock_irqrestore(&q->lock, flags);
	/* Recheck assignment and revision after dequeue, outside the IRQ lock. */
	err = c->receive_omcc(c, packet.epoch, packet.revision, packet.sid, packet.gem,
			      wire, packet.frame.len);
	if (err == -ESTALE) {
		spin_lock_irqsave(&q->lock, flags);
		uf_omcc_count(&q->stats.stale);
		spin_unlock_irqrestore(&q->lock, flags);
	}
	if (wake && c->omcc.active)
		uf_omcc_rx_ready(c);
	kfree_sensitive(packet.long_wire);
	memzero_explicit(&packet, sizeof(packet));
	return err;
}

static void uf_omcc_kick(struct uf_omcc_queues *q, unsigned long delay)
{
	unsigned long flags;

	spin_lock_irqsave(&q->lock, flags);
	if (q->failure || (q->accepting && q->rx_count && uf_omcc_tx_room(q)))
		schedule_delayed_work(&q->drain, delay);
	spin_unlock_irqrestore(&q->lock, flags);
}

/* An RX producer may run in softirq context. Processing can sleep and
 * change netdevices. Never wait for RTNL while detach cancels this work.
 */
static void uf_omcc_worker(struct work_struct *work)
{
	struct uf_omcc_queues *q = container_of(to_delayed_work(work),
					       struct uf_omcc_queues, drain);
	struct uf_controller *c = container_of(q, struct uf_controller, queues);
	unsigned int budget;

	if (!uf_rtnl_poll(c, &q->accepting)) {
		uf_omcc_kick(q, 1);
		return;
	}
	if (uf_omcc_health(c)) {
		uf_guard_trip(c, UF_TRIP_OMCC, -EIO);
		uf_rxtx_stop(c);
		rtnl_unlock();
		return;
	}
	for (budget = UF_OMCC_DEPTH; budget && READ_ONCE(q->tx_count) < UF_OMCC_DEPTH; budget--) {
		int rc = uf_omcc_drain_one(c);

		if (rc == -EOVERFLOW && q->last_cookie >= U64_MAX - 1) {
			uf_rxtx_stop(c);
			break;
		}
		/* Bad or stale frames have been consumed. A rejected frame
		 * must not prevent the next valid request from progressing.
		 */
		if (rc == -EAGAIN || rc == -ENOSPC || rc == -ENOLINK || rc == -EIO || rc == -ETIMEDOUT)
			break;
	}
	uf_omcc_kick(q, 0);
	rtnl_unlock();
}

int uf_omcc_health(struct uf_controller *c)
{
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	int err;

	spin_lock_irqsave(&q->lock, flags);
	err = uf_omcc_status_locked(q);
	spin_unlock_irqrestore(&q->lock, flags);
	return err;
}

/* Called under the GMAC reclaim lock just before publishing a reply.
 * An idle, supervised channel can be healthy without having any reply. */
int uf_omcc_tx_health(struct uf_controller *c)
{
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	int err;

	spin_lock_irqsave(&q->lock, flags);
	err = uf_omcc_status_locked(q);
	if (!err && (!q->accepting || q->awaiting_rx || !q->tx_count))
		err = -ENOLINK;
	spin_unlock_irqrestore(&q->lock, flags);
	return err;
}

int uf_omcc_complete(struct uf_controller *c, u64 cookie, bool success)
{
	struct uf_omcc_queues *q = &c->queues;
	struct uf_omcc_packet *slot;
	unsigned long flags;
	int err = -ESTALE;

	spin_lock_irqsave(&q->lock, flags);
	slot = &q->tx[q->tx_head];
	/* Cookies are unique even across detach. No unlocked epoch reads. */
	if (q->accepting && q->tx_count && slot->cookie == cookie) {
		err = uf_omcc_status_locked(q);
		if (!err && !success)
			err = q->failure = -EIO;
		if (!err) {
			if (slot->effect.confirmed)
				slot->effect.confirmed(slot->effect.ctx, slot->epoch,
						       slot->effect.action, slot->effect.instance);
			/* Autonomous messages are not replies to accepted requests. */
			if (slot->frame.bytes[2] & 0x20)
				uf_omcc_count(&q->stats.tx);
			else if (slot->frame.bytes[2] == 0x10 || slot->frame.bytes[2] == 0x11)
				q->notice_done = cookie;
			memzero_explicit(slot, sizeof(*slot));
			q->tx_head = (q->tx_head + 1) % UF_OMCC_DEPTH;
			WRITE_ONCE(q->tx_count, q->tx_count - 1);
		}
		/* Teardown takes RTNL, so defer to process context even when
		 * there is no pending RX to wake the worker. */
		if (err || q->rx_count)
			schedule_delayed_work(&q->drain, 0);
	}
	spin_unlock_irqrestore(&q->lock, flags);
	return err;
}

/* Configure_Port-ID is the sole source of the management GEM. The
 * stream is pinned by the ring owner, never derived from the GEM ID.
 * A table error aborts the activation. No further writes to uncertain
 * slots until the board owner has fenced and reset the affected rings.
 */
static int uf_omcc_disconnect(struct uf_controller *c)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_table_lease lease = {
		.map = c->map, .tcont_slot = m->ops.tcont_slot, .traffic = m->traffic,
	};
	unsigned int selector;
	int err;

	/* The old data path may use the GEM being reassigned. Drain it
	 * before taking a management CAM slot for this revision.
	 */
	c->expire(c, c->stream.generation);
	if (netif_running(c->net.pon))
		dev_close(c->net.pon);
	err = uf_omcc_mask_irq(c);
	uf_omcc_drain_irq(c);
	if (!err)
		err = m->ops.gate(c, false);
	if (!err)
		err = uf_switch_close(c->map, &c->fabric);
	if (!err)
		err = uf_omcc_retire_rx(c);
	if (!err)
		err = rtl9607c_gmac_release(m->ops.tx_dev, c);
	if (!err && m->rx->owner)
		err = -EBUSY;
	if (!err)
		uf_omcc_flush(c);
	if (!err)
		err = uf_word(c, c->gtc.read, UF_OMCI_SELECTOR, &selector);
	if (err || (selector & UF_MAX_SID) != m->ops.sid)
		return err ? err : -ESTALE;
	if (m->active) {
		m->active = false;
		err = uf_tables_remove(&lease, &m->service);
		if (err)
			return err;
		memset(&m->service, 0, sizeof(m->service));
	}
	m->traffic = 0;
	return 0;
}

static int uf_omcc_connect(struct uf_controller *c, unsigned int gem)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_table_lease lease = { .map = c->map, .tcont_slot = m->ops.tcont_slot };
	int err;

	m->traffic = uf_port_traffic(&c->gtc.oam.ports, gem, UF_TRAFFIC_OMCI);
	lease.traffic = m->traffic;
	m->service = (struct uf_pon_service){
		.epoch = c->gtc.epoch, .revision = c->gtc.revision,
		.generation = c->gtc.revision, .onu_id = c->state.id,
		.alloc = c->state.id, .gem = gem,
		.rx_sid = m->ops.sid, .tx_sid = m->ops.sid,
	};
	/* Do not acknowledge or program a route that cannot carry replies.
	 * On any later fault the line halt revokes this reservation. */
	err = uf_omcc_arm_rx(c);
	if (!err)
		err = uf_omcc_start_irq(c);
	if (!err) {
		const struct uf_gmac_omcc_binding b = {
			.owner = c, .complete = c->complete_omcc, .health = uf_omcc_tx_health,
			.epoch = m->service.epoch, .sid = m->service.tx_sid, .gem = m->service.gem,
			.last_cookie = c->queues.last_cookie, .extended = c->gtc.profile.extended,
		};

		err = rtl9607c_gmac_reserve(m->ops.tx_dev, &b);
	}
	if (!err)
		err = uf_tables_install(&lease, &m->service);
	if (!err)
		err = uf_tables_management(c->map, m->ops.sid, gem, m->traffic);
	return err ? err : uf_switch_open(c->map, &c->fabric);
}

static int uf_omcc_assign(struct uf_controller *c, const struct uf_change *change)
{
	struct uf_omcc *m = &c->omcc;
	int err;

	if (!c->gtc.automatic || !c->gtc.revision || c->gtc.fault ||
	    m->active != !!c->gtc.assignments.configured ||
	    (m->active && m->service.gem != c->gtc.assignments.omcc))
		return -ESTALE;
	if (!change->changed)
		return m->active ? uf_tables_management(c->map, m->ops.sid, m->service.gem,
							m->traffic) : 0;
	err = uf_omcc_disconnect(c);
	return err || !change->enable ? err : uf_omcc_connect(c, change->id);
}

/* RTNL excludes a producer between queuing the reply and publishing OWN.
 * Reclaim holds the GMAC lock through its completion callback. Follow that
 * same lock order here. Bound work by the eight management slots even on
 * the 2048-entry shared ring. Never inspect a DMA-owned descriptor or SDU. */
static int uf_omcc_tx_pending(const struct uf_gmac_tx_ring *r, const struct uf_omcc_queues *q)
{
	u32 used, previous = 0, i;

	lockdep_assert_held(&q->lock);
	if (r->head >= r->count || r->tail >= r->count || q->tx_head >= UF_OMCC_DEPTH ||
	    r->pending != q->tx_count || r->pending > UF_OMCC_DEPTH || q->last_cookie < r->pending)
		return -ESTALE;
	used = (r->head - r->tail) & (r->count - 1);
	if (used < r->pending || r->data_pending > used - r->pending)
		return -ESTALE;
	for (i = 0; i < r->pending; i++) {
		const struct uf_omcc_packet *pkt = &q->tx[(q->tx_head + i) % UF_OMCC_DEPTH];
		u64 cookie = q->last_cookie - (r->pending - i - 1);
		u32 index = r->omcc_index[cookie % UF_OMCC_DEPTH];
		u32 distance = (index - r->tail) & (r->count - 1);
		const struct uf_gmac_tx_slot *slot;

		if (index >= r->count || distance >= used || (i && distance <= previous) ||
		    pkt->epoch != r->omcc.epoch || pkt->cookie != cookie ||
		    pkt->gem != r->omcc.gem || pkt->sid != r->omcc.sid)
			return -ESTALE;
		slot = &r->slot[index];
		if (slot->cookie != cookie || slot->generation || !slot->skb ||
		    slot->skb->len != pkt->frame.len)
			return -ESTALE;
		previous = distance;
	}
	return 0;
}

/* Recheck the GMAC reservation under the same lock as submit and reclaim.
 * The queue lock must never be held while taking this lock. RTNL serializes
 * producers and binding changes, but completions may still be in flight. */
static int uf_omcc_tx_check(struct uf_controller *c)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_gmac_tx_port *p = rtl9607c_gmac_data_port(m->ops.tx_dev);
	const struct uf_gmac_omcc_binding *b;
	unsigned long flags;
	int err = 0;

	ASSERT_RTNL();
	if (!p || !p->ring || !p->lock || p->ndev != m->ops.tx_dev ||
	    p->rx != m->rx || &p->poller != m->poller)
		return -ENODEV;
	err = uf_gmac_check_shared(p);
	if (err)
		return err;
	spin_lock_bh(p->lock);
	b = &p->ring->omcc;
	if (!uf_gmac_port_live(p) || !p->kick)
		err = -ENETDOWN;
	else if (b->owner != c || b->epoch != c->gtc.epoch || b->sid != m->ops.sid ||
		 b->gem != m->service.gem || b->complete != c->complete_omcc ||
		 b->health != uf_omcc_tx_health || b->extended != !!c->gtc.profile.extended ||
		 (b->extended && !p->extended) || b->last_cookie != c->queues.last_cookie ||
		 (!m->active && p->ring->pending))
		err = -ESTALE;
	else {
		spin_lock_irqsave(&c->queues.lock, flags);
		err = uf_omcc_tx_pending(p->ring, &c->queues);
		spin_unlock_irqrestore(&c->queues.lock, flags);
	}
	spin_unlock_bh(p->lock);
	return err;
}

/* Only fixed names and an errno. Keep the failed check across the halt
 * without reading a descriptor, an address or any additional register. */
static int uf_dma_trip(struct uf_controller *c, const char *stage, const char *step, int err)
{
	if (!c->io.trip_latched) {
		c->io.dma_stage = stage;
		c->io.dma_step = step;
		c->io.dma_error = err < 0 ? err : -EIO;
	}
	return uf_guard_trip(c, UF_TRIP_DMA, err);
}

/* Validate the unopened route twice. A fault before the enqueue must
 * suppress the ACK. After enqueue it must prevent opening the stream.
 * Neither check may clear a pending source or consume a descriptor. */
static int uf_omcc_preopen(struct uf_controller *c, unsigned int gem, const char *stage)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_omcc_poller *p = m->poller;
	const char *step = "poller";
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	if (m->active || c->queues.accepting || !p || m->service.gem != gem ||
	    m->service.epoch != c->gtc.epoch || m->service.revision != c->gtc.revision)
		return uf_guard_trip(c, UF_TRIP_OMCC, -ESTALE);
	err = c->fabric.owned ? uf_switch_check(c->map, true) : -ESTALE;
	if (!err)
		err = uf_vlan_audit(&c->net.bank);
	if (err)
		return uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	err = uf_tables_management(c->map, m->ops.sid, gem, m->traffic);
	if (err)
		return uf_guard_trip(c, UF_TRIP_OMCC, err);
	err = uf_omcc_tx_check(c);
	if (err)
		return uf_dma_trip(c, stage, "tx", err);
	err = uf_omcc_confirm_rx(c);
	if (err)
		return uf_dma_trip(c, stage, "layout", err);
	err = uf_gmac_omcc_rx_ready(m->rx);
	if (err)
		return uf_dma_trip(c, stage, "descriptors", err);
	spin_lock_irqsave(&p->lock, flags);
	if (p->owner != c || !p->enabled || p->armed || p->waiting || p->failed ||
	    p->interrupt != uf_omcc_irq_locked)
		err = -ESTALE;
	else {
		step = "quiet";
		err = uf_rx_quiet_locked(c);
	}
	spin_unlock_irqrestore(&p->lock, flags);
	return err ? uf_dma_trip(c, stage, step, err > 0 ? -EBUSY : err) : 0;
}

/* Before admitting the first frame, the source must still be masked.
 * During service, NAPI owns masking until the poller is armed again. */
static int uf_omcc_verify_gate(struct uf_controller *c, bool opening)
{
	struct uf_omcc_poller *p = c->omcc.poller;
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	if (!p)
		return -ENOLINK;
	spin_lock_irqsave(&p->lock, flags);
	if (p->owner != c || !p->enabled || p->failed || p->interrupt != uf_omcc_irq_locked ||
	    (opening && (p->armed || p->waiting)) || (p->armed && p->waiting))
		err = -ESTALE;
	else
		err = uf_rx_observe_locked(c, UF_RX_OPEN, !p->armed);
	spin_unlock_irqrestore(&p->lock, flags);
	return err;
}

static int uf_ctl_write(void *ctx, unsigned int reg, unsigned int value)
{
	struct uf_controller *c = ctx;

	ASSERT_RTNL();
	return regmap_write(c->map, reg, value);
}

/* Select the urgent queue and wait for room. It drains one message per
 * PLOAMu the OLT grants, and an OLT sends each command three times. Give
 * up after about 1 ms, eight upstream frames. */
static int uf_ack_pick(struct uf_controller *c, unsigned long long epoch, unsigned int id, bool wait)
{
	unsigned int tries;
	int err;

	ASSERT_RTNL();
	err = regmap_write(c->map, UF_ACK_QUEUE, UF_ACK_URGENT);
	if (err)
		return err;
	for (tries = 0; (err = uf_ack_ready(c, epoch, id)) == -ENOSPC && wait && tries < 10; tries++)
		usleep_range(100, 150);
	return err;
}

static int uf_ack_select(struct uf_controller *c, unsigned long long epoch, unsigned int id)
{
	return uf_ack_pick(c, epoch, id, true);
}

/* The key engine and the port table are only touched in O5, in the current
 * epoch and with the transmit path already qualified. A full reply queue
 * does not matter. */
static int uf_ctl_line_ready(struct uf_controller *c, unsigned long long epoch)
{
	int err = uf_ack_select(c, epoch, c->state.id);

	return err == -ENOSPC ? 0 : err;
}

/* RTNL is held until the reply is queued, so the room cannot vanish. */
static int uf_ctl_room(void *ctx, unsigned long long epoch)
{
	struct uf_controller *c = ctx;

	return uf_ack_select(c, epoch, c->state.id);
}

static int uf_ctl_key_generate(void *ctx, unsigned char key[UF_KEY_SIZE])
{
	/* Do not sleep for entropy under RTNL. The OLT repeats its request. */
	if (!rng_is_initialized())
		return -EAGAIN;
	get_random_bytes(key, UF_KEY_SIZE);
	return 0;
}

static int uf_ctl_key_load(void *ctx, unsigned long long epoch, const unsigned char key[UF_KEY_SIZE])
{
	int err = uf_ctl_line_ready(ctx, epoch);

	return err ?: uf_key_engine_load(ctx, uf_ctl_read, uf_ctl_write, key);
}

static int uf_ctl_key_arm(void *ctx, unsigned long long epoch, unsigned int frame)
{
	int err = uf_ctl_line_ready(ctx, epoch);

	return err ?: uf_key_engine_arm(ctx, uf_ctl_read, uf_ctl_write, frame);
}

/* The copies are redundant. Once every message is queued, a queue that
 * stays full does not end the session. */
static int uf_ctl_send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
		       unsigned int count, unsigned int copies)
{
	struct uf_controller *c = ctx;
	unsigned int i, n;
	int err;

	for (n = 0; n < count * copies; n++) {
		const struct uf_ploam_words *m = &msg[n % count];

		/* Retry BER replies in the worker instead of sleeping under RTNL. */
		err = uf_ack_pick(c, epoch, c->state.id,
				  (m->data[0] & 255) != UF_REMOTE_ERROR && !uf_ber_ack(m));
		if (err == -ENOSPC && n >= count)
			return 0;
		for (i = 0; !err && i < UF_PLOAM_WORDS; i++)
			err = uf_rxtx_word(c, i, m->data[i]);
		if (!err)
			err = uf_ack_ready(c, epoch, c->state.id);
		if (!err && c->gtc.automatic && !uf_supervision_current(c))
			err = uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
		if (!err)
			err = regmap_write(c->map, UF_ACK_QUEUE, UF_ACK_URGENT | UF_ACK_ENQUEUE);
		if (err)
			return err;
		if (c->gtc.automatic && (m->data[0] & 255) == 9)
			uf_o5_count(&c->gtc.report.acks);
	}
	return 0;
}

/* The password replies take the same way as the key. */
static int uf_ctl_password(void *ctx, unsigned long long epoch, const struct uf_ploam_words *reply,
			   unsigned int copies)
{
	return uf_ctl_send(ctx, epoch, reply, 1, copies);
}

static const struct uf_key_ops uf_ctl_keys = {
	.generate = uf_ctl_key_generate, .load = uf_ctl_key_load,
	.arm = uf_ctl_key_arm, .send = uf_ctl_send,
};

static int uf_ctl_decrypt(void *ctx, unsigned long long epoch, unsigned int port, unsigned int on)
{
	struct uf_controller *c = ctx;
	struct uf_omcc *m = &c->omcc;
	unsigned int traffic = UF_TRAFFIC_OMCI | (on ? UF_TRAFFIC_DECRYPT : 0);
	int err = uf_ctl_line_ready(c, epoch);

	if (err)
		return err;
	if (!m->active || m->service.gem != port)
		return -ESTALE;
	err = uf_tables_decrypt(c->map, m->ops.sid, port, m->traffic, traffic);
	if (!err)
		m->traffic = traffic;
	return err;
}

/* The PLOAM interval is in 125 us frames, shorter than a scheduler tick.
 * Only wake the worker here. Register I/O always runs in process context. */
static enum hrtimer_restart uf_ctl_errors_due(struct hrtimer *timer)
{
	struct uf_error_report *r = container_of(timer, struct uf_error_report, timer);

	mod_delayed_work(system_wq, &r->work, 0);
	return HRTIMER_NORESTART;
}

/* The worker itself can end the session, so do not wait for it here. It
 * takes RTNL and checks the session before doing anything. */
static void uf_ctl_errors_pause(struct uf_controller *c)
{
	ASSERT_RTNL();
	WRITE_ONCE(c->errors.armed, false);
	c->errors.period_ns = 0;
	hrtimer_cancel(&c->errors.timer);
	cancel_delayed_work(&c->errors.work);
	c->errors.next_ns = 0;
	c->errors.carried = 0;
}

static void uf_ctl_errors_stop(struct uf_controller *c)
{
	uf_ctl_errors_pause(c);
	c->errors.epoch = 0;
	c->errors.ack_due_ns = 0;
	c->errors.ack_head = c->errors.ack_pending = 0;
}

/* The block counter uses all 32 bits. If it reads all ones, require a
 * successful read after the clear before accepting a saturated count.
 * The second sample cannot increase this report beyond U32_MAX. */
static int uf_ctl_bip(struct uf_controller *c, unsigned int *count)
{
	unsigned int check;
	int err;

	*count = U32_MAX;
	err = uf_ctl_read(c, UF_BIP_BLOCKS, count);
	if (err)
		return err < 0 ? err : -EIO;
	return *count == U32_MAX ? uf_word(c, uf_ctl_read, UF_BIP_BLOCKS, &check) : 0;
}

/* A blocked ACK needs another chance even if the interval is hours long
 * or the command stopped reporting. Keep the absolute REI deadline. */
static void uf_ctl_errors_arm(struct uf_controller *c)
{
	struct uf_error_report *r = &c->errors;
	u64 at = r->next_ns;

	if (r->ack_pending) {
		u64 now = ktime_get_ns();

		/* A later command can bring the retry forward, never defer
		 * the oldest ACK. Retiming may have cancelled a due worker. */
		if (!r->ack_due_ns)
			r->ack_due_ns = now + 8 * UF_FRAME_NS;
		if (r->period_ns && at < r->ack_due_ns)
			r->ack_due_ns = at;
		at = r->ack_due_ns;
		if (at <= now) {
			WRITE_ONCE(r->armed, true);
			mod_delayed_work(system_wq, &r->work, 0);
			return;
		}
	} else if (!r->period_ns) {
		uf_ctl_errors_stop(c);
		return;
	}
	WRITE_ONCE(r->armed, true);
	hrtimer_start(&r->timer, ns_to_ktime(at), HRTIMER_MODE_ABS);
}

/* G.984.3 9.2.1: every correctly received BER Interval needs its own
 * acknowledgement. Retry up to one triplet without waiting under RTNL. */
static int uf_ctl_ber_drain(struct uf_controller *c)
{
	struct uf_error_report *r = &c->errors;
	unsigned int i;
	int err;

	for (i = 0; i < 3 && r->ack_pending; i++) {
		err = uf_ctl_send(c, r->epoch, &r->ack[r->ack_head], 1, 1);
		if (err)
			return err == -ENOSPC ? 0 : err;
		r->ack_head = (r->ack_head + 1) % UF_BER_BACKLOG;
		r->ack_pending--;
	}
	return 0;
}

static int uf_ctl_oam_send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
			   unsigned int count, unsigned int copies)
{
	struct uf_controller *c = ctx;
	struct uf_error_report *r = &c->errors;
	int err;

	if (!uf_ber_ack(msg))
		return uf_ctl_send(ctx, epoch, msg, count, copies);
	if (r->ack_pending && r->epoch != epoch)
		return -ESTALE;
	if (r->ack_pending == UF_BER_BACKLOG) {
		err = uf_ctl_ber_drain(c);
		if (err || r->ack_pending == UF_BER_BACKLOG)
			return err ?: -ENOSPC;
	}
	if (!r->ack_pending) {
		err = uf_ctl_send(ctx, epoch, msg, count, copies);
		if (err != -ENOSPC)
			return err;
	}
	/* Preserve the original downstream bytes, even across a new period. */
	r->ack[(r->ack_head + r->ack_pending) % UF_BER_BACKLOG] = *msg;
	if (!r->ack_pending++) {
		r->epoch = epoch;
		uf_ctl_errors_arm(c);
	}
	return 0;
}

static int uf_ctl_watch(void *ctx, unsigned long long epoch, unsigned int interval)
{
	struct uf_controller *c = ctx;
	struct uf_error_report *r = &c->errors;
	bool retime = r->period_ns && r->epoch == epoch;
	u32 carried = r->carried;
	unsigned int before;
	int err;

	if (r->epoch == epoch)
		uf_ctl_errors_pause(c);
	else
		uf_ctl_errors_stop(c);
	if (!interval) {
		if (r->ack_pending)
			uf_ctl_errors_arm(c);
		return 0;
	}
	err = uf_ctl_line_ready(c, epoch);
	/* Only the first request starts from an empty counter. */
	if (!err)
		err = uf_ctl_bip(c, &before);
	if (err)
		return err;
	if (retime)
		r->carried = min_t(u64, (u64)carried + before, U32_MAX);
	r->epoch = epoch;
	r->period_ns = (u64)interval * UF_FRAME_NS;
	r->next_ns = ktime_get_ns() + r->period_ns;
	uf_ctl_errors_arm(c);
	return 0;
}

/* One Remote Error Indication per interval, G.984.3 9.2.4.8. Errors that
 * found no room in the queue go into the next one. */
static int uf_ctl_report(struct uf_controller *c)
{
	struct uf_error_report *r = &c->errors;
	struct uf_ploam_words msg;
	unsigned int count;
	int err = uf_ctl_bip(c, &count);

	if (err)
		return err;
	r->carried = min_t(u64, (u64)r->carried + count, U32_MAX);
	if (r->ack_pending)
		return 0;
	uf_remote_error(c->state.id, r->carried, c->gtc.oam.sequence, &msg);
	err = uf_ctl_send(c, r->epoch, &msg, 1, 1);
	if (err)
		return err == -ENOSPC ? 0 : err;
	r->carried = 0;
	c->gtc.oam.sequence = (c->gtc.oam.sequence + 1) & 15;
	return 0;
}

static void uf_ctl_errors(struct work_struct *work)
{
	struct uf_controller *c = container_of(to_delayed_work(work), struct uf_controller,
					       errors.work);
	struct uf_error_report *r = &c->errors;
	u64 now;
	int err = 0;

	/* Detach cancels synchronously while holding RTNL. */
	if (!uf_rtnl_poll(c, &r->armed)) {
		if (READ_ONCE(r->armed))
			schedule_delayed_work(&r->work, 1);
		return;
	}
	if (!r->armed)
		goto out;
	if (r->epoch != c->gtc.epoch || (r->period_ns && !c->gtc.oam.interval) || c->gtc.fault ||
	    c->state.phase != UF_OPERATION) {
		uf_ctl_errors_stop(c);
		goto out;
	}
	if (r->ack_pending) {
		r->ack_due_ns = 0;
		err = uf_ctl_ber_drain(c);
	}
	now = ktime_get_ns();
	if (!err && r->period_ns && now >= r->next_ns) {
		u64 remainder;

		err = uf_ctl_report(c);
		now = ktime_get_ns();
		/* A late read covers the missed periods. Keep the OLT's phase
		 * without sending a catch-up burst of empty reports. */
		div64_u64_rem(now - r->next_ns, r->period_ns, &remainder);
		r->next_ns = now + (r->period_ns - remainder);
	}
	if (err) {
		uf_channel_fail(&c->gtc, err);
		uf_rxtx_stop(c);
		goto out;
	}
	uf_ctl_errors_arm(c);
out:
	rtnl_unlock();
}

static const struct uf_oam_ops uf_ctl_oam = {
	.decrypt = uf_ctl_decrypt, .watch = uf_ctl_watch, .send = uf_ctl_oam_send,
};

/* Only the two directed O5 management commands handled by the parser
 * can get here. This queues a reply for a scheduled PLOAMu opportunity.
 * It neither issues a grant nor changes burst, laser or ONU-ID settings.
 * The channel faults the epoch on failure, even on an uncertain last
 * write. No automatic retries or flushing another command's reply.
 */
static void uf_ctl_retire_stale(struct uf_controller *c);

/* Called under RTNL, never under the OMCC lock. Freeze the assignment
 * seen by RX1 NAPI only after marking every pre-cutover completion stale.
 * Releasing the TX reservation removes the callback under this same lock. */
static bool uf_omcc_publish_inband(struct uf_controller *c)
{
	struct uf_gmac_tx_port *p = rtl9607c_gmac_data_port(c->omcc.ops.tx_dev);
	struct uf_gmac_omcc_binding *b;
	bool armed = false;

	ASSERT_RTNL();
	if (!p || p->ndev != c->net.conduit || !p->ring || !p->lock ||
	    !p->rx || p->rx != c->omcc.rx || !p->rx->no_echo ||
	    !uf_gmac_ingress_valid(p))
		return false;
	spin_lock_bh(p->lock);
	b = &p->ring->omcc;
	if (b->owner == c && b->epoch == c->gtc.epoch && b->sid == UF_OMCC_SID &&
	    b->gem == c->omcc.service.gem && READ_ONCE(p->rx1) == UF_RX1_CONFIRMED &&
	    uf_gmac_port_live(p)) {
		uf_gmac_ingress_snapshot(p);
		b->rx_revision = c->gtc.revision;
		b->inband = uf_omcc_inband;
		armed = true;
	}
	spin_unlock_bh(p->lock);
	return armed;
}

/* Publish only after a fresh check of every route and the closed gate.
 * Recovery reuses the acknowledged OMCC, without synthesizing an ACK. */
static int uf_omcc_activate(struct uf_controller *c, unsigned int gem, const char *stage)
{
	unsigned long long epoch = c->gtc.epoch;
	int err;

	err = uf_omcc_preopen(c, gem, stage);
	if (!err)
		err = uf_rxtx_check(c);
	if (!err) {
		c->io.dma_step = "gate";
		err = c->omcc.ops.gate(c, true);
		if (err)
			return uf_dma_trip(c, "open", c->io.dma_step, err);
		err = uf_omcc_confirm_rx(c);
		if (err)
			return uf_dma_trip(c, "open", "layout", err);
		err = uf_omcc_verify_gate(c, true);
		if (err)
			return uf_dma_trip(c, "open", "verify", err);
	}
	if (!err)
		err = uf_rxtx_check(c);
	if (!err) {
		unsigned long flags;

		c->omcc.active = true;
		spin_lock_irqsave(&c->queues.lock, flags);
		c->queues.epoch = epoch;
		c->queues.sid = c->omcc.ops.sid;
		c->queues.gem = gem;
		c->queues.reason = c->omcc.ops.rx_reason;
		c->queues.rx_revision = c->gtc.revision;
		c->queues.rx_timeout_ns = (u64)c->omcc.ops.rx_timeout_ms * NSEC_PER_MSEC;
		/* Whatever completed before this point belongs to no session. */
		uf_omcc_mark_stale_locked(&c->queues, c->omcc.rx, true);
		WRITE_ONCE(c->queues.awaiting_rx, c->omcc.rx->no_echo);
		c->queues.accepting = true;
		spin_unlock_irqrestore(&c->queues.lock, flags);
		uf_omcc_rx_ready(c);
		err = uf_omcc_health(c);
		if (!err && c->omcc.rx->no_echo) {
			bool armed = uf_omcc_publish_inband(c);

			if (net_ratelimit())
				netdev_info(c->net.pon, "GPON OMCC TX armed, RX2 supervised, RX1 %s\n",
					    armed ? "armed" : "unavailable");
		}
	}
	return err;
}

static int uf_ctl_configure(void *ctx, unsigned long long epoch, const struct uf_change *change)
{
	struct uf_controller *c = ctx;
	const struct uf_ploam_words *ack = &change->ack;
	bool management = c->gtc.automatic && change->type == UF_CONFIG_PORT;
	bool opening = management && change->changed && change->enable;
	bool mute;
	unsigned int id = c->state.id, i;
	int err;

	ASSERT_RTNL();
	if (!c->net.conduit || !c->apply || !epoch || epoch != c->gtc.epoch ||
	    c->state.phase != UF_OPERATION || c->gtc.fault || id >= UF_SN_ALLOC)
		return -ENOLINK;
	if ((change->type != UF_ASSIGN_ALLOC && change->type != UF_CONFIG_PORT) ||
	    ack->data[0] != ((id << 8) | 9) ||
	    ack->data[1] != ((change->type << 8) | id) ||
	    ack->data[2] >> 8 != change->type)
		return -EPROTO;
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		if (ack->data[i] > 0xffff)
			return -EPROTO;
	/* The OLT may give a withdrawn Alloc-ID to another ONU as soon as it
	 * reads the ACK. Stop answering its grants before that. */
	if (change->type == UF_ASSIGN_ALLOC && change->changed && !change->enable) {
		uf_ctl_retire_stale(c);
		if (c->net.bank.blocked)
			return -EIO;
	}
	err = uf_ack_select(c, epoch, id);
	/* A withdrawal does not wait for room. Without an ACK the OLT repeats
	 * it, and that copy finds nothing left to close. A new assignment
	 * ends the session, and a repeated one costs nothing. */
	mute = err == -ENOSPC && change->changed && !change->enable;
	if (err == -ENOSPC && change->changed && change->enable)
		return uf_guard_trip(c, UF_TRIP_OMCC, err);
	if (mute)
		err = 0;
	if (!err)
		/* The default Alloc-ID belongs to the management route. */
		err = management ? uf_omcc_assign(c, change) :
		      change->type == UF_ASSIGN_ALLOC && change->id == id ? 0 :
		      c->apply(c, epoch, change);
	if (!err && mute)
		return -ENOSPC;
	for (i = 0; !err && i < UF_PLOAM_WORDS; i++)
		err = uf_rxtx_word(c, i, ack->data[i]);
	if (!err && opening)
		err = uf_omcc_preopen(c, change->id, "before-ack");
	if (!err)
		err = uf_ack_ready(c, epoch, id);
	if (!err && c->gtc.automatic && !uf_supervision_current(c))
		err = uf_guard_trip(c, UF_TRIP_WATCHDOG, -ETIMEDOUT);
	if (!err)
		err = regmap_write(c->map, UF_ACK_QUEUE, UF_ACK_URGENT | UF_ACK_ENQUEUE);
	if (!err && c->gtc.automatic)
		uf_o5_count(&c->gtc.report.acks);
	return err || !opening ? err : uf_omcc_activate(c, change->id, "after-ack");
}

bool uf_vlan_claimed(const struct uf_controller *c, u16 vid)
{
	const struct uf_vlan_bank *b = &c->net.bank;

	ASSERT_RTNL();
	return !b->blocked && b->generation && uf_vlan_permitted(&b->grant, vid);
}

static bool uf_ctl_live_at(void *ctx, unsigned int generation, u64 now)
{
	struct uf_controller *c = ctx;

	return generation && (!READ_ONCE(c->gtc.automatic) || uf_supervision_at(c, now)) &&
		READ_ONCE(c->online) == generation;
}

static bool uf_ctl_live(void *ctx, unsigned int generation)
{
	return uf_ctl_live_at(ctx, generation, ktime_get_boottime_ns());
}

/* A quiet OLT may leave its existing MIB in place after POPUP. The
 * revalidated route can carry that revision's data while the first new
 * OMCI request is still outstanding. Never use this for OMCI admission. */
static bool uf_ctl_data_ready_locked(struct uf_controller *c)
{
	const struct uf_channel *ch = &c->gtc;
	struct uf_omcc_queues *q = &c->queues;

	lockdep_assert_held(&q->lock);
	return c->omcc.active && ch->assignments.configured && q->accepting && !q->failure &&
	       q->epoch == ch->epoch && q->epoch == c->omcc.service.epoch &&
	       q->gem == ch->assignments.omcc && q->gem == c->omcc.service.gem &&
	       q->sid == c->omcc.ops.sid && q->rx_revision == ch->revision &&
	       (!q->awaiting_rx || (ch->popup_revision && c->io.epoch == ch->epoch &&
				    ch->popup_revision == ch->revision));
}

/* One read-only snapshot under RTNL. No register reads, counter resets,
 * subscriber identifiers, or unlocked reads of the interrupt queues. */
static ssize_t uf_ctl_service_status(void *ctx, bool live, char *buf)
{
	struct uf_controller *c = ctx;
	struct uf_channel *ch = &c->gtc;
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	unsigned int rx, tx, phase;
	bool enabled, fault, ready;

	ASSERT_RTNL();
	if (!c->net.conduit)
		return sysfs_emit(buf, "service=detached\n");
	spin_lock_irqsave(&q->lock, flags);
	rx = q->rx_count;
	tx = q->tx_count;
	enabled = uf_ctl_data_ready_locked(c);
	fault = q->failure || ch->fault;
	spin_unlock_irqrestore(&q->lock, flags);
	phase = ch->epoch ? c->state.phase : 0;
	ready = !fault && phase == UF_OPERATION && ch->operational &&
		ch->assignments.configured && (!ch->automatic || enabled);
	return sysfs_emit(buf, "service=%s phase=%u omcc=%u ext=%u sync=%u rx=%u tx=%u tcont=%u gem=%u iw=%u lock=%u live=%u\n",
			  fault ? "fault" : ready ? "configured" : "waiting", phase, ready,
			  ready && ch->profile.extended, ready ? ch->mib.sync : 0, rx, tx,
			  ready && ch->path.assigned, ready && ch->path.created,
			  ready && ch->path.iw_present, ready && ch->path.admin, ready && live);
}

/* An interrupt for a previous service must not withdraw a replacement. */
static void uf_ctl_expire(struct uf_controller *c, unsigned int generation)
{
	if (generation)
		cmpxchg(&c->online, generation, 0U);
}

static void uf_ctl_retire(void *ctx, unsigned int generation)
{
	uf_ctl_expire(ctx, generation);
}

/* Controller history only. No access to GPIO, SMBus or read-to-clear
 * registers, and no subscriber or service identifiers. */
static ssize_t uf_ctl_dma_status(void *ctx, char *buf)
{
	struct uf_controller *c = ctx;
	struct uf_omcc_queues *q = &c->queues;
	struct uf_omcc_stats s;
	unsigned long flags;

	ASSERT_RTNL();
	spin_lock_irqsave(&q->lock, flags);
	s = q->stats;
	spin_unlock_irqrestore(&q->lock, flags);
	return sysfs_emit(buf, "dma=v1 rx=%u tx=%u stalled=%u stale=%u recovered=%u expired=%u\n",
			  s.rx, s.tx, s.stalled, s.stale, s.recovered, s.expired);
}

static ssize_t uf_ctl_gtc_status(void *ctx, char *buf)
{
	struct uf_controller *c = ctx;
	const struct uf_rxtx *io = &c->io;

	ASSERT_RTNL();
	return sysfs_emit(buf, "gtc=v1 o5=%u to1=%u polled=%u irq_faults=%u\n",
			  io->activations, io->to1_expired, io->polled, io->irq_faults);
}

static ssize_t uf_ctl_guard_status(void *ctx, char *buf)
{
	static const char * const names[] = {
		[UF_TRIP_NONE] = "none", [UF_TRIP_TIMEOUT] = "timeout",
		[UF_TRIP_SUPPLY] = "supply", [UF_TRIP_INHIBIT] = "inhibit",
		[UF_TRIP_PROFILE] = "profile", [UF_TRIP_LANE] = "lane",
		[UF_TRIP_QUALIFY] = "qualify", [UF_TRIP_SIGNAL] = "signal",
		[UF_TRIP_FRAME] = "frame", [UF_TRIP_ISOLATION] = "isolation",
		[UF_TRIP_DMA] = "dma", [UF_TRIP_OMCC] = "omcc",
		[UF_TRIP_DATA] = "data", [UF_TRIP_SHUTDOWN] = "shutdown",
		[UF_TRIP_ACTIVATION] = "activation", [UF_TRIP_IRQ] = "irq",
		[UF_TRIP_WATCHDOG] = "watchdog", [UF_TRIP_BURST] = "burst",
		[UF_TRIP_DEACTIVATED] = "deactivated", [UF_TRIP_DISABLED] = "disabled",
	};
	struct uf_controller *c = ctx;
	const struct uf_rxtx *io = &c->io;

	ASSERT_RTNL();
	return sysfs_emit(buf, "guard=%s last=%s phase=%u trips=%u\n",
			  io->power_fault ? "blocked" : io->running ? "running" :
			  io->start_deadline_ns ? "prepared" : "idle",
			  names[io->last_trip], io->trip_phase, io->trips);
}

static int uf_ctl_queues(struct uf_controller *c, const struct uf_stream *stream,
			 struct uf_queue_layout *out)
{
	const struct uf_path *path = &c->gtc.path;
	struct uf_queue_layout key = {
		.tcont = uf_channel_tcont(&c->gtc), .ctp = path->ctp,
		.upstream = path->upstream, .downstream = path->downstream,
		.us_descriptor = path->us_descriptor, .ds_descriptor = path->ds_descriptor,
		.rx_sid = stream->rx_sid, .tx_sid = stream->tx_sid,
	};

	int err = uf_queue_select(c->routes, c->route_count, &key, &stream->vlans,
				  c->gtc.automatic ? c->omcc.ops.tcont_slot : ~0U,
				  path->alloc == c->state.id, out);

	if (!err)
		out->traffic = uf_port_traffic(&c->gtc.oam.ports, path->gem, out->traffic);
	return err;
}

static int uf_ctl_resolve(void *ctx, const unsigned char serial[8], struct uf_pon_service *s)
{
	struct uf_controller *c = ctx;
	const struct uf_channel *ch = &c->gtc;
	const struct uf_stream *stream = &c->stream;
	struct uf_queue_layout layout;
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	bool ready;

	ASSERT_RTNL();
	if (!c->net.conduit || !uf_ctl_live(c, stream->generation) ||
	    ch->fault || !ch->operational || stream->epoch != ch->epoch ||
	    stream->revision != ch->revision || c->state.phase != UF_OPERATION ||
	    !c->state.serial.present || memcmp(c->state.serial.bytes, serial, 8) ||
	    !uf_path_ready(&ch->assignments, c->state.id, &ch->path))
		return -ENOLINK;
	if (ch->automatic) {
		spin_lock_irqsave(&q->lock, flags);
		ready = uf_ctl_data_ready_locked(c);
		spin_unlock_irqrestore(&q->lock, flags);
		if (!ready)
			return -ENOLINK;
	}
	if (uf_ctl_queues(c, stream, &layout) || !uf_queue_layout_equal(&layout, &c->queues_bound))
		return -ESTALE;
	*s = (struct uf_pon_service){
		.lower = c->net.conduit, .epoch = ch->epoch, .revision = ch->revision,
		.onu_id = c->state.id, .alloc = ch->path.alloc, .gem = ch->path.gem,
		.rx_sid = stream->rx_sid, .tx_sid = stream->tx_sid,
		.generation = stream->generation, .vlans = stream->vlans,
		.encryption = stream->encryption, .queues = layout,
	};
	return 0;
}

/* Only a refusal before or at reserve() without side effects is retryable. Never replay
 * table writes or restart the optics. Each open re-reads the assignment. */
static int uf_ctl_refresh(struct uf_controller *c)
{
	struct uf_pon_provider *p = &c->net;
	unsigned int gen = c->stream.generation;
	int err;

	ASSERT_RTNL();
	p->retryable = 0;
	err = p->refresh(p->pon);
	if (err == -EAGAIN && p->retryable == gen && uf_ctl_live(c, gen)) {
		if (c->retry_count < 3) {
			unsigned int delay = 50U << c->retry_count++;

			WRITE_ONCE(c->retry_generation, gen);
			schedule_delayed_work(&c->restore, msecs_to_jiffies(delay));
			return -EINPROGRESS;
		}
		err = -ETIMEDOUT;
	}
	if (err && c->retry_count)
		uf_ctl_expire(c, gen);
	WRITE_ONCE(c->retry_generation, 0);
	c->retry_count = 0;
	return err;
}

static void uf_ctl_restore(struct work_struct *work)
{
	struct uf_controller *c = container_of(to_delayed_work(work), struct uf_controller, restore);
	unsigned int gen;

	/* Detach and replacement cancel synchronously while holding RTNL. */
	if (!rtnl_trylock()) {
		if (READ_ONCE(c->retry_generation))
			schedule_delayed_work(&c->restore, 1);
		return;
	}
	gen = c->retry_generation;
	if (gen && gen == c->stream.generation && uf_ctl_live(c, gen) &&
	    c->net.conduit && c->net.pon && !netif_running(c->net.pon) &&
	    (!c->gtc.automatic || (c->io.running && c->omcc.active && !uf_omcc_health(c)))) {
		uf_ctl_refresh(c);
	} else {
		if (!c->net.pon || !netif_running(c->net.pon))
			uf_ctl_expire(c, gen);
		WRITE_ONCE(c->retry_generation, 0);
		c->retry_count = 0;
	}
	rtnl_unlock();
}

static void uf_ctl_cancel_restore(struct uf_controller *c)
{
	ASSERT_RTNL();
	WRITE_ONCE(c->retry_generation, 0);
	cancel_delayed_work_sync(&c->restore);
	c->retry_count = 0;
}

/* In O6 retain the OLT's assignments and MIB, never a live traffic
 * generation. The caller has already verified physical inhibition. */
int uf_ctl_popup_pause(struct uf_controller *c)
{
	struct uf_channel *ch = &c->gtc;
	unsigned long flags;
	bool retained;
	int err;

	ASSERT_RTNL();
	if (!c->io.running || !c->io.hold_required || !ch->automatic || ch->fault ||
	    !ch->epoch || c->io.epoch != ch->epoch || c->state.phase != UF_POPUP ||
	    c->omcc.active != !!ch->assignments.configured ||
	    (c->omcc.active && c->omcc.service.gem != ch->assignments.omcc))
		return -ESTALE;
	/* Snapshot the old binding before revise() invalidates its tags.
	 * Neither a first activation nor a different service inherits it. */
	spin_lock_irqsave(&c->queues.lock, flags);
	retained = uf_ctl_data_ready_locked(c) &&
		   uf_path_ready(&ch->assignments, c->state.id, &ch->path);
	spin_unlock_irqrestore(&c->queues.lock, flags);
	uf_ctl_expire(c, c->stream.generation);
	uf_ctl_cancel_restore(c);
	uf_ctl_errors_stop(c);
	err = uf_channel_revise(ch);
	if (!err && c->omcc.active)
		err = uf_omcc_disconnect(c);
	if (!err && (netif_running(c->net.pon) || c->fabric.owned || c->net.bank.blocked))
		err = -EBUSY;
	ch->popup_revision = !err && retained ? ch->revision : 0;
	/* Keep provisioned service and retry history. Autonomous messages
	 * start in baseline again after re-activation (G.988 11.1). */
	ch->extended_rx = 0;
	return err;
}

/* A directed POPUP or a new ranging grant has been validated. Rebuild
 * only the previously acknowledged management route. */
int uf_ctl_popup_restore(struct uf_controller *c)
{
	struct uf_channel *ch = &c->gtc;
	unsigned int gem = ch->assignments.omcc;
	int err = 0;

	ASSERT_RTNL();
	if (!c->io.recovering || !c->io.running || c->io.hold_required || c->io.olt_disabled ||
	    !ch->automatic || ch->fault || !ch->epoch || ch->epoch != c->io.epoch ||
	    c->state.phase != UF_OPERATION || ch->operational || c->omcc.active ||
	    c->fabric.owned || c->net.bank.blocked)
		return -ESTALE;
	if (ch->assignments.configured) {
		err = uf_omcc_connect(c, gem);
		if (!err)
			err = uf_omcc_activate(c, gem, "popup");
	}
	/* The RX2 and TX gate checks require a suspended packet path. */
	if (!err && (uf_pm_sources(&ch->profile) || ch->profile.ani))
		uf_pm_resume(&ch->mib.pm, ch->now(ch->ctx));
	if (!err)
		uf_channel_flag(&ch->operational, 1);
	if (!err && ch->oam.interval)
		err = uf_ctl_watch(c, ch->epoch, ch->oam.interval);
	if (err)
		uf_channel_flag(&ch->operational, 0);
	if (!err && c->revised)
		c->revised(c);
	return err;
}

/* Called after the software queues and the data path are closed. Retain
 * the epoch, generation floor and last TX cookie so delayed callbacks
 * cannot match the next service. DMA mappings remain with the GMAC. */
void uf_ctl_clear_session(struct uf_controller *c)
{
	struct uf_channel *ch = &c->gtc;
	unsigned int generation = c->stream.generation;

	ASSERT_RTNL();
	/* A stop can originate inside the recovery worker. Detach waits
	 * synchronously for it after the generation has been invalidated. */
	WRITE_ONCE(c->retry_generation, 0);
	cancel_delayed_work(&c->restore);
	c->retry_count = 0;
	uf_ctl_errors_stop(c);
	c->io.recovering = false;
	c->io.recheck_frame = false;
	uf_channel_clear_mib(ch);
	ch->oam = (struct uf_oam_state){};
	ch->assignments = (struct uf_assignments){};
	ch->path = (struct uf_path){};
	ch->key = (struct uf_key_state){};
	ch->revision = ch->last_frame = 0;
	ch->last_ticket = ch->expires = 0;
	ch->granted = UF_INITIAL;
	c->stream = (struct uf_stream){ .generation = generation };
	c->queues_bound = (struct uf_queue_layout){};
	c->omcc.service = (struct uf_pon_service){};
	c->omcc.traffic = 0;
	memzero_explicit(&c->state, sizeof(c->state));
	c->state.phase = UF_INITIAL;
	c->state.id = UF_UNASSIGNED;
}

static int uf_ctl_offer(struct uf_controller *c, const struct uf_stream *stream)
{
	const struct uf_stream *old = &c->stream;
	struct uf_channel *ch = &c->gtc;

	ASSERT_RTNL();
	if (!c->net.conduit || !c->net.pon)
		return -ENODEV;
	if (!stream || !stream->generation)
		return -EINVAL;
	if (stream->epoch != ch->epoch || stream->revision != ch->revision ||
	    stream->generation < old->generation)
		return -ESTALE;
	if (ch->fault || !ch->operational || c->state.phase != UF_OPERATION ||
	    !uf_path_ready(&ch->assignments, c->state.id, &ch->path))
		return -ENOLINK;
	if (stream->rx_sid > UF_MAX_SID || stream->tx_sid > UF_MAX_SID)
		return -ERANGE;
	if (ch->automatic && (!c->omcc.active || stream->rx_sid == c->omcc.ops.sid ||
	    stream->tx_sid == c->omcc.ops.sid))
		return -EACCES;
	if ((unsigned int)stream->encryption > UF_ENCRYPTION_ACTIVE ||
	    !uf_vlans_valid(&stream->vlans))
		return -EINVAL;
	/* The bridge MEs decide the VLANs. A wider or narrower offer would
	 * leave part of the OLT's configuration without effect. */
	if (!uf_handoff_permits(&ch->path, &stream->vlans))
		return -EACCES;
	/* A claim cannot contradict what the OLT stated for this port. */
	if (stream->encryption != UF_ENCRYPTION_UNKNOWN &&
	    uf_port_stated(&ch->oam.ports, ch->path.gem) &&
	    (stream->encryption == UF_ENCRYPTION_ACTIVE) !=
	    !!uf_port_encrypted(&ch->oam.ports, ch->path.gem))
		return -ESTALE;
	if (ch->automatic && (!c->fabric.owned || uf_switch_check(c->map, true))) {
		uf_guard_trip(c, UF_TRIP_ISOLATION, -ENOLINK);
		uf_rxtx_stop(c);
		return -ENOLINK;
	}
	if (c->net.bank.blocked)
		return -EIO;
	if (stream->generation == old->generation) {
		/* Idempotent delivery cannot bring an expired mapping back. */
		if (!uf_ctl_live(c, old->generation) || old->epoch != stream->epoch ||
		    old->encryption != stream->encryption ||
		    old->revision != stream->revision || old->rx_sid != stream->rx_sid ||
		    old->tx_sid != stream->tx_sid || !uf_vlans_equal(&old->vlans, &stream->vlans)) {
			uf_ctl_expire(c, old->generation);
			uf_ctl_cancel_restore(c);
			if (netif_running(c->net.pon))
				dev_close(c->net.pon);
			return -ESTALE;
		}
		if (c->retry_generation)
			return -EINPROGRESS;
	} else {
		struct uf_queue_layout layout;
		int err = uf_ctl_queues(c, stream, &layout);

		/* Do not withdraw the current service or touch its tables for
		 * a new allocation outside the owner's provisioned routes. */
		if (err)
			return err;
		uf_ctl_cancel_restore(c);
		uf_ctl_expire(c, old->generation);
		c->queues_bound = layout;
		c->stream = *stream;
		WRITE_ONCE(c->online, stream->generation);
	}
	return uf_ctl_refresh(c);
}

static void uf_omcc_advance_revision(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	bool advanced = false;

	ASSERT_RTNL();
	if (!c->omcc.active || c->gtc.fault || !c->gtc.operational)
		return;
	spin_lock_irqsave(&q->lock, flags);
	if (q->accepting && q->epoch == c->gtc.epoch && q->rx_revision < c->gtc.revision &&
	    q->sid == c->omcc.ops.sid && q->gem == c->gtc.assignments.omcc &&
	    q->epoch == c->omcc.service.epoch && q->gem == c->omcc.service.gem &&
	    uf_omcc_rx_bound(c) && r->owner == c && r->epoch == q->epoch && r->gem == q->gem) {
		unsigned int i;

		uf_omcc_mark_stale_locked(q, r, false);
		/* NAPI may copy a delayed retry but only the worker can
		 * confirm the cached reply. Never extend a receive deadline. */
		for (i = 0; i < 3; i++) {
			const struct uf_omci_retry *last = &c->gtc.retry[i];

			q->prior_tci[i] = last->valid ? uf_be16(last->reply.bytes) : U32_MAX;
		}
		q->prior_revision = q->rx_revision;
		q->rx_revision = c->gtc.revision;
		advanced = true;
	}
	spin_unlock_irqrestore(&q->lock, flags);
	if (advanced && r->no_echo)
		uf_omcc_publish_inband(c);
}

static void uf_ctl_recheck_service(struct uf_controller *c, bool mib_changed)
{
	uf_omcc_advance_revision(c);
	if (c->gtc.fault || !c->gtc.operational || c->stream.epoch != c->gtc.epoch ||
	    c->stream.revision != c->gtc.revision) {
		uf_ctl_expire(c, c->stream.generation);
		/* The session is ending and the caller halts it. The laser is
		 * inhibited first, and pon0 closes after that cutoff, when its
		 * queues are allowed to drain. No frame passes meanwhile. */
		if (c->gtc.automatic && c->io.running &&
		    (c->gtc.fault || c->state.phase != UF_OPERATION))
			return;
		if (netif_running(c->net.pon))
			dev_close(c->net.pon);
	} else if (!mib_changed) {
		return;
	}
	/* The OLT may add a broadcast or priority GEM without changing
	 * the selected service. Let the owner report those too. */
	if (c->revised && !c->gtc.fault && c->gtc.operational)
		c->revised(c);
}

static void uf_ctl_retire_stale(struct uf_controller *c)
{
	uf_ctl_recheck_service(c, false);
}

static int uf_ctl_omci(struct uf_controller *c, unsigned long long epoch,
		       unsigned int revision, unsigned int omcc, const unsigned char *wire,
		       size_t len, struct uf_omci_frame *reply)
{
	unsigned int sync;
	int err;

	ASSERT_RTNL();
	if (!c->net.pon || !c->net.conduit || c->gtc.automatic) {
		if (reply)
			memset(reply, 0, sizeof(*reply));
		return -ENOLINK;
	}
	sync = c->gtc.mib.sync;
	err = uf_channel_frame(&c->gtc, &c->state, epoch, revision, omcc, wire, len, reply);
	uf_ctl_recheck_service(c, sync != c->gtc.mib.sync);
	return err;
}

static int uf_omcc_alarm(struct uf_controller *c);

int uf_check_paths(struct uf_controller *c, bool periodic)
{
	const char *stage = periodic ? "periodic" : "message";
	int err;

	ASSERT_RTNL();
	err = uf_switch_check(c->map, c->omcc.active);
	if (!err && periodic && c->omcc.active)
		err = uf_vlan_audit(&c->net.bank);
	if (err)
		return uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	if (c->omcc.active) {
		err = uf_omcc_verify_gate(c, false);
		if (err)
			return uf_dma_trip(c, stage, "verify", err);
		/* Check both rings before changing the MIB and before the reply,
		 * including requests that arrive between watchdog passes. */
		err = uf_omcc_tx_check(c);
		if (err)
			return uf_dma_trip(c, stage, "tx", err);
		err = uf_omcc_confirm_rx(c);
		if (err)
			return uf_dma_trip(c, stage, "layout", err);
		err = uf_tables_management(c->map, c->omcc.ops.sid, c->omcc.service.gem,
					   c->omcc.traffic);
		if (err)
			return uf_guard_trip(c, UF_TRIP_OMCC, err);
	}
	if (netif_running(c->net.pon)) {
		err = uf_onu_check_service(c->net.pon);
		if (err)
			return uf_guard_trip(c, UF_TRIP_DATA, err);
	}
	if (periodic && c->omcc.active) {
		u32 observed = READ_ONCE(c->queues.inband_check);

		if (observed && observed != c->queues.inband_reported && net_ratelimit()) {
			c->queues.inband_reported = observed;
			netdev_info(c->net.pon, "GPON RX1 stage=%u size=%u\n", observed >> 16, observed & 0xffff);
		}
		observed = READ_ONCE(c->queues.rx2_check);
		if (observed && observed != c->queues.rx2_reported && net_ratelimit()) {
			c->queues.rx2_reported = observed;
			netdev_info(c->net.pon, "GPON RX2 stage=%u size=%u\n", observed >> 16, observed & 0xffff);
		}
		err = uf_omcc_watch_rx(c);
		if (!err)
			err = uf_omcc_alarm(c);
		if (err)
			return uf_dma_trip(c, stage, "watch", err);
	}
	return 0;
}

static int uf_omcc_check(struct uf_controller *c)
{
	int err = uf_rxtx_check(c);

	if (err)
		return err;
	if (!c->omcc.active)
		return uf_guard_trip(c, UF_TRIP_OMCC, -ENOLINK);
	return uf_check_paths(c, false);
}

static int uf_omcc_transmit(struct uf_controller *c, const struct uf_omci_frame *frame,
			     const struct uf_omci_effect *effect)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_omcc_queues *q = &c->queues;
	struct uf_omcc_packet *slot;
	struct uf_gmac_omcc_tx tx = {
		.owner = c, .epoch = m->service.epoch, .sid = m->ops.sid,
		.gem = m->service.gem, .extended = frame->bytes[3] == 11,
	};
	unsigned long flags;
	int err;

	ASSERT_RTNL();
	err = uf_gmac_mgmt_tx(&tx.route, tx.sid);
	if (err)
		return err;
	spin_lock_irqsave(&q->lock, flags);
	err = uf_omcc_status_locked(q);
	if (!err && (!q->accepting || q->awaiting_rx || q->epoch != tx.epoch ||
		     q->sid != tx.sid || q->gem != tx.gem || q->tx_count >= UF_OMCC_DEPTH ||
		     q->last_cookie == U64_MAX))
		err = -ENOLINK;
	if (err) {
		spin_unlock_irqrestore(&q->lock, flags);
		return err;
	}
	slot = &q->tx[(q->tx_head + q->tx_count) % UF_OMCC_DEPTH];
	tx.cookie = ++q->last_cookie;
	*slot = (struct uf_omcc_packet){
		.epoch = tx.epoch, .cookie = tx.cookie, .revision = c->gtc.revision,
		.deadline_ns = ktime_get_ns() + (u64)m->ops.completion_timeout_ms * NSEC_PER_MSEC,
		.sid = tx.sid, .gem = tx.gem, .frame = *frame,
	};
	if (effect)
		slot->effect = *effect;
	WRITE_ONCE(q->tx_count, q->tx_count + 1);
	spin_unlock_irqrestore(&q->lock, flags);
	/* The completion may free the slot before submit returns. */
	err = rtl9607c_gmac_submit(m->ops.tx_dev, &tx, frame->bytes, frame->len);
	return err ?: uf_omcc_health(c);
}

/* Only the completion cookie crosses from the reclaim lock to RTNL.
 * Read the full 64-bit value under the queue lock on 32-bit MIPS. */
static void uf_omcc_finish_notice(struct uf_controller *c)
{
	struct uf_omcc_queues *q = &c->queues;
	unsigned long flags;
	u64 done;

	if (!c->gtc.mib.pm.pending.cookie)
		return;
	spin_lock_irqsave(&q->lock, flags);
	done = q->notice_done;
	spin_unlock_irqrestore(&q->lock, flags);
	uf_pm_confirm(&c->gtc.mib.pm, done);
}

/* Use the already audited periodic path. Give requests priority and leave
 * a pending alert intact while backpressured or waiting for initial RX. */
static int uf_omcc_alarm(struct uf_controller *c)
{
	struct uf_omci_frame notice;
	struct uf_pm_notice next;
	struct uf_channel *ch = &c->gtc;
	struct uf_omcc_queues *q = &c->queues;
	u64 now;
	int err;

	ASSERT_RTNL();
	if (!ch->profile.present || (!uf_pm_sources(&ch->profile) && !uf_ani_mask(ch->profile.ani)) ||
	    !ch->operational || ch->fault || !ch->automatic ||
	    !c->omcc.active || !c->io.running || c->state.phase != UF_OPERATION ||
	    !ch->assignments.configured || ch->assignments.omcc != c->omcc.service.gem ||
	    ch->epoch != c->omcc.service.epoch)
		return 0;
	uf_omcc_finish_notice(c);
	now = ch->now(ch->ctx);
	if (uf_pm_sources(&ch->profile)) {
		uf_pm_tick(&ch->mib.pm, now, ch->profile.counters);
		uf_channel_pm_collect(ch, now, 0, 0, 0);
	}
	uf_pm_watch_ani(&ch->mib.pm, &ch->profile, now);
	if (READ_ONCE(q->awaiting_rx) || READ_ONCE(q->rx_count) ||
	    READ_ONCE(q->tx_count) >= UF_OMCC_DEPTH || q->last_cookie == U64_MAX)
		return 0;
	if (!uf_pm_prepare(&ch->mib.pm, ch->profile.extended && ch->extended_rx, &notice, &next))
		return 0;
	if (uf_check_assignment(ch->ctx, ch->read, c->state.id))
		return -ENOLINK;
	err = uf_omcc_transmit(c, &notice, NULL);
	/* Only RTNL holders allocate cookies. TX may already have
	 * completed, even before submit returned. */
	uf_pm_submitted(&ch->mib.pm, &next, err ? 0 : q->last_cookie);
	return err;
}

/* A synchronous refusal of a reply must leave the same cause as a
 * failed TX completion. The route check records its own cause. */
static int uf_omcc_reply(struct uf_controller *c, const struct uf_omci_frame *frame,
			 const struct uf_omci_effect *effect)
{
	int err = uf_omcc_check(c);

	if (err)
		return err;
	err = uf_omcc_transmit(c, frame, effect);
	return err ? uf_guard_trip(c, UF_TRIP_OMCC, err) : 0;
}

static int uf_omcc_rx(struct uf_controller *c, unsigned long long epoch,
		      unsigned int revision, unsigned int sid, unsigned int gem,
		      const unsigned char *wire, size_t len)
{
	struct uf_omci_frame reply;
	struct uf_omcc *m = &c->omcc;
	unsigned int sync;
	int err;

	ASSERT_RTNL();
	if (!c->gtc.automatic || !m->active || !c->io.running || READ_ONCE(c->queues.awaiting_rx) ||
	    !c->gtc.operational || c->gtc.fault || !c->gtc.assignments.configured)
		return -ENOLINK;
	if (epoch != c->gtc.epoch || epoch != m->service.epoch ||
	    revision != c->gtc.revision || sid != m->ops.sid ||
	    gem != m->service.gem || gem != c->gtc.assignments.omcc)
		return -ESTALE;
	/* Reserve capacity before any MIB side effect. */
	if (!wire || len < 14)
		return -EMSGSIZE;
	if (READ_ONCE(c->queues.tx_count) + uf_omcc_replies(wire) > UF_OMCC_DEPTH)
		return -ENOSPC;
	if (U64_MAX - c->queues.last_cookie < uf_omcc_replies(wire))
		return -EOVERFLOW;
	err = uf_omcc_check(c);
	if (err)
		goto halt;
	uf_omcc_finish_notice(c);
	sync = c->gtc.mib.sync;
	err = uf_channel_frame(&c->gtc, &c->state, epoch, revision, gem, wire, len, &reply);
	uf_ctl_recheck_service(c, sync != c->gtc.mib.sync);
	if (c->gtc.fault)
		goto halt;
	if (err || !reply.len)
		return err;
	/* Recheck the route after any MIB commit and before each transmission. */
	err = uf_omcc_reply(c, &reply, &c->gtc.effect);
	memset(&c->gtc.effect, 0, sizeof(c->gtc.effect));
	if (!err && c->gtc.notification.len) {
		err = uf_omcc_reply(c, &c->gtc.notification, NULL);
		c->gtc.notification.len = 0;
	}
	if (!err)
		return 0;
halt:
	uf_rxtx_stop(c);
	return err ? err : -EIO;
}

/* Consume a bounded batch from the real six-word FIFO. Stop on phase
 * transitions so the scheduler can commit its new hardware state first.
 * A loss or an OLT withdrawal shuts down forwarding before returning.
 */
static int uf_ctl_drain(struct uf_controller *c, unsigned int budget)
{
	unsigned int done = 0;
	int err = 0;

	ASSERT_RTNL();
	if (!c->net.pon || !c->net.conduit || !c->gtc.epoch)
		return -ENOLINK;
	if (!budget || budget > 64)
		return -EINVAL;
	while (done < budget) {
		enum uf_onu_phase before = c->state.phase;

		err = uf_channel_rx(&c->gtc, &c->state);
		if (err == -ENODATA && !c->gtc.fault) {
			err = 0;
			break;
		}
		if (err)
			break;
		done++;
		if (c->state.phase == UF_STOP)
			c->io.olt_disabled = true;
		else if (before == UF_STOP)
			c->io.olt_disabled = false;
		if (before != c->state.phase)
			break;
	}
	uf_ctl_retire_stale(c);
	return err ? err : (int)done;
}

static void uf_ctl_detach(struct uf_controller *c)
{
	struct uf_pon_provider *p = &c->net;

	ASSERT_RTNL();
	/* The light goes first. Nothing before it may wait for a worker. */
	uf_rxtx_stop(c);
	uf_ctl_cancel_restore(c);
	uf_ctl_errors_stop(c);
	cancel_delayed_work_sync(&c->errors.work);
	cancel_delayed_work_sync(&c->queues.drain);
	uf_ctl_expire(c, c->stream.generation);
	uf_channel_flag(&c->gtc.fault, 1);
	uf_channel_flag(&c->gtc.operational, 0);
	if (p->pon && netif_running(p->pon))
		dev_close(p->pon);
	uf_ctl_clear_session(c);
	p->conduit = NULL;
	p->data_timeout_ms = 0;
	c->gtc.prepare = NULL;
	c->gtc.submit = NULL;
	c->gtc.automatic = 0;
	c->gtc.profile = (struct uf_mib_profile){};
	memset(&c->omcc, 0, sizeof(c->omcc));
	memset(&c->io.line, 0, sizeof(c->io.line));
	c->gtc.configure = NULL;
	c->gtc.room = NULL;
	c->gtc.registration = (struct uf_registration_ops){};
	c->gtc.keys = (struct uf_key_ops){};
	c->gtc.key = (struct uf_key_state){};
	c->gtc.oam_ops = (struct uf_oam_ops){};
	c->apply = NULL;
	c->revised = NULL;
	c->gtc.map_path = NULL;
	c->gtc.now = uf_ctl_time;
	c->routes = NULL;
	c->route_count = 0;
	p->reserve = NULL;
	p->read_queues = NULL;
	p->read_encryption = NULL;
	p->allow_olt_config = false;
	p->publish = NULL;
	p->quiesce = NULL;
	p->release = NULL;
}

/* The identity changed. The epoch stays, so nothing old can come back. */
static void uf_ctl_forget(void *ctx)
{
	struct uf_controller *c = ctx;

	ASSERT_RTNL();
	uf_channel_flag(&c->gtc.fault, 1);
	uf_channel_clear_mib(&c->gtc);
	memset(&c->state, 0, sizeof(c->state));
}

/* The interface vouches for the identity and for its own state. */
int uf_ctl_begin(struct uf_controller *c, unsigned long long epoch)
{
	struct uf_onu_serial serial;
	int err = c->net.begin(c->net.pon, &serial);

	return err ?: uf_channel_begin(&c->gtc, &c->state, &serial, epoch);
}

static void uf_ctl_disconnect(void *ctx)
{
	uf_ctl_detach(ctx);
}

int uf_optics_recheck(struct uf_controller *c)
{
	int err;

	ASSERT_RTNL();
	if (c->io.running || !c->io.hold_required)
		return -EBUSY;
	err = uf_eu_recheck(c->factory, &c->io.monitor);
	return err ? uf_guard_trip(c, UF_TRIP_PROFILE, err) : 0;
}

static int uf_optics_stage(struct uf_controller *c, const struct uf_optics *line)
{
	const struct uf_eu_target *t = line->calibration;
	struct uf_eu_target guarded;
	int err;

	if (!t || !t->validate || !t->inhibited || !t->stage || !t->abort_stage ||
	    !t->readback || !t->status_client || !c->factory)
		return -EINVAL;
	/* Never take over an already powered module. Verify ownership before
	 * the first command and do not keep a pointer to the staging API. */
	c->io.trip_latched = false;
	c->io.dma_stage = c->io.dma_step = NULL;
	c->io.dma_error = 0;
	guarded = *t;
	err = uf_eu_pin(&guarded);
	if (err)
		return uf_guard_trip(c, UF_TRIP_PROFILE, err);
	err = uf_switch_check(c->map, false);
	if (err) {
		uf_eu_unpin(&guarded);
		return uf_guard_trip(c, UF_TRIP_ISOLATION, err);
	}
	err = t->inhibited(t->ctx);
	if (err) {
		uf_eu_unpin(&guarded);
		return uf_guard_trip(c, UF_TRIP_INHIBIT, err);
	}
	err = line->powered(c, false);
	if (err) {
		uf_eu_unpin(&guarded);
		return uf_guard_trip(c, UF_TRIP_SUPPLY, err);
	}
	/* The supply observation may take time. Do not issue a power
	 * request on the strength of an earlier inhibit indication. */
	err = guarded.inhibited(guarded.ctx);
	if (err) {
		uf_eu_unpin(&guarded);
		return uf_guard_trip(c, UF_TRIP_INHIBIT, err);
	}
	c->io.line = *line;
	c->io.line.calibration = NULL;
	guarded.power_ctx = c;
	guarded.power_ok = uf_optics_supply;
	c->io.monitor = guarded;
	c->io.monitor.validate = NULL;
	c->io.monitor.stage = NULL;
	c->io.monitor.abort_stage = NULL;
	c->io.hold_required = true;
	c->io.start_deadline_ns = ktime_get_boottime_ns() +
				 (u64)line->startup_timeout_ms * NSEC_PER_MSEC;
	err = line->power(c, true);
	if (err)
		err = uf_guard_trip(c, UF_TRIP_SUPPLY, err);
	else
		err = uf_optics_settle(c);
	if (!err) {
		err = uf_eu_apply(c->factory, &guarded);
		if (err)
			err = uf_guard_trip(c, UF_TRIP_PROFILE, err);
	}
	if (err) {
		uf_optics_shutdown(c, ktime_get_boottime_ns());
		c->io.line = (struct uf_optics){};
	}
	return err;
}

static int uf_ctl_attach(struct uf_controller *c, struct net_device *lower,
			 const struct uf_scheduler *ops)
{
	struct uf_pon_provider *p = &c->net;

	ASSERT_RTNL();
	if (!p->pon || !lower || lower == p->pon || lower->reg_state != NETREG_REGISTERED ||
	    !net_eq(dev_net(p->pon), dev_net(lower)))
		return -ENODEV;
	if (p->conduit || netif_running(p->pon) || c->fabric.owned || p->bank.generation)
		return -EBUSY;
	if (c->io.power_fault || p->bank.blocked)
		return -EIO;
	if (!ops || !ops->data_timeout_ms || !ops->read_queues ||
	    !uf_queue_routes_valid(ops->routes, ops->route_count, ops->tcont,
				   uf_tcont_count(ops->inventory),
				   ops->management ? ops->management->sid : ~0U) ||
	    (ops->inventory && (!uf_inventory_valid(ops->inventory) ||
				!uf_subscriber_tcont(ops->inventory, ops->tcont))) ||
	    (ops->registration.queue && !ops->registration.load) ||
	    !ops->apply || !ops->map_path || !ops->reserve || !ops->publish ||
	    !ops->quiesce || !ops->release)
		return -EINVAL;
	if (ops->optics) {
		const struct uf_optics *line = ops->optics;
		const struct uf_omcc_ops *m = ops->management;
		struct uf_gmac_omcc_rx *rx;
		struct uf_rx_storage storage;
		struct uf_omcc_poller *poller;
		int rc;

		if (!m || !m->rx_mask || !m->rx_ack || !m->rx_pending ||
		    !m->rx_fenced || !m->rx_state || m->tx_dev != lower ||
		    !m->gate || !m->rx_publish || !m->rx_readback || !m->completion_timeout_ms ||
		    !m->rx_timeout_ms ||
		    !uf_gmac_mgmt_reason(m->rx_reason) ||
		    m->sid > UF_MAX_SID || m->tcont_slot >= 32 ||
		    !line->irq || !line->startup_timeout_ms ||
		    !uf_supervision_fits(line->supervision_timeout_ms, 0) ||
		    !line->shutdown_timeout_us || !line->settle_us ||
		    line->settle_us >= (u64)line->startup_timeout_ms * USEC_PER_MSEC ||
		    !line->power || !line->powered || !line->prepare_lane ||
		    !line->qualify || !line->hold || !line->resume || !line->halt ||
		    line->irq != c->switch_irq ||
		    (line->order != UF_TX_MSB_FIRST && line->order != UF_TX_LSB_FIRST) ||
		    ops->prepare || ops->submit || ops->now)
			return -EINVAL;
		poller = rtl9607c_gmac_rx_poller(lower);
		if (!poller || poller->owner)
			return poller ? -EBUSY : -ENODEV;
		rc = uf_gmac_data_idle(rtl9607c_gmac_data_port(lower));
		if (rc)
			return rc;
		rx = rtl9607c_gmac_prepare_rx(lower, m->rx_count, m->rx_stride, m->rx_shift,
					       ops->inventory && ops->inventory->extended);
		if (IS_ERR(rx))
			return PTR_ERR(rx);
		if (!uf_gmac_omcc_rx_valid(rx) || rx->count != m->rx_count ||
		    rx->stride != m->rx_stride || rx->shift != m->rx_shift)
			return -ESTALE;
		storage = uf_rx_storage_of(rx);
		rc = uf_vlan_preflight(&p->bank);
		if (rc)
			return rc;
		rc = uf_optics_stage(c, line);
		if (rc)
			return rc;
		c->omcc.poller = poller;
		c->omcc.rx = rx;
		c->omcc.storage = storage;
		c->omcc.ops = *m;
	} else if (!ops->prepare || !ops->submit || ops->management) {
		return -EINVAL;
	} else {
		int rc = uf_vlan_preflight(&p->bank);

		if (rc)
			return rc;
	}
	c->dequeue_low = false;
	c->gtc.profile = ops->inventory ? *ops->inventory : (struct uf_mib_profile){};
	c->gtc.tcont = ops->tcont;
	c->routes = ops->routes;
	c->route_count = ops->route_count;
	c->gtc.automatic = !!ops->optics;
	c->gtc.prepare = ops->optics ? uf_rxtx_prepare : ops->prepare;
	c->gtc.submit = ops->submit;
	c->apply = ops->apply;
	c->revised = ops->revised;
	c->gtc.configure = uf_ctl_configure;
	c->gtc.room = uf_ctl_room;
	c->gtc.registration = ops->registration;
	if (ops->registration.load && !ops->registration.queue)
		c->gtc.registration.queue = uf_ctl_password;
	c->gtc.keys = ops->key_exchange ? uf_ctl_keys : (struct uf_key_ops){};
	/* An explicit scheduler owns its own port table. */
	c->gtc.oam_ops = ops->optics ? uf_ctl_oam : (struct uf_oam_ops){};
	c->gtc.map_path = ops->map_path;
	c->gtc.now = ops->now ? ops->now : uf_ctl_time;
	p->reserve = ops->reserve;
	p->read_queues = ops->read_queues;
	p->read_encryption = ops->read_encryption;
	p->publish = ops->publish;
	p->quiesce = ops->quiesce;
	p->release = ops->release;
	p->data_timeout_ms = ops->data_timeout_ms;
	p->conduit = lower;
	if (ops->optics)
		uf_optics_watch(c);
	return 0;
}

int rtl9607c_controller_register(struct device *dev, struct regmap *map,
				 struct uf_controller **out)
{
	struct uf_controller *c;
	int err;

	if (!out || IS_ERR_OR_NULL(map))
		return -EINVAL;
	*out = NULL;
	c = devm_kzalloc(dev, sizeof(*c), GFP_KERNEL);
	if (!c)
		return -ENOMEM;
	spin_lock_init(&c->queues.lock);
	INIT_DELAYED_WORK(&c->queues.drain, uf_omcc_worker);
	INIT_DELAYED_WORK(&c->restore, uf_ctl_restore);
	hrtimer_setup(&c->errors.timer, uf_ctl_errors_due, CLOCK_MONOTONIC, HRTIMER_MODE_ABS);
	INIT_DELAYED_WORK(&c->errors.work, uf_ctl_errors);
	c->map = map;
	c->attach = uf_ctl_attach;
	c->start = uf_rxtx_start;
	c->detach = uf_ctl_detach;
	c->offer = uf_ctl_offer;
	c->expire = uf_ctl_expire;
	c->drain = uf_ctl_drain;
	c->omci = uf_ctl_omci;
	c->receive_omcc = uf_omcc_rx;
	c->poll_omcc = uf_omcc_poll;
	c->enqueue_omcc = uf_omcc_enqueue;
	c->drain_omcc = uf_omcc_drain_one;
	c->complete_omcc = uf_omcc_complete;
	c->gtc.ctx = c;
	c->gtc.read = uf_ctl_read;
	c->gtc.now = uf_ctl_time;
	c->gtc.dequeue = uf_ctl_dequeue;
#ifdef CONFIG_MIPS
	/* Failure must leave LAN, diagnosis and OpenWrt available for recovery. */
	rtl9607c_vlan_bind(&c->net.bank, dev_get_drvdata(dev));
	c->net.optics_status = uf_eu_probe(dev, c);
#endif
	c->net.activation = &c->state;
	c->net.disconnect = uf_ctl_disconnect;
	c->net.forget = uf_ctl_forget;
	c->net.service_status = uf_ctl_service_status;
	c->net.guard_status = uf_ctl_guard_status;
	c->net.dma_status = uf_ctl_dma_status;
	c->net.gtc_status = uf_ctl_gtc_status;
	c->net.channel = &c->gtc;
	c->net.live = uf_ctl_live;
	c->net.live_at = uf_ctl_live_at;
	c->net.online = &c->online;
	c->net.retire = uf_ctl_retire;
	c->net.resolve = uf_ctl_resolve;
	err = rtl9607c_onu_register(dev, c, uf_ctl_read, &c->net);
	if (!err)
		*out = c;
	return err;
}
