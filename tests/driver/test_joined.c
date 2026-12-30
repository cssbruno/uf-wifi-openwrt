// SPDX-License-Identifier: GPL-2.0-only
/* A data frame from pon0 through the Ethernet driver's ring to the switch, and
 * one back. Each driver is compiled in the folder where openwrt/build.sh put
 * it, with the headers that it has there. test_joined_pon.c is the other half. */
#include "test_joined.h"
#define UF_GMAC_SHARED_BODY
#include "rtl9607c_dma.h"
#include "rtl9607c_gmac_irq.h"
#include "rtl9607c_gmac_rx.h"

#define TX_RING 64U
#define RX_RING 16U
static struct device dma_device;
static const u8 address[6] = { 2, 0, 0, 0, 0, 1 };
struct net_device eth0 = {
	.name = "eth0", .up = true, .present = true, .carrier = true, .dev_addr = address,
	.reg_state = NETREG_REGISTERED,
};
struct rtl960x_gmac {
	struct uf_gmac_tx_port management;
	struct uf_gmac_tx_ring tx;
	struct uf_gmac_irq_owner irq_owner;
	spinlock_t tx_lock;
};
static struct rtl960x_gmac gm;
#define netdev_priv(d) (assert((d) == &eth0), (void *)&gm)
static struct uf_gmac_tx_port *rtl960x_gmac_port(struct net_device *dev)
{
	return dev == &eth0 ? &gm.management : NULL;
}
#include "gmac_code.h"

static void unmapping(struct sk_buff *skb) { (void)skb; }
static struct sk_buff *alloc_skb(u32 len, int gfp) { (void)len, (void)gfp; return NULL; }
static struct sk_buff *delivered;
static void netif_receive_skb_core(struct sk_buff *skb)
{
	assert(!delivered);
	delivered = skb;
}

void eth_free(struct sk_buff *skb) { free_skb(skb); }
struct sk_buff *eth_frame(void)
{
	struct sk_buff *skb = new_skb(64);

	skb->vlan_proto = skb->vlan_tci = 0;
	return skb;
}

static u32 kicks;
static int kick(struct uf_gmac_tx_port *p, bool empty)
{
	(void)empty;
	assert(p == &gm.management && p->lock->held);
	kicks++;
	return 0;
}

static int read_ring(struct uf_gmac_tx_port *p, enum uf_gmac_field f, u32 *v)
{
	u32 n = p->ingress.count - 1;
	const u32 words[UF_GMAC_FIELDS] = {
		0x40000030, 0x30010000, 0, 0, p->ingress.base,
		(n & 0xff) << 8 | n >> 8, (n & 0xff) << 24 | (n >> 8) << 4, p->ring->base,
	};

	*v = words[f];
	return 0;
}

static void open_rings(void)
{
	u32 i;

	assert(!uf_gmac_tx_alloc(&gm.tx, &dma_device, TX_RING));
	gm.tx.data_limit = TX_RING / 4;
	gm.management = (struct uf_gmac_tx_port){
		.ndev = &eth0, .ring = &gm.tx, .lock = &gm.tx_lock, .kick = kick, .read_ring = read_ring,
		.dedicated_pon = true,
		.ingress = { .count = RX_RING, .closed = true },
	};
	gm.management.ingress.desc = dmam_alloc_coherent(&dma_device, RX_RING * sizeof(struct uf_gmac_rx_desc),
							 &gm.management.ingress.base, GFP_KERNEL);
	for (i = 0; i < RX_RING; i++)
		uf_gmac_rx_arm(&gm.management.ingress.desc[i], 0x1000 * i, 1600, i == RX_RING - 1);
	eth0.rx_handler = eth0.rx_handler_data = &pon0;
}

static void payload(struct sk_buff *skb, u16 proto, u32 len)
{
	static const u8 hosts[12] = { 2, 0, 0, 0, 0, 9, 2, 0, 0, 0, 0, 8 };

	const u8 ip[20] = { 0x45, 0, (len - 14) >> 8, len - 14, 0, 0, 0, 0, 64, 17, 0, 0, 10, 0, 0, 1, 10, 0, 0, 2 };

	assert(!skb->len && len >= 60);
	memset(skb->data, 0x5a, len);
	memcpy(skb->data + 14, ip, sizeof(ip));
	memcpy(skb->data, hosts, sizeof(hosts));
	skb->data[12] = proto >> 8;
	skb->data[13] = proto;
	skb->len = len;
}

/* The bytes that the switch gets, or NULL when pon0 refused the frame. */
static const u8 *upstream(bool tagged, u16 tci, u32 len)
{
	static u8 wire[1600];
	struct sk_buff *skb = eth_frame();
	u32 head = gm.tx.head, drops = pon0.stats.tx_dropped, rung = kicks;
	struct uf_gmac_tx_desc *d = &gm.tx.desc[head];
	u32 total = len + (tagged ? VLAN_HLEN : 0) + UF_TAG_LEN;
	struct uf_gmac_reap pass = {};
	bool valid, data;
	u64 cookie;

	payload(skb, 0x0800, len);
	pon_send(skb, tagged, tci);
	if (gm.tx.head == head) {
		assert(pon0.stats.tx_dropped == drops + 1 && !skb->used);
		return NULL;
	}
	assert(kicks == rung + 1 && !gm.tx.unkicked);
	assert(d->opts1 == (0xb0800000U | total | (head == TX_RING - 1 ? BIT(30) : 0)));
	assert(!d->opts2 && !d->opts3 && !d->opts4 && frame_at(d->addr) == skb && skb->size == total);
	memcpy(wire, skb->device, total);
	d->opts1 &= ~BIT(31);
	assert(uf_gmac_tx_reap(&gm.tx, &cookie, &valid, &data, &pass) == skb && valid && data && !cookie);
	free_skb(skb);
	return wire;
}

/* What pon0 gets, or NULL. The caller frees it. */
static struct sk_buff *downstream(u32 sid, u16 vid_tci, u32 slot)
{
	struct sk_buff *skb = eth_frame();
	u8 tag[12] = { 0x88, 0x99, 4, 202, sid >> 2, (sid & 3) << 6 | 5, 0, 1, 0x81, 0, vid_tci >> 8, vid_tci };

	payload(skb, 0x0800, 200);
	skb->data -= sizeof(tag);
	skb->len += sizeof(tag);
	memmove(skb->data, skb->data + sizeof(tag), 12);
	memcpy(skb->data + 12, tag, sizeof(tag));
	delivered = NULL;
	assert(uf_gmac_ingress_receive(&gm.management, slot, skb));
	assert(delivered == skb || (!delivered && !skb->used));
	return delivered;
}

static void pass_both(u32 generation)
{
	static const u8 tag[8] = { 0x88, 0x99, 4, 0x20, 0, 0xb2, 0, 87 };
	struct uf_gmac_data_counts *c = &gm.tx.counts;
	struct uf_gmac_rx_counts *x = &gm.management.ingress.counts;
	u32 done = c->completed, accepted = x->accepted, i;
	struct sk_buff *skb;
	const u8 *wire;

	assert(gm.tx.data.generation == generation && gm.tx.data.rx_sid == 86 && !gm.tx.data.failed);
	assert(gm.tx.data.timeout_ns == 1000ULL * NSEC_PER_MSEC && gm.tx.data.vlans.count == 2);
	/* The first VLAN gets the priority of the service, whatever the stack put there. */
	for (i = 0; i < 8; i++) {
		wire = upstream(true, i << 13 | (generation == 8 ? 0x1000 : 0) | 110, 400);
		assert(wire && !memcmp(wire + 12, tag, 8) && !memcmp(wire + 20, "\x81\0\xa0\x6e\x08\0", 6));
		assert(wire[26] == 0x45 && wire[411] == 0x5a);
		wire = upstream(true, i << 13 | 900, 400);
		if (generation == 8 && i == 3)
			assert(!wire); /* Only VLAN 900 still has PCP 3. */
		else
			assert(wire && (u32)(wire[22] << 8 | wire[23]) ==
			       (i << 13 | (generation == 8 ? 0x1000 : 0) | 900));
	}
	assert(c->completed == done + 16 - (generation == 8) && !c->discarded && !c->faults);
	/* No other VLAN, in either direction. */
	assert(!upstream(true, 777, 400) && !upstream(false, 0, 400));
	for (i = 0; i < 16; i++) {
		u16 tci = (i % 8) << 13 | (i < 8 ? 110 : 900);

		skb = downstream(86, tci, i % RX_RING);
		assert(skb && skb->dev == &pon0 && skb->vlan && skb->vlan_tci == tci);
		assert(skb->len == 186 && skb->data[0] == 0x45 && skb->data[185] == 0x5a);
		free_skb(skb);
	}
	assert(x->accepted == accepted + 16 && !x->stale && !x->inactive);
	assert(!downstream(86, 777, 0) && !downstream(85, 110, 0));
	assert(!pon_verify());
}

static unsigned int traps;
struct uf_controller {
	struct { struct net_device *conduit; } net;
	struct { u64 epoch; u32 revision; } gtc;
	struct {
		struct { struct net_device *tx_dev; } ops;
		struct { u32 gem; } service;
		struct uf_gmac_omcc_rx *rx;
	} omcc;
};
static int uf_omcc_inband(struct uf_controller *owner, u64 epoch, u32 revision, u32 sid, u32 gem,
			  const u8 *frame, size_t len)
{
	assert(gm.tx_lock.held && owner == gm.tx.omcc.owner && epoch == 4 && revision == 2);
	assert(sid == 127 && gem == 427 && (len == 60 || len == 56) && frame[15] == 229);
	traps++;
	return 0;
}
#include "inband_code.h"

static void test_inband_trap(void)
{
	static const u8 tag[8] = { 0x88, 0x99, 4, 229, 0xff, 0xc5, 0, 1 };
	struct uf_gmac_tx_port *p = &gm.management;
	struct uf_gmac_ingress *rx = &p->ingress;
	const enum uf_rx1_mode saved = p->rx1;
	struct uf_gmac_omcc_rx sideband = { .no_echo = true };
	struct uf_controller ctl = {
		.net.conduit = &eth0, .gtc = { .epoch = 4, .revision = 2 },
		.omcc = { .ops.tx_dev = &eth0, .rx = &sideband, .service.gem = 427 },
	};
	unsigned int i;

	assert(!p->rx && !gm.tx.data.pon && rx->closed && !gm.tx.omcc.owner);
	gm.tx.omcc = (struct uf_gmac_omcc_binding){
		.owner = &ctl, .epoch = 4, .sid = 127, .gem = 427,
	};
	assert(!uf_omcc_publish_inband(&ctl));
	p->rx = &sideband;
	p->rx1 = UF_RX1_NORMAL;
	assert(!uf_omcc_publish_inband(&ctl));
	p->rx1 = UF_RX1_CONFIRMED;
	ctl.gtc.epoch++;
	assert(!uf_omcc_publish_inband(&ctl) && !gm.tx.omcc.inband);
	ctl.gtc.epoch--;
	assert(uf_omcc_publish_inband(&ctl) && gm.tx.omcc.inband == uf_omcc_inband);
	for (i = 56; i <= 60; i += 4) {
		u8 frame[60] = {0};

		memcpy(frame + 12, tag, sizeof(tag));
		rx->desc[0].opts1 = 0x30000000 | i;
		assert(!uf_gmac_ingress_compact(p, 0, frame, i - 1));
		assert(uf_gmac_ingress_compact(p, 0, frame, i));
		frame[15] = 202;
		assert(!uf_gmac_ingress_compact(p, 0, frame, i));
		frame[15] = 229;
		rx->desc[0].opts1 |= BIT(21);
		assert(!uf_gmac_ingress_compact(p, 0, frame, i));
		rx->desc[0].opts1 &= ~BIT(21);
		spin_lock_bh(p->lock);
		uf_gmac_ingress_snapshot(p);
		spin_unlock_bh(p->lock);
		assert(!uf_gmac_ingress_compact(p, 0, frame, i));
		uf_gmac_ingress_rearm(p, 0, 0, 1600);
	}
	assert(traps == 2 && rx->counts.rejected == 2 && rx->counts.stale == 2);
	traps = 0;
	memset(&rx->counts, 0, sizeof(rx->counts));
	for (i = 0; i < 7; i++) {
		struct sk_buff *skb = eth_frame();

		payload(skb, 0x8899, 60);
		memcpy(skb->data + 12, tag, sizeof(tag));
		rx->desc[0].opts1 = 0x30000040;
		switch (i) {
		case 0:
			spin_lock_bh(p->lock);
			uf_gmac_ingress_snapshot(p);
			spin_unlock_bh(p->lock);
			break;
		case 1: rx->desc[0].opts1 |= BIT(21); break;
		case 2: rx->desc[0].opts1 |= BIT(30); break;
		case 3: rx->desc[0].opts1++; break;
		case 4: skb->pfmemalloc = true; break;
		case 5: break;
		case 6: assert(!uf_gmac_tx_unbind(&gm.tx, gm.tx.omcc.owner)); break;
		}
		delivered = NULL;
		assert(uf_gmac_ingress_receive(p, 0, skb) && !delivered);
		assert(traps == (i >= 5));
		uf_gmac_ingress_rearm(p, 0, 0, 1600);
	}
	assert(rx->counts.stale == 1 && rx->counts.rejected == 4 && rx->counts.inactive == 1);
	memset(&rx->counts, 0, sizeof(rx->counts));
	p->rx1 = saved;
	p->rx = NULL;
	puts("RX1 trap: stale, CRC error, EOR, length, reserve skb and retired binding refused");
}

int main(void)
{
	static const size_t layout[JOINED_WORDS] = JOINED_LAYOUT;
	struct uf_gmac_tx_port *port;
	u32 i;

	for (i = 0; i < JOINED_WORDS; i++)
		if (layout[i] != pon_layout[i])
			fprintf(stderr, "The drivers disagree on word %u of the layout: %zu and %zu\n",
				i, layout[i], pon_layout[i]);
	jiffies = 1;
	frames_reset();
	busy = ON_RTNL;
	open_rings();
	port = rtl9607c_gmac_data_port(&eth0);
	assert(port);
	pon_observe_all();
	test_inband_trap();
	for (i = 7; i < 9; i++) {
		assert(!pon_open(port, i));
		pass_both(i);
		assert(!pon_close());
		/* Nothing passes without a service. */
		assert(!gm.tx.data.pon && !upstream(true, 110, 400));
		assert(!downstream(86, 110, 0));
		memset(&gm.management.ingress.counts, 0, sizeof(gm.management.ingress.counts));
	}
	assert(!in_use && !mapped_tx);
	assert(!memcmp(layout, pon_layout, sizeof(layout)));
	puts("Joined drivers: frames with 802.1p in both directions, each side with its own headers");
	return 0;
}
