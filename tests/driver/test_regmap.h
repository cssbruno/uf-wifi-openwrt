/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_TEST_REGMAP_H
#define UF_TEST_REGMAP_H
#include <stdbool.h>

#ifdef __KERNEL__
#error "The RAM fixture is for userspace tests only"
#endif

/* Deliberately provide only the two Linux operations used by reset_writer.c. */
struct regmap {
	unsigned int model, version, reset;
	unsigned int reads, writes, attempted[2], masks[2], targets[2];
	unsigned int fail_read, fail_write, ignored_write, bad_read;
	unsigned int polls, complete_at, downstream;
	unsigned int lane, lane_polls, positive_at;
	unsigned int clock_word, clock_reads, clock_updates;
	unsigned int clock_failure, clock_change_at, clock_change_mask;
	unsigned int tx_force, tx_reads, tx_change_at, tx_change_mask, tx_change_reg;
	unsigned int reads_at_write[2], clock_at_write[2], tx_at_write[2];
	unsigned int clock_at_downstream;
	unsigned int missing_read, positive_read, skipped_change;
	unsigned int checks, checks_at_write[2];
	unsigned int reset_reads, reset_change_at, reset_change_mask, reset_at_write[2];
	unsigned int lane_reads, lane_change_at, lane_at_write[2];
	bool prequalified;
};

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value);
int regmap_update_bits_check(struct regmap *map, unsigned int reg,
			     unsigned int mask, unsigned int value, bool *changed);

#endif
