/* SPDX-License-Identifier: GPL-2.0-only */
/* The receive step of rtl9607c_onu.c before and after onu-receive.patch. Both
 * copies and the kernel's own VLAN code run on the same frames. The stack must
 * get the same frame, and every refusal and counter must be the same. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl9607c_data.h"

typedef uint8_t u8;
typedef uint16_t u16, __be16;
typedef uint32_t u32;
#define __force
#define EXPORT_SYMBOL(name)
#define likely(x) (x)
#define unlikely(x) (x)
#define noinline
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define U32_MAX UINT32_MAX
#define GFP_ATOMIC 0
#define ETH_ALEN 6
#define ETH_HLEN 14
#define ETH_TLEN 2
#define ETH_ZLEN 60
#define ETH_FRAME_LEN 1514
#define ETH_P_802_3_MIN 0x600
#define ETH_P_802_3 1
#define ETH_P_802_2 4
#define ETH_P_IP 0x800
#define ETH_P_ARP 0x806
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88a8
#define ETH_P_XDSA 0xf8
#define VLAN_HLEN 4
#define VLAN_ETH_HLEN 18
#define VLAN_ETH_FRAME_LEN 1518
#define VLAN_VID_MASK 0xfff
#define CHECKSUM_NONE 0
/* libc defines this one on every machine, the kernel only where it is true. */
#undef __BIG_ENDIAN
#if __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define __BIG_ENDIAN
#endif

enum { PACKET_HOST, PACKET_BROADCAST, PACKET_MULTICAST, PACKET_OTHERHOST };
struct net_device { u8 dev_addr[6], broadcast[6]; bool dsa; void *priv; u32 packets, bytes; };
struct ethhdr { u8 h_dest[6], h_source[6]; __be16 h_proto; } __attribute__((packed));
struct vlan_hdr { __be16 h_vlan_TCI, h_vlan_encapsulated_proto; };
/* Only the fields that either path touches. Offsets count from head. */
struct sk_buff {
	_Alignas(64) u8 head[1664];
	u8 *data;
	unsigned int len;
	struct net_device *dev;
	u16 mac_header, network_header, transport_header, mac_len;
	__be16 protocol, vlan_proto;
	u16 vlan_tci;
	u8 pkt_type, ip_summed;
	u32 hash;
};

/* Usable in a case label. */
#ifdef __BIG_ENDIAN
#define htons(x) (x)
#else
#define htons(x) ((((x) & 0xff) << 8) | (((x) >> 8) & 0xff))
#endif
#define ntohs(x) htons(x)
#define skb_vlan_tag_present(s) (!!((s)->vlan_proto || (s)->vlan_tci))
#define skb_vlan_tag_get(s) ((s)->vlan_tci)
#define skb_vlan_tag_get_id(s) ((s)->vlan_tci & VLAN_VID_MASK)
#define skb_share_check(s, flags) (s)
#define skb_headroom(s) ((unsigned int)((s)->data - (s)->head))
#define skb_cow_head skb_cow
#define skb_metadata_len(s) 0
#define skb_metadata_end(s) ((s)->data)
#define skb_mac_header(s) ((s)->head + (s)->mac_header)
#define eth_hdr(s) ((struct ethhdr *)skb_mac_header(s))
#define skb_reset_mac_header(s) ((s)->mac_header = (s)->data - (s)->head)
#define skb_reset_network_header(s) ((s)->network_header = (s)->data - (s)->head)
#define skb_reset_transport_header(s) ((s)->transport_header = (s)->data - (s)->head)
#define skb_transport_header_was_set(s) ((s)->transport_header != 0xffff)
#define skb_reset_mac_len(s) ((s)->mac_len = (s)->network_header - (s)->mac_header)
#define skb_clear_hash(s) ((s)->hash = 0)
#define netdev_uses_dsa(d) ((d)->dsa)
#define netdev_priv(d) ((d)->priv)
#define dev_sw_netstats_rx_add(d, n) ((d)->packets++, (d)->bytes += (n))
#define kfree_skb(s) abort()

static void *pull(struct sk_buff *s, unsigned int n)
{
	assert(n <= s->len);
	s->len -= n;
	return s->data += n;
}
static void *push(struct sk_buff *s, unsigned int n)
{
	assert(n <= skb_headroom(s));
	s->len += n;
	return s->data -= n;
}
#define __skb_pull pull
#define skb_pull_inline pull
#define skb_pull_rcsum pull
#define skb_push push

static int skb_cow(const struct sk_buff *s, unsigned int room) { return skb_headroom(s) < room ? -ENOMEM : 0; }
static bool pskb_may_pull(const struct sk_buff *s, unsigned int n) { return n <= s->len; }
static void __vlan_hwaccel_put_tag(struct sk_buff *s, __be16 proto, u16 tci)
{
	s->vlan_proto = proto;
	s->vlan_tci = tci;
}
static const void *skb_header_pointer(const struct sk_buff *s, int at, unsigned int n, void *copy)
{
	(void)copy;
	return at + n <= s->len ? s->data + at : NULL;
}
static int skb_copy_bits(const struct sk_buff *s, int at, void *to, unsigned int n)
{
	if (at + n > s->len)
		return -1;
	memcpy(to, s->data + at, n);
	return 0;
}
static void ether_addr_copy(u8 *to, const u8 *from)
{
	/* The kernel moves halfwords in order. Overlap must be safe that way. */
	assert(!((uintptr_t)to & 1) && !((uintptr_t)from & 1));
	for (int i = 0; i < 6; i += 2) {
		u8 a = from[i], b = from[i + 1];

		to[i] = a;
		to[i + 1] = b;
	}
}
static bool ether_addr_equal_64bits(const u8 *a, const u8 *b) { return !memcmp(a, b, 6); }
static bool is_multicast_ether_addr_64bits(const u8 *a) { return a[0] & 1; }

#include "kernel_code.h" /* eth_type_trans(), skb_vlan_untag() and what they use */
#include "sample.h"

struct uf_onu { struct { struct uf_service_vlans vlans; struct net_device *lower; unsigned int generation; } service; struct uf_vlan_sample vlans; };
static bool bound;
static bool uf_service_bound(const struct uf_onu *onu) { (void)onu; return bound; }

#define uf_rx_frame before_rx_frame
#define uf_service_frame before_service_frame
#define uf_onu_receive before_receive
#include "before.h"
#undef uf_rx_frame
#undef uf_service_frame
#undef uf_onu_receive
#define uf_rx_frame after_rx_frame
#define uf_service_frame after_service_frame
#define uf_onu_receive after_receive
#include "after.h"

static u32 seed = 1;
static u32 draw(u32 n)
{
	seed = seed * 1664525 + 1013904223;
	return (seed >> 8) % n;
}

static struct net_device lower = { .dsa = true }, port[2];
static struct uf_onu onu[2];
static struct sk_buff skb[2];
static unsigned int runs, passed, tagged;

/* outer and inner are EtherTypes in host order. The caller of the driver has
 * already refused every other length, SID and state. */
static void frame(unsigned int outer, unsigned int tci, unsigned int inner, unsigned int payload,
		  const u8 *dest, u32 generation)
{
	static const u8 tag[] = { 0x88, 0x99, 4, 204, 0x15, 0xc5, 0, 1 };
	static u8 wire[1600];
	bool vlan = outer == ETH_P_8021Q, ok[2];
	unsigned int len = 12 + 8 + (vlan ? 4 : 0) + 2 + payload, at = 0, i;

	if (len < ETH_ZLEN + UF_TAG_LEN)
		len = ETH_ZLEN + UF_TAG_LEN;
	assert(len <= ETH_FRAME_LEN + UF_TAG_LEN + (vlan ? VLAN_HLEN : 0));
	memcpy(wire, dest, 6);
	for (i = 6; i < len; i++)
		wire[i] = draw(256);
	wire[6] &= 0xfe;
	at = 12;
	memcpy(wire + at, tag, 8);
	at += 8;
	wire[at++] = outer >> 8;
	wire[at++] = outer;
	if (vlan) {
		wire[at++] = tci >> 8;
		wire[at++] = tci;
		wire[at++] = inner >> 8;
		wire[at++] = inner;
	} else {
		inner = outer;
	}
	if (inner == ETH_P_IP || inner == ETH_P_ARP) {
		static const u8 ip[] = { 0x45, 0, 0, 40, 0, 0, 0, 0, 64, 6, 0, 0, 10, 0, 0, 1, 10, 0, 0, 2 };
		static const u8 arp[] = { 0, 1, 8, 0, 6, 4, 0, 1 };

		if (inner == ETH_P_IP)
			memcpy(wire + at, ip, sizeof(ip));
		else
			memcpy(wire + at, arp, sizeof(arp));
		/* Some of them carry an address of the wired management network. */
		if (!draw(4))
			memcpy(wire + at + (inner == ETH_P_IP ? 12 + 4 * draw(2) : 14 + 10 * draw(2)),
			       (u8[]){ 192, 168, 58, 1 }, 4);
	} else if (inner < ETH_P_802_3_MIN && draw(2)) {
		wire[at] = wire[at + 1] = 0xff;
	}
	for (i = 0; i < 2; i++) {
		/* The GMAC writes at two bytes past an aligned address. */
		skb[i].data = skb[i].head + 66;
		skb[i].len = len;
		skb[i].dev = &lower;
		skb[i].mac_header = skb[i].transport_header = 0xffff;
		skb[i].network_header = skb[i].mac_len = 0;
		skb[i].protocol = skb[i].vlan_proto = 0;
		skb[i].vlan_tci = 0;
		skb[i].pkt_type = PACKET_HOST;
		skb[i].ip_summed = CHECKSUM_NONE;
		skb[i].hash = 0;
		memcpy(skb[i].data, wire, len);
	}
	ok[0] = before_receive(&port[0], generation, &skb[0]);
	ok[1] = after_receive(&port[1], generation, &skb[1]);
	runs++;
	assert(ok[0] == ok[1]);
	assert(!memcmp(&onu[0].vlans, &onu[1].vlans, sizeof(onu[0].vlans)));
	assert(port[0].packets == port[1].packets && port[0].bytes == port[1].bytes);
	if (!ok[1])
		return;
	passed++;
	/* What __netif_receive_skb_core() does before any tap or hook. */
	for (i = 0; i < 2; i++) {
		if (eth_type_vlan(skb[i].protocol))
			assert(!i && vlan && skb_vlan_untag(&skb[i]) == &skb[i]);
	}
	assert(skb[1].dev == &port[1] && skb[0].dev == &port[0]);
	assert(skb[0].protocol == skb[1].protocol && skb[0].len == skb[1].len);
	assert(skb[0].vlan_proto == skb[1].vlan_proto && skb[0].vlan_tci == skb[1].vlan_tci);
	assert(skb[0].pkt_type == skb[1].pkt_type && skb[0].ip_summed == skb[1].ip_summed);
	assert(skb[0].data - skb[0].head == skb[1].data - skb[1].head);
	assert(skb[0].mac_header == skb[1].mac_header && skb[0].mac_len == skb[1].mac_len);
	assert(skb[0].network_header == skb[1].network_header);
	assert(!memcmp(skb_mac_header(&skb[0]), skb_mac_header(&skb[1]), ETH_HLEN + skb[0].len));
	/* The protocol handlers set this one before they read it. The old path
	 * left it at the customer tag. */
	assert(skb[1].transport_header == skb[1].network_header);
	/* And against the wire, without either copy of the code. */
	assert(skb[1].vlan_tci == (vlan ? tci : 0) && skb_vlan_tag_present(&skb[1]) == vlan);
	assert(skb[1].len == len - at && !memcmp(skb_mac_header(&skb[1]), wire, 12));
	assert(!memcmp(skb[1].data - 2, wire + at - 2, len - at + 2));
	tagged += vlan;
}

int main(void)
{
	static const u8 mac[4][6] = { { 2, 0, 0, 0, 0, 9 }, { 255, 255, 255, 255, 255, 255 }, { 1, 0, 0x5e, 0, 0, 1 }, { 2, 0, 0, 0, 0, 8 } };
	static const unsigned int types[] = { ETH_P_IP, ETH_P_ARP, 0x86dd, 0x8863, 0x8864, ETH_P_8021Q, ETH_P_8021AD, 0x9100, 0x88b5, 46, 1500, 0x5ff, 0x600 };
	unsigned int i, k, grant;

	for (i = 0; i < 2; i++) {
		memcpy(port[i].dev_addr, mac[0], 6);
		memset(port[i].broadcast, 255, 6);
		port[i].priv = &onu[i];
	}
	for (grant = 1; grant < 4; grant++) {
		for (i = 0; i < 2; i++) {
			memset(&onu[i], 0, sizeof(onu[i]));
			onu[i].service.lower = &lower;
			onu[i].service.generation = 7;
			onu[i].service.vlans.native = grant & 1;
			if (grant & 2) {
				onu[i].service.vlans.count = 12;
				for (k = 0; k < 12; k++)
					onu[i].service.vlans.vid[k] = 595 + k;
			}
			port[i].packets = port[i].bytes = 0;
		}
		bound = true;
		/* Every EtherType in both places, then every tag. */
		for (i = 0; i < 65536; i++) {
			frame(i, 600, ETH_P_IP, 46, mac[i % 4], 7);
			frame(ETH_P_8021Q, i & 1 ? 600 : 0, i, 46, mac[i % 4], 7);
			frame(ETH_P_8021Q, i, types[i % ARRAY_SIZE(types)], 46, mac[0], 7);
		}
		for (i = 0; i < 30000; i++) {
			unsigned int outer = draw(2) ? ETH_P_8021Q : types[draw(ARRAY_SIZE(types))];
			unsigned int tci = draw(8) * 8192, inner = types[draw(ARRAY_SIZE(types))];
			unsigned int payload = draw(1501), to = draw(4);

			bound = draw(16);
			if (draw(4))
				tci += 594 + draw(14);
			frame(outer, tci, inner, payload, mac[to], draw(16) ? 7 : 8);
		}
	}
	assert(passed > 100000 && tagged > 50000 && tagged < passed && passed < runs);
	printf("OK: %u frames, %u accepted, %u with a customer tag\n", runs, passed, tagged);
	return 0;
}
