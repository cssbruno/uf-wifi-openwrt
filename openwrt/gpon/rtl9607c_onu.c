// SPDX-License-Identifier: GPL-2.0-only
/* UF-WIFI RTL9607C rev A GPON control interface. The DSA parent supplies
 * a read callback only. Editing the pre-activation identity must never
 * start the lane, claim switch port 5 or enqueue an optical burst.
 */
#include <linux/capability.h>
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/if_vlan.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/sysfs.h>
#include <net/dsa.h>
#include "rtl9607c_gpon.h"
#include "rtl9607c_data.h"
#include "onu_activation.h"
#include "rtl9607c_channel.h"
#include "onu_storage.h"

/* Bound both per-packet work and memory. Only keep VID counters for the
 * current data service. Never store packet contents or guess a WAN from
 * an untagged frame, a priority tag or a second service. */
struct uf_vlan_sample {
	struct { u16 vid; u32 frames; } tags[8];
	u32 used, untagged, other;
};

struct uf_onu {
	void *ctx;
	uf_read_fn read;
	struct uf_pon_provider *provider;
	struct uf_pon_service service;
	netdevice_tracker conduit_ref;
	struct uf_table_lease lease;
	struct notifier_block lower_events;
	unsigned int retired_generation;
	unsigned char initial[ETH_ALEN];
	struct uf_onu_serial serial;
	bool bench_only;
	int storage;
	unsigned int generation;
	spinlock_t vlan_lock;
	struct uf_vlan_sample vlans;
};

static bool uf_service_live(struct net_device *ndev);
static bool uf_valid_conduit(struct net_device *ndev, struct net_device *lower);

/* RTNL serializes profile edits with ip link changes and unregister.
 * A blocking lock inside a sysfs callback could deadlock device removal.
 */
static int uf_onu_lock(struct net_device *ndev)
{
	if (!capable(CAP_NET_ADMIN))
		return -EPERM;
	if (!rtnl_trylock())
		return -EBUSY;
	if (ndev->reg_state != NETREG_REGISTERED || !netif_device_present(ndev)) {
		rtnl_unlock();
		return -ENODEV;
	}
	return 0;
}

static int uf_onu_idle(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_startup s;
	int err;

	if (netif_running(ndev) || netif_carrier_ok(ndev))
		return -EBUSY;
	err = uf_startup_read(onu->ctx, onu->read, &s);
	if (err)
		return err;
	if (s.mode != UF_MODE_OFF || s.rst_done || s.soft_rst)
		return -EBUSY;
	return 0;
}

static int uf_onu_set_mac(struct net_device *ndev, void *addr)
{
	struct sockaddr *sa = addr;
	int err = uf_onu_idle(ndev);

	if (err)
		return err;
	if (dev_getbyhwaddr(dev_net(ndev), ndev->type, sa->sa_data))
		return -EADDRINUSE;
	return eth_mac_addr(ndev, addr);
}

/* Keep the epoch so switching back cannot resurrect grants or O5. */
static void uf_onu_retire(struct uf_onu *onu)
{
	if (onu->provider && onu->provider->channel->epoch) {
		uf_channel_flag(&onu->provider->channel->fault, 1);
		uf_channel_clear_mib(onu->provider->channel);
		memset(onu->provider->activation, 0, sizeof(*onu->provider->activation));
	}
}

static ssize_t onu_identity_store(struct device *dev, struct device_attribute *attr,
				  const char *buf, size_t count)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct sockaddr_storage ss = { .ss_family = ndev->type };
	struct uf_onu_edit edit;
	int err;

	err = uf_onu_parse(buf, count, onu->initial, &edit);
	if (err)
		return err;
	err = uf_onu_lock(ndev);
	if (err)
		return err;

	/* The MAC setter checks hardware before committing. Serial-only
	 * requests and no-op MAC changes must pass the same check.
	 */
	if (edit.change_mac && memcmp(edit.mac, ndev->dev_addr, ETH_ALEN)) {
		memcpy(ss.__data, edit.mac, ETH_ALEN);
		err = dev_set_mac_address_user(ndev, &ss, NULL);
	} else {
		err = uf_onu_idle(ndev);
	}
	if (!err && edit.change_serial) {
		uf_onu_retire(onu);
		onu->serial = edit.serial;
	}
	rtnl_unlock();
	if (err)
		return err;
	return count;
}

/* Owner-only readback for the editor. No identifiers in logs or status. */
static ssize_t onu_identity_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	const unsigned char *s = onu->serial.bytes;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	if (onu->serial.present)
		ret = sysfs_emit(buf, "%.4s%02X%02X%02X%02X %pM\n", s,
				 s[4], s[5], s[6], s[7], ndev->dev_addr);
	else
		ret = sysfs_emit(buf, "- %pM\n", ndev->dev_addr);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_ADMIN_RW(onu_identity);

/* Auto (boot default) accepts a qualified controller's GPON session.
 * Bench blocks session entry while keeping offline tests available.
 * Changing policy never opens the lane or initiates registration.
 */
static ssize_t onu_profile_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = sysfs_emit(buf, "%s\n", onu->bench_only ? "bench" : "auto");
	rtnl_unlock();
	return ret;
}

static ssize_t onu_profile_store(struct device *dev, struct device_attribute *attr,
				 const char *buf, size_t count)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	size_t len = count - (count && buf[count - 1] == '\n');
	bool bench = len == 5 && !memcmp(buf, "bench", 5);
	int err;

	if (!bench && (len != 4 || memcmp(buf, "auto", 4)))
		return -EINVAL;
	err = uf_onu_lock(ndev);
	if (err)
		return err;
	err = uf_onu_idle(ndev);
	if (!err && onu->bench_only != bench) {
		uf_onu_retire(onu);
		onu->bench_only = bench;
	}
	rtnl_unlock();
	return err ? err : (ssize_t)count;
}
static DEVICE_ATTR_ADMIN_RW(onu_profile);

static ssize_t onu_storage_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = sysfs_emit(buf, "profile_v1 state=%s generation=%u\n",
			 onu->storage < 0 ? "invalid" : !onu->storage ? "empty" :
			 onu->storage == 2 ? "fallback" : "loaded", onu->generation);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_storage);

static ssize_t onu_vlans_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_vlan_sample snapshot = {};
	unsigned int i;
	int n = uf_onu_lock(ndev);
	bool live;

	if (n)
		return n;
	live = uf_service_live(ndev);
	if (live) {
		spin_lock_bh(&onu->vlan_lock);
		snapshot = onu->vlans;
		spin_unlock_bh(&onu->vlan_lock);
	}
	rtnl_unlock();
	n = sysfs_emit(buf, "live=%u untagged=%u other=%u", live, snapshot.untagged,
		       snapshot.other);
	for (i = 0; i < snapshot.used; i++)
		n += sysfs_emit_at(buf, n, " %u=%u", snapshot.tags[i].vid, snapshot.tags[i].frames);
	return n + sysfs_emit_at(buf, n, "\n");
}
static DEVICE_ATTR_RO(onu_vlans);

static ssize_t onu_status_show(struct device *dev, struct device_attribute *attr,
			       char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_startup s;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = uf_startup_read(onu->ctx, onu->read, &s);
	if (!ret)
		ret = sysfs_emit(buf, "rtl9607c-onu-v1 serial=%s mac=%s mode=0x%02x rst_done=%u soft_rst=%u driver_tx=%s registration=%s\n",
				 onu->serial.present ? "configured" : "unset",
				 memcmp(onu->initial, ndev->dev_addr, ETH_ALEN) ? "configured" : "random",
				 s.mode, s.rst_done, s.soft_rst,
				 uf_service_live(ndev) ? "enabled" : "disabled",
				 onu->provider->conduit ? "managed" : "unsupported");
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_status);

static ssize_t onu_preflight_show(struct device *dev, struct device_attribute *attr,
				  char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_preflight p;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = uf_preflight_read(onu->ctx, onu->read, &p);
	if (!ret)
		ret = sysfs_emit(buf, "serial=%s mac=%s lane=%s mode=0x%02x reset=%s\n",
				 onu->serial.present ? "configured" : "unset",
				 memcmp(onu->initial, ndev->dev_addr, ETH_ALEN) ? "configured" : "random",
				 p.lane.mode == UF_MODE_OFF ? "off" :
				 p.lane.mode == UF_MODE_GPON ? "gpon" : "other", p.lane.mode,
				 p.lane.soft_rst ? "asserted" :
				 p.lane.rst_done ? "complete" : "unconfirmed");
	if (ret < 0) {
		rtnl_unlock();
		return ret;
	}
	if (p.digital)
		ret += sysfs_emit_at(buf, ret, "clock_stop=%u override125=%u burst_override=%u\n",
				     p.stop, p.force125, p.burst);
	else
		ret += sysfs_emit_at(buf, ret, "digital_controls=unavailable\n");
	if (p.observed)
		ret += sysfs_emit_at(buf, ret, "controller_state_code=%u\n", p.state);
	else
		ret += sysfs_emit_at(buf, ret, "controller_state_code=unavailable\n");
	ret += sysfs_emit_at(buf, ret, "clock_lock=unverified physical_tx=unknown driver_tx=%s registration=%s\n",
			     uf_service_live(ndev) ? "enabled" : "disabled",
			     onu->provider->conduit ? "managed" : "unsupported");
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_preflight);

/* Only the non-destructive current status. Never sample the FIFO here. */
static ssize_t onu_channel_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_channel_sample s;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = uf_channel_sample(onu->ctx, onu->read, &s);
	if (ret == -ENOLINK)
		ret = sysfs_emit(buf, "channel=unavailable\n");
	else if (!ret)
		ret = sysfs_emit(buf, "channel=sampled state=%u superframe=%u los=%u lof=%u lom=%u fec=%u rx_crc=%u tx_checks=%u us_fec=%u normal_empty=%u urgent_empty=%u suppression=%u\n",
				 s.state, s.frame, s.alarms & 1, (s.alarms >> 1) & 1,
				 (s.alarms >> 3) & 1, s.fec, s.rx_crc,
				 uf_tx_allowed(onu->provider->channel, &s), s.us_fec,
				 s.normal_empty, s.urgent_empty, s.suppression);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_channel);

/* Exercise the provisioned serial with a synthetic grant and assignment
 * entirely inside the driver. Never change the real ONU state or ID.
 */
static ssize_t onu_test_show(struct device *dev, struct device_attribute *attr,
			     char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = uf_activation_test(&onu->serial);
	rtnl_unlock();
	if (ret)
		return ret;
	return sysfs_emit(buf, "RAM test passed. Simulated O1-O5, signal loss, recovery and timeout. No optical registration.\n");
}
static DEVICE_ATTR_RO(onu_test);

/* Insert/remove the switch tag between the two MAC addresses and the
 * inner EtherType. No assumptions about alignment on big-endian MIPS.
 */
static int uf_tx_frame(struct sk_buff *skb, unsigned int sid, unsigned int reserve)
{
	unsigned char *frame;

	if (skb->len < ETH_HLEN || skb->len > VLAN_ETH_FRAME_LEN ||
	    !pskb_may_pull(skb, ETH_HLEN) || sid > UF_MAX_SID)
		return -EINVAL;
	if (skb_cow_head(skb, reserve + UF_TAG_LEN))
		return -ENOMEM;
	frame = skb_push(skb, UF_TAG_LEN);
	memmove(frame, frame + UF_TAG_LEN, 2 * ETH_ALEN);
	skb_reset_mac_header(skb);
	skb->protocol = htons(ETH_P_REALTEK);
	return uf_tag_tx(frame + 2 * ETH_ALEN, sid);
}

/* eth_type_trans() on the lower GMAC already pulled ETH_HLEN. */
static int uf_rx_frame(struct sk_buff *skb, struct net_device *ndev)
{
	unsigned char *frame;

	if (skb->len < UF_TAG_LEN || skb->len > VLAN_ETH_FRAME_LEN - ETH_HLEN + UF_TAG_LEN ||
	    !pskb_may_pull(skb, UF_TAG_LEN))
		return -EMSGSIZE;
	if (skb_cow_head(skb, ETH_HLEN))
		return -ENOMEM;
	frame = skb->data - ETH_HLEN;
	memmove(frame + UF_TAG_LEN, frame, 2 * ETH_ALEN);
	skb_pull_rcsum(skb, UF_TAG_LEN);
	skb_push(skb, ETH_HLEN);
	skb->pkt_type = PACKET_HOST;
	skb->ip_summed = CHECKSUM_NONE;
	skb_clear_hash(skb);
	skb->protocol = eth_type_trans(skb, ndev);
	/* RX_HANDLER_ANOTHER resumes below the initial header resets.
	 * The GMAC's offsets still point into the stripped switch tag.
	 */
	skb_reset_network_header(skb);
	skb_reset_transport_header(skb);
	skb_reset_mac_len(skb);
	return 0;
}

/* Exercise both transformations locally with an independent switch-side
 * tag and a byte-for-byte payload check. Never enqueue a test skb.
 */
static int uf_loop_frame(struct net_device *ndev, struct net_device *lower,
			 unsigned int len, bool vlan)
{
	static const u8 tx[] = { 0x88, 0x99, 4, 0x20, 0, 0xb2, 0, 87 };
	static const u8 rx[] = { 0x88, 0x99, 4, 204, 0x15, 0xc5, 0, 1 };
	struct sk_buff *skb;
	u8 *p, *original;
	unsigned int i;
	int err = -EIO;

	skb = alloc_skb(len + UF_TAG_LEN, GFP_KERNEL);
	if (!skb)
		return -ENOMEM;
	skb_reserve(skb, UF_TAG_LEN);
	p = skb_put(skb, len);
	for (i = 0; i < len; i++)
		p[i] = i * 29 + 17;
	ether_addr_copy(p, ndev->dev_addr);
	p[6] = 2;
	p[12] = vlan ? 0x81 : 0x88;
	p[13] = vlan ? 0x00 : 0xb5;
	if (vlan) {
		p[14] = 600 >> 8;
		p[15] = 600 & 255;
		p[16] = 0x88;
		p[17] = 0xb5;
	}
	original = kmemdup(p, len, GFP_KERNEL);
	if (!original) {
		err = -ENOMEM;
		goto out;
	}
	if (uf_tx_frame(skb, 87, 0) || skb->len != len + UF_TAG_LEN ||
	    memcmp(skb->data + 12, tx, sizeof(tx)))
		goto out;
	memcpy(skb->data + 12, rx, sizeof(rx));
	/* Use the same eth_type_trans path as GMAC RX. DSA selects
	 * ETH_P_XDSA even though the switch bytes contain 0x8899. */
	skb->protocol = eth_type_trans(skb, lower);
	if (skb->protocol != htons(netdev_uses_dsa(lower) ? ETH_P_XDSA : ETH_P_REALTEK) ||
	    uf_tag_rx(skb->data - 2, 86) != -EACCES ||
	    uf_tag_rx(skb->data - 2, 87) || uf_rx_frame(skb, ndev) ||
	    skb_network_header(skb) != skb->data || skb_transport_header(skb) != skb->data ||
	    skb->mac_len != ETH_HLEN ||
	    skb->len != len - ETH_HLEN || memcmp(skb_mac_header(skb), original, len))
		goto out;
	err = 0;
out:
	kfree(original);
	kfree_skb(skb);
	return err;
}

static int uf_loop_conduit(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->provider->conduit;
	int err;

	/* A passive board has no active scheduler. Find the physical CPU
	 * port under RTNL without claiming its handler or changing the LAN. */
	ASSERT_RTNL();
	if (!lower) {
		struct net_device *dev;

		for_each_netdev(dev_net(ndev), dev) {
			if (netdev_uses_dsa(dev) && uf_valid_conduit(ndev, dev)) {
				lower = dev;
				break;
			}
		}
	}
	if (!lower || !uf_valid_conduit(ndev, lower))
		return -ENODEV;
	if (netdev_is_rx_handler_busy(lower) || lower->priv_flags & IFF_NO_RX_HANDLER)
		return -EBUSY;
	err = uf_loop_frame(ndev, lower, ETH_ZLEN, false);
	if (!err)
		err = uf_loop_frame(ndev, lower, ETH_FRAME_LEN, false);
	if (!err)
		err = uf_loop_frame(ndev, lower, VLAN_ETH_FRAME_LEN, true);
	return err;
}

static ssize_t onu_loopback_show(struct device *dev, struct device_attribute *attr,
				 char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = uf_onu_idle(ndev);
	if (!ret)
		ret = uf_loop_conduit(ndev);
	if (!ret)
		ret = uf_onu_idle(ndev);
	rtnl_unlock();
	if (ret)
		return ret;
	return sysfs_emit(buf, "loopback=software tx_frames=3 rx_frames=3 tx_bytes=3092 rx_bytes=3092 optical_tx=0\n");
}
static DEVICE_ATTR_RO(onu_loopback);

static struct attribute *uf_onu_attrs[] = {
	&dev_attr_onu_identity.attr,
	&dev_attr_onu_profile.attr,
	&dev_attr_onu_storage.attr,
	&dev_attr_onu_vlans.attr,
	&dev_attr_onu_status.attr,
	&dev_attr_onu_preflight.attr,
	&dev_attr_onu_test.attr,
	&dev_attr_onu_loopback.attr,
	&dev_attr_onu_channel.attr,
	NULL
};

static const struct attribute_group uf_onu_group = {
	.attrs = uf_onu_attrs,
};

static bool uf_service_live(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;

	return lower && netif_carrier_ok(ndev) && netif_running(lower) &&
		netif_carrier_ok(lower) &&
		READ_ONCE(onu->provider->channel->operational) &&
		!READ_ONCE(onu->provider->channel->fault) &&
		READ_ONCE(onu->provider->channel->revision) == onu->service.revision &&
		onu->provider->live(onu->ctx, onu->service.generation);
}

static int uf_onu_begin(struct net_device *ndev, unsigned long long epoch)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_pon_provider *p = onu->provider;

	ASSERT_RTNL();
	if (!p->conduit || p->pon != ndev || ndev->reg_state != NETREG_REGISTERED ||
	    !netif_device_present(ndev))
		return -ENODEV;
	if (onu->bench_only)
		return -EACCES;
	if (netif_running(ndev) || netif_carrier_ok(ndev))
		return -EBUSY;
	return uf_channel_begin(p->channel, p->activation, &onu->serial, epoch);
}

static void uf_vlan_observe(struct uf_onu *onu, struct sk_buff *skb)
{
	struct uf_vlan_sample *v = &onu->vlans;
	struct vlan_hdr header;
	unsigned int vid = 0, i;
	u32 *count;
	bool other = false;

	if (skb_vlan_tag_present(skb)) {
		vid = skb_vlan_tag_get_id(skb);
		other = skb->vlan_proto != htons(ETH_P_8021Q) || eth_type_vlan(skb->protocol);
	} else if (skb->protocol == htons(ETH_P_8021Q)) {
		if (skb_copy_bits(skb, 0, &header, sizeof(header)))
			return;
		vid = ntohs(header.h_vlan_TCI) & VLAN_VID_MASK;
		other = eth_type_vlan(header.h_vlan_encapsulated_proto);
	} else if (eth_type_vlan(skb->protocol)) {
		other = true;
	}
	spin_lock_bh(&onu->vlan_lock);
	count = &v->other;
	if (!other && !vid) {
		count = &v->untagged;
	} else if (!other && vid < VLAN_VID_MASK) {
		for (i = 0; i < v->used && v->tags[i].vid != vid; i++)
			;
		if (i < ARRAY_SIZE(v->tags)) {
			if (i == v->used) {
				v->tags[i].vid = vid;
				v->used++;
			}
			count = &v->tags[i].frames;
		}
	}
	if (*count != U32_MAX)
		(*count)++;
	spin_unlock_bh(&onu->vlan_lock);
}

static rx_handler_result_t uf_onu_receive(struct sk_buff **pskb)
{
	struct sk_buff *skb = *pskb;
	struct net_device *ndev = rcu_dereference(skb->dev->rx_handler_data);
	struct uf_onu *onu = netdev_priv(ndev);
	u8 tag[UF_TAG_LEN];
	int ret;

	if (!skb_mac_header_was_set(skb) || skb_mac_header_len(skb) != ETH_HLEN ||
	    skb_headroom(skb) < ETH_HLEN || skb->data - skb_mac_header(skb) != ETH_HLEN ||
	    skb_copy_bits(skb, -2, tag, sizeof(tag)))
		return RX_HANDLER_PASS;
	ret = uf_tag_rx(tag, onu->service.rx_sid);
	if (ret == -ENOENT)
		return RX_HANDLER_PASS;
	if (ret || !uf_service_live(ndev))
		goto drop;
	skb = skb_share_check(skb, GFP_ATOMIC);
	*pskb = skb;
	if (!skb || uf_rx_frame(skb, ndev) || !uf_service_live(ndev))
		goto drop;
	uf_vlan_observe(onu, skb);
	dev_sw_netstats_rx_add(ndev, skb->len + ETH_HLEN);
	return RX_HANDLER_ANOTHER;
drop:
	dev_core_stats_rx_dropped_inc(ndev);
	kfree_skb(skb);
	return RX_HANDLER_CONSUMED;
}

/* The UF-WIFI's GMAC0 is already the switch's DSA conduit. Only the
 * matching CPU port on our own switch can deliver ApolloPro frames.
 * The diskless guest uses a private Ethernet peer without a DSA tree.
 */
static bool uf_valid_conduit(struct net_device *ndev, struct net_device *lower)
{
#ifdef CONFIG_NET_DSA_TAG_RTL8_4AP
	struct dsa_port *cpu = lower->dsa_ptr;
#endif

	/* The ONU MTU may increase again while the service is live. */
	if (lower->mtu < ETH_DATA_LEN + UF_TAG_LEN)
		return false;
#ifdef CONFIG_NET_DSA_TAG_RTL8_4AP
	return netdev_uses_dsa(lower) && dsa_port_is_cpu(cpu) && cpu->index == 9 &&
		cpu->conduit == lower && cpu->ds && cpu->ds->dev == ndev->dev.parent &&
		cpu->tag_ops && cpu->tag_ops->proto == DSA_TAG_PROTO_RTL8_4AP;
#else
	return !IS_ENABLED(CONFIG_MIPS) && !netdev_uses_dsa(lower);
#endif
}

static int uf_resolve_service(struct net_device *ndev, struct uf_pon_service *s)
{
	struct uf_onu *onu = netdev_priv(ndev);
	const struct uf_activation *a;
	const struct uf_channel *ch;
	struct uf_channel_sample sample;
	int err;

	if (!onu->provider->conduit || !onu->serial.present)
		return -ENOLINK;
	a = onu->provider->activation;
	ch = onu->provider->channel;
	if (onu->provider->channel->fault || !onu->provider->channel->epoch ||
	    !onu->provider->channel->operational ||
	    a->phase != UF_OPERATION || !a->serial.present ||
	    !uf_path_ready(&ch->assignments, a->id, &ch->path) ||
	    memcmp(a->serial.bytes, onu->serial.bytes, sizeof(a->serial.bytes)))
		return -ENOLINK;
	err = onu->provider->resolve(onu->ctx, onu->serial.bytes, s);
	if (err)
		return err;
	if (s->epoch != ch->epoch || s->revision != ch->revision ||
	    s->alloc != ch->path.alloc || s->gem != ch->path.gem ||
	    s->onu_id != a->id || !s->lower || s->lower == ndev ||
	    !net_eq(dev_net(ndev), dev_net(s->lower)) ||
	    s->lower->reg_state != NETREG_REGISTERED || !netif_device_present(s->lower) ||
	    s->lower->type != ARPHRD_ETHER || s->rx_sid > UF_MAX_SID || s->tx_sid > UF_MAX_SID ||
	    s->generation <= onu->retired_generation ||
	    !netif_running(s->lower) || !netif_carrier_ok(s->lower) ||
	    !uf_valid_conduit(ndev, s->lower) || !onu->provider->live(onu->ctx, s->generation))
		return -ENOLINK;
	err = uf_check_assignment(onu->ctx, onu->read, s->onu_id);
	if (!err)
		err = uf_channel_sample(onu->ctx, onu->read, &sample);
	if (err)
		return err;
	if (!uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != s->onu_id)
		return -ENOLINK;
	return onu->provider->live(onu->ctx, s->generation) ? 0 : -ENOLINK;
}

static bool uf_same_binding(const struct uf_pon_service *a, const struct uf_pon_service *b)
{
	return a->generation == b->generation && a->lower == b->lower &&
		a->onu_id == b->onu_id && a->epoch == b->epoch && a->revision == b->revision &&
		a->alloc == b->alloc && a->gem == b->gem &&
		a->rx_sid == b->rx_sid && a->tx_sid == b->tx_sid;
}

static void uf_onu_release(struct uf_onu *onu, bool quarantine)
{
	struct uf_pon_provider *p = onu->provider;

	if (p->quiesce(onu->ctx, &onu->service))
		quarantine = true;
	if (!quarantine && uf_tables_remove(&onu->lease, &onu->service))
		quarantine = true;
	p->release(onu->ctx, &onu->service, quarantine);
	onu->retired_generation = onu->service.generation;
	memset(&onu->lease, 0, sizeof(onu->lease));
}

static int uf_onu_open(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_pon_service s = {}, confirm = {};
	int err = uf_resolve_service(ndev, &s);
	if (err)
		return err;
	/* DSA rejects unknown upper devices on a conduit. Pin the GMAC
	 * while we own the RX handler, leaving its topology and the DSA
	 * packet handler for every copper port intact.
	 */
	netdev_hold(s.lower, &onu->conduit_ref, GFP_KERNEL);
	onu->service = s;
	/* Before installing the RX handler, under RTNL after the old one drained. */
	memset(&onu->vlans, 0, sizeof(onu->vlans));
	err = netdev_rx_handler_register(s.lower, uf_onu_receive, ndev);
	if (err)
		goto put_conduit;
	err = onu->provider->reserve(onu->ctx, &s, &onu->lease);
	if (err)
		goto detach;
	/* A data lease can never select the management decoder. */
	err = (onu->lease.traffic & UF_TRAFFIC_OMCI) ? -EINVAL : uf_tables_install(&onu->lease, &s);
	if (err) {
		uf_onu_release(onu, true);
		goto detach;
	}
	/* A CAM completion can take longer than a GPON frame. Recheck
	 * both hardware assignments and the service before publishing.
	 */
	err = uf_resolve_service(ndev, &confirm);
	if (!err && !uf_same_binding(&s, &confirm))
		err = -ESTALE;
	if (!err)
		err = onu->provider->publish(onu->ctx, &s);
	if (err || !onu->provider->live(onu->ctx, s.generation)) {
		uf_onu_release(onu, false);
		if (!err)
			err = -ENOLINK;
		goto detach;
	}
	netif_carrier_on(ndev);
	netif_start_queue(ndev);
	return 0;
detach:
	netdev_rx_handler_unregister(s.lower);
put_conduit:
	memset(&onu->service, 0, sizeof(onu->service));
	memset(&onu->lease, 0, sizeof(onu->lease));
	netdev_put(s.lower, &onu->conduit_ref);
	return err;
}

static int uf_onu_stop(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;

	netif_carrier_off(ndev);
	netif_tx_disable(ndev);
	netdev_rx_handler_unregister(lower);
	uf_onu_release(onu, false);
	netdev_put(lower, &onu->conduit_ref);
	memset(&onu->service, 0, sizeof(onu->service));
	return 0;
}

/* A controller event can only request a fresh lookup, never supply a
 * user-selected mapping. Tear down the old RX handler before reopening.
 * The fast path checks live() while a withdrawal is waiting for RTNL.
 */
static int uf_onu_refresh(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	const struct uf_pon_service *old = &onu->service;
	struct uf_pon_service next = {};
	int err;

	ASSERT_RTNL();
	if (ndev->reg_state != NETREG_REGISTERED || !netif_device_present(ndev))
		return -ENODEV;
	if (netif_running(ndev)) {
		err = uf_resolve_service(ndev, &next);
		if (!err && next.generation == old->generation) {
			if (uf_same_binding(&next, old))
				return 0;
			err = -ESTALE;
		}
		dev_close(ndev);
		if (err)
			return err;
	}
	/* ndo_open repeats validation after the previous mapping drained. */
	return dev_open(ndev, NULL);
}

/* Close a binding even if the Ethernet driver reports loss before the
 * controller does. A subsequent carrier-up alone cannot renew service.
 */
static int uf_onu_lower_event(struct notifier_block *nb, unsigned long event, void *info)
{
	struct uf_onu *onu = container_of(nb, struct uf_onu, lower_events);
	struct net_device *lower = netdev_notifier_info_to_dev(info);
	struct net_device *pon = onu->provider->pon;

	/* Observation VLANs use loose binding to stay down across a parent
	 * restart. Require a live service for an explicit open as well. */
	if (event == NETDEV_PRE_UP && pon && is_vlan_dev(lower) &&
	    vlan_dev_real_dev(lower) == pon && !uf_service_live(pon))
		return notifier_from_errno(-ENOLINK);
	if (event != NETDEV_DOWN && event != NETDEV_UNREGISTER && event != NETDEV_CHANGEMTU &&
	    (event != NETDEV_CHANGE || netif_carrier_ok(lower)))
		return NOTIFY_DONE;
	if (event == NETDEV_UNREGISTER && lower == onu->provider->conduit) {
		onu->provider->disconnect(onu->ctx);
		return NOTIFY_DONE;
	}
	if (pon && lower == onu->service.lower && netif_running(pon) &&
	    (event != NETDEV_CHANGEMTU || !uf_valid_conduit(pon, lower)))
		dev_close(pon);
	return NOTIFY_DONE;
}

static void uf_onu_detach(void *data)
{
	struct uf_onu *onu = data;
	struct uf_pon_provider *provider = onu->provider;

	rtnl_lock();
	provider->disconnect(onu->ctx);
	provider->refresh = NULL;
	provider->begin = NULL;
	provider->receive = NULL;
	provider->grant = NULL;
	provider->pon = NULL;
	rtnl_unlock();
	unregister_netdevice_notifier(&onu->lower_events);
}

static netdev_tx_t uf_onu_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;
	unsigned int len;
	int result;

	if (!uf_service_live(ndev) || skb_is_gso(skb))
		goto drop;
	if (skb_vlan_tag_present(skb)) {
		skb = __vlan_hwaccel_push_inside(skb);
		if (!skb)
			goto count_drop;
	}
	len = skb->len;
	if (len < ETH_HLEN || len > VLAN_ETH_FRAME_LEN || skb_linearize(skb))
		goto drop;
	if (skb_put_padto(skb, ETH_ZLEN))
		goto count_drop;
	if (uf_tx_frame(skb, onu->service.tx_sid, lower->needed_headroom) ||
	    !uf_service_live(ndev))
		goto drop;
	skb->dev = lower;
	skb_set_queue_mapping(skb, 0);
	/* dev_queue_xmit consumes the skb. net_xmit_eval can evaluate its
	 * argument twice on successful submission. */
	result = dev_queue_xmit(skb);
	if (net_xmit_eval(result))
		goto count_drop;
	dev_sw_netstats_tx_add(ndev, 1, len);
	return NETDEV_TX_OK;
drop:
	dev_kfree_skb_any(skb);
count_drop:
	dev_core_stats_tx_dropped_inc(ndev);
	return NETDEV_TX_OK;
}

static const struct net_device_ops uf_onu_ops = {
	.ndo_open = uf_onu_open,
	.ndo_stop = uf_onu_stop,
	.ndo_get_stats64 = dev_get_tstats64,
	.ndo_start_xmit = uf_onu_xmit,
	.ndo_set_mac_address = uf_onu_set_mac,
	.ndo_validate_addr = eth_validate_addr,
};

static void uf_onu_load_saved(struct device *dev, struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct sockaddr_storage addr = { .ss_family = ndev->type };
	unsigned char records[2][UF_RECORD_SIZE];
	struct uf_saved_profile profile;
	int status;

	ASSERT_RTNL();
	onu->storage = -ENODEV;
	if (uf_onu_idle(ndev) || uf_read_saved_profile(dev, records))
		return;
	status = uf_profile_select(records[0], records[1], onu->initial, &profile);
	memzero_explicit(records, sizeof(records));
	if (status <= 0) {
		onu->storage = status;
		return;
	}
	if (profile.edit.change_mac && memcmp(profile.edit.mac, ndev->dev_addr, ETH_ALEN)) {
		memcpy(addr.__data, profile.edit.mac, ETH_ALEN);
		if (dev_set_mac_address_user(ndev, &addr, NULL))
			return;
	}
	onu->serial = profile.edit.serial;
	onu->bench_only = profile.bench;
	onu->generation = profile.generation;
	onu->storage = status;
}

int rtl9607c_onu_register(struct device *dev, void *ctx, uf_read_fn read,
			  struct uf_pon_provider *provider)
{
	struct net_device *ndev;
	struct uf_onu *onu;
	int err;

	if (!provider || !provider->resolve || !provider->live || provider->pon || provider->refresh ||
	    provider->conduit || !provider->disconnect || provider->begin || provider->receive ||
	    provider->grant || !provider->activation || !provider->channel ||
	    provider->channel->ctx != ctx || provider->channel->read != read ||
	    !provider->channel->now || !provider->channel->dequeue)
		return -EINVAL;
	ndev = devm_alloc_etherdev(dev, sizeof(*onu));
	if (!ndev)
		return -ENOMEM;
	SET_NETDEV_DEV(ndev, dev);
	strscpy(ndev->name, "pon0", IFNAMSIZ);
	ndev->netdev_ops = &uf_onu_ops;
	ndev->pcpu_stat_type = NETDEV_PCPU_STAT_TSTATS;
	ndev->needed_headroom = UF_TAG_LEN;
	ndev->max_mtu = ETH_DATA_LEN;
	ndev->sysfs_groups[0] = &uf_onu_group;
	ndev->priv_flags |= IFF_DONT_BRIDGE | IFF_NO_QUEUE;
	ndev->netns_immutable = true;
	netif_carrier_off(ndev);
	eth_hw_addr_random(ndev);
	onu = netdev_priv(ndev);
	spin_lock_init(&onu->vlan_lock);
	onu->read = read;
	onu->provider = provider;
	onu->ctx = ctx;
	memcpy(onu->initial, ndev->dev_addr, ETH_ALEN);
	err = devm_register_netdev(dev, ndev);
	if (err)
		return err;
	onu->lower_events.notifier_call = uf_onu_lower_event;
	err = register_netdevice_notifier(&onu->lower_events);
	if (err)
		return err;
	rtnl_lock();
	uf_onu_load_saved(dev, ndev);
	provider->pon = ndev;
	provider->refresh = uf_onu_refresh;
	provider->begin = uf_onu_begin;
	provider->receive = uf_channel_rx;
	provider->grant = uf_channel_grant;
	rtnl_unlock();
	return devm_add_action_or_reset(dev, uf_onu_detach, onu);
}
