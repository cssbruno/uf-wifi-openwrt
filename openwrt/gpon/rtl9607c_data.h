/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DATA_H
#define UF_RTL9607C_DATA_H

#include "rtl9607c_queues.h"

/* ApolloPro protocol 4, on the wire between GMAC0 and the switch.
 * See the pinned OpenWrt net/dsa/tag_rtl8_4ap.c. The RX and TX formats
 * differ. Stream indices are 7 bits, distinct from 12-bit GEM port IDs.
 */
#define UF_TAG_LEN 8
#define UF_MAX_SID 127
#define UF_PON_PORT 5
#define UF_OMCI_SELECTOR 0xf021a0U
#define UF_TRAFFIC_OMCI 4U
#define UF_TRAFFIC_DECRYPT 0x10U

/* A controller assignment, independent of the LuCI interface list and
 * the receive counters. The pinned RTL960x DSA driver reserves 4084..4094.
 * Use a canonical list so a generation cannot silently change its VLANs. */
#define UF_SERVICE_VIDS 17U
#define UF_DSA_FIRST_VID 4084U
struct uf_service_vlans {
	unsigned int native, count;
	unsigned short vid[UF_SERVICE_VIDS];
};

static inline int uf_vlans_valid(const struct uf_service_vlans *v)
{
	unsigned int i, prev = 0;

	if (v->native > 1 || (!v->native && !v->count) || v->count > UF_SERVICE_VIDS)
		return 0;
	for (i = 0; i < v->count; i++) {
		if (v->vid[i] <= prev || v->vid[i] >= UF_DSA_FIRST_VID)
			return 0;
		prev = v->vid[i];
	}
	return 1;
}

static inline int uf_vlan_permitted(const struct uf_service_vlans *v, unsigned int id)
{
	unsigned int i;

	if (!id)
		return v->native == 1;
	if (id >= UF_DSA_FIRST_VID || v->count > UF_SERVICE_VIDS)
		return 0;
	for (i = 0; i < v->count; i++)
		if (v->vid[i] == id)
			return 1;
	return 0;
}

static inline int uf_vlans_equal(const struct uf_service_vlans *a, const struct uf_service_vlans *b)
{
	unsigned int i;

	if (a->native != b->native || a->count != b->count || a->count > UF_SERVICE_VIDS)
		return 0;
	for (i = 0; i < a->count; i++)
		if (a->vid[i] != b->vid[i])
			return 0;
	return 1;
}

/* An OMCI queue pointer is not a stream index or a CAM slot. The owner
 * must describe an exact authorized combination, never a cross product
 * of separate upstream, downstream and VLAN lists. No wildcard IDs. */
struct uf_queue_layout {
	unsigned int tcont, ctp, upstream, downstream, us_descriptor, ds_descriptor;
	unsigned int rx_sid, tx_sid, tcont_slot, traffic;
};

struct uf_queue_route {
	struct uf_queue_layout layout;
	struct uf_service_vlans vlans;
};

static inline int uf_queue_key_equal(const struct uf_queue_layout *a,
				     const struct uf_queue_layout *b)
{
	return a->tcont == b->tcont && a->ctp == b->ctp &&
		a->upstream == b->upstream && a->downstream == b->downstream &&
		a->us_descriptor == b->us_descriptor && a->ds_descriptor == b->ds_descriptor &&
		a->rx_sid == b->rx_sid && a->tx_sid == b->tx_sid;
}

static inline int uf_queue_layout_equal(const struct uf_queue_layout *a,
					const struct uf_queue_layout *b)
{
	return uf_queue_key_equal(a, b) && a->tcont_slot == b->tcont_slot &&
		a->traffic == b->traffic;
}

/* `tconts` consecutive T-CONT instances from `tcont` on. */
static inline int uf_queue_routes_valid(const struct uf_queue_route *routes, unsigned int count,
					unsigned int tcont, unsigned int tconts,
					unsigned int reserved_sid)
{
	unsigned int i, j;

	if (!routes || !count || tcont > 0xffff)
		return 0;
	for (i = 0; i < count; i++) {
		const struct uf_queue_layout *r = &routes[i].layout;

		if (r->tcont < tcont || r->tcont - tcont >= tconts || r->ctp > 0xffff || r->upstream > 0xffff ||
		    r->downstream > 0xffff || r->us_descriptor > 0xffff || r->ds_descriptor > 0xffff ||
		    r->rx_sid > UF_MAX_SID || r->tx_sid > UF_MAX_SID ||
		    r->rx_sid == reserved_sid || r->tx_sid == reserved_sid ||
		    r->tcont_slot >= 32 || (r->traffic & ~0x11U) != 2 ||
		    !uf_vlans_valid(&routes[i].vlans))
			return 0;
		for (j = 0; j < i; j++)
			if (uf_queue_key_equal(&routes[j].layout, r) &&
			    uf_vlans_equal(&routes[j].vlans, &routes[i].vlans))
				return 0;
	}
	return 1;
}

/* The implicit allocation must reuse the existing management T-CONT.
 * A distinct allocation must never overwrite it. The explicit scheduler
 * has no management slot and passes an out-of-range sentinel. */
static inline int uf_queue_select(const struct uf_queue_route *routes, unsigned int count,
				  const struct uf_queue_layout *key, const struct uf_service_vlans *vlans,
				  unsigned int management_slot, int implicit,
				  struct uf_queue_layout *out)
{
	const struct uf_queue_layout *match = NULL;
	unsigned int i;

	*out = (struct uf_queue_layout){ 0 };
	for (i = 0; i < count; i++) {
		const struct uf_queue_layout *r = &routes[i].layout;

		if (!uf_queue_key_equal(r, key) || !uf_vlans_equal(&routes[i].vlans, vlans))
			continue;
		if (match || (management_slot < 32 && (r->tcont_slot == management_slot) != implicit))
			return -EACCES;
		match = r;
	}
	if (!match)
		return -EACCES;
	*out = *match;
	return 0;
}

/* CPU-native snapshots from an ApolloPro management-capable owner only.
 * The DMA owner must synchronize the buffer and validate its mapping.
 * These words exclude the address. The shared DSA Ethernet ring has
 * in-band tags instead and cannot supply this format.
 */
struct uf_gmac_rx {
	unsigned int opts1, opts2, opts3;
};

#define UF_9607C_OMCI_BYTES 48U
#define UF_9607C_OMCI_MAX 1980U
/* Stock takes four bytes off every received length, yet its OMCI program
 * reads a CRC at bytes 44..47. The raw length of a 48-byte message can
 * therefore be 48 or 52. Accept both and never use the extra bytes. */
#define UF_9607C_OMCI_EXTRA 4U
#define UF_9607C_OMCI_REASON UF_OMCC_REASON
#define UF_9607C_OMCI_TX_QUEUE 4U
#define UF_OMCC_DEPTH 8U
#define UF_OMCC_MAX_RX 2048U
struct uf_gmac_tx_route {
	unsigned int opts2, opts3, queue;
};

/* A valid payload may still arrive with a four-byte GMAC tail. Account
 * for it before publishing any RX descriptor, in both OMCI formats. */
static inline int uf_gmac_omci_fits(unsigned int stride, unsigned int shift, int extended)
{
	unsigned int bytes = extended ? UF_9607C_OMCI_MAX : UF_9607C_OMCI_BYTES;

	return shift <= stride && stride - shift >= bytes + UF_9607C_OMCI_EXTRA;
}

static inline int uf_gmac_mgmt_reason(unsigned int reason)
{
	/* Both archived 9607 paths select this reason. Other families differ. */
	return reason == UF_9607C_OMCI_REASON;
}

static inline int uf_gmac_mgmt_rx_size(const struct uf_gmac_rx *d, unsigned int reason,
				  unsigned int sid, unsigned int len, int extended)
{
	if (!d || !uf_gmac_mgmt_reason(reason) || sid > UF_MAX_SID)
		return -EINVAL;
	if (d->opts1 & 0x80000000U)
		return -EBUSY;
	/* Whole SDU, no CRC error, DMA close failure or watchdog error.
	 * Reject the high length bits even on the 12-bit GMAC layout.
	 */
	if ((d->opts1 & 0x39200000U) != 0x30000000U)
		return -EBADMSG;
	if ((extended ? len < 14 || len > UF_9607C_OMCI_MAX + UF_9607C_OMCI_EXTRA :
	     len != UF_9607C_OMCI_BYTES && len != UF_9607C_OMCI_BYTES + UF_9607C_OMCI_EXTRA) ||
	    (d->opts1 & 0x3fffU) != len)
		return -EMSGSIZE;
	/* CPU-tag metadata only. Reject PTP and stripped S/C VLAN frames. */
	if ((d->opts2 & 0xffe10000U) != (0x80000000U | (reason << 21)) ||
	    ((d->opts3 >> 16) & 15U) != UF_PON_PORT ||
	    ((d->opts3 >> 22) & UF_MAX_SID) != sid)
		return -EACCES;
	return 0;
}

static inline int uf_gmac_mgmt_rx(const struct uf_gmac_rx *d, unsigned int reason,
				  unsigned int sid, unsigned int len)
{
	return uf_gmac_mgmt_rx_size(d, reason, sid, len, 0);
}

/* Construct the route only. The ring owner controls DMA ownership,
 * length, CRC handling and publication after checking the hardware mode.
 */
static inline int uf_gmac_mgmt_tx(struct uf_gmac_tx_route *route, unsigned int sid)
{
	if (!route)
		return -EINVAL;
	*route = (struct uf_gmac_tx_route){ 0 };
	if (sid > UF_MAX_SID)
		return -ERANGE;
	route->opts2 = 0x80000000U | (1U << (16 + UF_PON_PORT));
	/* The management sender only sets KEEP, DISLRN and PSEL.
	 * Queue 4 is the vendor NIC API index, not a Linux ring number. */
	route->opts3 = 0x00b00000U | sid;
	route->queue = UF_9607C_OMCI_TX_QUEUE;
	return 0;
}

/* Host-side plan for the linear, one-buffer management path. No DMA
 * address or OWN bit. Only the ring owner may map and publish a buffer.
 */
struct uf_gmac_tx_plan {
	unsigned int opts1, opts2, opts3, opts4, next, poll;
};

/* One empty slot distinguishes full from empty. Each posted OMCI frame
 * already occupies one of the reserved slots. After revocation only
 * actual occupancy matters, including any completions still in flight.
 */
static inline unsigned int uf_gmac_lan_space(unsigned int head, unsigned int tail,
					     unsigned int count, unsigned int pending,
					     int bound)
{
	unsigned int available, reserve;

	if (count < 2 || (count & (count - 1)) || head >= count || tail >= count ||
	    pending > UF_OMCC_DEPTH || pending > ((head - tail) & (count - 1)))
		return 0;
	available = (tail - head - 1) & (count - 1);
	reserve = bound ? UF_OMCC_DEPTH - pending : 0;
	return available > reserve ? available - reserve : 0;
}

/* One word for both users of the ring. The stock sender clears bits 27
 * and 26 for stream 127, which leaves exactly the Ethernet value. */
#define UF_GMAC_TX_CONTROL 0x30800000U
static inline unsigned int uf_gmac_tx_control(unsigned int len, int last)
{
	return UF_GMAC_TX_CONTROL | len | (last ? 0x40000000U : 0);
}

/* NULL route selects the padded, in-band Ethernet path. Only a validated
 * management route can request the shorter frame and sideband fields.
 */
static inline int uf_gmac_tx_plan_size(struct uf_gmac_tx_plan *out,
				  const struct uf_gmac_tx_route *route,
				  unsigned int sid, unsigned int len,
				  unsigned int head, unsigned int tail,
				  unsigned int count, unsigned int old_opts1, int extended)
{
	struct uf_gmac_tx_route expected = { 0 };
	unsigned int next;

	if (!out)
		return -EINVAL;
	*out = (struct uf_gmac_tx_plan){ 0 };
	if (count < 2 || (count & (count - 1)) ||
	    head >= count || tail >= count)
		return -EINVAL;
	if (route) {
		if (extended ? len < 14 || len > UF_9607C_OMCI_MAX : len != UF_9607C_OMCI_BYTES)
			return -EMSGSIZE;
		if (uf_gmac_mgmt_tx(&expected, sid) || route->queue != expected.queue ||
		    route->opts2 != expected.opts2 || route->opts3 != expected.opts3)
			return -EPROTO;
	} else if (sid) {
		return -EINVAL;
	} else if (len < 60 || len > 0xfff) {
		return -EMSGSIZE;
	}
	next = (head + 1) & (count - 1);
	if (next == tail || (old_opts1 & 0x80000000U))
		return -EBUSY;
	out->opts1 = uf_gmac_tx_control(len, !next);
	out->opts2 = expected.opts2;
	out->opts3 = expected.opts3;
	out->next = next;
	out->poll = 1U; /* queue 4 selects bit 0 at GMAC_IO_CMD */
	return 0;
}

static inline int uf_gmac_tx_plan(struct uf_gmac_tx_plan *out,
				  const struct uf_gmac_tx_route *route,
				  unsigned int sid, unsigned int len,
				  unsigned int head, unsigned int tail,
				  unsigned int count, unsigned int old_opts1)
{
	return uf_gmac_tx_plan_size(out, route, sid, len, head, tail, count, old_opts1, 0);
}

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

/* The copper path must never submit a port mask containing the PON
 * port, even when the mask also names another destination. */
static inline int uf_gmac_targets_pon(const unsigned char *frame, unsigned int len)
{
	return len >= 16 && frame[12] == 0x88 && frame[13] == 0x99 &&
	       frame[14] == 4 && (frame[15] & (1U << UF_PON_PORT));
}

/* Keep the entire TCI until admission. A priority tag with VID zero
 * and an untagged frame share the native VLAN. */
static inline int uf_tx_vlan_permitted(const struct uf_service_vlans *v, int tagged, unsigned short tci)
{
	return uf_vlan_permitted(v, tagged ? tci & 0xfff : 0);
}

/* Recheck the exact wire image under the GMAC lock. Outer ApolloPro
 * metadata is followed by either the payload type or one customer tag. */
static inline int uf_gmac_data_frame(const unsigned char *frame, unsigned int len,
				     unsigned int sid, const struct uf_service_vlans *vlans)
{
	unsigned char tag[UF_TAG_LEN];
	unsigned int proto, tagged, tci = 0, i;

	if (!frame || len < 60 + UF_TAG_LEN || len > 1518 + UF_TAG_LEN ||
	    uf_tag_tx(tag, sid))
		return -EINVAL;
	for (i = 0; i < UF_TAG_LEN; i++)
		if (frame[12 + i] != tag[i])
			return -EACCES;
	proto = (frame[20] << 8) | frame[21];
	tagged = proto == 0x8100;
	if (tagged) {
		tci = (frame[22] << 8) | frame[23];
		proto = (frame[24] << 8) | frame[25];
	} else if (len > 1514 + UF_TAG_LEN) {
		return -EMSGSIZE;
	}
	if (proto == 0x8100 || proto == 0x88a8 || !uf_tx_vlan_permitted(vlans, tagged, tci))
		return -EACCES;
	return 0;
}

static inline int uf_gmac_from_pon(const unsigned char *tag, unsigned int len)
{
	return len >= 6 && tag[0] == 0x88 && tag[1] == 0x99 && tag[2] == 4 &&
	       (tag[5] & 15) == UF_PON_PORT;
}

/* A non-PON frame belongs to the existing DSA handler. A PON frame
 * for a different stream must never reach this Ethernet interface.
 */
static inline int uf_tag_rx(const unsigned char *tag, unsigned int sid)
{
	if (!uf_gmac_from_pon(tag, UF_TAG_LEN))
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
struct uf_controller;

/* Passed synchronously from the controller to the ring owner. */
struct uf_gmac_omcc_tx {
	struct uf_controller *owner;
	u64 epoch, cookie;
	u32 sid, gem;
	bool extended;
	struct uf_gmac_tx_route route;
};

int uf_read_saved_profile(struct device *dev, unsigned char records[2][64]);
struct net_device;
struct uf_activation;
struct uf_onu_serial;
struct uf_channel;
struct uf_grant_window;
struct regmap;

enum uf_encryption {
	UF_ENCRYPTION_UNKNOWN, UF_ENCRYPTION_CLEAR, UF_ENCRYPTION_ACTIVE,
};

/* The data engine observation is separate from an offer or a requested
 * OMCI policy. A reused GEM/SID cannot authenticate a previous reading.
 * The owner samples the reserved route under RTNL. No key data crosses
 * this interface. Never infer a clear link from an empty sample. */
struct uf_encryption_sample {
	u64 epoch;
	u32 revision, generation, onu_id, alloc, gem, rx_sid, tx_sid;
	enum uf_encryption state;
};

/* Read the pinned queue mapping without passing the expected route to
 * the reader. Gate and idle are independent per-direction observations.
 * Idle means no outstanding use of this service's mapping by the data
 * engine. It is not a statement about CPU reclaim on the shared GMAC. */
struct uf_queue_sample {
	u64 epoch;
	u32 revision, generation, rx_enabled, tx_enabled;
	u32 rx_idle, tx_idle;
	struct uf_queue_layout layout;
};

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
	struct uf_queue_layout queues;
	enum uf_encryption encryption;
	struct uf_service_vlans vlans;
};

/* Every member, by value. A new one changes the size and has to be added
 * here, or a changed grant could keep the queues of the old one. */
static_assert(sizeof(struct uf_pon_service) == 136);
static inline bool uf_service_equal(const struct uf_pon_service *a, const struct uf_pon_service *b)
{
	return b && a->generation && a->generation == b->generation && a->epoch == b->epoch &&
		a->revision == b->revision && a->lower == b->lower && a->onu_id == b->onu_id &&
		a->alloc == b->alloc && a->gem == b->gem && a->encryption == b->encryption &&
		a->rx_sid == b->rx_sid && a->tx_sid == b->tx_sid &&
		uf_queue_layout_equal(&a->queues, &b->queues) && uf_vlans_equal(&a->vlans, &b->vlans);
}

/* Exclusive, drained, inactive service slots. The controller owns
 * arbitration across the entire CAM operation, not just a single word.
 * Traffic attributes are controller policy, never a user-provided flag.
 */
struct uf_table_lease {
	struct regmap *map;
	unsigned int tcont_slot, traffic;
	/* The Alloc-ID stays in its table as long as the OLT assigns it, with
	 * or without a service. Whoever keeps the plan writes that entry. */
	bool planned;
};

/* The table that decides which grants this side answers. Setting reads the
 * slot back. Clearing also accepts an empty slot. */
int uf_tables_alloc(struct regmap *map, unsigned int slot, unsigned int alloc);
int uf_tables_unalloc(struct regmap *map, unsigned int slot);
/* After a MAC reset and before any light: no Alloc-ID and no GEM port of
 * an earlier session remains. check() runs between groups of slots. */
int uf_tables_clear(struct regmap *map, int (*check)(void *), void *ctx);

int uf_tables_install(const struct uf_table_lease *lease, const struct uf_pon_service *s);
/* Issues CAM reads. Exclusive data reservation with both gates closed only. */
int uf_tables_gated(const struct uf_table_lease *lease, const struct uf_pon_service *s);
int uf_tables_remove(const struct uf_table_lease *lease, const struct uf_pon_service *s);
int uf_tables_management(struct regmap *map, unsigned int sid, unsigned int gem,
			 unsigned int traffic);
/* Change only the AES bit of the live management stream. */
int uf_tables_decrypt(struct regmap *map, unsigned int sid, unsigned int gem,
		      unsigned int from, unsigned int to);
int uf_tables_data(const struct uf_table_lease *lease, const struct uf_pon_service *s);
int uf_onu_check_service(struct net_device *ndev);

/* DSA owns all other isolation bits. Only an exclusive scheduler may
 * lease this pair of directions while both streams are gated. */
struct uf_switch_path {
	bool owned;
};
int uf_switch_check(struct regmap *map, bool active);
int uf_switch_open(struct regmap *map, struct uf_switch_path *path);
int uf_switch_close(struct regmap *map, struct uf_switch_path *path);

/* One RTNL-owned Ethernet grant. The LAN shadow belongs to DSA. read()
 * returns both the physical word and (when requested) what DSA would
 * install now without PON. Never restore a saved copy of LAN state. */
struct uf_vlan_bank {
	void *ctx;
	struct regmap *map;
	int (*read)(void *, u16, u32 *word, u32 *lan);
	int (*write)(void *, u16, u32);
	struct uf_service_vlans grant;
	u32 generation;
	u16 cursor;
	bool blocked;
};

static inline u32 uf_vlan_lan_word(u16 members, u16 untag)
{
	return members ? (members | BIT(9) | ((u32)untag << 11) | BIT(25)) : 0;
}

int uf_vlan_preflight(struct uf_vlan_bank *b);
int uf_vlan_preflight_guarded(struct uf_vlan_bank *b, int (*check_interlock)(void *), void *ctx);
int uf_vlan_audit(struct uf_vlan_bank *b);
int uf_vlan_install(struct uf_vlan_bank *b, const struct uf_pon_service *s);
int uf_vlan_verify(struct uf_vlan_bank *b, const struct uf_pon_service *s);
int uf_vlan_remove(struct uf_vlan_bank *b, const struct uf_pon_service *s);
bool uf_vlan_claimed(const struct uf_controller *c, u16 vid);
void rtl9607c_vlan_bind(struct uf_vlan_bank *b, void *ctx);

struct uf_pon_provider {
	struct uf_vlan_bank bank;
	unsigned int data_timeout_ms;
	int optics_status; /* Immutable. 0 unavailable, 1 matched, negative errno on failure. */
	struct net_device *conduit;
	void (*disconnect)(void *ctx);
	ssize_t (*service_status)(void *ctx, bool live, char *buf);
	ssize_t (*guard_status)(void *ctx, char *buf);
	ssize_t (*dma_status)(void *ctx, char *buf);
	ssize_t (*gtc_status)(void *ctx, char *buf);
	int (*resolve)(void *ctx, const unsigned char serial[8], struct uf_pon_service *out);
	bool (*live)(void *ctx, unsigned int generation);
	/* The same answer from the caller's boot-time sample, and the word
	 * that every withdrawal clears, for checks that need no clock. */
	bool (*live_at)(void *ctx, unsigned int generation, u64 now);
	const unsigned int *online;
	void (*retire)(void *ctx, unsigned int generation);
	/* reserve() pins the session, masks the data streams and drains
	 * the queues. Only return -EAGAIN for contention before any side
	 * effects, when the exact same request may safely be retried.
	 * publish() permits only scheduled data. quiesce()
	 * has to stop and drain before teardown. release() quarantines
	 * uncertain state until a controller reset. All run under RTNL.
	 */
	int (*reserve)(void *ctx, const struct uf_pon_service *, struct uf_table_lease *);
	int (*read_queues)(void *ctx, struct uf_queue_sample *);
	int (*read_encryption)(void *ctx, struct uf_encryption_sample *);
	/* Board opt-in for reporting an explicit OLT order matched against
	 * the installed decoder. This is separate from read_encryption. */
	bool allow_olt_config;
	int (*publish)(void *ctx, const struct uf_pon_service *);
	int (*quiesce)(void *ctx, const struct uf_pon_service *);
	void (*release)(void *ctx, const struct uf_pon_service *, bool quarantine);
	/* Per-device outputs. Only the kernel controller can publish changes.
	 * The provider outlives device teardown. Access these under RTNL.
	 */
	struct net_device *pon;
	unsigned int retryable; /* Generation blocked at reserve(), under RTNL. */
	int (*refresh)(struct net_device *pon);
	/* Controller-owned activation and exclusive GTC queue. Serialize
	 * receive and grant events with service changes. Invalidate live()
	 * immediately when the optical path is lost or the session ends.
	 */
	struct uf_channel *channel;
	struct uf_activation *activation;
	int (*begin)(struct net_device *pon, struct uf_onu_serial *serial);
	void (*forget)(void *ctx);
};
#endif
#endif
