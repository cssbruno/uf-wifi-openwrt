/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_TEST_REGMAP_H
#define UF_TEST_REGMAP_H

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
};

int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value);
int regmap_update_bits(struct regmap *map, unsigned int reg,
		       unsigned int mask, unsigned int value);

#endif
