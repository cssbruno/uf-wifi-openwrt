/* SPDX-License-Identifier: GPL-2.0-only */
/* The notifier of rtl9607c_onu.c, with only what it looks at. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define UF_DSA_FIRST_VID 4084
#define ETH_P_8021Q 0x8100
#define ETH_P_8021AD 0x88a8
#define htons(x) (x)
#define NOTIFY_DONE 0
#define notifier_from_errno(e) (e)
#define NL_SET_ERR_MSG_MOD(ack, text) ((void)(ack))
#define netdev_notifier_info_to_extack(info) (info)
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define rtnl_dereference(p) (p)
#define test_bit(n, map) ((map)[n])

enum { NETDEV_REGISTER, NETDEV_PRECHANGEUPPER, NETDEV_PRE_UP, NETDEV_GOING_DOWN, NETDEV_DOWN,
       NETDEV_UNREGISTER, NETDEV_CHANGEMTU, NETDEV_CHANGE };

struct in_device { void *ifa_list; };
struct net_device {
	char name[16];
	enum { PLAIN, VLAN, BRIDGE, OVS } kind;
	struct net_device *real_dev;
	unsigned int proto, vid;
	struct in_device in;
	bool running, carrier;
};
struct netdev_notifier_info { struct net_device *dev; };
struct netdev_notifier_changeupper_info {
	struct netdev_notifier_info info;
	struct net_device *upper_dev;
	bool linking;
};
struct notifier_block { int unused; };
struct channel { bool automatic; };
struct uf_pon_provider {
	struct net_device *pon, *conduit;
	struct channel *channel;
	void (*disconnect)(void *ctx);
};
struct uf_onu {
	void *ctx;
	struct uf_pon_provider *provider;
	struct { struct net_device *lower; unsigned int vlans; } service;
	struct notifier_block lower_events;
	bool residual_vlans[UF_DSA_FIRST_VID];
};

static bool live;
static int closed;

#define netdev_notifier_info_to_dev(p) (((struct netdev_notifier_info *)(p))->dev)
#define __in_dev_get_rtnl(d) (&(d)->in)
#define is_vlan_dev(d) ((d)->kind == VLAN)
#define vlan_dev_priv(d) (d)
#define vlan_dev_vlan_proto(d) ((d)->proto)
#define vlan_dev_vlan_id(d) ((d)->vid)
#define netif_is_bridge_master(d) ((d)->kind == BRIDGE)
#define netif_is_any_bridge_master(d) ((d)->kind == BRIDGE || (d)->kind == OVS)
#define netif_carrier_ok(d) ((d)->carrier)
#define netif_running(d) ((d)->running)
#define dev_close(d) ((void)(d), closed++)
#define uf_service_live(d) (live)
#define uf_vlan_permitted(v, id) (*(v) == (id))
#define uf_valid_conduit(p, l) (true)
#define uf_clear_empty_ipv4(o, d) ((void)(o))

static struct net_device *vlan_dev_real_dev(struct net_device *d)
{
	while (d->kind == VLAN)
		d = d->real_dev;
	return d;
}

#include "driver_code.h"

static struct channel channel;
static struct net_device pon = { "pon0", .running = true, .carrier = true }, lan = { "lan4" };
static struct uf_pon_provider provider = { .pon = &pon, .channel = &channel };
static struct uf_onu onu = { .provider = &provider, .service.vlans = 700 };

static int join(struct net_device *lower, struct net_device *upper)
{
	struct netdev_notifier_changeupper_info link = { { lower }, upper, true };

	return uf_onu_lower_event(&onu.lower_events, NETDEV_PRECHANGEUPPER, &link);
}

static int up(struct net_device *dev)
{
	struct netdev_notifier_info info = { dev };

	return uf_onu_lower_event(&onu.lower_events, NETDEV_PRE_UP, &info);
}

int main(void)
{
	struct net_device tv = { "br-tv", BRIDGE }, home = { "br-lan", BRIDGE }, other = { "br-tv", OVS };
	struct net_device v700 = { "pon0.700", VLAN, &pon, ETH_P_8021Q, 700 };
	struct net_device v701 = { "pon0.701", VLAN, &pon, ETH_P_8021Q, 701 };
	struct net_device stacked = { "pon0.700.5", VLAN, &v700, ETH_P_8021Q, 5 };
	int address;

	/* Only a VLAN, and only the television's bridge. */
	assert(!join(&v700, &tv) && join(&v700, &home) == -EACCES && join(&v700, &other) == -EACCES);
	assert(join(&pon, &tv) == -EACCES && join(&pon, &home) == -EACCES);
	v700.in.ifa_list = &address;
	assert(join(&v700, &tv) == -EACCES);
	v700.in.ifa_list = NULL;
	/* The copper side stays free, and stacked VLANs stay refused. */
	assert(!join(&lan, &home) && !join(&lan, &tv) && join(&v700, &stacked) == -EACCES && !join(&pon, &v700));
	/* In the bridge or not, it opens only with a grant. */
	assert(up(&v700) == -ENOLINK);
	live = true;
	assert(!up(&v700) && up(&v701) == -EACCES);
	onu.residual_vlans[700] = true;
	assert(up(&v700) == -ESTALE);
	assert(!closed);
	puts("Only br-tv takes a VLAN of the PON, and only a granted one opens.");
	return 0;
}
