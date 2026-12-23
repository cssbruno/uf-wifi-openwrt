/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_MANAGEMENT_H
#define UF_RTL9607C_MANAGEMENT_H

/* Dedicated wired management profile in openwrt/network. This constraint
 * applies only to the PON service, never the copper or OMCC receive path.
 * Parse network-order bytes so unaligned VLAN payloads work on MIPS. */
static inline int uf_wired_management(const unsigned char *address)
{
	return address[0] == 192 && address[1] == 168 && address[2] == 58;
}

static inline int uf_management_permitted(unsigned int protocol, const unsigned char *p,
					  unsigned int copied, unsigned int length)
{
	if (protocol == 0x0800) {
		unsigned int ihl, total;

		if (!p || copied < 20 || length < 20 || (p[0] >> 4) != 4)
			return 0;
		ihl = (p[0] & 15) * 4;
		total = (p[2] << 8) | p[3];
		if (ihl < 20 || total < ihl || total > length)
			return 0;
		return !uf_wired_management(p + 12) && !uf_wired_management(p + 16);
	}
	if (protocol == 0x0806) {
		/* Ethernet/IPv4 ARP. A probe can have a zero sender address. */
		if (!p || copied < 28 || length < 28 || p[0] || p[1] != 1 ||
		    p[2] != 8 || p[3] || p[4] != 6 || p[5] != 4)
			return 0;
		return !uf_wired_management(p + 14) && !uf_wired_management(p + 24);
	}
	return 1;
}

#ifdef __KERNEL__
/* Called after VLAN admission and before delivery, statistics or DMA.
 * skb->data starts at the Ethernet header on TX and just past it on RX.
 * The caller has already decoded any inline VLAN header. */
static noinline bool uf_management_skb(const struct sk_buff *skb, __be16 proto, unsigned int offset)
{
	u8 scratch[28];
	unsigned int need;
	const u8 *payload;

	if (proto != htons(ETH_P_IP) && proto != htons(ETH_P_ARP))
		return true;
	need = proto == htons(ETH_P_IP) ? 20 : 28;
	if (offset > skb->len || skb->len - offset < need)
		return false;
	payload = skb_header_pointer(skb, offset, need, scratch);
	return uf_management_permitted(ntohs(proto), payload, need, skb->len - offset);
}
#endif
#endif
