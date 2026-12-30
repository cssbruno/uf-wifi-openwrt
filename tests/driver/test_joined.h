/* SPDX-License-Identifier: GPL-2.0-only */
/* What the two drivers of test_joined.py hand to each other, and no header
 * of theirs. Each side is compiled with the headers of its own folder. */
#include "test_rings.h"

struct uf_gmac_tx_port;

/* Offsets of the shared structures, in the same order on both sides. */
#define JOINED_LAYOUT { \
	sizeof(struct uf_pon_service), sizeof(struct uf_gmac_tx_ring), sizeof(struct uf_gmac_tx_port), \
	sizeof(struct uf_gmac_tx_slot), sizeof(struct uf_gmac_tx_desc), sizeof(struct uf_gmac_rx_desc), \
	sizeof(struct uf_service_vlans), sizeof(struct uf_gmac_data_binding), \
	offsetof(struct uf_gmac_tx_ring, data), offsetof(struct uf_gmac_tx_ring, counts), \
	offsetof(struct uf_gmac_tx_ring, data_pending), offsetof(struct uf_gmac_tx_ring, unkicked), \
	offsetof(struct uf_gmac_data_binding, timeout_ns), offsetof(struct uf_gmac_data_binding, generation), \
	offsetof(struct uf_gmac_data_binding, rx_sid), offsetof(struct uf_gmac_data_binding, failed), \
	offsetof(struct uf_gmac_tx_port, ingress), offsetof(struct uf_gmac_tx_port, lock), \
	offsetof(struct uf_gmac_ingress, closed), offsetof(struct uf_pon_service, vlans), \
}
#define JOINED_WORDS 20

/* The side of the Ethernet driver. */
extern struct net_device eth0;
struct sk_buff *eth_frame(void);
void eth_free(struct sk_buff *skb);

/* The side of the GPON driver. */
extern struct net_device pon0;
extern const size_t pon_layout[JOINED_WORDS];
void pon_observe_all(void);
int pon_open(struct uf_gmac_tx_port *port, u32 generation);
int pon_verify(void);
int pon_close(void);
void pon_send(struct sk_buff *skb, bool tagged, u16 tci);

static void engine(void) { }
static void others(void) { }
static void locked(void) { }
static void snapshot(void) { }
static void settle_time(void) { }
static void receiving(void) { }
