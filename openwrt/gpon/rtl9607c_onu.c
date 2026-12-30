// SPDX-License-Identifier: GPL-2.0-only
/* UF-WIFI RTL9607C rev A GPON control interface. The DSA parent supplies
 * a read callback only. Editing the pre-activation identity must never
 * start the lane, claim switch port 5 or enqueue an optical burst.
 */
#include <linux/bitmap.h>
#include <linux/capability.h>
#include <linux/etherdevice.h>
#include <linux/if_arp.h>
#include <linux/if_vlan.h>
#include <linux/inetdevice.h>
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/sysfs.h>
#include <net/dsa.h>
#include "rtl9607c_gpon.h"
#include "rtl9607c_data.h"
#include "rtl9607c_dma.h"
#include "onu_activation.h"
#include "rtl9607c_channel.h"
#include "onu_storage.h"

#define UF_WAN_VID 600

/* Bound both per-packet work and memory. Only keep VID counters for the
 * current data service. Never store packet contents or guess a WAN from
 * an untagged frame, a priority tag or a second service. */
struct uf_vlan_sample {
	struct { u16 vid; u32 frames; } tags[UF_SERVICE_VIDS];
	u32 used, untagged, other;
};

struct uf_onu {
	void *ctx;
	uf_read_fn read;
	struct uf_pon_provider *provider;
	struct uf_pon_service service;
	netdevice_tracker conduit_ref;
	struct uf_table_lease lease;
	struct uf_gmac_tx_port *port;
	struct notifier_block lower_events;
	struct notifier_block address_events;
	/* Under RTNL. Retain no addresses or netdev pointers. A VID can
	 * remain blocked across several grants that do not include it. */
	DECLARE_BITMAP(residual_vlans, UF_DSA_FIRST_VID);
	bool residual_native;
	unsigned int retired_generation;
	unsigned int olt_config_generation; /* last successful live table check */
	unsigned char initial[ETH_ALEN];
	struct uf_onu_serial serial;
	bool bench_only;
	int storage;
	unsigned int generation;
	struct uf_vlan_sample vlans; /* under the GMAC lock while bound */
};

static bool uf_service_live(struct net_device *ndev);
static bool uf_binding_current(struct net_device *ndev);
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
	if (onu->provider && onu->provider->channel->epoch)
		onu->provider->forget(onu->ctx);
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

static ssize_t onu_optics_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	const char *state;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	switch (onu->provider->optics_status) {
	case 1: state = "matched"; break;
	case -ENOENT: state = "missing"; break;
	case -EBADMSG: state = "invalid"; break;
	case -EOPNOTSUPP: state = "unsupported"; break;
	case -EUCLEAN: state = "mismatch"; break;
	default: state = "unavailable"; break;
	}
	rtnl_unlock();
	return sysfs_emit(buf, "europa_v1 state=%s calibration=unverified\n", state);
}
static DEVICE_ATTR_RO(onu_optics);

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
		spin_lock_bh(onu->port->lock);
		snapshot = onu->vlans;
		spin_unlock_bh(onu->port->lock);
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
				 s.lom, s.fec, s.rx_crc,
				 uf_tx_allowed(onu->provider->channel, &s), s.us_fec,
				 s.normal_empty, s.urgent_empty, s.suppression);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_channel);

static ssize_t onu_service_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = onu->provider->service_status(onu->ctx, uf_service_live(ndev), buf);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR_RO(onu_service);

static ssize_t onu_guard_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = onu->provider->guard_status(onu->ctx, buf);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR(onu_guard, 0400, onu_guard_show, NULL);

static ssize_t onu_dma_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = onu->provider->dma_status(onu->ctx, buf);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR(onu_dma, 0400, onu_dma_show, NULL);

/* RTNL pins the conduit even when the grant has already been retired.
 * Snapshot the counters together with the number still owned by DMA. */
static ssize_t onu_data_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_gmac_tx_port *port;
	struct uf_gmac_data_counts c;
	u32 pending;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	port = rtl9607c_gmac_data_port(onu->provider->conduit);
	if (port) {
		spin_lock_bh(port->lock);
		c = port->ring->counts;
		pending = port->ring->data_pending;
		spin_unlock_bh(port->lock);
	}
	rtnl_unlock();
	if (!port)
		return sysfs_emit(buf, "data=unavailable\n");
	return sysfs_emit(buf, "data=v1 posted=%u completed=%u discarded=%u pending=%u busy=%u faults=%u\n",
			  c.posted, c.completed, c.discarded, pending, c.busy, c.faults);
}
static DEVICE_ATTR(onu_data, 0400, onu_data_show, NULL);

static ssize_t onu_ingress_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_gmac_tx_port *port;
	struct uf_gmac_rx_counts c;
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	port = rtl9607c_gmac_data_port(onu->provider->conduit);
	if (!port || !uf_gmac_ingress_valid(port)) {
		rtnl_unlock();
		return sysfs_emit(buf, "ingress=unavailable\n");
	}
	spin_lock_bh(port->lock);
	c = port->ingress.counts;
	spin_unlock_bh(port->lock);
	rtnl_unlock();
	return sysfs_emit(buf, "ingress=v1 accepted=%u stale=%u inactive=%u rejected=%u\n",
			  c.accepted, c.stale, c.inactive, c.rejected);
}
static DEVICE_ATTR(onu_ingress, 0400, onu_ingress_show, NULL);

static ssize_t onu_gtc_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	int ret = uf_onu_lock(ndev);

	if (ret)
		return ret;
	ret = onu->provider->gtc_status(onu->ctx, buf);
	rtnl_unlock();
	return ret;
}
static DEVICE_ATTR(onu_gtc, 0400, onu_gtc_show, NULL);

/* What the bridge MEs ask for, with or without a live grant. The answer to
 * a service that stays closed. `any` lists the VIDs it leaves out. */
static ssize_t onu_provision_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	static const char *const state[] = {
		[UF_HANDOFF_NONE] = "none", [UF_HANDOFF_WAIT] = "waiting",
		[UF_HANDOFF_OPEN] = "any", [UF_HANDOFF_EXACT] = "exact",
	};
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	const struct uf_channel *ch;
	unsigned int i;
	int n = uf_onu_lock(ndev);

	if (n)
		return n;
	ch = onu->provider->channel;
	if (!ch->epoch || ch->fault || !ch->operational || ch->path.handoff >= ARRAY_SIZE(state)) {
		n = sysfs_emit(buf, "provision=unavailable\n");
		goto out;
	}
	n = sysfs_emit(buf, "provision=v1 handoff=%s mapper=%u untagged=%u vlans=",
		       state[ch->path.handoff], ch->path.mapper, ch->path.grant.native);
	for (i = 0; i < ch->path.grant.count; i++)
		n += sysfs_emit_at(buf, n, "%s%u", i ? "," : "", ch->path.grant.vid[i]);
	n += sysfs_emit_at(buf, n, "%s\n", ch->path.grant.count ? "" : "-");
out:
	rtnl_unlock();
	return n;
}
static DEVICE_ATTR(onu_provision, 0400, onu_provision_show, NULL);

/* Report only the current Ethernet grant. No register access, subscriber
 * identity, raw OMCI frames or key material. RTNL pins all path fields. */
static ssize_t onu_binding_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev);
	struct uf_onu *onu = netdev_priv(ndev);
	const struct uf_pon_service *s = &onu->service;
	const struct uf_channel *ch;
	unsigned int i;
	int n = uf_onu_lock(ndev);

	if (n)
		return n;
	ch = onu->provider->channel;
	if (!uf_binding_current(ndev) || (ch->path_format != 10 && ch->path_format != 11)) {
		n = sysfs_emit(buf, "binding=unavailable\n");
		goto out;
	}
	n = sysfs_emit(buf, "binding=v1 epoch=%llu revision=%u generation=%u state=5 "
		       "onu_id=%u omcc_gem=%u alloc_id=%u tcont=%u gem=%u queue_us=%u queue_ds=%u "
		       "omci=%s encrypted=%s untagged=%u vlans=",
		       s->epoch, s->revision, s->generation, s->onu_id, ch->assignments.omcc,
		       s->alloc, uf_channel_tcont(ch), s->gem, ch->path.upstream, ch->path.downstream,
		       ch->path_format == 11 ? "extended" : "basic",
		       s->encryption == UF_ENCRYPTION_ACTIVE ? "1" :
		       s->encryption == UF_ENCRYPTION_CLEAR ? "0" : "?", s->vlans.native);
	for (i = 0; i < s->vlans.count; i++)
		n += sysfs_emit_at(buf, n, "%s%u", i ? "," : "", s->vlans.vid[i]);
	if (!s->vlans.count)
		n += sysfs_emit_at(buf, n, "-");
	if (s->generation && onu->olt_config_generation == s->generation)
		n += sysfs_emit_at(buf, n, " olt_config=%u", !!(s->queues.traffic & UF_TRAFFIC_DECRYPT));
	n += sysfs_emit_at(buf, n, "\n");
	/* An IRQ may invalidate the generation without taking RTNL. */
	if (!uf_service_live(ndev))
		n = sysfs_emit(buf, "binding=unavailable\n");
out:
	rtnl_unlock();
	return n;
}
static DEVICE_ATTR(onu_binding, 0400, onu_binding_show, NULL);

/* Observe the boot VLAN even after a grant is revoked. Closing a VLAN
 * can leave IPv4 addresses behind. Never expose their values or assume
 * the addresses came from DHCP. RTNL pins the devices and address list. */
static ssize_t onu_wan_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct net_device *ndev = to_net_dev(dev), *upper;
	struct uf_onu *onu = netdev_priv(ndev);
	unsigned int index = 0, ipv4 = 0, generation = 0;
	bool up = false, carrier = false, allowed = false, stale = false;
	const u16 vid = UF_WAN_VID;
	int n = uf_onu_lock(ndev);

	if (n)
		return n;
	rcu_read_lock();
	upper = __vlan_find_dev_deep_rcu(ndev, htons(ETH_P_8021Q), vid);
	rcu_read_unlock();
	if (upper && vlan_dev_priv(upper)->real_dev == ndev &&
	    net_eq(dev_net(upper), dev_net(ndev))) {
		struct in_device *in_dev = __in_dev_get_rtnl(upper);
		struct in_ifaddr *ifa;

		index = upper->ifindex;
		stale = test_bit(vid, onu->residual_vlans);
		up = netif_running(upper);
		carrier = up && netif_carrier_ok(upper);
		if (in_dev)
			in_dev_for_each_ifa_rtnl(ifa, in_dev)
				ipv4++;
	}
	if (uf_binding_current(ndev) && uf_service_live(ndev)) {
		generation = onu->service.generation;
		allowed = uf_vlan_permitted(&onu->service.vlans, vid);
	}
	rtnl_unlock();
	return sysfs_emit(buf, "wan=v2 vid=%u ifindex=%u generation=%u allowed=%u "
			  "up=%u carrier=%u ipv4=%u stale=%u\n",
			  vid, index, generation, allowed, up, carrier, ipv4, stale);
}
static DEVICE_ATTR(onu_wan, 0400, onu_wan_show, NULL);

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
	/* The GMAC's offsets still point into the stripped switch tag. */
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
	&dev_attr_onu_optics.attr,
	&dev_attr_onu_vlans.attr,
	&dev_attr_onu_status.attr,
	&dev_attr_onu_preflight.attr,
	&dev_attr_onu_test.attr,
	&dev_attr_onu_loopback.attr,
	&dev_attr_onu_channel.attr,
	&dev_attr_onu_service.attr,
	&dev_attr_onu_guard.attr,
	&dev_attr_onu_dma.attr,
	&dev_attr_onu_data.attr,
	&dev_attr_onu_ingress.attr,
	&dev_attr_onu_gtc.attr,
	&dev_attr_onu_provision.attr,
	&dev_attr_onu_binding.attr,
	&dev_attr_onu_wan.attr,
	NULL
};

static const struct attribute_group uf_onu_group = {
	.attrs = uf_onu_attrs,
};

static bool uf_service_live_at(struct net_device *ndev, u64 now)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;

	return lower && netif_carrier_ok(ndev) && onu->port &&
		!READ_ONCE(onu->port->ring->data.failed) && netif_running(lower) &&
		netif_carrier_ok(lower) &&
		READ_ONCE(onu->provider->channel->operational) &&
		!READ_ONCE(onu->provider->channel->fault) &&
		READ_ONCE(onu->provider->channel->revision) == onu->service.revision &&
		onu->provider->live_at(onu->ctx, onu->service.generation, now);
}

static bool uf_service_live(struct net_device *ndev)
{
	return uf_service_live_at(ndev, ktime_get_boottime_ns());
}

/* Everything an IRQ or a withdrawal can clear, without reading the clock.
 * It spares a dead service the work. The GMAC takes the full answer, with
 * the deadline, once per frame. online is zero while no service is open. */
static bool uf_service_bound(const struct uf_onu *onu)
{
	const struct uf_channel *channel = onu->provider->channel;

	return onu->service.lower && onu->port && onu->service.generation &&
		!READ_ONCE(onu->port->ring->data.failed) &&
		READ_ONCE(channel->operational) && !READ_ONCE(channel->fault) &&
		READ_ONCE(channel->revision) == onu->service.revision &&
		READ_ONCE(*onu->provider->online) == onu->service.generation;
}

static int uf_onu_begin(struct net_device *ndev, struct uf_onu_serial *serial)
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
	*serial = onu->serial;
	return 0;
}

/* Accept only a single customer tag or provisioned native service.
 * RX counters represent accepted frames only, under the GMAC lock that
 * the receive callback already holds. Tagged TX is checked after any
 * hardware tag has been materialized inside the skb. */
static bool uf_service_frame(struct uf_onu *onu, struct sk_buff *skb, bool rx)
{
	struct uf_vlan_sample *v = &onu->vlans;
	struct vlan_hdr header;
	__be16 proto = rx ? skb->protocol : ((struct ethhdr *)skb->data)->h_proto;
	unsigned int vid = 0, i;
	u32 *count;

	if (skb_vlan_tag_present(skb)) {
		if (skb->vlan_proto != htons(ETH_P_8021Q) || eth_type_vlan(proto))
			return false;
		vid = skb_vlan_tag_get_id(skb);
	} else if (proto == htons(ETH_P_8021Q)) {
		if (skb_copy_bits(skb, rx ? 0 : ETH_HLEN, &header, sizeof(header)) ||
		    eth_type_vlan(header.h_vlan_encapsulated_proto))
			return false;
		vid = ntohs(header.h_vlan_TCI) & VLAN_VID_MASK;
	} else if (eth_type_vlan(proto))
		return false;
	if (!uf_vlan_permitted(&onu->service.vlans, vid))
		return false;
	if (!rx)
		return true;
	count = &v->other;
	if (!vid) {
		count = &v->untagged;
	} else {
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
	return true;
}

/* The GMAC verified the descriptor and SID before calling us. Prepare
 * the frame for immediate delivery on pon0 without calling the stack
 * under the GMAC lock. The caller retains the skb on both paths. */
static bool uf_onu_receive(struct net_device *ndev, u32 generation, struct sk_buff *skb)
{
	struct uf_onu *onu = netdev_priv(ndev);

	if (onu->service.generation != generation)
		return false;
	skb->protocol = eth_type_trans(skb, onu->service.lower);
	if (uf_rx_frame(skb, ndev) || !uf_service_bound(onu) ||
	    !uf_service_frame(onu, skb, true))
		return false;
	dev_sw_netstats_rx_add(ndev, skb->len + ETH_HLEN);
	return true;
}

/* Keep exclusive use of the lower RX handler. Any PON frame reaching
 * this path bypassed descriptor admission and has no proven generation. */
static rx_handler_result_t uf_onu_rx_guard(struct sk_buff **pskb)
{
	struct sk_buff *skb = *pskb;
	struct net_device *ndev = rcu_dereference(skb->dev->rx_handler_data);
	u8 tag[6];

	if (!skb_mac_header_was_set(skb) || skb_mac_header_len(skb) != ETH_HLEN ||
	    skb_headroom(skb) < ETH_HLEN || skb->data - skb_mac_header(skb) != ETH_HLEN ||
	    skb_copy_bits(skb, -2, tag, sizeof(tag)) || !uf_gmac_from_pon(tag, sizeof(tag)))
		return RX_HANDLER_PASS;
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
	    !uf_vlans_valid(&s->vlans) || s->generation <= onu->retired_generation ||
	    !netif_running(s->lower) || !netif_carrier_ok(s->lower) ||
	    !uf_valid_conduit(ndev, s->lower) || !onu->provider->live(onu->ctx, s->generation))
		return -ENOLINK;
	err = uf_check_assignment(onu->ctx, onu->read, s->onu_id);
	if (!err)
		err = uf_channel_stable(onu->ctx, onu->read, &sample);
	if (err)
		return err;
	if (!uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != s->onu_id)
		return -ENOLINK;
	return onu->provider->live(onu->ctx, s->generation) ? 0 : -ENOLINK;
}

static bool uf_binding_current(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_pon_service fresh = {};

	ASSERT_RTNL();
	return netif_running(ndev) && uf_service_live(ndev) && onu->serial.present &&
		!onu->provider->resolve(onu->ctx, onu->serial.bytes, &fresh) &&
		uf_service_equal(&onu->service, &fresh);
}

/* Called only with the exclusive reservation held, never from sysfs.
 * The owner gets no expected values to echo back. An interrupt may
 * retire the generation during an otherwise successful observation. */
static int uf_service_encryption(struct uf_onu *onu)
{
	const struct uf_pon_service *s = &onu->service;
	struct uf_pon_provider *p = onu->provider;
	struct uf_encryption_sample seen;
	int err;

	ASSERT_RTNL();
	if (!p->live(onu->ctx, s->generation))
		return -ENOLINK;
	if (!p->read_encryption)
		return s->encryption == UF_ENCRYPTION_UNKNOWN ? 0 : -ENODATA;
	/* Zero is a legal ONU-ID, GEM, allocation or SID. A short reader
	 * must not accidentally validate one of those fields. */
	memset(&seen, 0xff, sizeof(seen));
	seen.epoch = seen.revision = seen.generation = 0;
	err = p->read_encryption(onu->ctx, &seen);
	if (err)
		return err < 0 ? err : -EIO;
	if (seen.epoch != s->epoch || seen.revision != s->revision ||
	    seen.generation != s->generation || seen.onu_id != s->onu_id ||
	    seen.alloc != s->alloc || seen.gem != s->gem ||
	    seen.rx_sid != s->rx_sid || seen.tx_sid != s->tx_sid ||
	    seen.state != s->encryption)
		return -ESTALE;
	return p->live(onu->ctx, s->generation) ? 0 : -ENOLINK;
}

enum uf_queue_phase { UF_QUEUE_GATED, UF_QUEUE_LIVE, UF_QUEUE_STOPPED };

/* Closing admission cannot retract work already accepted by the data
 * engine. Require both directions drained while gated, including after
 * quiesce. A stopped generation is retired, so only compare its snapshot. */
static int uf_service_queues(struct uf_onu *onu, enum uf_queue_phase phase)
{
	const struct uf_pon_service *s = &onu->service;
	struct uf_pon_provider *p = onu->provider;
	struct uf_queue_sample seen;
	bool enabled = phase == UF_QUEUE_LIVE;
	int err;

	ASSERT_RTNL();
	if (!p->read_queues)
		return -ENODATA;
	if (phase != UF_QUEUE_STOPPED && !p->live(onu->ctx, s->generation))
		return -ENOLINK;
	/* Zero is a valid slot, SID, queue, descriptor and disabled gate. */
	memset(&seen, 0xff, sizeof(seen));
	seen.epoch = seen.revision = seen.generation = 0;
	err = p->read_queues(onu->ctx, &seen);
	if (err)
		return err < 0 ? err : -EIO;
	if (seen.epoch != s->epoch || seen.revision != s->revision ||
	    seen.generation != s->generation || seen.rx_enabled != enabled ||
	    seen.tx_enabled != enabled || seen.rx_idle > 1 || seen.tx_idle > 1 ||
	    !uf_queue_layout_equal(&seen.layout, &s->queues))
		return -ESTALE;
	if (!enabled && (!seen.rx_idle || !seen.tx_idle))
		return -EBUSY;
	return phase == UF_QUEUE_STOPPED || p->live(onu->ctx, s->generation) ? 0 : -ENOLINK;
}

/* Only after uf_tables_data has read RX_ATTR and TX_GEM for this lease.
 * The order can precede the OMCI creation of the GEM. An unstated port,
 * including one whose configured default is clear, has no OLT evidence. */
static bool uf_olt_config_matches(const struct uf_onu *onu)
{
	const struct uf_pon_provider *p = onu->provider;
	const struct uf_channel *ch = p->channel;
	const struct uf_pon_service *s = &onu->service;

	return p->allow_olt_config && !p->read_encryption && s->encryption == UF_ENCRYPTION_UNKNOWN &&
	       ch && ch->automatic && ch->operational && !ch->fault && ch->epoch == s->epoch &&
	       ch->revision == s->revision && ch->path.created && ch->path.gem == s->gem &&
	       ch->assignments.configured && ch->assignments.omcc != s->gem &&
	       uf_port_stated(&ch->oam.ports, s->gem) && onu->lease.traffic == s->queues.traffic &&
	       !!uf_port_encrypted(&ch->oam.ports, s->gem) == !!(s->queues.traffic & UF_TRAFFIC_DECRYPT);
}

static int uf_service_tables(struct uf_onu *onu)
{
	int err = uf_gmac_data_verify(onu->port, onu->provider->pon, &onu->service);

	if (!err)
		err = uf_tables_data(&onu->lease, &onu->service);
	if (!err)
		err = uf_vlan_verify(&onu->provider->bank, &onu->service);
	if (!err)
		err = uf_service_queues(onu, UF_QUEUE_LIVE);
	if (!err)
		err = uf_service_encryption(onu);
	/* RTNL covers publication and every watchdog check. Sysfs never
	 * launches a register transaction or reuses a retired generation. */
	onu->olt_config_generation = !err && uf_olt_config_matches(onu) ? onu->service.generation : 0;
	return err;
}

int uf_onu_check_service(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);

	if (!uf_binding_current(ndev))
		return -ENOLINK;
	return uf_service_tables(onu);
}

enum uf_table_state { UF_TABLES_UNTOUCHED, UF_TABLES_UNCERTAIN, UF_TABLES_OWNED };

static void uf_onu_release(struct uf_onu *onu, enum uf_table_state state)
{
	struct uf_pon_provider *p = onu->provider;
	bool quarantine = state == UF_TABLES_UNCERTAIN;

	/* Revoke this generation even on a failed open. A newer offer may
	 * already be online while the old mapping drains under RTNL. */
	onu->olt_config_generation = 0;
	p->retire(onu->ctx, onu->service.generation);
	if (onu->port) {
		if (uf_gmac_data_unbind(onu->port, p->pon, onu->service.generation))
			quarantine = true;
		onu->port = NULL;
	}
	/* Always stop the owner. Leave potentially shared tables intact. */
	if (p->quiesce(onu->ctx, &onu->service) || uf_service_queues(onu, UF_QUEUE_STOPPED) ||
	    p->bank.blocked)
		quarantine = true;
	if (!quarantine && p->bank.generation && uf_vlan_remove(&p->bank, &onu->service))
		quarantine = true;
	if (!quarantine && state == UF_TABLES_OWNED && uf_tables_remove(&onu->lease, &onu->service))
		quarantine = true;
	/* A failed CAM transaction or a foreign GMAC binding also poisons
	 * this controller. Do not rely solely on the owner's release hook. */
	if (quarantine)
		p->bank.blocked = true;
	p->release(onu->ctx, &onu->service, quarantine);
	onu->retired_generation = onu->service.generation;
	memset(&onu->lease, 0, sizeof(onu->lease));
}

/* Re-resolve the current OLT assignment and independent GEM status at
 * both ends of the GMAC and CAM checks. No prior sample may carry over. */
static int uf_confirm_grant(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_pon_service confirmed = {};
	int err = uf_resolve_service(ndev, &confirmed);

	if (err)
		return err;
	if (!uf_service_equal(&onu->service, &confirmed))
		return -ESTALE;
	return uf_service_encryption(onu);
}

static int uf_onu_open(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct uf_pon_service s = {};
	struct uf_gmac_tx_port *port;
	int err;

	onu->provider->retryable = 0;
	if (onu->provider->bank.blocked || onu->provider->bank.generation)
		return -EBUSY;
	err = uf_resolve_service(ndev, &s);
	if (err)
		return err;
	/* A tagged-only service cannot use the parent's native path. Do
	 * not take any queue or table ownership for a stale native grant. */
	if (s.vlans.native && onu->residual_native)
		return -ESTALE;
	port = rtl9607c_gmac_data_port(s.lower);
	err = uf_gmac_data_idle(port);
	if (err) {
		if (err == -EAGAIN)
			onu->provider->retryable = s.generation;
		return err;
	}
	/* DSA rejects unknown upper devices on a conduit. Pin the GMAC
	 * while we own the RX handler, leaving its topology and the DSA
	 * packet handler for every copper port intact.
	 */
	netdev_hold(s.lower, &onu->conduit_ref, GFP_KERNEL);
	onu->service = s;
	/* Before installing the RX handler, under RTNL after the old one drained. */
	memset(&onu->vlans, 0, sizeof(onu->vlans));
	err = netdev_rx_handler_register(s.lower, uf_onu_rx_guard, ndev);
	if (err)
		goto put_conduit;
	err = onu->provider->reserve(onu->ctx, &s, &onu->lease);
	if (err == -EAGAIN)
		onu->provider->retryable = s.generation;
	if (err)
		goto detach;
	/* Never issue a CAM command through a foreign regmap, slot or decoder.
	 * Require both hardware gates to be closed before the first access. */
	if (onu->lease.map != onu->provider->bank.map || (onu->lease.traffic & UF_TRAFFIC_OMCI) ||
	    onu->lease.tcont_slot != s.queues.tcont_slot || onu->lease.traffic != s.queues.traffic)
		err = -ESTALE;
	else
		err = uf_service_queues(onu, UF_QUEUE_GATED);
	if (err) {
		uf_onu_release(onu, UF_TABLES_UNTOUCHED);
		goto detach;
	}
	err = uf_tables_install(&onu->lease, &s);
	if (err) {
		uf_onu_release(onu, UF_TABLES_UNCERTAIN);
		goto detach;
	}
	/* Keep the data gates closed until both tables have read back.
	 * A CAM completion can take longer than a GPON frame. Recheck
	 * both hardware assignments and the service before publishing.
	 */
	err = uf_vlan_install(&onu->provider->bank, &s);
	if (!err)
		err = uf_confirm_grant(ndev);
	if (!err) {
		err = uf_gmac_data_bind(port, ndev, uf_service_live_at, uf_onu_receive,
					&s, onu->provider->data_timeout_ms);
		if (!err)
			onu->port = port;
	}
	if (!err)
		err = uf_service_queues(onu, UF_QUEUE_GATED);
	/* VLAN programming and DMA binding may outlast the initial CAM
	 * readback. Check both CAMs while still gated, then the switch,
	 * the shared rings and the reservation before opening either SID.
	 * Live supervision below must never launch an indirect CAM read. */
	if (!err)
		err = uf_tables_gated(&onu->lease, &s);
	if (!err)
		err = uf_vlan_verify(&onu->provider->bank, &s);
	if (!err)
		err = uf_gmac_data_verify(port, ndev, &s);
	if (!err)
		err = uf_confirm_grant(ndev);
	if (!err)
		err = uf_service_queues(onu, UF_QUEUE_GATED);
	if (!err)
		err = onu->provider->publish(onu->ctx, &s);
	if (!err)
		err = uf_service_tables(onu);
	if (err || !onu->provider->live(onu->ctx, s.generation)) {
		uf_onu_release(onu, UF_TABLES_OWNED);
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

static bool uf_has_ipv4(struct net_device *dev)
{
	struct in_device *in_dev = __in_dev_get_rtnl(dev);

	return in_dev && rtnl_dereference(in_dev->ifa_list);
}

/* Only a direct customer VLAN belongs to this ONU. In particular an
 * address event on the peer or a copper VID must never clear a block. */
static void uf_clear_empty_ipv4(struct uf_onu *onu, struct net_device *dev)
{
	struct net_device *pon = onu->provider->pon;
	u16 vid;

	if (!pon)
		return;
	if (dev == pon) {
		if (onu->residual_native && !uf_has_ipv4(dev))
			onu->residual_native = false;
		return;
	}
	if (!is_vlan_dev(dev) || vlan_dev_priv(dev)->real_dev != pon ||
	    vlan_dev_vlan_proto(dev) != htons(ETH_P_8021Q))
		return;
	vid = vlan_dev_vlan_id(dev);
	if (vid < UF_DSA_FIRST_VID && test_bit(vid, onu->residual_vlans) &&
	    !uf_has_ipv4(dev))
		__clear_bit(vid, onu->residual_vlans);
}

/* Never delete user addresses. Require an empty list before reusing
 * the interface. A new static assignment is then valid even if made
 * while the interface is still down. */
static int uf_onu_address_event(struct notifier_block *nb, unsigned long event, void *info)
{
	struct uf_onu *onu = container_of(nb, struct uf_onu, address_events);
	struct in_ifaddr *ifa = info;

	if (event == NETDEV_DOWN)
		uf_clear_empty_ipv4(onu, ifa->ifa_dev->dev);
	return NOTIFY_DONE;
}

/* Loose binding keeps observation devices down on parent startup, but it
 * also leaves an explicitly opened VLAN up when the parent stops. Close
 * the old grant's interfaces before another generation can reuse a VID.
 * RTNL pins the device across the lookup. Never sleep in the RCU section.
 */
static void uf_close_service_vlans(struct net_device *ndev, const struct uf_service_vlans *v)
{
	struct uf_onu *onu = netdev_priv(ndev);
	unsigned int i;

	ASSERT_RTNL();
	if (v->native && uf_has_ipv4(ndev))
		onu->residual_native = true;
	for (i = 0; i < v->count + v->native; i++) {
		u16 vid = i < v->count ? v->vid[i] : 0;
		struct net_device *upper;

		rcu_read_lock();
		upper = __vlan_find_dev_deep_rcu(ndev, htons(ETH_P_8021Q), vid);
		rcu_read_unlock();
		if (!upper || vlan_dev_priv(upper)->real_dev != ndev)
			continue;
		if (uf_has_ipv4(upper))
			__set_bit(vid, onu->residual_vlans);
		/* A simultaneous batch close has already cleared START. */
		if (netif_running(upper))
			dev_close(upper);
	}
}

static int uf_onu_stop(struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;

	netif_carrier_off(ndev);
	netif_tx_disable(ndev);
	uf_close_service_vlans(ndev, &onu->service.vlans);
	netdev_rx_handler_unregister(lower);
	uf_onu_release(onu, UF_TABLES_OWNED);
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
			err = uf_service_equal(&next, old) ?
				uf_service_tables(onu) : -ESTALE;
			if (!err)
				return 0;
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

	/* An empty replacement starts clean. A namespace move with the
	 * original address list still populated cannot waive the block. */
	if (event == NETDEV_REGISTER)
		uf_clear_empty_ipv4(onu, lower);

	/* Constrain the link topology even before the first service opens.
	 * The boot VLAN and learned VLANs may exist while unprovisioned.
	 * Do not interfere with bridge ports on the copper side. */
	if (event == NETDEV_PRECHANGEUPPER && pon &&
	    (lower == pon || (is_vlan_dev(lower) && vlan_dev_real_dev(lower) == pon))) {
		struct netdev_notifier_changeupper_info *link = info;
		struct net_device *upper = link->upper_dev;

		if (!link->linking)
			return NOTIFY_DONE;
		if (netif_is_any_bridge_master(upper))
			return notifier_from_errno(-EACCES);
		if (is_vlan_dev(upper) && (lower != pon ||
		    vlan_dev_vlan_proto(upper) != htons(ETH_P_8021Q) ||
		    vlan_dev_vlan_id(upper) >= UF_DSA_FIRST_VID))
			return notifier_from_errno(-EACCES);
	}
	/* Observation VLANs use loose binding to stay down across a parent
	 * restart. Require a live service for an explicit open as well. */
	if (event == NETDEV_PRE_UP && pon && is_vlan_dev(lower) &&
	    vlan_dev_real_dev(lower) == pon) {
		if (!uf_service_live(pon))
			return notifier_from_errno(-ENOLINK);
		if (vlan_dev_priv(lower)->real_dev != pon ||
		    vlan_dev_vlan_proto(lower) != htons(ETH_P_8021Q) ||
		    !uf_vlan_permitted(&onu->service.vlans, vlan_dev_vlan_id(lower)))
			return notifier_from_errno(-EACCES);
		if (test_bit(vlan_dev_vlan_id(lower), onu->residual_vlans)) {
			NL_SET_ERR_MSG_MOD(netdev_notifier_info_to_extack(info),
					   "Clear previous IPv4 addresses before reopening the PON VLAN");
			return notifier_from_errno(-ESTALE);
		}
	}
	/* A running GMAC owns the management TX mappings. Revoke its
	 * callback before ndo_stop can cancel and free any pending skb. */
	if (event == NETDEV_GOING_DOWN && lower == onu->provider->conduit &&
	    onu->provider->channel->automatic) {
		onu->provider->disconnect(onu->ctx);
		return NOTIFY_DONE;
	}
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
	provider->pon = NULL;
	rtnl_unlock();
	unregister_inetaddr_notifier(&onu->address_events);
	unregister_netdevice_notifier(&onu->lower_events);
}

static netdev_tx_t uf_onu_xmit(struct sk_buff *skb, struct net_device *ndev)
{
	struct uf_onu *onu = netdev_priv(ndev);
	struct net_device *lower = onu->service.lower;
	bool more = netdev_xmit_more();
	unsigned int len;
	int result;

	if (!uf_service_bound(onu) || skb_is_gso(skb))
		goto drop;
	if (skb_vlan_tag_present(skb)) {
		skb = __vlan_hwaccel_push_inside(skb);
		if (!skb)
			goto count_drop;
	}
	len = skb->len;
	if (len < ETH_HLEN || len > VLAN_ETH_FRAME_LEN || skb_linearize(skb) ||
	    !uf_service_frame(onu, skb, false))
		goto drop;
	if (skb->ip_summed == CHECKSUM_PARTIAL && skb_checksum_help(skb))
		goto drop;
	if (skb_put_padto(skb, ETH_ZLEN))
		goto count_drop;
	if (uf_tx_frame(skb, onu->service.tx_sid, lower->needed_headroom))
		goto drop;
	skb->dev = lower;
	skb_set_queue_mapping(skb, 0);
	/* Submit the generation alongside the skb, outside the wire tag.
	 * The port was pinned under RTNL before carrier was published. */
	result = rtl9607c_gmac_data_submit(onu->port, ndev, onu->service.generation, skb, more);
	if (result)
		goto count_drop;
	dev_sw_netstats_tx_add(ndev, 1, len);
	return NETDEV_TX_OK;
drop:
	dev_kfree_skb_any(skb);
count_drop:
	/* The last frame of a list must not strand the ones before it. */
	if (!more && onu->port)
		rtl9607c_gmac_data_flush(onu->port);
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

	if (!provider || !provider->service_status || !provider->guard_status || !provider->dma_status ||
	    !provider->gtc_status || !provider->resolve ||
	    !provider->live || !provider->live_at || !provider->online || !provider->retire ||
	    provider->pon || provider->refresh ||
	    provider->conduit || !provider->disconnect || !provider->forget ||
	    provider->begin || !provider->activation || !provider->channel ||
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
	onu->address_events.notifier_call = uf_onu_address_event;
	err = register_inetaddr_notifier(&onu->address_events);
	if (err) {
		unregister_netdevice_notifier(&onu->lower_events);
		return err;
	}
	rtnl_lock();
	uf_onu_load_saved(dev, ndev);
	provider->pon = ndev;
	provider->refresh = uf_onu_refresh;
	provider->begin = uf_onu_begin;
	rtnl_unlock();
	return devm_add_action_or_reset(dev, uf_onu_detach, onu);
}
