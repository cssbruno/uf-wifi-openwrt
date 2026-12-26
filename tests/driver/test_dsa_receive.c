/* SPDX-License-Identifier: GPL-2.0-only */
/* The end of dsa_switch_rcv() after dsa-receive.patch, with counters in place
 * of the two ways into the network stack. */
#include <stdbool.h>
#include <stdio.h>

#define IFF_UP 1U
#define NETIF_F_GRO 2U
#define likely(x) (x)
struct net_device { unsigned int flags, features; void *xdp_prog; };
struct sk_buff { struct net_device *dev; unsigned short transport_header; };
struct gro_cells { int unused; };
struct dsa_user_priv { struct gro_cells gcells; bool defer; };

static unsigned int direct, cells;

static bool dsa_skb_defer_rx_timestamp(struct dsa_user_priv *p, struct sk_buff *skb)
{
	(void)skb;
	return p->defer;
}

/* As in include/linux/netdevice.h. */
static bool netif_elide_gro(const struct net_device *dev)
{
	return !(dev->features & NETIF_F_GRO) || dev->xdp_prog;
}

static void skb_unset_transport_header(struct sk_buff *skb) { skb->transport_header = 0xffff; }

static void netif_receive_skb(struct sk_buff *skb)
{
	/* A header left from the tagged frame would point into the tag. */
	direct += skb->transport_header == 0xffff ? 1 : 100;
}

static void gro_cells_receive(struct gro_cells *gcells, struct sk_buff *skb)
{
	(void)gcells;
	(void)skb;
	cells++;
}

static int receive(struct dsa_user_priv *p, struct sk_buff *skb)
{
#include "receive.inc"

int main(void)
{
	for (unsigned int i = 0; i < 16; i++) {
		struct net_device dev = { .flags = i & 1 ? IFF_UP : 0, .features = i & 2 ? NETIF_F_GRO : 0,
					  .xdp_prog = i & 4 ? &dev : NULL };
		struct dsa_user_priv p = { .defer = i & 8 };
		struct sk_buff skb = { .dev = &dev, .transport_header = 40 };
		/* Straight on only for a port that is up and does not merge. */
		bool on = (i & 1) && (!(i & 2) || (i & 4));

		direct = cells = 0;
		if (receive(&p, &skb) || direct != (!p.defer && on) || cells != (!p.defer && !on)) {
			printf("Wrong way: case %u, direct %u, cells %u\n", i, direct, cells);
			return 1;
		}
	}
	printf("OK: 16 cases\n");
	return 0;
}
