// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C GTC allocation CAM, downstream GEM CAM and stream tables.
 * A controller must own the whole transaction, with queues stopped.
 * Switch isolation changes are limited to the CPU and PON pair.
 * DSA owns the LAN membership of every VLAN, including during recovery.
 */
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_data.h"

#define ALLOC_CAM 0x7010c0U
#define PORT_CAM  0x701100U
#define RX_ATTR   0x701400U
#define TX_GEM    0x706400U
#define CAM_WRITE 1U
#define CAM_READ  2U
#define CAM_CLEAR 3U
#define REQUEST   0x8000U
#define COMPLETE  0x4000U
#define HIT       0x2000U
#define ID_MASK   0xfffU
#define UF_ALLOC_SLOTS 32U

/* Pinned rtl960x_dsa.c, rtl960x_port_set_isolation(). The UF-WIFI tree
 * has user ports 0..3 and CPU port 9. Bits 11..28 cover extension ports.
 * Never change learning, PVID, STP, bridge membership or flooding. */
#define UF_ISO(port) (0x27000U + 4U * (port))
#define UF_CPU_PORT 9
#define UF_LAN_MASK GENMASK(3, 0)

/* Pinned rtl960x_vlan.c. KEEP preserves the incoming tag even on VID 0.
 * The standalone VLAN always has the CPU. Regular VLANs with no other
 * member need a CPU bit and IVL only for the lifetime of the grant. */
#define UF_VLAN_PON BIT(UF_PON_PORT)
#define UF_VLAN_UNTAG BIT(11 + UF_PON_PORT)
#define UF_VLAN_IVL BIT(25)
#define UF_VLAN_ROWS 4096U
#define UF_VLAN_BATCH 32U

/* These settings belong to the qualified switch owner. Do not change
 * PVID, global filtering or tag handling to make a failed check pass. */
static int vlan_ports(struct uf_vlan_bank *b)
{
	static const struct { u32 reg, mask, expected; } checks[] = {
		{ 0x13008, BIT(0), BIT(0) },            /* global filtering */
		{ 0x13004, UF_VLAN_PON, UF_VLAN_PON }, /* PON ingress */
		{ 0x13014, GENMASK(23, 12), 0 },        /* PON PVID */
		{ 0x2a014, ~0U, 1 },                   /* PON KEEP */
		{ 0x2a024, ~0U, 1 },                   /* CPU KEEP */
	};
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(checks); i++) {
		u32 value;
		int err = regmap_read(b->map, checks[i].reg, &value);

		if (err)
			return err;
		if (value == ~0U || (value & checks[i].mask) != checks[i].expected)
			return -EACCES;
	}
	return 0;
}

/* Zero can be an empty VLAN. Fail closed on an incomplete hardware
 * or DSA shadow read, including readback after a lost write completion. */
static int vlan_read(struct uf_vlan_bank *b, u16 vid, u32 *word, u32 *lan)
{
	int err;

	*word = ~0U;
	if (lan)
		*lan = ~0U;
	err = b->read(b->ctx, vid, word, lan);
	if (err < 0)
		return err;
	return err || *word == ~0U || (lan && *lan == ~0U) ? -EIO : 0;
}

static int vlan_scan(struct uf_vlan_bank *b, unsigned int count)
{
	while (count--) {
		u16 vid = b->cursor;
		bool claimed = b->generation && uf_vlan_permitted(&b->grant, vid);
		u32 word;
		int err = vlan_read(b, vid, &word, NULL);

		if (err)
			return err;
		if ((word & (UF_VLAN_PON | UF_VLAN_UNTAG)) != (claimed ? UF_VLAN_PON : 0))
			return -EACCES;
		b->cursor = (vid + 1) % UF_VLAN_ROWS;
	}
	return 0;
}

/* Check the entire table before power-up and after the inhibited reset.
 * A powered scan must recheck interlocks between bounded groups of rows. */
int uf_vlan_preflight_guarded(struct uf_vlan_bank *b, int (*check_interlock)(void *), void *ctx)
{
	unsigned int left = UF_VLAN_ROWS;
	int err;

	ASSERT_RTNL();
	if (b->blocked || b->generation)
		return -EBUSY;
	if (IS_ERR_OR_NULL(b->map) || !b->read || !b->write)
		return -EOPNOTSUPP;
	b->cursor = 0;
	err = vlan_ports(b);
	while (!err && left) {
		unsigned int count = min(left, UF_VLAN_BATCH);

		if (check_interlock)
			err = check_interlock(ctx);
		if (!err)
			err = vlan_scan(b, count);
		left -= count;
	}
	if (!err && check_interlock)
		err = check_interlock(ctx);
	return err;
}

int uf_vlan_preflight(struct uf_vlan_bank *b)
{
	return uf_vlan_preflight_guarded(b, NULL, NULL);
}

int uf_vlan_audit(struct uf_vlan_bank *b)
{
	int err;

	ASSERT_RTNL();
	if (b->blocked)
		return -EIO;
	err = vlan_ports(b);
	return err ?: vlan_scan(b, UF_VLAN_BATCH);
}

static int vlan_sample(struct uf_vlan_bank *b, u16 vid, u32 *actual, u32 *off, u32 *on)
{
	const u32 cpu = BIT(UF_CPU_PORT);
	u32 member, untag;
	int err = vlan_read(b, vid, actual, off);

	if (err)
		return err;
	member = *off & GENMASK(10, 0);
	untag = (*off >> 11) & GENMASK(10, 0);
	if ((member & ~(UF_LAN_MASK | cpu)) || (untag & ~member) ||
	    (*off && !(member & cpu)))
		return -EACCES;
	if (vid) {
		if (*off && (*off != (member | (untag << 11) | UF_VLAN_IVL) ||
			     !(member & UF_LAN_MASK) || (untag & cpu)))
			return -EACCES;
		*on = *off | cpu | UF_VLAN_IVL | UF_VLAN_PON;
	} else {
		if (!(member & cpu) || untag != member || *off != (member | (untag << 11)))
			return -EACCES;
		*on = *off | UF_VLAN_PON;
	}
	return 0;
}

static u16 vlan_index(const struct uf_service_vlans *v, unsigned int i)
{
	return i < v->count ? v->vid[i] : 0;
}

static int vlan_check(struct uf_vlan_bank *b, const struct uf_service_vlans *v, bool active)
{
	unsigned int i;
	int err = vlan_ports(b);

	for (i = 0; !err && i < v->count + v->native; i++) {
		u32 actual, off, on;

		err = vlan_sample(b, vlan_index(v, i), &actual, &off, &on);
		if (!err && actual != (active ? on : off))
			err = -ESTALE;
	}
	return err;
}

/* A write may take effect even if its completion was lost. Re-read the
 * attempted rows in reverse order. A changed owner must not be overwritten.
 * Keep removing the remaining rows even when one cannot be reconciled. */
static int vlan_unwind(struct uf_vlan_bank *b, const struct uf_service_vlans *v,
		       unsigned int attempted)
{
	int failure = 0;

	while (attempted) {
		u16 vid = vlan_index(v, --attempted);
		u32 actual, off, on;
		int err = vlan_sample(b, vid, &actual, &off, &on);

		if (!err && actual == on) {
			int write = b->write(b->ctx, vid, off);

			err = vlan_read(b, vid, &actual, NULL);
			if (!err && actual != off)
				err = write < 0 ? write : -EIO;
		} else if (!err && actual != off) {
			err = -ESTALE;
		}
		if (err && !failure)
			failure = err;
	}
	if (failure)
		b->blocked = true;
	return failure;
}

int uf_vlan_install(struct uf_vlan_bank *b, const struct uf_pon_service *s)
{
	const struct uf_service_vlans *v = &s->vlans;
	unsigned int attempted = 0;
	int err;

	ASSERT_RTNL();
	if (b->blocked || b->generation)
		return -EBUSY;
	if (!s->generation || !uf_vlans_valid(v))
		return -EINVAL;
	err = vlan_check(b, v, false);
	while (!err && attempted < v->count + v->native) {
		u16 vid = vlan_index(v, attempted);
		u32 actual, off, on;

		err = vlan_sample(b, vid, &actual, &off, &on);
		if (!err && actual != off)
			err = -ESTALE;
		if (err)
			break;
		attempted++;
		err = b->write(b->ctx, vid, on);
		if (err > 0)
			err = -EIO;
		if (!err)
			err = vlan_read(b, vid, &actual, NULL);
		if (!err && actual != on)
			err = -EIO;
	}
	if (!err)
		err = vlan_check(b, v, true);
	if (err)
		return vlan_unwind(b, v, attempted) ?: err;
	b->grant = *v;
	b->generation = s->generation;
	return 0;
}

int uf_vlan_verify(struct uf_vlan_bank *b, const struct uf_pon_service *s)
{
	ASSERT_RTNL();
	if (b->blocked || !b->generation || b->generation != s->generation ||
	    !uf_vlans_equal(&b->grant, &s->vlans))
		return -ESTALE;
	return vlan_check(b, &b->grant, true);
}

int uf_vlan_remove(struct uf_vlan_bank *b, const struct uf_pon_service *s)
{
	int err;

	ASSERT_RTNL();
	if (!b->generation || b->generation != s->generation ||
	    !uf_vlans_equal(&b->grant, &s->vlans))
		return -ESTALE;
	b->generation = 0;
	err = vlan_unwind(b, &b->grant, b->grant.count + b->grant.native);
	b->grant = (struct uf_service_vlans){};
	return err;
}

int uf_switch_check(struct regmap *map, bool active)
{
	unsigned int port, mask;
	int err;

	ASSERT_RTNL();
	for (port = 0; port < 11; port++) {
		err = regmap_read(map, UF_ISO(port), &mask);
		if (err || mask == ~0U)
			return err ?: -EIO;
		mask &= GENMASK(28, 0);
		if (port == UF_PON_PORT) {
			if (mask != (active ? BIT(UF_CPU_PORT) : 0))
				return -EACCES;
		} else if (port == UF_CPU_PORT) {
			if (mask != (UF_LAN_MASK | (active ? BIT(UF_PON_PORT) : 0)))
				return -EACCES;
		} else if (mask & BIT(UF_PON_PORT)) {
			return -EACCES;
		}
	}
	return 0;
}

int uf_switch_close(struct regmap *map, struct uf_switch_path *path)
{
	int tx, rx, err;

	ASSERT_RTNL();
	if (!path->owned)
		return 0;
	/* Attempt both directions even on a bus error. A lost completion
	 * must not allow a subsequent open until closure is confirmed. */
	tx = regmap_clear_bits(map, UF_ISO(UF_CPU_PORT), BIT(UF_PON_PORT));
	rx = regmap_clear_bits(map, UF_ISO(UF_PON_PORT), BIT(UF_CPU_PORT));
	err = uf_switch_check(map, false);
	if (!err)
		path->owned = false;
	return tx ?: rx ?: err;
}

int uf_switch_open(struct regmap *map, struct uf_switch_path *path)
{
	int err;

	ASSERT_RTNL();
	if (path->owned)
		return -EBUSY;
	err = uf_switch_check(map, false);
	if (err)
		return err;
	path->owned = true;
	err = regmap_set_bits(map, UF_ISO(UF_PON_PORT), BIT(UF_CPU_PORT));
	if (!err)
		err = regmap_set_bits(map, UF_ISO(UF_CPU_PORT), BIT(UF_PON_PORT));
	if (!err)
		err = uf_switch_check(map, true);
	if (err && uf_switch_close(map, path))
		return -EIO;
	return err;
}

static bool valid(const struct uf_table_lease *lease, const struct uf_pon_service *s)
{
	return lease && !IS_ERR_OR_NULL(lease->map) && s && s->epoch && s->revision &&
	       s->generation && s->onu_id <= 253 && s->alloc <= ID_MASK &&
	       (s->alloc >= 256 || s->alloc == s->onu_id) && s->gem <= ID_MASK &&
	       s->rx_sid <= UF_MAX_SID && s->tx_sid <= UF_MAX_SID &&
	       lease->tcont_slot < 32 &&
	       (((lease->traffic & ~UF_TRAFFIC_DECRYPT) == UF_TRAFFIC_OMCI && s->alloc == s->onu_id && s->rx_sid == s->tx_sid) ||
		(lease->traffic & ~0x11U) == 2);
}

/* Low request level, optional 12-bit operand, then one rising edge.
 * Completion is bounded. Never retry a request after a bus error.
 */
static int cam_access(struct regmap *map, unsigned int reg, unsigned int slot,
		      unsigned int op, unsigned int id, bool present, bool *hit)
{
	unsigned int cmd = (op << 8) | slot, status, result;
	int err;

	err = regmap_write(map, reg, cmd);
	if (!err && op == CAM_WRITE)
		err = regmap_update_bits(map, reg + 4, ID_MASK, id);
	if (!err)
		err = regmap_write(map, reg, cmd | REQUEST);
	if (err)
		return err;
	err = regmap_read_poll_timeout(map, reg, status,
				       (status & COMPLETE) || status == ~0U, 5, 10000);
	if (err)
		return err;
	if (status == ~0U || (status & 0x37f) != cmd)
		return -EIO;
	if (op != CAM_READ)
		return 0;
	if (hit) {
		*hit = !!(status & HIT);
		return 0;
	}
	if (!present)
		return (status & HIT) ? -EBUSY : 0;
	if (!(status & HIT))
		return -ENOENT;
	err = regmap_read(map, reg + 12, &result);
	if (err)
		return err;
	return result != ~0U && (result & ID_MASK) == id ? 0 : -ESTALE;
}

static int cam(struct regmap *map, unsigned int reg, unsigned int slot,
	       unsigned int op, unsigned int id, bool present)
{
	return cam_access(map, reg, slot, op, id, present, NULL);
}

static int verify_field(struct regmap *map, unsigned int reg, unsigned int mask,
			unsigned int expected)
{
	unsigned int value;
	int err = regmap_read(map, reg, &value);

	if (err)
		return err;
	return value != ~0U && (value & mask) == expected ? 0 : -ESTALE;
}

static int cam_empty(struct regmap *map, unsigned int reg, unsigned int slot)
{
	bool hit;
	int err = cam_access(map, reg, slot, CAM_READ, 0, false, &hit);

	if (err || !hit)
		return err;
	err = cam(map, reg, slot, CAM_CLEAR, 0, false);
	return err ?: cam(map, reg, slot, CAM_READ, 0, false);
}

int uf_tables_alloc(struct regmap *map, unsigned int slot, unsigned int alloc)
{
	int err;

	ASSERT_RTNL();
	if (IS_ERR_OR_NULL(map) || slot >= UF_ALLOC_SLOTS || alloc >= ID_MASK)
		return -EINVAL;
	err = cam(map, ALLOC_CAM, slot, CAM_READ, alloc, true);
	if (!err)
		return 0;
	if (err != -ENOENT && err != -ESTALE)
		return err;
	err = cam_empty(map, ALLOC_CAM, slot);
	if (!err)
		err = cam(map, ALLOC_CAM, slot, CAM_WRITE, alloc, false);
	return err ?: cam(map, ALLOC_CAM, slot, CAM_READ, alloc, true);
}

int uf_tables_unalloc(struct regmap *map, unsigned int slot)
{
	ASSERT_RTNL();
	if (IS_ERR_OR_NULL(map) || slot >= UF_ALLOC_SLOTS)
		return -EINVAL;
	return cam_empty(map, ALLOC_CAM, slot);
}

int uf_tables_clear(struct regmap *map, int (*check)(void *), void *ctx)
{
	unsigned int slot;
	int err = 0;

	ASSERT_RTNL();
	for (slot = 0; !err && slot <= UF_MAX_SID; slot++) {
		if (!(slot % 16))
			err = check(ctx);
		if (!err && slot < UF_ALLOC_SLOTS)
			err = cam_empty(map, ALLOC_CAM, slot);
		if (!err)
			err = cam_empty(map, PORT_CAM, slot);
	}
	return err ?: check(ctx);
}

/* The scheduler owns the global PON_OMCI_CFG selector. Never rewrite
 * it to accommodate an inbound frame. The direct attributes can be
 * sampled while the data CAM is in use without launching a CAM command.
 */
int uf_tables_management(struct regmap *map, unsigned int sid, unsigned int gem,
			 unsigned int traffic)
{
	int err;

	if (IS_ERR_OR_NULL(map) || sid > UF_MAX_SID || gem > ID_MASK ||
	    (traffic & ~UF_TRAFFIC_DECRYPT) != UF_TRAFFIC_OMCI)
		return -EINVAL;
	err = verify_field(map, UF_OMCI_SELECTOR, UF_MAX_SID, sid);
	if (!err)
		err = verify_field(map, RX_ATTR + 4 * sid, 31, traffic);
	if (!err)
		err = verify_field(map, TX_GEM + 4 * sid, ID_MASK, gem);
	return err;
}

int uf_tables_decrypt(struct regmap *map, unsigned int sid, unsigned int gem,
		      unsigned int from, unsigned int to)
{
	int err = uf_tables_management(map, sid, gem, from);

	if (err || from == to)
		return err;
	if ((to & ~UF_TRAFFIC_DECRYPT) != UF_TRAFFIC_OMCI)
		return -EINVAL;
	err = regmap_update_bits(map, RX_ATTR + 4 * sid, 31, to);
	return err ? err : uf_tables_management(map, sid, gem, to);
}

static int verify_direct(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	int err;

	err = verify_field(l->map, RX_ATTR + 4 * s->rx_sid, 31, l->traffic);
	if (!err)
		err = verify_field(l->map, TX_GEM + 4 * s->tx_sid, ID_MASK, s->gem);
	return err;
}

/* Only the direct words may be sampled after publication. The two
 * directions usually use different stream indices. */
int uf_tables_data(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	if (!valid(l, s) || (l->traffic & UF_TRAFFIC_OMCI))
		return -EINVAL;
	return verify_direct(l, s);
}

static bool kept(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	return l->planned || s->alloc == s->onu_id;
}

static int verify(struct regmap *map, const struct uf_table_lease *l,
		  const struct uf_pon_service *s, bool active)
{
	int err;

	/* The implicit allocation is shared with management. Its CAM
	 * entry must already exist, even before and after data service.
	 * The same holds for an allocation that the plan keeps.
	 */
	err = cam(map, ALLOC_CAM, l->tcont_slot, CAM_READ, s->alloc, active || kept(l, s));
	if (!err)
		err = cam(map, PORT_CAM, s->rx_sid, CAM_READ, s->gem, active);
	if (!err && active)
		err = verify_direct(l, s);
	return err;
}

int uf_tables_gated(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	ASSERT_RTNL();
	if (!valid(l, s) || (l->traffic & UF_TRAFFIC_OMCI) ||
	    l->tcont_slot != s->queues.tcont_slot || l->traffic != s->queues.traffic ||
	    s->rx_sid != s->queues.rx_sid || s->tx_sid != s->queues.tx_sid)
		return -EINVAL;
	return verify(l->map, l, s, true);
}

int uf_tables_install(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	struct regmap *map;
	int err;

	if (!valid(l, s))
		return -EINVAL;
	map = l->map;
	/* Only newly reserved empty CAM slots may be used. An allocation
	 * already owned by an active OMCC must never be replaced.
	 */
	err = verify(map, l, s, false);
	if (!err && !kept(l, s))
		err = cam(map, ALLOC_CAM, l->tcont_slot, CAM_WRITE, s->alloc, false);
	if (!err)
		err = cam(map, PORT_CAM, s->rx_sid, CAM_WRITE, s->gem, false);
	if (!err)
		err = regmap_update_bits(map, RX_ATTR + 4 * s->rx_sid, 31, l->traffic);
	if (!err)
		err = regmap_update_bits(map, TX_GEM + 4 * s->tx_sid, ID_MASK, s->gem);
	return err ? err : verify(map, l, s, true);
}

int uf_tables_remove(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	struct regmap *map;
	int err;

	if (!valid(l, s))
		return -EINVAL;
	map = l->map;
	/* Never clear a reassigned slot. Direct table entries have no
	 * invalid ID. The controller keeps those SIDs masked until reuse.
	 */
	err = verify(map, l, s, true);
	if (!err)
		err = cam(map, PORT_CAM, s->rx_sid, CAM_CLEAR, 0, false);
	if (!err && !kept(l, s))
		err = cam(map, ALLOC_CAM, l->tcont_slot, CAM_CLEAR, 0, false);
	return err ? err : verify(map, l, s, false);
}
