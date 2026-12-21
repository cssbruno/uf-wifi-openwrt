// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C GTC allocation CAM, downstream GEM CAM and stream tables.
 * A controller must own the whole transaction, with queues stopped.
 * No reset, clock, laser, grant, or switch-port control is available here.
 */
#include <linux/regmap.h>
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

static bool valid(const struct uf_table_lease *lease, const struct uf_pon_service *s)
{
	return lease && !IS_ERR_OR_NULL(lease->map) && s && s->epoch && s->revision &&
	       s->generation && s->onu_id <= 253 && s->alloc <= ID_MASK &&
	       (s->alloc >= 256 || s->alloc == s->onu_id) && s->gem <= ID_MASK &&
	       s->rx_sid <= UF_MAX_SID && s->tx_sid <= UF_MAX_SID &&
	       lease->tcont_slot < 32 &&
	       ((lease->traffic == UF_TRAFFIC_OMCI && s->alloc == s->onu_id && s->rx_sid == s->tx_sid) ||
		(lease->traffic & ~0x11U) == 2);
}

/* Low request level, optional 12-bit operand, then one rising edge.
 * Completion is bounded. Never retry a request after a bus error.
 */
static int cam(struct regmap *map, unsigned int reg, unsigned int slot,
	       unsigned int op, unsigned int id, bool present)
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
	if (!present)
		return (status & HIT) ? -EBUSY : 0;
	if (!(status & HIT))
		return -ENOENT;
	err = regmap_read(map, reg + 12, &result);
	if (err)
		return err;
	return result != ~0U && (result & ID_MASK) == id ? 0 : -ESTALE;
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

/* The scheduler owns the global PON_OMCI_CFG selector. Never rewrite
 * it to accommodate an inbound frame. The direct attributes can be
 * sampled while the data CAM is in use without launching a CAM command.
 */
int uf_tables_management(struct regmap *map, unsigned int sid, unsigned int gem)
{
	int err;

	if (IS_ERR_OR_NULL(map) || sid > UF_MAX_SID || gem > ID_MASK)
		return -EINVAL;
	err = verify_field(map, UF_OMCI_SELECTOR, UF_MAX_SID, sid);
	if (!err)
		err = verify_field(map, RX_ATTR + 4 * sid, 31, UF_TRAFFIC_OMCI);
	if (!err)
		err = verify_field(map, TX_GEM + 4 * sid, ID_MASK, gem);
	return err;
}

static int verify(struct regmap *map, const struct uf_table_lease *l,
		  const struct uf_pon_service *s, bool active)
{
	int err;

	/* The implicit allocation is shared with management. Its CAM
	 * entry must already exist, even before and after data service.
	 */
	err = cam(map, ALLOC_CAM, l->tcont_slot, CAM_READ, s->alloc,
		  active || s->alloc == s->onu_id);
	if (!err)
		err = cam(map, PORT_CAM, s->rx_sid, CAM_READ, s->gem, active);
	if (!err && active)
		err = verify_field(map, RX_ATTR + 4 * s->rx_sid, 31, l->traffic);
	if (!err && active)
		err = verify_field(map, TX_GEM + 4 * s->tx_sid, ID_MASK, s->gem);
	return err;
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
	if (!err && s->alloc != s->onu_id)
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
	if (!err && s->alloc != s->onu_id)
		err = cam(map, ALLOC_CAM, l->tcont_slot, CAM_CLEAR, 0, false);
	return err ? err : verify(map, l, s, false);
}
