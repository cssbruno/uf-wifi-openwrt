/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RESET_WRITER_H
#define UF_RESET_WRITER_H

#include "reset_flow.h"

struct regmap;

/* No shell-facing arguments. A future board owner must provide fresh
 * interlocks, exclusive access and an independently validated timing policy.
 * observe() must fail on loss of mode or lane preparation. It must check
 * the input reference and lane lock separately, without deriving lock
 * from the mode selector, clock enables or lane poll. All times use
 * the same monotonic clock. Supply ordered absolute cutoffs for mode,
 * lane polling, assertion (including clock handoff), release and DONE.
 * The overall deadline caps every phase and result delivery. A new
 * poll cannot extend any deadline. wait() must respect its argument.
 */
struct uf_reset_guard {
	void *ctx;
	int (*observe)(void *ctx, struct uf_conditions *out, unsigned long long *now);
	int (*wait)(void *ctx, unsigned long long deadline);
	unsigned long long deadline;
	unsigned long long phase_end[UF_MAC_CONFIRMED - UF_WAIT_MODE];
};

/* Preserve the last side effect on error. A failed bus transaction may
 * have reached the device even when its acknowledgement was lost.
 */
enum uf_reset_effect {
	UF_UNTOUCHED,
	UF_ASSERT_UNCERTAIN,
	UF_ASSERT_SEEN,
	UF_RELEASE_UNCERTAIN,
	UF_RELEASE_SEEN,
	UF_COMPLETION_SEEN
};

/* A successful clock handoff is distinct from MAC reset completion. */
enum uf_clock_effect {
	UF_CLOCK_UNCHECKED,
	UF_CLOCK_UNCERTAIN,
	UF_CLOCK_ALREADY_CLEAR,
	UF_CLOCK_RELEASED,
	UF_CLOCK_KEPT	/* Burst gate held, 125 MHz override left selected */
};

struct uf_reset_tx {
	struct uf_flow flow;
	enum uf_reset_effect effect;
	enum uf_clock_effect clock_effect;
	unsigned int clock_expected;
	struct uf_tx_settings tx_expected;
	unsigned int tx_captured;
	unsigned long long last_time;
};

int uf_reset_mac(struct uf_reset_tx *tx, struct regmap *map,
		 const struct uf_reset_guard *guard);

/* The transmitter baseline selects one of two sequences.
 *
 * Burst override selected with value 0, both output enables clear: the state
 * recorded on the UF-WIFI. The MAC reset completed there with no change to the
 * 125 MHz override. The writer leaves that word alone, accepts an RST_DONE
 * that rose with the lane mode, requires the request to clear it, and needs
 * no lane lock. Success means an awake MAC, not a received signal. The
 * controller still requires reference and lock before starting an epoch.
 *
 * Override not selected: the bursts are not gated here, so the writer also
 * requires lane lock and hands the clock over as the factory code does.
 *
 * Override selected with value 1 is always refused.
 */

/* Controller bring-up owns a fresh transaction. Board-specific SerDes
 * preparation and timing must be supplied by the owner of the lane.
 * Only the RAM-backed test provides these hooks.
 */
struct uf_lane_ops {
	int (*prepare)(void *ctx, unsigned long long deadline);
	int (*wait_sample)(void *ctx, unsigned long long deadline);
	int (*finish)(void *ctx, unsigned long long deadline);
};

int uf_init_mac(struct uf_reset_tx *tx, struct regmap *map,
		const struct uf_reset_guard *guard, const struct uf_lane_ops *lane,
		struct uf_gtc *result);

#endif
