// SPDX-License-Identifier: GPL-2.0-only
/* Native RTL9607C controller. Registering this object never starts the
 * SerDes or claims a queue. The receiver can only consume messages after
 * the scheduler has obtained the lane and started a synchronized epoch.
 */
#include <linux/device.h>
#include <linux/io.h>
#include <linux/of.h>
#include <linux/ktime.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"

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
		err = uf_channel_sample(c, uf_ctl_read, &sample);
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

/* Configure_Port-ID is the sole source of the management GEM. The
 * stream is pinned by the ring owner, never derived from the GEM ID.
 * A table error aborts the activation. No further writes to uncertain
 * slots until the board owner has fenced and reset the affected rings.
 */
static int uf_omcc_assign(struct uf_controller *c, const struct uf_change *change)
{
	struct uf_omcc *m = &c->omcc;
	struct uf_table_lease lease = {
		.map = c->map, .tcont_slot = m->ops.tcont_slot, .traffic = UF_TRAFFIC_OMCI,
	};
	unsigned int selector;
	int err;

	if (!c->gtc.automatic || !c->gtc.revision || c->gtc.fault ||
	    m->active != !!c->gtc.assignments.configured ||
	    (m->active && m->service.gem != c->gtc.assignments.omcc))
		return -ESTALE;
	if (!change->changed)
		return m->active ? uf_tables_management(c->map, m->ops.sid, m->service.gem) : 0;
	/* The old data path may use the GEM being reassigned. Drain it
	 * before taking a management CAM slot for this revision.
	 */
	c->expire(c, c->stream.generation);
	if (netif_running(c->net.pon))
		dev_close(c->net.pon);
	err = m->ops.gate(c, false);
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
	if (!change->enable)
		return 0;
	m->service = (struct uf_pon_service){
		.epoch = c->gtc.epoch, .revision = c->gtc.revision,
		.generation = c->gtc.revision, .onu_id = c->state.id,
		.alloc = c->state.id, .gem = change->id,
		.rx_sid = m->ops.sid, .tx_sid = m->ops.sid,
	};
	err = uf_tables_install(&lease, &m->service);
	return err ? err : uf_tables_management(c->map, m->ops.sid, change->id);
}

/* Only the two directed O5 management commands handled by the parser
 * can get here. This queues a reply for a scheduled PLOAMu opportunity.
 * It neither issues a grant nor changes burst, laser or ONU-ID settings.
 * The channel faults the epoch on failure, even on an uncertain last
 * write. No automatic retries or flushing another command's reply.
 */
static int uf_ctl_configure(void *ctx, unsigned long long epoch, const struct uf_change *change)
{
	struct uf_controller *c = ctx;
	const struct uf_ploam_words *ack = &change->ack;
	bool management = c->gtc.automatic && change->type == UF_CONFIG_PORT;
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
	err = regmap_write(c->map, UF_ACK_QUEUE, UF_ACK_URGENT);
	if (!err)
		err = uf_ack_ready(c, epoch, id);
	if (!err)
		err = management ? uf_omcc_assign(c, change) : c->apply(c, epoch, change);
	for (i = 0; !err && i < UF_PLOAM_WORDS; i++)
		err = uf_rxtx_word(c, i, ack->data[i]);
	if (!err)
		err = uf_ack_ready(c, epoch, id);
	if (!err)
		err = regmap_write(c->map, UF_ACK_QUEUE, UF_ACK_URGENT | UF_ACK_ENQUEUE);
	if (!err && management && change->changed && change->enable) {
		err = uf_rxtx_check(c);
		if (!err)
			err = uf_tables_management(c->map, c->omcc.ops.sid, change->id);
		if (!err)
			err = c->omcc.ops.gate(c, true);
		if (!err)
			c->omcc.active = true;
	}
	return err;
}

static bool uf_ctl_live(void *ctx, unsigned int generation)
{
	struct uf_controller *c = ctx;

	return generation && READ_ONCE(c->online) == generation;
}

/* An interrupt for a previous service must not withdraw a replacement. */
static void uf_ctl_expire(struct uf_controller *c, unsigned int generation)
{
	if (generation)
		cmpxchg(&c->online, generation, 0U);
}

static int uf_ctl_resolve(void *ctx, const unsigned char serial[8], struct uf_pon_service *s)
{
	struct uf_controller *c = ctx;
	const struct uf_channel *ch = &c->gtc;
	const struct uf_stream *stream = &c->stream;

	ASSERT_RTNL();
	if (!c->net.conduit || !uf_ctl_live(c, stream->generation) ||
	    ch->fault || !ch->operational || stream->epoch != ch->epoch ||
	    stream->revision != ch->revision || c->state.phase != UF_OPERATION ||
	    !c->state.serial.present || memcmp(c->state.serial.bytes, serial, 8) ||
	    !uf_path_ready(&ch->assignments, c->state.id, &ch->path))
		return -ENOLINK;
	*s = (struct uf_pon_service){
		.lower = c->net.conduit, .epoch = ch->epoch, .revision = ch->revision,
		.onu_id = c->state.id, .alloc = ch->path.alloc, .gem = ch->path.gem,
		.rx_sid = stream->rx_sid, .tx_sid = stream->tx_sid,
		.generation = stream->generation,
	};
	return 0;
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
	if (stream->generation == old->generation) {
		/* Idempotent delivery cannot bring an expired mapping back. */
		if (!uf_ctl_live(c, old->generation) || old->epoch != stream->epoch ||
		    old->revision != stream->revision || old->rx_sid != stream->rx_sid ||
		    old->tx_sid != stream->tx_sid) {
			uf_ctl_expire(c, old->generation);
			if (netif_running(c->net.pon))
				dev_close(c->net.pon);
			return -ESTALE;
		}
	} else {
		uf_ctl_expire(c, old->generation);
		c->stream = *stream;
		WRITE_ONCE(c->online, stream->generation);
	}
	return c->net.refresh(c->net.pon);
}

static void uf_ctl_retire_stale(struct uf_controller *c)
{
	if (c->gtc.fault || !c->gtc.operational || c->stream.epoch != c->gtc.epoch ||
	    c->stream.revision != c->gtc.revision) {
		uf_ctl_expire(c, c->stream.generation);
		if (netif_running(c->net.pon))
			dev_close(c->net.pon);
	}
}

static int uf_ctl_omci(struct uf_controller *c, unsigned long long epoch,
		       unsigned int revision, unsigned int omcc, const unsigned char *wire,
		       size_t len, struct uf_omci_frame *reply)
{
	int err;

	ASSERT_RTNL();
	if (!c->net.pon || !c->net.conduit || c->gtc.automatic) {
		if (reply)
			memset(reply, 0, sizeof(*reply));
		return -ENOLINK;
	}
	err = uf_channel_frame(&c->gtc, &c->state, epoch, revision, omcc, wire, len, reply);
	uf_ctl_retire_stale(c);
	return err;
}

static int uf_omcc_check(struct uf_controller *c)
{
	int err = uf_rxtx_check(c);

	if (!err)
		err = uf_tables_management(c->map, c->omcc.ops.sid, c->omcc.service.gem);
	return err;
}

static int uf_omcc_rx(struct uf_controller *c, unsigned long long epoch,
		      unsigned int revision, unsigned int sid, unsigned int gem,
		      const unsigned char *wire, size_t len)
{
	struct uf_omci_frame reply;
	struct uf_omcc *m = &c->omcc;
	int err;

	ASSERT_RTNL();
	if (!c->gtc.automatic || !m->active || !c->io.running ||
	    !c->gtc.operational || c->gtc.fault || !c->gtc.assignments.configured)
		return -ENOLINK;
	if (epoch != c->gtc.epoch || epoch != m->service.epoch ||
	    revision != c->gtc.revision || sid != m->ops.sid ||
	    gem != m->service.gem || gem != c->gtc.assignments.omcc)
		return -ESTALE;
	err = uf_omcc_check(c);
	if (err)
		goto halt;
	err = uf_channel_frame(&c->gtc, &c->state, epoch, revision, gem, wire, len, &reply);
	uf_ctl_retire_stale(c);
	if (c->gtc.fault)
		goto halt;
	if (err)
		return err;
	/* A successful request may have advanced the provisioning
	 * revision. Check the same management route again after closing
	 * any expired Ethernet service. Never retry an uncertain enqueue.
	 */
	err = uf_omcc_check(c);
	if (!err)
		err = m->ops.submit(c, epoch, sid, gem, &reply);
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

		err = c->net.receive(&c->gtc, &c->state);
		if (err == -ENODATA && !c->gtc.fault) {
			err = 0;
			break;
		}
		if (err)
			break;
		done++;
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
	uf_rxtx_stop(c);
	uf_ctl_expire(c, c->stream.generation);
	uf_channel_flag(&c->gtc.fault, 1);
	uf_channel_flag(&c->gtc.operational, 0);
	if (p->pon && netif_running(p->pon))
		dev_close(p->pon);
	p->conduit = NULL;
	c->gtc.prepare = NULL;
	c->gtc.submit = NULL;
	c->gtc.automatic = 0;
	memset(&c->omcc, 0, sizeof(c->omcc));
	memset(&c->io.line, 0, sizeof(c->io.line));
	c->gtc.configure = NULL;
	c->gtc.registration = (struct uf_registration_ops){};
	c->apply = NULL;
	c->gtc.map_path = NULL;
	uf_channel_clear_mib(&c->gtc);
	c->gtc.now = uf_ctl_time;
	p->reserve = NULL;
	p->publish = NULL;
	p->quiesce = NULL;
	p->release = NULL;
	memset(&c->state, 0, sizeof(c->state));
}

static void uf_ctl_disconnect(void *ctx)
{
	uf_ctl_detach(ctx);
}

static int uf_ctl_attach(struct uf_controller *c, struct net_device *lower,
			 const struct uf_scheduler *ops)
{
	struct uf_pon_provider *p = &c->net;

	ASSERT_RTNL();
	if (!p->pon || !lower || lower == p->pon || lower->reg_state != NETREG_REGISTERED ||
	    !net_eq(dev_net(p->pon), dev_net(lower)))
		return -ENODEV;
	if (p->conduit || netif_running(p->pon))
		return -EBUSY;
	if (!ops || ops->tcont > 0xffff ||
	    (!!ops->registration.load != !!ops->registration.queue) ||
	    !ops->apply || !ops->map_path || !ops->reserve || !ops->publish ||
	    !ops->quiesce || !ops->release)
		return -EINVAL;
	if (ops->optics) {
		const struct uf_optics *line = ops->optics;
		const struct uf_omcc_ops *m = ops->management;

		if (!m || !m->gate || !m->submit || m->sid > UF_MAX_SID || m->tcont_slot >= 32 ||
		    !line->irq || !line->qualify || !line->hold || !line->resume || !line->halt ||
		    line->irq != c->switch_irq ||
		    (line->order != UF_TX_MSB_FIRST && line->order != UF_TX_LSB_FIRST) ||
		    ops->prepare || ops->submit || ops->now)
			return -EINVAL;
		c->io.line = *line;
		c->omcc.ops = *m;
	} else if (!ops->prepare || !ops->submit || ops->management) {
		return -EINVAL;
	}
	c->dequeue_low = false;
	c->gtc.tcont = ops->tcont;
	c->gtc.automatic = !!ops->optics;
	c->gtc.prepare = ops->optics ? uf_rxtx_prepare : ops->prepare;
	c->gtc.submit = ops->submit;
	c->apply = ops->apply;
	c->gtc.configure = uf_ctl_configure;
	c->gtc.registration = ops->registration;
	c->gtc.map_path = ops->map_path;
	c->gtc.now = ops->now ? ops->now : uf_ctl_time;
	p->reserve = ops->reserve;
	p->publish = ops->publish;
	p->quiesce = ops->quiesce;
	p->release = ops->release;
	p->conduit = lower;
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
	c->map = map;
	c->attach = uf_ctl_attach;
	c->start = uf_rxtx_start;
	c->detach = uf_ctl_detach;
	c->offer = uf_ctl_offer;
	c->expire = uf_ctl_expire;
	c->drain = uf_ctl_drain;
	c->omci = uf_ctl_omci;
	c->receive_omcc = uf_omcc_rx;
	c->gtc.ctx = c;
	c->gtc.read = uf_ctl_read;
	c->gtc.now = uf_ctl_time;
	c->gtc.dequeue = uf_ctl_dequeue;
	c->net.activation = &c->state;
	c->net.disconnect = uf_ctl_disconnect;
	c->net.channel = &c->gtc;
	c->net.live = uf_ctl_live;
	c->net.resolve = uf_ctl_resolve;
	err = rtl9607c_onu_register(dev, c, uf_ctl_read, &c->net);
	if (!err)
		*out = c;
	return err;
}
