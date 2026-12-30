// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the O5 service path through the same OMCI and PLOAM fixtures
 * as the channel tests. Nothing below talks to a network or a device. */
#include <stdlib.h>
#define main channel_test_main
#include "test_channel.c"
#undef main
#include "rtl9607c_plan.h"

static struct lab onu;

/* G.988 9.3.13 and Figure A.1.2-1. Use literal octets for the three default
 * rows, independent of lab_pack() and the driver's current MIB. A Set
 * changes the untagged treatment after Get latched the 48-byte table. */
static void check_snapshot(void)
{
	unsigned char expected[48] = {
		0xe8, 0, 0, 0, 0xe8, 0, 0, 0, 0, 15, 0, 0, 0, 15, 0, 0,
		0xf8, 0, 0, 0, 0xe8, 0, 0, 0, 0, 15, 0, 0, 0, 15, 0, 0,
		0xf8, 0, 0, 0, 0xf8, 0, 0, 0, 0, 15, 0, 0, 0, 15, 0, 0
	};
	const unsigned char drop[] = {
		4, 0, 0xf8, 0, 0, 0, 0xf8, 0, 0, 0, 0xc0, 15, 0, 0, 0, 15, 0, 0
	};
	unsigned int round, offset = onu.ext ? 0 : 29;

	many_open(&onu, 600, 2);
	assert(!LAB(&onu, CREATE, 171, 1, 2, W(LAB_UNI)));
	for (round = 0; round < 3; round++) {
		assert(!LAB(&onu, GET, 171, 1, 4, 0));
		assert(uf_be32(onu.r + (onu.ext ? 7 : 3)) == sizeof(expected));
		if (!onu.ext) {
			assert(!LAB(&onu, NEXT, 171, 1, 4, 0, 0, 0));
			assert(!memcmp(onu.r + 3, expected, offset));
		}
		if (round == 1)
			assert(!lab_send(&onu, SET, 171, 1, drop, sizeof(drop)));
		assert(!LAB(&onu, NEXT, 171, 1, 4, 0, 0, !onu.ext));
		assert(onu.r[1] == 4 && !onu.r[2]);
		assert(!memcmp(onu.r + 3, expected + offset, sizeof(expected) - offset));
		if (round == 1)
			expected[40] = 0xc0;
	}
}

/* Report the data decision separately from the state of the control channel.
 * A GEM ID alone cannot establish that a frame on this VLAN would pass. */
static void observe(const char *step)
{
	const struct uf_channel *ch = &onu.b.ch;
	const struct uf_path *path = &ch->path;
	unsigned int vid = ch->profile.service_vid;
	struct uf_data_plan plan = { .vlans = { .count = 1, .vid = { vid } } };
	struct uf_service_vlans admitted;
	int ready = uf_path_ready(&ch->assignments, onu.b.a.id, path);
	int allowed = ready && !uf_plan_vlans(&plan, path, &admitted) &&
		      uf_vlan_permitted(&admitted, vid);

	assert(onu.b.a.phase == UF_OPERATION && ch->operational && !ch->fault);
	printf("%s %u %u %u %u %u %u %u %u %u %u\n", step, onu.b.a.phase,
	       ch->assignments.configured, path->gem, path->alloc, path->assigned,
	       ready, allowed, allowed ? uf_vlan_priority(&admitted, vid) : 0,
	       ch->mib.sync, onu.sent);
}

static void run_profile(unsigned int requested, unsigned int offered, unsigned int pcp, int reverse)
{
	/* The fictional OLT maps priorities 0..3 and 4..7 to different GEMs. */
	unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x31, 0x31, 0x31, 0x31 };
	unsigned int selected, step;
	struct lab_rule row = { 15, 4096, 8, offered, 0, 0, 1, 15, pcp, offered, 0 };

	if (reverse)
		for (step = 0; step < 8; step++)
			map[step] ^= 1;
	selected = map[pcp] - 0x30;
	many_open(&onu, requested, 2);
	observe("o5");
	many_base(&onu);
	for (step = 0; step < MANY_STEPS; step++) {
		if (step == 3)
			assert(!lab_filter(&onu, 3, 0x10, 1, &offered));
		else
			assert(!many_step(&onu, 0, step));
	}
	assert(!many_step(&onu, 1, 0));
	assert(!LAB(&onu, CREATE, 266, 0x31, W(MANY_CTP(1)), 5, W(0x40), W(0), W(5)));
	if (!pcp && offered == requested) {
		/* Copy the implicit PCP 0 before the OLT writes it explicitly.
		 * G.988 9.3.10: the sole target of PCP 5 cannot take PCP 0. */
		unsigned int sparse[] = { 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, map[5], 0xffff, 0xffff };

		row.add = 8;
		assert(!lab_rule(&onu, 2, &row));
		assert(!many_map(&onu, 0x40, sparse));
		many_closed(&onu);
		sparse[0] = map[0];
		assert(!many_map(&onu, 0x40, sparse));
		assert(onu.b.ch.path.gem == MANY_GEM(selected) &&
		       uf_path_ready(&onu.b.ch.assignments, onu.b.a.id, &onu.b.ch.path));
		row.add = pcp;
	}
	assert(!many_map(&onu, 0x40, map));
	assert(!lab_rule(&onu, 2, &row));
	observe("service");
	if (offered != requested)
		return;

	/* An ANI rule that copies the filter value, then a conflicting rule. */
	assert(!many_drop(&onu, 171, 1) && !LAB(&onu, CREATE, 171, 9, 0, W(3)));
	row.add = 8;
	assert(!lab_rule(&onu, 9, &row));
	observe("copy");
	row.vid = offered == 1 ? 2 : 1;
	assert(!lab_rule(&onu, 9, &row));
	observe("rewrite");
	row.vid = offered;
	assert(!lab_rule(&onu, 9, &row));
	observe("restored");

	map[pcp] = 0xffff;
	assert(!many_map(&onu, 0x40, map));
	observe("unmapped");
	map[pcp] = 0x30 + selected;
	assert(!many_map(&onu, 0x40, map));
	observe("mapped");

	many_alloc(&onu, MANY_ALLOC(1 - selected), 0xff);
	observe("other");
	many_alloc(&onu, MANY_ALLOC(selected), 0xff);
	observe("withdrawn");
	many_alloc(&onu, MANY_ALLOC(selected), 1);
	observe("returned");
}

static unsigned int decimal(const char *arg, unsigned int min, unsigned int max)
{
	char *end;
	unsigned long n = strtoul(arg, &end, 10);

	if (!*arg || *end || n < min || n > max)
		exit(2);
	return n;
}

int main(int argc, char **argv)
{
	if (argc != 6)
		return 2;
	onu.ext = decimal(argv[4], 0, 1);
	check_snapshot();
	run_profile(decimal(argv[1], 1, 4083), decimal(argv[2], 1, 4083), decimal(argv[3], 0, 7),
		    decimal(argv[5], 0, 1));
	return 0;
}
