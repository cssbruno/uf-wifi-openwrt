// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. Burst header, equalization delay and the order in
 * which both reach the MAC. The expected words are written out by hand. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "rtl9607c_mac.h"

static struct {
	unsigned int reg[32], word[32], used, ops, fail, fault, delays, first;
	int held;
} lab;

static unsigned int *cell(unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < lab.used; i++)
		if (lab.reg[i] == reg)
			return lab.word + i;
	assert(i < 32);
	lab.reg[lab.used++] = reg;
	lab.word[i] = 0x5a5a5a5a;
	return lab.word + i;
}

static int step(void)
{
	return ++lab.ops == lab.fail ? (int)lab.fault : 0;
}

static int hold(void *ctx)
{
	assert(ctx == &lab);
	return lab.held ? 0 : -EPERM;
}

static int read_word(void *ctx, unsigned int reg, unsigned int *value)
{
	int err = step();

	assert(ctx == &lab);
	*value = *cell(reg);
	if (err == 2)
		*value ^= 0xffffffff;
	return err == 2 ? 0 : err;
}

static int update_word(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	int err = step();

	assert(ctx == &lab && lab.held && !(value & ~mask));
	if (!lab.first)
		lab.first = reg;
	/* The delay is the last word, after the whole header. */
	assert(!lab.delays);
	lab.delays += reg == UF_EQ_DELAY;
	if (err)
		return err == 2 ? 0 : err;
	*cell(reg) = (*cell(reg) & ~mask) | value;
	return 0;
}

static const struct uf_mac_ops ops = { .read = read_word, .update = update_word, .hold = hold };

static void fresh(void)
{
	memset(&lab, 0, sizeof(lab));
	lab.held = 1;
}

static const struct uf_activation standby = { .phase = UF_STANDBY },
	serial = { .phase = UF_SERIAL, .overhead = { 32, 0, 0, 0xaa, 0xab, 0x59, 0x83 },
		   .extended = 1, .preamble_before = 50, .preamble_after = 18, .pre_delay = 7 };

static void check_header(void)
{
	static const struct {
		struct uf_activation a;
		unsigned int setup;
		unsigned char byte[12];
	} c[] = {
		/* 4 guard bytes, 50 of preamble, 3 of delimiter. */
		{ { .phase = UF_SERIAL, .overhead = { 32, 0, 0, 0xaa, 0xab, 0x59, 0x83 },
		    .extended = 1, .preamble_before = 50, .preamble_after = 18 }, 0x839,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xab, 0x59, 0x83 } },
		/* The same OLT once the ONU is in operation: 4 + 18 + 3. */
		{ { .phase = UF_OPERATION, .overhead = { 32, 0, 0, 0xaa, 0xab, 0x59, 0x83 },
		    .extended = 1, .preamble_before = 50, .preamble_after = 18 }, 0x819,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xaa, 0xab, 0x59, 0x83 } },
		/* Default overhead. The type 1 and type 2 octets precede type 3. */
		{ { .phase = UF_SERIAL, .overhead = { 32, 8, 8, 0x96, 1, 2, 3 } }, 0x80c,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0, 0x96, 0x96, 0x96, 1, 2, 3 } },
		/* Six ones, three zeros, then the first 35 bits of repeated 0xd2. */
		{ { .phase = UF_RANGING, .overhead = { 28, 6, 3, 0xd2, 1, 2, 3 } }, 0x80c,
		  { 0xaa, 0xaa, 0xaa, 0xaf, 0xc6, 0x96, 0x96, 0x96, 0x96, 1, 2, 3 } },
		/* An explicit zero type 3 length is different from no extension. */
		{ { .phase = UF_SERIAL, .overhead = { 32, 8, 8, 0x96, 1, 2, 3 },
		    .extended = 1 }, 0x509,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0, 1, 2, 3 } },
		{ { .phase = UF_OPERATION, .overhead = { 32, 10, 6, 0x81, 1, 2, 3 },
		    .extended = 1, .preamble_before = 50, .preamble_after = 0 }, 0x509,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0xc0, 1, 2, 3 } },
		/* The non-repeating part fills all eight available bytes. */
		{ { .phase = UF_SERIAL, .overhead = { 32, 15, 17, 0x81, 1, 2, 3 },
		    .extended = 1, .preamble_before = 117, .preamble_after = 0 }, 0x880,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0xfe, 0, 0, 0x81, 1, 2, 3 } },
		/* A longer prefix fits if the repeated bytes really are identical. */
		{ { .phase = UF_RANGING, .overhead = { 32, 40, 0, 0xff, 1, 2, 3 },
		    .extended = 1, .preamble_before = 5 }, 0x811,
		  { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0xff, 0xff, 0xff, 0xff, 1, 2, 3 } },
	};
	struct uf_mac_burst b;
	unsigned int i;

	for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		assert(!uf_mac_header(&c[i].a, &b));
		if (b.setup != c[i].setup || b.bytes != (c[i].setup >> 8) + 4 ||
		    memcmp(b.byte, c[i].byte, 12)) {
			printf("header %u: setup 0x%x, %u bytes\n", i, b.setup, b.bytes);
			assert(0);
		}
	}
}

static void check_refused_headers(void)
{
	static const struct uf_activation invalid[] = {
		{ .phase = UF_SERIAL, .overhead = { 33 } },
		{ .phase = UF_SERIAL, .overhead = { 32, 0, 41 } },
		{ .phase = UF_OPERATION, .overhead = { 32, 0, 7 }, .extended = 1,
		  .preamble_before = 1, .preamble_after = 1 },
		{ .phase = UF_SERIAL, .overhead = { 32 }, .extended = 1, .preamble_before = 5 },
		{ .phase = UF_SERIAL, .overhead = { 32, 15, 17 }, .extended = 1,
		  .preamble_before = 118, .preamble_after = 1 },
		{ .phase = UF_RANGING, .overhead = { 32 }, .extended = 1,
		  .preamble_before = 50, .preamble_after = 255 },
		/* Only O5 would need the impossible change after the ninth byte. */
		{ .phase = UF_SERIAL, .overhead = { 32, 40, 0, 0x55 }, .extended = 1,
		  .preamble_before = 0, .preamble_after = 1 },
	};
	struct uf_mac_burst b, empty = {0};
	unsigned int i;

	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		fresh();
		memset(&b, 0xff, sizeof(b));
		assert(uf_mac_header(&invalid[i], &b) == -ERANGE && !memcmp(&b, &empty, sizeof(b)));
		assert(uf_mac_timing(&lab, &ops, &standby, &invalid[i]) == -ERANGE);
		assert(uf_mac_timing(&lab, &ops, &invalid[i], &serial) == -ERANGE);
		assert(!lab.ops && !lab.used && !lab.first);
	}
}

static void check_delay(void)
{
	static const struct { struct uf_activation a; unsigned int word; } c[] = {
		{ { .phase = UF_SERIAL, .pre_delay = 7 }, 0x00009800 },
		{ { .phase = UF_RANGING, .pre_delay = 7, .eqd_bits = 99 }, 0x00009800 },
		{ { .phase = UF_OPERATION, .pre_delay = 7, .eqd_bits = 0x12345 }, 0x0001b445 },
		{ { .phase = UF_OPERATION, .pre_delay = ~0U, .eqd_bits = 0x12345 }, 0x0001b445 },
		{ { .phase = UF_OPERATION, .eqd_bits = 0 }, 0x00009100 },
		/* One frame of 155520 bits is carried over, less the 37120. */
		{ { .phase = UF_OPERATION, .eqd_bits = 118399 }, 0x00025f7f },
		{ { .phase = UF_OPERATION, .eqd_bits = 118400 }, 0x01000000 },
		{ { .phase = UF_SERIAL, .pre_delay = 4714 }, 0x07025e80 },
		{ { .phase = UF_RANGING, .pre_delay = 4714 }, 0x07025e80 },
		{ { .phase = UF_OPERATION, .eqd_bits = 1207039 }, 0x07025f7f },
	};
	static const struct uf_activation invalid[] = {
		{ .phase = UF_SERIAL, .pre_delay = 4715 },
		{ .phase = UF_RANGING, .pre_delay = 65535 },
		{ .phase = UF_SERIAL, .pre_delay = 1U << 24 },
		{ .phase = UF_RANGING, .pre_delay = (1U << 24) + 4714 },
		{ .phase = UF_OPERATION, .eqd_bits = 1207040 },
		{ .phase = UF_OPERATION, .eqd_bits = ~0U - 37119 },
		{ .phase = UF_OPERATION, .eqd_bits = ~0U },
	};
	unsigned int i, word;

	for (i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
		assert(!uf_mac_delay(&c[i].a, &word));
		if (word != c[i].word) {
			printf("delay %u: 0x%08x\n", i, word);
			assert(0);
		}
	}
	for (i = 0; i < sizeof(invalid) / sizeof(invalid[0]); i++) {
		fresh();
		word = 77;
		assert(uf_mac_delay(&invalid[i], &word) == -ERANGE && word == 77);
		assert(uf_mac_timing(&lab, &ops, &standby, &invalid[i]) == -ERANGE && !lab.ops);
	}
}

static void check_order(void)
{
	struct uf_activation ranged = serial, moved;
	unsigned int ops_first, i, refused = 0;
	static const int faults[] = { -EIO, 1, 2 };

	fresh();
	assert(!uf_mac_timing(&lab, &ops, &standby, &serial));
	assert(lab.first == UF_BURST_BYTE(0) && lab.delays == 1 && lab.used == 14);
	for (i = 0; i < 12; i++) {
		static const unsigned char delimiter[] = { 0xab, 0x59, 0x83 };

		assert(lab.reg[i] == 0x705080 + 4 * i);
		assert((lab.word[i] & 0xff) == (i < 9 ? 0xaa : delimiter[i - 9]));
	}
	assert(*cell(UF_BURST_SETUP) == 0x5a5a5839 && *cell(UF_EQ_DELAY) == 0x58589800);
	ops_first = lab.ops;
	/* O4 sends the header of O3 after the same delay. */
	ranged.phase = UF_RANGING;
	fresh();
	assert(!uf_mac_timing(&lab, &ops, &serial, &ranged) && !lab.used && !lab.ops);
	/* O5 changes the header. A later Ranging_Time changes the delay only. */
	ranged.phase = UF_OPERATION;
	ranged.eqd_bits = 0x12345;
	fresh();
	assert(!uf_mac_timing(&lab, &ops, &serial, &ranged) && lab.used == 2);
	assert(lab.first == UF_BURST_SETUP && lab.delays == 1 && (*cell(UF_BURST_SETUP) & 0xfff) == 0x819);
	moved = ranged;
	moved.eqd_bits++;
	fresh();
	assert(!uf_mac_timing(&lab, &ops, &ranged, &moved));
	assert(lab.used == 1 && lab.ops == 2 && (*cell(UF_EQ_DELAY) & 0x3ffff) == 0x1b446);
	/* Without the block, or outside a registration, nothing is written. */
	fresh();
	lab.held = 0;
	assert(uf_mac_timing(&lab, &ops, &standby, &serial) == -EPERM && !lab.ops);
	fresh();
	assert(uf_mac_timing(&lab, &ops, &serial, &standby) == -EPROTO && !lab.ops);
	for (i = 0; i < 3 * ops_first; i++) {
		fresh();
		lab.fail = i % ops_first + 1;
		lab.fault = faults[i / ops_first];
		assert(uf_mac_timing(&lab, &ops, &standby, &serial) < 0);
		refused++;
	}
	printf("Burst timing: %u accesses per state change, 2 per new delay, %u faults refused\n",
	       ops_first, refused);
}

int main(void)
{
	check_header();
	check_refused_headers();
	check_delay();
	check_order();
	return 0;
}
