/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DATA_H
#define UF_RTL9607C_DATA_H

/* ApolloPro protocol 4, on the wire between GMAC0 and the switch.
 * See the pinned OpenWrt net/dsa/tag_rtl8_4ap.c. The RX and TX formats
 * differ. Stream indices are 7 bits, distinct from 12-bit GEM port IDs.
 */
#define UF_TAG_LEN 8
#define UF_MAX_SID 127
#define UF_PON_PORT 5
#define UF_OMCI_SELECTOR 0xf021a0U
#define UF_TRAFFIC_OMCI 4U

static inline int uf_tag_tx(unsigned char *tag, unsigned int sid)
{
	if (sid > UF_MAX_SID)
		return -ERANGE;
	tag[0] = 0x88;
	tag[1] = 0x99;
	tag[2] = 4;
	tag[3] = 1U << UF_PON_PORT;
	tag[4] = 0;
	tag[5] = 0xb2; /* KEEP, LEARN_DIS, PSEL and DIRTX */
	tag[6] = 0;
	tag[7] = sid;
	return 0;
}

/* A non-PON frame belongs to the existing DSA handler. A PON frame
 * for a different stream must never reach this Ethernet interface.
 */
static inline int uf_tag_rx(const unsigned char *tag, unsigned int sid)
{
	if (tag[0] != 0x88 || tag[1] != 0x99 || tag[2] != 4 ||
	    (tag[5] & 15) != UF_PON_PORT)
		return -ENOENT;
	if (sid > UF_MAX_SID || (((tag[4] & 31U) << 2) | (tag[5] >> 6)) != sid)
		return -EACCES;
	/* Only switch flooding and CPU-directed LUT traffic belong to
	 * the Ethernet service. Trap and mirror reasons are not data.
	 */
	if (tag[3] != 202 && (tag[3] != 204 || !(tag[7] & 1)))
		return -EACCES;
	return 0;
}

#ifdef __KERNEL__
int uf_read_saved_profile(struct device *dev, unsigned char records[2][64]);
struct net_device;
struct uf_activation;
struct uf_channel;
struct uf_grant_window;
struct regmap;

/* The controller owns the lower device and service lifetime. resolve()
 * runs under RTNL and returns only the Ethernet service that the OLT
 * provisioned for this serial after ranging. live() cannot sleep. The
 * controller must invalidate the generation on service loss, then call
 * refresh under RTNL before freeing or reusing the lower device. Every
 * new service or recovery gets a strictly increasing generation.
 */
struct uf_pon_service {
	struct net_device *lower;
	unsigned long long epoch;
	unsigned int revision, alloc, gem;
	unsigned int onu_id, rx_sid, tx_sid, generation;
};

/* Exclusive, drained, inactive service slots. The controller owns
 * arbitration across the entire CAM operation, not just a single word.
 * Traffic attributes are controller policy, never a user-provided flag.
 */
struct uf_table_lease {
	struct regmap *map;
	unsigned int tcont_slot, traffic;
};

int uf_tables_install(const struct uf_table_lease *lease, const struct uf_pon_service *s);
int uf_tables_remove(const struct uf_table_lease *lease, const struct uf_pon_service *s);
int uf_tables_management(struct regmap *map, unsigned int sid, unsigned int gem);

struct uf_pon_provider {
	struct net_device *conduit;
	void (*disconnect)(void *ctx);
	int (*resolve)(void *ctx, const unsigned char serial[8], struct uf_pon_service *out);
	bool (*live)(void *ctx, unsigned int generation);
	/* reserve() pins the session, masks the data streams and drains
	 * the queues. publish() permits only scheduled data. quiesce()
	 * has to stop and drain before teardown. release() quarantines
	 * uncertain state until a controller reset. All run under RTNL.
	 */
	int (*reserve)(void *ctx, const struct uf_pon_service *, struct uf_table_lease *);
	int (*publish)(void *ctx, const struct uf_pon_service *);
	int (*quiesce)(void *ctx, const struct uf_pon_service *);
	void (*release)(void *ctx, const struct uf_pon_service *, bool quarantine);
	/* Per-device outputs. Only the kernel controller can publish changes.
	 * The provider outlives device teardown. Access these under RTNL.
	 */
	struct net_device *pon;
	int (*refresh)(struct net_device *pon);
	/* Controller-owned activation and exclusive GTC queue. Serialize
	 * receive and grant events with service changes. Invalidate live()
	 * immediately when the optical path is lost or the session ends.
	 */
	struct uf_channel *channel;
	struct uf_activation *activation;
	int (*begin)(struct net_device *pon, unsigned long long epoch);
	int (*receive)(struct uf_channel *, struct uf_activation *);
	int (*grant)(struct uf_channel *, struct uf_activation *,
		     const struct uf_grant_window *, unsigned int);
};
#endif
#endif
