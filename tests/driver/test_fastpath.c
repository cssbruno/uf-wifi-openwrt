/* SPDX-License-Identifier: GPL-2.0-only */
/* The code of fastpath.patch against the original: the connection key of the
 * fast path, and the check of a frame before it leaves. */
#include <netinet/in.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint8_t u8;
typedef uint16_t u16, __be16;
typedef uint32_t u32, __be32;
typedef uint64_t netdev_features_t;

#define CHECK(x) do { if (!(x)) { printf("Line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define BUILD_BUG_ON(x) _Static_assert(!(x), #x)
#define ETH_ALEN 6
#define fallthrough __attribute__((__fallthrough__))
#define likely(x) (x)
#define unlikely(x) (x)
#define __get_unaligned_cpu32(p) ({ u32 value; memcpy(&value, p, 4); value; })
#define get_unaligned(p) __get_unaligned_cpu32(p)
static inline u32 rol32(u32 word, unsigned int shift) { return word << shift | word >> (32 - shift); }
#include <linux/jhash.h>
#include "tuple.inc"

#define KEY offsetof(struct flow_offload_tuple, __hash)

static u32 seed = 1;
static u32 any(void) { seed ^= seed << 13; seed ^= seed >> 17; return seed ^= seed << 5; }

/* A tuple as each side of the lookup makes it. The table clears the whole
 * entry. The packet path only clears what nf_flow_tuple_init() does. */
static void fill(struct flow_offload_tuple *t, const struct flow_offload_tuple *key, bool table)
{
	for (size_t i = 0; i < sizeof(*t); i++)
		((u8 *)t)[i] = table ? 0 : any() >> 7;
	if (!table)
		nf_flow_tuple_init(t);
	if (key->l3proto == AF_INET) {
		t->src_v4 = key->src_v4;
		t->dst_v4 = key->dst_v4;
	} else {
		t->src_v6 = key->src_v6;
		t->dst_v6 = key->dst_v6;
	}
	if (key->l4proto != IPPROTO_GRE) {
		t->src_port = key->src_port;
		t->dst_port = key->dst_port;
	}
	t->iifidx = key->iifidx;
	t->l3proto = key->l3proto;
	t->l4proto = key->l4proto;
	for (int i = 0; i < NF_FLOW_TABLE_ENCAP_MAX; i++)
		if (key->encap[i].proto)
			t->encap[i] = key->encap[i];
}

static void random_key(struct flow_offload_tuple *key, int family)
{
	static const u8 protocols[] = { IPPROTO_TCP, IPPROTO_UDP, IPPROTO_GRE };

	memset(key, 0, sizeof(*key));
	for (size_t i = 0; i < (family == AF_INET ? 4 : 16); i++) {
		((u8 *)&key->src_v6)[i] = any() >> 9;
		((u8 *)&key->dst_v6)[i] = any() >> 9;
	}
	key->src_port = any();
	key->dst_port = any();
	key->iifidx = any() % 40;
	key->l3proto = family;
	key->l4proto = protocols[any() % 3];
	if (key->l4proto == IPPROTO_GRE)
		key->src_port = key->dst_port = 0;
	for (unsigned int i = 0, n = any() % 3; i < n; i++) {
		key->encap[i].id = any() & 0xfff;
		key->encap[i].proto = htons(i ? 0x8864 : 0x8100);
	}
}

static unsigned int keys(void)
{
	unsigned int runs = 0;

	for (unsigned int round = 0; round < 4000; round++) {
		struct flow_offload_tuple key, table, packet, other;
		u32 salt = any();

		random_key(&key, round & 1 ? AF_INET6 : AF_INET);
		fill(&table, &key, true);
		fill(&packet, &key, false);
		CHECK(!memcmp(&table, &key, KEY));
		CHECK(flow_offload_tuple_equal(&table, &packet));
		CHECK(flow_offload_tuple_equal(&packet, &table));
		CHECK(flow_offload_tuple_hash(&table, salt) == flow_offload_tuple_hash(&packet, salt));

		/* Any other bit of the key makes it another connection, as it did
		 * for memcmp(). encap[1].proto is the only part out of the hash. */
		for (size_t bit = 0; bit < 8 * KEY; bit++) {
			size_t byte = bit / 8;

			if (key.l3proto == AF_INET && byte < 32 && byte % 16 >= 4)
				continue;
			other = packet;
			((u8 *)&other)[byte] ^= 1 << bit % 8;
			CHECK(!flow_offload_tuple_equal(&table, &other));
			CHECK(!flow_offload_tuple_equal(&other, &table));
			if (byte < offsetof(struct flow_offload_tuple, encap[1].proto) &&
			    byte != offsetof(struct flow_offload_tuple, l3proto))
				CHECK(flow_offload_tuple_hash(&table, salt) != flow_offload_tuple_hash(&other, salt));
			runs++;
		}
		random_key(&key, any() & 1 ? AF_INET6 : AF_INET);
		fill(&other, &key, true);
		CHECK(flow_offload_tuple_equal(&table, &other) == !memcmp(&table, &other, KEY));
	}
	return runs;
}

/* Pairs of connections in the same bucket, for keys that differ as little as
 * those of a home network do. An even spread of 4096 in 4096 gives 2048. */
static void spread(void)
{
	enum { FLOWS = 4096 };
	static u16 bucket[2][FLOWS];
	unsigned int worst[2] = { 0, 0 };

	for (unsigned int kind = 0; kind < 10; kind++)
		for (unsigned int round = 0; round < 8; round++) {
			unsigned int pairs[2] = { 0, 0 };
			u32 salt = any();

			memset(bucket, 0, sizeof(bucket));
			for (unsigned int i = 0; i < FLOWS; i++) {
				struct flow_offload_tuple t = { .iifidx = 3, .l4proto = IPPROTO_TCP, .l3proto = AF_INET };

				t.src_v4.s_addr = htonl(0xc0a83a02);
				t.dst_v4.s_addr = htonl(0x08080808);
				t.src_port = htons(40000);
				t.dst_port = htons(443);
				if (kind >= 5) {
					t.l3proto = AF_INET6;
					t.src_v6.s6_addr[15] = 7;
					t.dst_v6.s6_addr[15] = 9;
				}
				switch (kind % 5) {
				case 0: t.src_port = htons(32768 + i); break;
				case 1: t.dst_port = htons(1024 + 2 * i); break;
				case 2: t.src_v4.s_addr = htonl(0xc0a80000 + i); break;
				case 3: t.dst_v4.s_addr = htonl(0x08000000 + (i << 12)); break;
				case 4: t.src_port = htons(32768 + i % 64); t.encap[0].id = i / 64; break;
				}
				pairs[0] += bucket[0][jhash(&t, KEY, salt) % FLOWS]++;
				pairs[1] += bucket[1][flow_offload_tuple_hash(&t, salt) % FLOWS]++;
			}
			for (int i = 0; i < 2; i++)
				if (pairs[i] > worst[i])
					worst[i] = pairs[i];
		}
	printf("Pairs in one bucket at worst: %u, %u before, 2048 on average\n", worst[1], worst[0]);
	CHECK(worst[1] < 2048 * 5 / 4);
}

/* A frame with only the state that validate_xmit_skb() can look at. */
enum { CHECKSUM_NONE, CHECKSUM_UNNECESSARY, CHECKSUM_COMPLETE, CHECKSUM_PARTIAL };
#define SKB_GSO_FRAGLIST 1
#define NETIF_F_FRAGLIST 1
#define NETIF_F_SG 2
#define FEATURE_GSO 4
#define FEATURE_VLAN 8
#define FEATURE_CSUM 16
#define FEATURE_XFRM 32
struct shared { unsigned int gso_size, gso_type, nr_frags; };
struct flow_ports { __be16 source, dest; };
struct sk_buff {
	struct shared shared;
	struct flow_ports ports;
	unsigned int addresses, changes;
	bool frag_list, tag, offload, encapsulation, unreadable, freed;
	int ip_summed;
	void *sk;
	__be16 vlan_proto;
};
struct net_device { netdev_features_t features; };

/* Count the address and transport checksum updates separately. The actual
 * packet and checksum bytes are checked by the forwarding guest. */
enum flow_offload_tuple_dir { FLOW_OFFLOAD_DIR_ORIGINAL, FLOW_OFFLOAD_DIR_REPLY };
enum { NF_FLOW_SNAT, NF_FLOW_DNAT };
struct flow_offload {
	struct { struct flow_offload_tuple tuple; } tuplehash[2];
	unsigned long flags;
};
struct iphdr { u8 protocol; };
#define test_bit(n, word) (*(word) & (1UL << (n)))
#define skb_network_header(skb) ((u8 *)&(skb)->ports)
#define nf_flow_snat_ip(flow, skb, iph, thoff, dir) ((skb)->addresses |= 1)
#define nf_flow_dnat_ip(flow, skb, iph, thoff, dir) ((skb)->addresses |= 2)
static void nf_flow_nat_port(struct sk_buff *skb, unsigned int thoff, u8 protocol,
			     __be16 port, __be16 new_port)
{
	CHECK(!thoff && (protocol == IPPROTO_TCP || protocol == IPPROTO_UDP));
	CHECK(port != new_port);
	skb->changes++;
}
#include "nat.inc"

static void translations(void)
{
	for (int i = 0; i < 32; i++) {
		int reply = i & 1, snat = i & 2, dnat = i & 4;
		__be16 src = htons(12345), dst = htons(443);
		__be16 outside = snat && (i & 8) ? htons(60000) : src;
		__be16 inside = dnat && (i & 16) ? htons(8443) : dst;
		struct flow_offload flow = { .flags = i >> 1 & 3 };

		flow.tuplehash[0].tuple.src_port = src;
		flow.tuplehash[0].tuple.dst_port = dst;
		flow.tuplehash[1].tuple.src_port = inside;
		flow.tuplehash[1].tuple.dst_port = outside;
		for (int udp = 0; udp < 2; udp++) {
			struct iphdr ip = { .protocol = udp ? IPPROTO_UDP : IPPROTO_TCP };
			struct sk_buff skb = { .ports = { reply ? inside : src, reply ? outside : dst } };

			nf_flow_nat_ip(&flow, &skb, 0, reply, &ip);
			CHECK(skb.addresses == flow.flags);
			CHECK(skb.changes == (src != outside) + (dst != inside));
			CHECK(skb.ports.source == (reply ? dst : outside));
			CHECK(skb.ports.dest == (reply ? src : inside));
		}
	}
}

static struct { u32 step[24]; unsigned int count, features; } record;
/* How the outside world answers: segmentation, checksum, socket, memory. */
static unsigned int fate;

static void log_step(u32 what, const struct sk_buff *skb, netdev_features_t features)
{
	CHECK(record.count + 3 <= 24);
	record.step[record.count++] = what;
	record.step[record.count++] = features;
	record.step[record.count++] = !skb ? 0 : 1 | skb->ip_summed << 1 | skb->tag << 3 | skb->frag_list << 4 |
		skb->shared.nr_frags << 5 | skb->shared.gso_size << 8;
}

#define skb_shinfo(skb) (&(skb)->shared)
static bool skb_is_gso(const struct sk_buff *skb) { return skb->shared.gso_size; }
static bool skb_has_frag_list(const struct sk_buff *skb) { return skb->frag_list; }
static bool skb_is_nonlinear(const struct sk_buff *skb) { return skb->frag_list || skb->shared.nr_frags; }
static bool skb_vlan_tag_present(const struct sk_buff *skb) { return skb->tag; }
static void *xfrm_offload(struct sk_buff *skb) { return skb->offload ? skb : NULL; }
static bool skb_gso_ok(struct sk_buff *skb, netdev_features_t features) { (void)skb; return features & FEATURE_GSO; }
static bool vlan_hw_offload_capable(netdev_features_t features, __be16 proto) { (void)proto; return features & FEATURE_VLAN; }
static struct net_device device;
static netdev_features_t netif_skb_features(struct sk_buff *skb) { (void)skb; record.features++; return device.features; }
static struct sk_buff *__vlan_hwaccel_push_inside(struct sk_buff *skb)
{
	log_step('v', skb, 0);
	skb->tag = false;
	return fate & 1 ? NULL : skb;
}
static struct sk_buff *validate_xmit_unreadable_skb(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	return skb->unreadable ? NULL : skb;
}
/* A socket may hand back another frame, in pieces or with a checksum to fill. */
static struct sk_buff *sk_validate_xmit_skb(struct sk_buff *skb, struct net_device *dev)
{
	(void)dev;
	log_step('s', skb, 0);
	if (!skb->sk)
		return skb;
	if (fate & 2)
		skb->shared.nr_frags = 1;
	if (fate & 4)
		skb->ip_summed = CHECKSUM_PARTIAL;
	return fate & 8 ? NULL : skb;
}
#define IS_ERR(skb) ((skb) == (struct sk_buff *)-1L)
static struct sk_buff *skb_gso_segment(struct sk_buff *skb, netdev_features_t features)
{
	static struct sk_buff segment;

	log_step('g', skb, features);
	return fate & 1 ? (struct sk_buff *)-1L : fate & 2 ? NULL : &segment;
}
static int __skb_linearize(struct sk_buff *skb)
{
	log_step('l', skb, 0);
	skb->frag_list = false;
	skb->shared.nr_frags = 0;
	return fate & 1;
}
static int skb_checksum_start_offset(const struct sk_buff *skb) { (void)skb; return 34; }
static void skb_set_inner_transport_header(struct sk_buff *skb, int at) { log_step('i', skb, at); }
static void skb_set_transport_header(struct sk_buff *skb, int at) { log_step('t', skb, at); }
static int skb_csum_hwoffload_help(struct sk_buff *skb, netdev_features_t features) { log_step('c', skb, features); return fate >> 1 & 1; }
static struct sk_buff *validate_xmit_xfrm(struct sk_buff *skb, netdev_features_t features, bool *again)
{
	(void)again;
	/* As in net/xfrm/xfrm_device.c, only an offloaded frame needs them. */
	log_step('x', skb, xfrm_offload(skb) ? features : 0);
	return skb;
}
static void consume_skb(struct sk_buff *skb) { log_step('d', skb, 0); }
static void kfree_skb(struct sk_buff *skb) { log_step('k', skb, 0); }
static void dev_core_stats_tx_dropped_inc(struct net_device *dev) { (void)dev; log_step('n', NULL, 0); }

#include "features.inc"
#include "old.inc"
#include "new.inc"

static unsigned int frames(void)
{
	unsigned int runs = 0, skipped = 0;

	for (unsigned int state = 0; state < 1 << 12; state++)
		for (fate = 0; fate < 16; fate++)
			for (device.features = 0; device.features < 64; device.features += 1) {
				struct sk_buff frame = {
					.shared = { .gso_size = state & 1, .gso_type = state >> 1 & 1, .nr_frags = state >> 2 & 1 },
					.frag_list = state >> 3 & 1, .tag = state >> 4 & 1, .offload = state >> 5 & 1,
					.encapsulation = state >> 6 & 1, .unreadable = state >> 7 & 1,
					.ip_summed = state >> 8 & 3, .sk = state >> 10 & 1 ? &device : NULL,
					.vlan_proto = htons(state >> 11 & 1 ? 0x88a8 : 0x8100),
				}, copy, *before, *after;
				bool plain = !(state & 0x43d) && frame.ip_summed != CHECKSUM_PARTIAL, again = false;
				typeof(record) first;

				memset(&record, 0, sizeof(record));
				memcpy(&copy, &frame, sizeof(frame));
				before = validate_xmit_old(&frame, &device, &again);
				first = record;
				memset(&record, 0, sizeof(record));
				after = validate_xmit_skb(&copy, &device, &again);
				CHECK((before == &frame) == (after == &copy) && !before == !after);
				CHECK(!memcmp(&frame, &copy, sizeof(frame)));
				CHECK(record.count == first.count && !memcmp(record.step, first.step, sizeof(first.step)));
				/* Only a plain frame may skip them, and it must. */
				CHECK(record.features == (plain ? 0 : first.features));
				skipped += plain;
				runs++;
			}
	CHECK(skipped);
	return runs;
}

int main(void)
{
	unsigned int bits = keys(), states;

	spread();
	translations();
	states = frames();
	printf("OK: %u different keys, %u frame states\n", bits, states);
	return 0;
}
