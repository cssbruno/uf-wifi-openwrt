// SPDX-License-Identifier: GPL-2.0-only
/* The GPON side of test_joined.c, compiled in the folder of that driver. */
#include "test_joined.h"

#undef dev_kfree_skb_any
#define dev_kfree_skb_any eth_free
#include "rtl9607c_dma.h"

#define noinline
/* The bytes are big-endian on every machine. */
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define htons(x) (x)
#else
#define htons(x) ((__be16)((((x) & 0xff) << 8) | (((x) >> 8) & 0xff)))
#endif
#define ntohs(x) htons(x)
#define ETH_P_IP 0x0800
#define ETH_P_ARP 0x0806
#define VLAN_ETH_HLEN 18
#define VLAN_PRIO_MASK 0xe000
#define VLAN_PRIO_SHIFT 13
#define PACKET_HOST 0
#define CHECKSUM_NONE 0
typedef u16 __be16;
struct ethhdr { u8 h_dest[6], h_source[6]; __be16 h_proto; };
struct vlan_hdr { __be16 h_vlan_TCI, h_vlan_encapsulated_proto; };
#define skb_vlan_tag_get_id(s) ((s)->vlan_tci & VLAN_VID_MASK)
#define eth_type_vlan(p) ((p) == htons(ETH_P_8021Q) || (p) == htons(ETH_P_8021AD))
#define pskb_may_pull(s, n) ((n) <= (s)->len)
#define skb_cow_head(s, n) ((s)->data - (s)->room < (int)(n) ? -ENOMEM : 0)
#define skb_reset_mac_header(s) ((void)(s))
#define skb_reset_network_header(s) ((void)(s))
#define skb_reset_transport_header(s) ((void)(s))
#define skb_reset_mac_len(s) ((void)(s))
#define skb_clear_hash(s) ((void)(s))
#define skb_linearize(s) 0
#define skb_header_pointer(s, at, n, copy) ((void)(copy), (at) + (n) <= (s)->len ? (s)->data + (at) : NULL)
#define skb_checksum_help(s) 0
#define skb_set_queue_mapping(s, n) ((void)(s))
#define netdev_xmit_more() false
#define dev_core_stats_tx_dropped_inc(d) ((d)->stats.tx_dropped++)
#define dev_sw_netstats_rx_add(d, n) ((d)->tstats->rx_packets++, (d)->tstats->rx_bytes += (n))
#define ether_addr_copy(to, from) memmove(to, from, ETH_ALEN)
static u8 *skb_push(struct sk_buff *s, u32 n) { s->len += n; return s->data -= n; }
static u8 *__skb_pull(struct sk_buff *s, u32 n) { s->len -= n; return s->data += n; }
static void put_unaligned_be16(u16 v, u8 *p) { p[0] = v >> 8; p[1] = v; }
static u16 word(const u8 *p) { return p[0] << 8 | p[1]; }

static int skb_copy_bits(const struct sk_buff *s, u32 at, void *to, u32 n)
{
	memcpy(to, s->data + at, n);
	return at + n > s->len;
}

static void __vlan_hwaccel_put_tag(struct sk_buff *s, __be16 proto, u16 tci)
{
	s->vlan = true;
	s->vlan_proto = proto;
	s->vlan_tci = tci;
}

static struct sk_buff *__vlan_hwaccel_push_inside(struct sk_buff *s)
{
	u8 *p = skb_push(s, VLAN_HLEN);

	memmove(p, p + VLAN_HLEN, 2 * ETH_ALEN);
	put_unaligned_be16(ntohs(s->vlan_proto), p + 12);
	put_unaligned_be16(s->vlan_tci, p + 14);
	s->vlan = false;
	return s;
}

static int skb_put_padto(struct sk_buff *s, u32 len)
{
	if (s->len < len) {
		memset(s->data + s->len, 0, len - s->len);
		s->len = len;
	}
	return 0;
}

static __be16 eth_type_trans(struct sk_buff *s, struct net_device *dev)
{
	__be16 proto = htons(word(s->data + 12));

	s->dev = dev;
	__skb_pull(s, ETH_HLEN);
	return proto;
}

/* Only what the packet path reads. */
struct uf_channel { int operational, fault; unsigned int revision; };
#include "vlan_sample.h"
struct uf_onu {
	void *ctx;
	struct uf_pon_provider *provider;
	struct uf_pon_service service;
	struct uf_gmac_tx_port *port;
	struct uf_vlan_sample vlans;
};
static struct uf_onu state;
#define netdev_priv(d) (assert((d) == &pon0), &state)
#include "rtl9607c_management.h"
#include "onu_code.h"

/* Unused parts of the shared kernel model. */
static void unmapping(struct sk_buff *skb) { (void)skb; }
static struct sk_buff *alloc_skb(u32 len, int gfp) { (void)len, (void)gfp; return NULL; }
static void netif_receive_skb_core(struct sk_buff *skb) { (void)skb; }

struct net_device pon0 = { .name = "pon0", .up = true, .present = true, .carrier = true };
const size_t pon_layout[JOINED_WORDS] = JOINED_LAYOUT;
static struct uf_channel channel = { .operational = 1, .revision = 3 };
static unsigned int online;
static bool live_at(void *ctx, unsigned int generation, u64 now)
{
	(void)ctx, (void)now;
	return generation == online;
}
static struct uf_pon_provider provider = { .channel = &channel, .online = &online, .live_at = live_at };

/* A burst of the first eight VIDs cannot hide a later one in the same grant. */
void pon_observe_all(void)
{
	struct uf_onu onu = { 0 };
	struct sk_buff skb = { .protocol = htons(0x86dd) };
	unsigned int i;

	onu.service.vlans.count = UF_SERVICE_VIDS;
	for (i = 0; i < UF_SERVICE_VIDS; i++)
		onu.service.vlans.vid[i] = 101 + i;
	for (i = 0; i < UF_SERVICE_VIDS; i++) {
		__vlan_hwaccel_put_tag(&skb, htons(ETH_P_8021Q), 101 + i);
		assert(uf_service_frame(&onu, &skb, true));
	}
	__vlan_hwaccel_put_tag(&skb, htons(ETH_P_8021Q), 109);
	assert(uf_service_frame(&onu, &skb, true));
	assert(onu.vlans.used == UF_SERVICE_VIDS && !onu.vlans.other);
	assert(onu.vlans.tags[8].vid == 109 && onu.vlans.tags[8].frames == 2);
}

int pon_open(struct uf_gmac_tx_port *port, u32 generation)
{
	/* A new generation clears DEI on 110, sets it on 900 and moves PCP 3. */
	const struct uf_pon_service s = {
		.lower = &eth0, .epoch = 11, .revision = 3, .alloc = 0x320, .gem = 0x480, .onu_id = 42,
		.rx_sid = 86, .tx_sid = 87, .generation = generation,
		.vlans = { .count = 2, .vid = { 110, 900 },
			   .priority = { 6 | (generation == 8 ? UF_CLEAR_DEI : 0),
					 generation == 8 ? UF_SET_DEI : 0 },
			   .blocked_pcp = generation == 8 ? 1U << 3 : 0 },
	};
	int err;

	busy |= ON_RTNL;
	err = uf_gmac_data_idle(port);
	if (!err)
		err = uf_gmac_data_bind(port, &pon0, uf_service_live_at, uf_onu_receive, &s, 1000);
	if (err)
		return err;
	state.port = port;
	state.service = s;
	state.provider = &provider;
	online = generation;
	return uf_gmac_data_admit(port, true);
}

int pon_verify(void) { return uf_gmac_data_verify(state.port, &pon0, &state.service); }

/* The frame reaches pon0 as the network stack sends it. */
void pon_send(struct sk_buff *skb, bool tagged, u16 tci)
{
	skb->dev = &pon0;
	if (tagged)
		__vlan_hwaccel_put_tag(skb, htons(ETH_P_8021Q), tci);
	uf_onu_xmit(skb, &pon0);
}

int pon_close(void)
{
	int err = uf_gmac_data_unbind(state.port, &pon0, state.service.generation);

	online = 0;
	return err;
}
