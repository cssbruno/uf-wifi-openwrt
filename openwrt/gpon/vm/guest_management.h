/* SPDX-License-Identifier: GPL-2.0-only */
/* Included only in the guest copy of the ONU driver. Exercise the exact
 * admission function on private skbs without transmitting any frames. */
#include <linux/moduleparam.h>

static int guest_management_frame(struct uf_onu *onu, bool rx, int tag, bool arp,
				  bool split, unsigned int fault)
{
	u8 payload[28] = { 0 };
	unsigned int size = arp ? 28 : 20, linear, header = (rx ? 0 : ETH_HLEN) + (tag == 1 ? VLAN_HLEN : 0);
	__be16 inner = htons(arp ? ETH_P_ARP : ETH_P_IP);
	__be16 outer = tag == 1 ? htons(ETH_P_8021Q) : inner;
	struct sk_buff *skb;
	u8 *p;
	bool allowed;

	if (arp) {
		payload[1] = 1;
		payload[2] = 8;
		payload[4] = 6;
		payload[5] = fault == 4 ? 3 : 4;
		payload[7] = 1;
	} else {
		payload[0] = fault == 4 ? 0x44 : 0x45;
		payload[3] = 20;
	}
	if (fault == 1 || fault == 2) {
		u8 *address = payload + (arp ? (fault == 1 ? 14 : 24) : (fault == 1 ? 12 : 16));

		address[0] = 192;
		address[1] = 168;
		address[2] = 58;
		address[3] = 1;
	}
	if (fault == 3)
		size--;
	linear = split ? 13 : size;
	skb = alloc_skb(header + linear, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	p = skb_put_zero(skb, header + linear);
	skb->protocol = outer;
	if (!rx)
		((struct ethhdr *)p)->h_proto = outer;
	if (tag == 1) {
		struct vlan_hdr *v = (void *)(p + header - VLAN_HLEN);

		v->h_vlan_TCI = htons(600);
		v->h_vlan_encapsulated_proto = inner;
	} else if (tag == 2) {
		__vlan_hwaccel_put_tag(skb, htons(ETH_P_8021Q), 600);
	}
	memcpy(p + header, payload, linear);
	if (split) {
		struct page *page = alloc_page(GFP_KERNEL);

		if (!page) {
			kfree_skb(skb);
			return -ENOMEM;
		}
		memcpy(page_address(page), payload + linear, size - linear);
		skb_add_rx_frag(skb, 0, page, 0, size - linear, PAGE_SIZE);
	}
	allowed = uf_service_frame(onu, skb, rx);
	kfree_skb(skb);
	return allowed == !fault ? 0 : -EPROTO;
}

static int guest_management_summary(char *buf, const struct kernel_param *kp)
{
	struct uf_onu *onu = kzalloc(sizeof(*onu), GFP_KERNEL);
	unsigned int i, ok = 0;
	int err = 0;

	if (!onu)
		return -ENOMEM;
	spin_lock_init(&onu->vlan_lock);
	onu->service.vlans.native = 1;
	onu->service.vlans.count = 1;
	onu->service.vlans.vid[0] = 600;
	/* RX/TX x 3 tag layouts x IP/ARP x linear/fragment x 5 outcomes. */
	for (i = 0; i < 120; i++) {
		err = guest_management_frame(onu, i / 60, (i / 20) % 3,
					     (i / 10) % 2, (i / 5) % 2, i % 5);
		if (err)
			break;
		ok += !(i % 5);
	}
	if (!err && (onu->vlans.untagged != 4 || onu->vlans.used != 1 ||
		     onu->vlans.tags[0].vid != 600 || onu->vlans.tags[0].frames != 8 || onu->vlans.other))
		err = -EPROTO;
	kfree(onu);
	return err ?: sysfs_emit(buf, "languard=v1 allowed=%u denied=%u rx_native=4 rx_vid=8\n", ok, i-ok);
}

static const struct kernel_param_ops guest_lan_ops = { .get = guest_management_summary };
module_param_cb(lan_guard, &guest_lan_ops, NULL, 0400);
