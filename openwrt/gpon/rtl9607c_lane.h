/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_LANE_H
#define UF_RTL9607C_LANE_H

#include "reset_writer.h"

struct uf_controller;

/* Optional prepare_lane() backend. RTNL and exclusive ownership of the
 * uncached lane regmap are required. All cutoffs and observations are
 * CLOCK_BOOTTIME nanoseconds. The board must separately verify reference,
 * lock, isolation and the electrical TX inhibit. Its hooks and regmap
 * accesses must be bounded even when their underlying bus fails.
 * Preserve tx on failure for diagnosis. Never retry the same attachment. */
int uf_lane_prepare(struct uf_controller *c, struct regmap *map,
		    struct uf_reset_tx *tx, const struct uf_reset_guard *guard,
		    const struct uf_lane_ops *ops);

#endif
