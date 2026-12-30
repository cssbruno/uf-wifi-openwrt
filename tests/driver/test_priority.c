// SPDX-License-Identifier: GPL-2.0-only
/* 802.1p priority of the service, with the headers of the router images: the
 * owner's, the one that the OLT states, and the connection that it leads to. */
#define main channel_main
#include "test_channel.c"
#undef main
#include "rtl9607c_plan.h"

#define VID MANY_VID(0)
#define ANY 4096U
static struct lab lab;

static void open_with(unsigned int vid, unsigned int priority)
{
	many_open(&lab, vid, MANY);
	lab.b.ch.profile.service_prio = priority;
	assert(uf_inventory_valid(&lab.b.ch.profile));
	many_all(&lab);
}

/* Priority plus one of the only VLAN that is granted, as the driver gets it. */
static unsigned int granted(void)
{
	const struct uf_path *path = &lab.b.ch.path;
	const struct uf_data_plan plan = { .vlans = { .count = 1, .vid = { VID } } };
	struct uf_service_vlans v;

	assert(path->created && !uf_plan_vlans(&plan, path, &v) && v.count == 1 && v.vid[0] == VID);
	assert(uf_vlan_mark(&v, VID) == v.priority[0] && !uf_vlan_priority(&v, VID + 1));
	return uf_vlan_priority(&v, VID);
}

static struct lab_rule tagged(unsigned int from, unsigned int match, unsigned int add, unsigned int to)
{
	return (struct lab_rule){ 15, ANY, match, from, 0, 0, 1, 15, add, to, 4 };
}

/* For the virtual and for the Ethernet port. */
static void row(const struct lab_rule f) { assert(!lab_rule(&lab, 1, &f) && !lab_rule(&lab, 2, &f)); }

static void test_who_states(void)
{
	/* The table drops this VLAN, so only the owner knows its tag. */
	open_with(VID, 0);
	assert(!granted());
	open_with(VID, 5);
	assert(granted() == 6);
	/* The priority is copied, taken from the DSCP, or stated. */
	row(tagged(VID, 8, 8, VID));
	assert(granted() == 6);
	row(tagged(VID, 8, 10, VID));
	assert(granted() == 6);
	row(tagged(VID, 8, 3, VID));
	assert(granted() == 4);
	row(tagged(VID, 8, 0, VID));
	assert(granted() == 1);
	/* The usual row of an OLT that tags for the subscriber. */
	open_with(VID, 0);
	row((struct lab_rule){ 15, ANY, 15, ANY, 0, 0, 0, 15, 4, VID, 4 });
	assert(granted() == 5);
	/* The owner leaves the VLAN to the OLT. The priority is still theirs. */
	open_with(0, 5);
	many_closed(&lab);
}

/* A row for one priority counts if the service has it, and only then. */
static void test_match(void)
{
	open_with(VID, 5);
	row(tagged(VID, 3, 1, VID));
	assert(granted() == 6);
	row(tagged(VID, 5, 2, VID));
	assert(granted() == 3);
	open_with(VID, 5);
	row(tagged(ANY, 0, 1, ANY));
	assert(granted() == 6);
	row(tagged(ANY, 5, 7, ANY));
	assert(granted() == 8);
	/* The service is not in the way of the other VLANs, nor they in its. */
	open_with(VID, 5);
	assert(!many_drop(&lab, 84, 3) && !lab_filter(&lab, 3, 0x10, 2, (const unsigned int[]){ VID, 900 }));
	row(tagged(ANY, 5, 7, ANY));
	assert(granted() == 8);
	row(tagged(900, 8, 2, 900));
	assert(lab.b.ch.path.grant.count == 2 && lab.b.ch.path.grant.priority[0] == 8 &&
	       lab.b.ch.path.grant.vid[1] == 900 && lab.b.ch.path.grant.priority[1] == 3);
}

/* No VLAN filter and a table that passes everything: the owner chooses. */
static void test_open(void)
{
	const struct lab_rule all = { 15, ANY, 14, ANY, 0, 0, 0, 15, 15, 0, 0 };

	open_with(VID, 6);
	assert(!LAB(&lab, SET, 84, 3, 0x40, 0, 0x02));
	assert(!lab_rule(&lab, 2, &all) && lab.b.ch.path.handoff == UF_HANDOFF_OPEN);
	assert(granted() == 7);
	row(tagged(VID, 8, 2, VID));
	assert(lab.b.ch.path.handoff == UF_HANDOFF_OPEN && granted() == 3);
}

/* The mapper sends each priority to its own connection. */
static void test_mapper(void)
{
	const unsigned int by_bit[] = { 0x30, 0x31, 0x32, 0x33, 0x34, 0x31, 0x32, 0x33 };
	const unsigned int two[] = { 0xffff, 0x31, 0xffff, 0x33, 0xffff, 0xffff, 0xffff, 0xffff };
	const unsigned int one[] = { 0x30, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff };
	unsigned int i;

	for (i = 0; i < 8; i++) {
		open_with(VID, i);
		assert(!many_drop(&lab, 266, 0x31) && !many_drop(&lab, 266, 0x32) &&
		       !many_drop(&lab, 266, 0x33) && !many_drop(&lab, 266, 0x34));
		for (unsigned int n = 1; n < MANY; n++)
			assert(!LAB(&lab, CREATE, 266, 0x30 + n, W(MANY_CTP(n)), 5, W(0x40), W(0), W(5)));
		assert(!many_map(&lab, 0x40, by_bit));
		assert(lab.b.ch.path.gem == MANY_GEM(by_bit[i] - 0x30));
		/* What the OLT writes in the tag decides, not what the owner sends. */
		row(tagged(VID, 8, 3, VID));
		assert(lab.b.ch.path.gem == MANY_GEM(3) && granted() == 4);
		assert(!many_map(&lab, 0x40, two) && lab.b.ch.path.gem == MANY_GEM(3));
		row(tagged(VID, 8, 2, VID));
		many_closed(&lab);
		/* An explicit priority 2 cannot use the sole GEM of priority 0. */
		assert(!many_map(&lab, 0x40, one));
		many_closed(&lab);
	}
}

/* One service, two GEM ports on one mapper. Automatic and explicit VLAN
 * selection must agree, even when only a port filter names the service. */
static void test_auto_mapper(void)
{
	const unsigned int split[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x91, 0x91, 0xffff };
	struct lab *l = &lab;

	for (unsigned int ext = 0; ext < 2; ext++) {
		for (unsigned int automatic = 0; automatic < 2; automatic++) {
			l->ext = ext;
			many_open(l, automatic ? 0 : VID, MANY);
			l->b.ch.profile.service_prio = 5;
			assert(uf_inventory_valid(&l->b.ch.profile));
			many_base(l);
			for (unsigned int step = 0; step < MANY_STEPS; step++)
				assert(!many_step(l, 0, step));
			assert(!LAB(l, CREATE, 268, 0x91, W(0x91), W(0x8001), 3, W(0x8000), W(0), W(0), W(0), 0));
			assert(!LAB(l, CREATE, 266, 0x91, W(0x91), 5, W(0x40), W(0), W(5)));
			assert(!many_map(l, 0x40, split));
			assert(l->b.ch.path.gem == 0x91 && granted() == 6);
			assert(!many_drop(l, 171, 1) && !many_drop(l, 171, 2));
			assert(l->b.ch.path.gem == 0x91 && granted() == 6);
		}
	}
}

/* Two explicitly assigned T-CONTs behind a single ANI mapper. */
static void split_mapper(unsigned int vid, const unsigned int tp[8])
{
	unsigned int step;

	many_open(&lab, vid, 2);
	many_base(&lab);
	for (step = 0; step < MANY_STEPS; step++)
		assert(!many_step(&lab, 0, step));
	assert(!many_step(&lab, 1, 0));
	assert(!LAB(&lab, CREATE, 266, 0x31, W(MANY_CTP(1)), 5, W(0x40), W(0), W(5)));
	assert(!many_map(&lab, 0x40, tp));
}

static void selected(unsigned int n)
{
	const struct uf_path *path = &lab.b.ch.path;

	assert(path->gem == MANY_GEM(n) && path->tcont == 0x8001 + n && path->chosen &&
	       path->alloc == MANY_ALLOC(n) && uf_path_ready(&lab.b.ch.assignments, 42, path));
}

/* The lower VID would select GEM 0x0400, but the filters only pass VID 110. */
static void test_filtered_mapper(unsigned int vid)
{
	const unsigned int split[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule internet = { 15, ANY, 15, ANY, 0, 0, 0, 15, 5, VID, 4 };
	const struct lab_rule other = tagged(90, 8, 0, 90);
	const struct lab_rule pass = { 15, ANY, 14, ANY, 0, 0, 0, 15, 15, 0, 0 };
	unsigned char deletion[18] = { 4, 0 };
	unsigned int revision;

	split_mapper(vid, split);
	assert(!lab_rule(&lab, 2, &internet) && granted() == 6);
	selected(1);
	revision = lab.b.ch.revision;
	assert(!lab_rule(&lab, 2, &other) && granted() == 6);
	selected(1);
	lab_pack(&other, deletion + 2);
	memset(deletion + 10, 0xff, 8);
	assert(!lab_send(&lab, SET, 171, 2, deletion, sizeof(deletion)) && granted() == 6);
	selected(1);
	assert(lab.b.ch.revision == revision);
	if (vid)
		return;
	/* The UNI filter can narrow either an exact or an open ANI grant. */
	assert(!lab_rule(&lab, 2, &other) && !many_drop(&lab, 84, 3));
	many_closed(&lab);
	assert(!lab_filter(&lab, 2, 0x10, 1, (const unsigned int[]){ VID }) && granted() == 6);
	selected(1);
	assert(!lab_rule(&lab, 2, &pass) && granted() == 6);
	selected(1);
}

static void set_dscp(const unsigned char *table)
{
	unsigned char body[26] = { 0, 0x20 };

	memcpy(body + 2, table, 24);
	assert(!lab_send(&lab, SET, 130, 0x40, body, sizeof(body)));
	assert(!LAB(&lab, GET, 130, 0x40, W(0x0020)) && !memcmp(lab.r + (lab.ext ? 7 : 3), table, 24));
}

static void test_unmarked_mapper(void)
{
	const unsigned int split[] = { 0x30, 0x30, 0x30, 0x31, 0x30, 0x30, 0x30, 0x31 };
	const unsigned int one[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0xffff };
	const struct lab_rule plain = { 15, ANY, 15, ANY, 0, 0, 0, 15, 15, 0, 0 };
	unsigned char table[24];
	unsigned int i;

	split_mapper(0, split);
	assert(!LAB(&lab, SET, 84, 3, W(0x4000), 0x01) && !lab_rule(&lab, 2, &plain));
	lab_expect(&lab, UF_HANDOFF_EXACT, 1, 0, NULL);
	selected(0);
	memset(table, 0xff, sizeof(table)); /* Every DSCP maps to PCP 7. */
	set_dscp(table);
	selected(1);
	/* Change each three-bit entry in turn, including those crossing
	 * octets. PCP 3 still uses the GEM of 7. PCP 6 needs the other one. */
	for (i = 0; i < 64; i++) {
		unsigned int bit = i * 3;

		memset(table, 0xff, sizeof(table));
		table[bit / 8] ^= 0x80 >> (bit % 8);
		set_dscp(table);
		selected(1);
		table[bit / 8] ^= 0x80 >> (bit % 8);
		bit += 2;
		table[bit / 8] ^= 0x80 >> (bit % 8);
		set_dscp(table);
		many_closed(&lab);
	}
	/* Fixed mode ignores the table. A null pointer means discard. */
	assert(!LAB(&lab, SET, 130, 0x40, W(0x0050), 1, 7));
	selected(1);
	assert(!LAB(&lab, SET, 130, 0x40, W(0x0010), 0));
	selected(0);
	assert(!many_map(&lab, 0x40, one) && !LAB(&lab, SET, 130, 0x40, W(0x0010), 7));
	many_closed(&lab);
	assert(!LAB(&lab, SET, 130, 0x40, W(0x0040), 0));
	many_closed(&lab);
	memset(table, 0, sizeof(table));
	set_dscp(table);
	selected(0);
}

static void test_limits(void)
{
	struct uf_mib_profile p = many_profile;
	struct uf_service_vlans a = { .count = 2, .vid = { 5, 9 }, .priority = { 0, 8 } }, b = a;

	p.service_prio = 7;
	assert(uf_inventory_valid(&p));
	p.service_prio = 8;
	assert(!uf_inventory_valid(&p));
	p = lab_profile;
	p.service_prio = 1;
	assert(!uf_inventory_valid(&p));
	assert(uf_vlans_valid(&a) && uf_vlans_equal(&a, &b));
	uf_vid_add(&a, 7);
	uf_vid_state(&a, 7, 3);
	uf_vid_state(&a, 7, 4);
	assert(a.count == 3 && !a.priority[0] && a.priority[1] == 3 && a.priority[2] == 8);
	b.priority[0] = 1;
	b.count = 1;
	a.count = 1;
	assert(!uf_vlans_equal(&a, &b));
	b.priority[0] = 9;
	assert(!uf_vlans_valid(&b));
	b.priority[0] = UF_CLEAR_DEI | 8;
	assert(uf_vlans_valid(&b) && uf_vlan_priority(&b, 5) == 8);
	b.priority[0] = UF_CLEAR_DEI | 9;
	assert(!uf_vlans_valid(&b));
	b.priority[0] = UF_SET_DEI | 8;
	assert(uf_vlans_valid(&b) && uf_vlan_priority(&b, 5) == 8);
	b.priority[0] |= UF_CLEAR_DEI;
	assert(!uf_vlans_valid(&b));
	b.priority[0] = 0x40;
	assert(!uf_vlans_valid(&b));
	b = a;
	b.blocked_pcp = 1U << 5;
	assert(!uf_vlans_equal(&a, &b));
}

/* The step of the transmit path, on a frame that has its switch tag. */
struct sk_buff { unsigned char *data; };
struct uf_onu { struct { struct uf_service_vlans vlans; } service; };
typedef unsigned char u8;
typedef unsigned short u16;
#define ETH_ALEN 6
#define ETH_P_8021Q 0x8100
#define VLAN_VID_MASK 0xfff
#define VLAN_PRIO_MASK 0xe000
#define VLAN_PRIO_SHIFT 13
static u16 get_unaligned_be16(const u8 *p) { return p[0] << 8 | p[1]; }
static void put_unaligned_be16(unsigned int v, u8 *p) { p[0] = v >> 8; p[1] = v; }
#include "stamp_code.h"

static void test_stamp(void)
{
	static const struct uf_onu onu = { .service.vlans = { .count = 3, .vid = { 600, 100, 4083 }, .priority = { 6, 0, 1 } } };
	static const struct { u16 type, before, after; } frame[] = {
		{ 0x8100, 0x0258, 0xa258 }, { 0x8100, 0xe258, 0xa258 }, { 0x8100, 0x1258, 0xb258 },	/* The DEI bit stays */
		{ 0x8100, 0x6064, 0x6064 }, { 0x8100, 0xeff3, 0x0ff3 }, { 0x8100, 0x0007, 0x0007 },
		{ 0x8100, 0xe007, 0xe007 },
		{ 0x0800, 0x0258, 0x0258 }, { 0x88a8, 0x0258, 0x0258 },
	};
	u8 data[64], want[64];

	for (unsigned int i = 0; i < sizeof(frame) / sizeof(*frame); i++) {
		struct sk_buff skb = { data };

		memset(data, 0x5a, sizeof(data));
		put_unaligned_be16(frame[i].type, data + 12 + UF_TAG_LEN);
		memcpy(want, data, sizeof(data));
		put_unaligned_be16(frame[i].before, data + 14 + UF_TAG_LEN);
		put_unaligned_be16(frame[i].after, want + 14 + UF_TAG_LEN);
		uf_service_priority(&onu, &skb);
		assert(!memcmp(data, want, sizeof(data)));
	}
}

/* A negative input means no tag. A negative result means refusal. */
static void check_tci(int before, int after)
{
	const struct uf_path *path = &lab.b.ch.path;
	const struct uf_data_plan plan = { .vlans = { .count = 1, .vid = { VID } } };
	struct uf_onu onu = { 0 };
	struct uf_service_vlans *v = &onu.service.vlans;
	u8 frame[72] = { 0 };
	struct sk_buff skb = { frame };

	assert(!uf_plan_vlans(&plan, path, v) && !uf_tag_tx(frame + 12, 1));
	if (before >= 0) {
		uf_put16(frame + 20, ETH_P_8021Q);
		uf_put16(frame + 22, before);
		uf_put16(frame + 24, 0x0800);
	} else {
		uf_put16(frame + 20, 0x0800);
	}
	uf_service_priority(&onu, &skb);
	assert(uf_gmac_data_frame(frame, sizeof(frame), 1, v) == (after < 0 ? -EACCES : 0));
	if (after >= 0 && before >= 0)
		assert(uf_be16(frame + 22) == (unsigned int)after);
}

static void check_frame(unsigned int vid, int priority)
{
	check_tci(vid ? (int)(0xe000 | vid) : -1, priority < 0 ? -1 : (priority << 13) | (int)vid);
}

/* A mapper Set can move a Linux priority without changing the selected
 * GEM. Verify the revised grant even when the ANI filter is the only rule. */
static void test_linux_pcp(unsigned int vid)
{
	unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30 };
	const int high = (5 << 13) | VID;
	unsigned int revision;

	split_mapper(vid, map);
	selected(0);
	check_tci(high, high);
	revision = lab.b.ch.revision;
	map[5] = 0x31;
	assert(!many_map(&lab, 0x40, map) && lab.b.ch.revision > revision);
	selected(0);
	check_tci(high, -1);
	check_tci(VID, VID);
	assert(!many_drop(&lab, 171, 1) && !many_drop(&lab, 171, 2));
	selected(0);
	check_tci(high, -1);
	check_frame(VID, 7);
	map[5] = 0xffff;
	assert(!many_map(&lab, 0x40, map));
	check_tci(high, -1);
	map[5] = 0x30;
	assert(!many_map(&lab, 0x40, map));
	check_tci(high, high);
	if (!vid)
		return;
	/* An open grant gets its VID from the board and its PCPs from OMCI. */
	assert(!LAB(&lab, SET, 84, 3, W(0x4000), 0x02));
	map[5] = 0x31;
	assert(!many_map(&lab, 0x40, map) && lab.b.ch.path.handoff == UF_HANDOFF_OPEN);
	check_tci(high, -1);
	check_tci(VID, VID);
	/* A fixed PCP is written before admission. Reassigning another
	 * priority should not interrupt this service. */
	lab.b.ch.profile.service_prio = 5;
	assert(!many_map(&lab, 0x40, map));
	selected(1);
	check_tci(VID, high);
	revision = lab.b.ch.revision;
	map[3] = 0x31;
	assert(!many_map(&lab, 0x40, map) && lab.b.ch.revision == revision);
	check_tci(3 << 13 | VID, high);
}

static void test_uni_dei(unsigned int vid)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	struct lab_rule mark = tagged(VID, 8, 5, VID);
	unsigned int revision;

	split_mapper(vid, map);
	assert(!many_drop(&lab, 47, 1) && !many_drop(&lab, 84, 3));
	mark.kind = 2;
	assert(!lab_rule(&lab, 2, &mark));
	selected(1);
	check_tci(0x1000 | VID, 0xb000 | VID);
	revision = lab.b.ch.revision;
	mark.kind = 6;
	assert(!lab_rule(&lab, 2, &mark) && lab.b.ch.revision > revision && granted() == 6);
	selected(1);
	check_tci(0x1000 | VID, 0xa000 | VID);
	revision = lab.b.ch.revision;
	mark.kind = 7;
	assert(!lab_rule(&lab, 2, &mark) && lab.b.ch.revision > revision && granted() == 6);
	selected(1);
	check_tci(VID, 0xb000 | VID);
	check_tci(0xf000 | VID, 0xb000 | VID);
	/* Both explicit DEI treatments require a supported output TPID. */
	assert(!LAB(&lab, SET, 171, 2, W(0x1000), W(0x88a8)));
	many_closed(&lab);
	assert(!LAB(&lab, SET, 171, 2, W(0x1000), W(0x8100)));
	selected(1);
	mark.add = 8; /* Copy PCP independently of DEI. */
	assert(!lab_rule(&lab, 2, &mark) && !granted());
	selected(0);
	check_tci(0x6000 | VID, 0x7000 | VID);
	check_tci(0xa000 | VID, -1);
	mark.kind = 6;
	assert(!lab_rule(&lab, 2, &mark) && !granted());
	selected(0);
	check_tci(0x7000 | VID, 0x6000 | VID);
	check_tci(0xb000 | VID, -1);
	lab.b.ch.profile.service_prio = 5;
	assert(!lab_rule(&lab, 2, &mark) && granted() == 6);
	selected(1);
	check_tci(0x1000 | VID, 0xa000 | VID);
	mark.kind = 2;
	assert(!lab_rule(&lab, 2, &mark));
	check_tci(0x1000 | VID, 0xb000 | VID);
	if (vid) {
		const struct lab_rule all = { 15, ANY, 14, ANY, 0, 0, 0, 15, 15, 0, 0 };

		mark.kind = 6;
		assert(!lab_rule(&lab, 2, &mark) && !lab_rule(&lab, 2, &all));
		assert(lab.b.ch.path.handoff == UF_HANDOFF_OPEN);
		selected(1);
		check_tci(0x1000 | VID, 0xa000 | VID);
		mark.kind = 7;
		assert(!lab_rule(&lab, 2, &mark) && granted() == 6);
		selected(1);
		check_tci(VID, 0xb000 | VID);
	}
}

/* A tag without an explicit priority uses PCP 0. A fixed priority for
 * unmarked traffic applies only to frames without a tag (G.988 9.3.10). */
static void test_mapper_default(unsigned int vid)
{
	unsigned int map[] = { 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0x31, 0xffff, 0xffff };
	const struct lab_rule copy = tagged(VID, 8, 8, VID);
	const struct lab_rule plain = { 15, ANY, 15, ANY, 0, 0, 0, 15, 15, 0, 0 };

	split_mapper(vid, map);
	many_closed(&lab);
	assert(!lab_rule(&lab, 2, &copy) && !LAB(&lab, SET, 130, 0x40, W(0x0050), 1, 5));
	many_closed(&lab);
	map[0] = 0x30;
	assert(!many_map(&lab, 0x40, map));
	selected(0);
	assert(!granted());
	map[0] = 0xffff;
	assert(!many_map(&lab, 0x40, map));
	many_closed(&lab);
	if (vid)
		return;
	assert(!LAB(&lab, SET, 84, 3, W(0x4000), 0x03) && !lab_rule(&lab, 2, &plain));
	selected(1);
	check_frame(0, 0);
	check_frame(VID, -1);
}

/* The same mapper can split one filter across GEMs. Neither the other
 * GEM's VLAN nor an explicitly discarded priority belongs on this GEM. */
static void test_mapper_grant(unsigned int vid)
{
	unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const unsigned int list[] = { 90, VID, 120 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule lower = tagged(90, 8, 0, 90), higher = tagged(120, 8, 0, 120);
	unsigned int revision;

	split_mapper(vid, map);
	assert(!lab_rule(&lab, 2, &service) && !lab_rule(&lab, 2, &lower) && !lab_rule(&lab, 2, &higher));
	selected(1);
	assert(!many_drop(&lab, 84, 3) && !lab_filter(&lab, 3, 0x10, 3, list));
	if (!vid) {
		many_closed(&lab); /* Picking a GEM first would make VID look unique. */
		return;
	}
	selected(1);
	assert(granted() == 6);
	check_frame(VID, 5);
	check_frame(90, -1);
	check_frame(120, -1);
	revision = lab.b.ch.revision;
	map[0] = 0xffff;
	assert(!many_map(&lab, 0x40, map) && lab.b.ch.revision == revision);
	check_frame(90, -1);
	check_frame(120, -1);
	map[0] = 0x31;
	assert(!many_map(&lab, 0x40, map) && lab.b.ch.revision > revision);
	selected(1);
	check_frame(90, 0);
	check_frame(VID, 5);
	check_frame(120, 0);
}

static void test_mapper_native(unsigned int vid)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule plain = { 15, ANY, 15, ANY, 0, 0, 0, 15, 15, 0, 0 };

	split_mapper(vid, map);
	assert(!lab_rule(&lab, 2, &service) && !lab_rule(&lab, 2, &plain));
	assert(!LAB(&lab, SET, 84, 3, W(0x4000), 0x03));
	selected(vid ? 1 : 0);
	check_frame(0, vid ? -1 : 0);
	check_frame(VID, vid ? 5 : -1);
	assert(!LAB(&lab, SET, 130, 0x40, W(0x0050), 1, 5));
	selected(1);
	check_frame(0, 0);
	check_tci(0, -1); /* VID zero still has an explicit PCP. */
	check_tci(5 << 13, 5 << 13);
	check_frame(VID, 5);
	assert(!LAB(&lab, SET, 130, 0x40, W(0x0010), 0));
	selected(vid ? 1 : 0);
	check_frame(0, vid ? -1 : 0);
	check_frame(VID, vid ? 5 : -1);
}

/* The preferred port selects a priority. A different subscriber port
 * that relies on the ANI filter alone must not lose that decision. */
static void test_mapper_preferred(unsigned int vid)
{
	unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = { 15, ANY, 15, ANY, 0, 0, 0, 15, 5, VID, 4 };

	split_mapper(vid, map);
	assert(!lab_rule(&lab, 2, &service) && granted() == 6);
	selected(1);
	map[5] = 0xffff;
	assert(!many_map(&lab, 0x40, map));
	many_closed(&lab);
	/* An administratively disabled virtual port makes no decision. */
	assert(!LAB(&lab, SET, 329, LAB_VEIP, W(0x8000), 1));
	selected(0);
	assert(!LAB(&lab, SET, 329, LAB_VEIP, W(0x8000), 0));
	many_closed(&lab);
	map[5] = 0x31;
	assert(!many_map(&lab, 0x40, map));
	selected(1);
	assert(!many_drop(&lab, 266, 0x31));
	many_closed(&lab);
	assert(!LAB(&lab, CREATE, 266, 0x31, W(MANY_CTP(1)), 5, W(0x40), W(0), W(5)));
	selected(1);
	check_frame(VID, 5);
}

/* Reversing the placement of the two tables must not turn a fallback
 * on the virtual port into an explicit priority. */
static void test_mapper_ethernet(unsigned int vid)
{
	unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = { 15, ANY, 15, ANY, 0, 0, 0, 15, 5, VID, 4 };
	const struct lab_rule other = { 15, ANY, 15, ANY, 0, 0, 0, 15, 0, VID, 4 };

	split_mapper(vid, map);
	assert(!lab_rule(&lab, 1, &service));
	selected(1);
	check_frame(VID, 5);
	map[5] = 0xffff;
	assert(!many_map(&lab, 0x40, map));
	many_closed(&lab);
	map[5] = 0x31;
	assert(!many_map(&lab, 0x40, map) && !lab_rule(&lab, 2, &other));
	selected(0); /* Explicit decisions on both ports still prefer VEIP. */
	check_frame(VID, 0);
	map[5] = 0xffff;
	assert(!many_map(&lab, 0x40, map));
	selected(0);
}

static void test_mapper_other_ani(void)
{
	unsigned int map[] = { 0x31, 0x31, 0x31, 0x31, 0x31, 0xffff, 0x31, 0x31 };
	const struct lab_rule second = { 15, ANY, 15, ANY, 0, 0, 0, 15, 5, MANY_VID(1), 4 };

	many_some(&lab, 0, 2);
	assert(!lab_rule(&lab, 1, &second));
	many_closed(&lab);
	/* Rejecting a later, weaker candidate must preserve the earlier one. */
	assert(!many_map(&lab, 0x41, map));
	many_expect(&lab, 0);
	map[5] = 0x31;
	assert(!many_map(&lab, 0x41, map));
	many_closed(&lab);
}

/* Offers describe the configured graph even when no service is selected.
 * The OLT can retarget an IW before replacing its old mapper entry. */
static void test_mapper_offers(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x31, 0x30 };
	const unsigned int vids[] = { VID, MANY_VID(1) };
	unsigned int gem;

	split_mapper(VID, map);
	selected(0);
	offered(&lab, 2, 0, 1, vids);
	assert(lost_ports(&lab, &gem) == 1 && gem == MANY_GEM(1));
	assert(!LAB(&lab, SET, 266, 0x31, W(0x2000), W(0x41)));
	selected(0);
	offered(&lab, 1, 0, 1, vids);
	assert(!lost_ports(&lab, &gem));
	assert(!LAB(&lab, SET, 266, 0x30, W(0x2000), W(0x41)));
	many_closed(&lab);
	offered(&lab, 0, 0, 0, NULL);
	assert(!LAB(&lab, SET, 266, 0x30, W(0x2000), W(0x40)));
	assert(!LAB(&lab, SET, 266, 0x31, W(0x2000), W(0x40)));

	/* Both ANI filters count. The GEM ports behind them are the same. */
	assert(!lab_port(&lab, 4, 1, 4, 3, 0x40));
	assert(!lab_filter(&lab, 4, 0x10, 1, vids + 1));
	selected(0);
	offered(&lab, 2, 0, 2, vids);
	assert(lost_ports(&lab, &gem) == 1 && gem == MANY_GEM(1));
	assert(!many_drop(&lab, 47, 4));

	/* A direct port needs an IW for this bridge, not a mapper IW. */
	assert(!lab_port(&lab, 4, 1, 4, 5, 0x30));
	offered(&lab, 2, 0, 1, vids);
	assert(!LAB(&lab, SET, 266, 0x30, W(0x6000), 1, W(1)));
	offered(&lab, 2, 0, 2, vids);
	assert(!LAB(&lab, SET, 266, 0x30, W(0x2000), W(2)));
	offered(&lab, 1, 0, 1, vids);
	assert(!many_drop(&lab, 84, 3));
	offered(&lab, 1, 1, 0, NULL);

	/* 0xffff discards a mapper priority, but can name a real direct IW. */
	many_some(&lab, VID, 1);
	assert(!many_drop(&lab, 266, 0x30));
	assert(!LAB(&lab, CREATE, 266, 0xffff, W(MANY_CTP(0)), 5, W(0x40), W(0), W(5)));
	assert(!many_map(&lab, 0x40, (const unsigned int[]){
		0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff, 0xffff }));
	many_closed(&lab);
	offered(&lab, 0, 0, 0, NULL);
	assert(!LAB(&lab, SET, 47, 3, W(0x3000), 5, W(0xffff)));
	assert(!LAB(&lab, SET, 266, 0xffff, W(0x6000), 1, W(1)));
	selected(0);
	offered(&lab, 1, 0, 1, vids);
	assert(!many_drop(&lab, 266, 0xffff));
	many_closed(&lab);
	offered(&lab, 0, 0, 0, NULL);

	/* Several CTPs can share a GEM Port-ID. Never warn about losing
	 * the very GEM that the board is carrying. */
	split_mapper(VID, map);
	assert(!LAB(&lab, SET, 268, MANY_CTP(1), W(0x8000), W(MANY_GEM(0))));
	selected(0);
	offered(&lab, 1, 0, 1, vids);
	assert(!lost_ports(&lab, &gem));
	assert(!LAB(&lab, SET, 268, MANY_CTP(1), W(0x8000), W(MANY_GEM(1))));
	offered(&lab, 2, 0, 1, vids);
	assert(lost_ports(&lab, &gem) == 1 && gem == MANY_GEM(1));
}

static void test_ani_remark(unsigned int vid)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	struct lab_rule rule = tagged(ANY, 8, 8, ANY);

	split_mapper(vid, map);
	assert(!many_drop(&lab, 171, 1) && !many_drop(&lab, 171, 2));
	assert(!LAB(&lab, CREATE, 171, 9, 0, W(3)));
	selected(0);
	rule.kind = 0; /* Copy the VID, TPID and DEI. */
	for (rule.add = 0; rule.add < 8; rule.add++) {
		assert(!lab_rule(&lab, 9, &rule));
		many_closed(&lab);
	}
	rule.add = 8;
	assert(!lab_rule(&lab, 9, &rule));
	selected(0);
	rule.add = 10; /* Derive the priority from DSCP. */
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	rule.add = 8;
	rule.kind = 6; /* Clear DEI. */
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	rule.kind = 7; /* The ANI cannot set DEI either. */
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	rule.kind = 2; /* Output TPID is 0x8100. Keep DEI. */
	assert(!lab_rule(&lab, 9, &rule));
	selected(0);
}

static void clear_row(unsigned int table, const struct lab_rule *rule)
{
	unsigned char body[18] = { 4, 0 };

	lab_pack(rule, body + 2);
	memset(body + 10, 0xff, 8);
	assert(!lab_send(&lab, SET, 171, table, body, sizeof(body)));
}

/* Two source VLANs reach one output VID. A copied PCP is a decision
 * even though the internal mark for "copy" is zero. */
static void test_first_output_priority(unsigned int vid)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	struct lab_rule first = tagged(VID, 5, 8, VID);
	unsigned int revision;

	split_mapper(vid, map);
	lab.b.ch.profile.service_prio = 5;
	row(first);
	selected(1);
	check_tci(0xa000 | VID, 0xa000 | VID);
	revision = lab.b.ch.revision;
	row(tagged(900, 8, 0, VID));
	selected(1);
	check_tci(0xa000 | VID, 0xa000 | VID);
	first.add = 5; /* An explicit 5 and copying an input 5 are equivalent. */
	row(first);
	assert(lab.b.ch.revision == revision);
	selected(1);
	check_tci(0xa000 | VID, 0xa000 | VID);
	clear_row(1, &first);
	clear_row(2, &first);
	selected(0);
	check_tci(0xa000 | VID, VID);
}

/* A protocol-specific copy for PCP 5 cannot overlap a drop for PCP 3. */
static void test_disjoint_priorities(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	struct lab_rule drop = { 15, ANY, 3, VID, 0, 0, 3, 15, 15, 0, 0 };
	struct lab_rule copy = tagged(VID, 5, 8, ANY);
	unsigned int revision;

	split_mapper(VID, map);
	lab.b.ch.profile.service_prio = 5;
	assert(!many_drop(&lab, 84, 3));
	row(tagged(ANY, 14, 8, ANY));
	row(drop);
	selected(1);
	revision = lab.b.ch.revision;
	copy.type = 1;
	row(copy);
	assert(lab.b.ch.revision == revision);
	selected(1);
	check_frame(VID, 5);
	drop.inner = 5;
	row(drop);
	many_closed(&lab);
}

/* A secondary VLAN starts at PCP 0 even when the owner chose another
 * priority for the primary service. Check both rules and the actual TCI. */
static void test_secondary_priority(void)
{
	const unsigned int both[] = { VID, 900 };
	struct lab_rule zero = tagged(900, 0, 2, 900);
	unsigned int revision;

	open_with(VID, 5);
	assert(!many_drop(&lab, 84, 3) && !lab_filter(&lab, 3, 0x10, 2, both));
	row(tagged(ANY, 5, 7, ANY));
	row(tagged(900, 8, 2, 900));
	check_tci(900, 0x4000 | 900);
	revision = lab.b.ch.revision;
	row(zero);
	assert(lab.b.ch.revision == revision);
	lab_expect(&lab, UF_HANDOFF_EXACT, 0, 2, both);
	check_tci(900, 0x4000 | 900);
	zero.add = 3;
	row(zero);
	check_tci(900, 0x6000 | 900);
	check_tci(VID, 0xe000 | VID);
}

static void test_stacked_defaults(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule pass = { 14, ANY, 14, ANY, 0, 0, 0, 15, 15, 0, 0 };
	unsigned int revision;

	/* Both directions of the pair matter. First the ANI filter is the
	 * only source of VID 110 and the bridge port is transparent. */
	split_mapper(VID, map);
	assert(!many_drop(&lab, 47, 1) && !many_drop(&lab, 171, 1));
	assert(!LAB(&lab, CREATE, 171, 9, 0, W(2)));
	selected(0);
	revision = lab.b.ch.revision;
	assert(!lab_rule(&lab, 9, &drop_double));
	selected(0);
	clear_row(9, &drop_double);
	selected(0);
	assert(!lab_rule(&lab, 9, &pass) && lab.b.ch.revision == revision);
	/* Now the VEIP is transparent and the port assigns priority 5. */
	assert(!many_drop(&lab, 84, 3) && !many_drop(&lab, 171, 2));
	assert(!LAB(&lab, CREATE, 171, 2, 10, W(LAB_VEIP)));
	assert(!lab_rule(&lab, 9, &drop_single) && !lab_rule(&lab, 9, &service));
	selected(1);
	revision = lab.b.ch.revision;
	assert(!lab_rule(&lab, 2, &drop_double));
	selected(1);
	check_frame(VID, 5);
	assert(!lab_rule(&lab, 2, &pass) && lab.b.ch.revision == revision);
	assert(!lab_rule(&lab, 2, &drop_single));
	many_closed(&lab);
}

/* Either stage can be transparent. A conditional copy cannot establish
 * full coverage or conceal a second real rewrite. */
static void test_transparent_pair(unsigned int vid)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule wildcard = { 15, ANY, 8, ANY, 0, 0, 0, 15, 15, 0, 0 };
	struct lab_rule same = tagged(VID, 5, 8, VID);
	struct lab_rule pass = tagged(ANY, 14, 8, ANY);
	unsigned int order;

	same.kind = pass.kind = 0;
	for (order = 0; order < 2; order++) {
		unsigned int id = order ? 2 : 9, active = order ? 9 : 2, revision;
		struct lab_rule protocol = wildcard;

		split_mapper(vid, map);
		assert(!many_drop(&lab, 47, 1));
		if (vid)
			assert(!many_drop(&lab, 84, 3));
		assert(!many_drop(&lab, 171, 1) && !many_drop(&lab, 171, 2));
		assert(!LAB(&lab, CREATE, 171, 2, 10, W(LAB_VEIP)));
		assert(!LAB(&lab, CREATE, 171, 9, 0, W(2)));
		assert(!lab_rule(&lab, active, &drop_single) && !lab_rule(&lab, active, &service));
		selected(1);
		revision = lab.b.ch.revision;
		assert(!lab_rule(&lab, id, &same) && lab.b.ch.revision == revision);
		selected(1);
		check_tci(0x1000 | VID, 0xb000 | VID);
		assert(!lab_rule(&lab, id, &pass) && lab.b.ch.revision == revision);
		clear_row(id, &pass);
		many_closed(&lab);
		assert(!lab_rule(&lab, id, &pass));
		selected(1);
		clear_row(id, &same);
		selected(1);
		pass.add = 3;
		assert(!lab_rule(&lab, id, &pass));
		many_closed(&lab);
		pass.add = 8;
		assert(!lab_rule(&lab, id, &pass));
		selected(1);
		/* The wildcard preserves all one-tag frames. A shadowed
		 * default cannot close the path, even when it is deleted. */
		revision = lab.b.ch.revision;
		assert(!lab_rule(&lab, id, &wildcard));
		assert(!lab_rule(&lab, id, &drop_single));
		selected(1);
		check_frame(VID, 5);
		clear_row(id, &drop_single);
		assert(lab.b.ch.revision == revision);
		selected(1);
		check_frame(VID, 5);
		clear_row(id, &wildcard);
		many_closed(&lab);
		/* A wildcard restricted to one EtherType is not universal. */
		protocol.type = 1;
		assert(!lab_rule(&lab, id, &protocol));
		many_closed(&lab);
	}
}

/* Two different ME 171 attachments on the same path. The VEIP table
 * assigns priority before the bridge port restricts the resulting VIDs. */
static void test_port_after_veip(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const unsigned int named[] = { 90, VID, 120 };
	const struct lab_rule lower = tagged(90, 8, 0, 90);
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule allow = { 15, ANY, 8, VID, 0, 0, 0, 15, 15, 0, 0 };
	const struct lab_rule other = { 15, ANY, 8, 120, 0, 0, 0, 15, 15, 0, 0 };
	const struct lab_rule exclude = { 15, ANY, 8, VID, 0, 0, 3, 15, 15, 0, 0 };
	const struct lab_rule open = { 15, ANY, 14, ANY, 0, 0, 0, 15, 15, 0, 0 };
	struct lab_rule copy = tagged(VID, 8, 8, VID);
	unsigned int order, revision;

	for (order = 0; order < 2; order++) {
		split_mapper(VID, map);
		assert(!many_drop(&lab, 47, 1) && !many_drop(&lab, 84, 3));
		assert(!many_drop(&lab, 171, 1) && !many_drop(&lab, 171, 2));
		if (!order)
			assert(!LAB(&lab, CREATE, 171, 2, 10, W(LAB_VEIP)));
		assert(!LAB(&lab, CREATE, 171, 9, 0, W(2)));
		if (order)
			assert(!LAB(&lab, CREATE, 171, 2, 10, W(LAB_VEIP)));
		assert(!lab_rule(&lab, 2, &drop_single) && !lab_rule(&lab, 2, &lower) &&
		       !lab_rule(&lab, 2, &service));
		selected(1);
		assert(!lab_rule(&lab, 9, &drop_single) && !lab_rule(&lab, 9, &other));
		many_closed(&lab);
		assert(!lab_rule(&lab, 9, &allow));
		offered(&lab, 2, 0, 3, named);
		selected(1);
		check_frame(VID, 5);
		check_frame(90, -1);
		check_frame(120, -1);
		/* Removing and rebuilding the exact tag has the same effect
		 * as pass. A real change to VID, PCP or DEI still suspends it. */
		revision = lab.b.ch.revision;
		copy.kind = 0;
		assert(!lab_rule(&lab, 9, &copy) && lab.b.ch.revision == revision);
		selected(1);
		check_tci(0x1000 | VID, 0xb000 | VID);
		copy.vid++;
		assert(!lab_rule(&lab, 9, &copy));
		many_closed(&lab);
		copy.vid--;
		copy.add = 1;
		assert(!lab_rule(&lab, 9, &copy));
		many_closed(&lab);
		copy.add = 8;
		copy.kind = 6;
		assert(!lab_rule(&lab, 9, &copy));
		many_closed(&lab);
		assert(!lab_rule(&lab, 9, &allow));
		selected(1);
		/* An open first stage narrowed to an exact list still needs PCP 5. */
		assert(!lab_rule(&lab, 2, &open));
		selected(1);
		check_frame(VID, 5);
		assert(!lab_rule(&lab, 9, &open) && !lab_rule(&lab, 9, &exclude));
		many_closed(&lab);
		clear_row(9, &exclude);
		selected(1);
		assert(!lab_rule(&lab, 9, &lower)); /* A second rewrite is unsupported. */
		many_closed(&lab);
		assert(!many_drop(&lab, 171, 9));
		selected(1);
	}
}

/* G.988 9.3.13. A UNI rule for one protocol or DEI can leave a
 * tagged service intact. Remove the ANI filter to isolate the UNI. */
static void test_uni_tag_subset(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	struct lab_rule fallback = tagged(ANY, 14, 8, ANY);
	struct lab_rule rule = tagged(VID, 8, 8, ANY);

	split_mapper(VID, map);
	assert(!many_drop(&lab, 84, 3));
	fallback.kind = rule.kind = 0;
	assert(!lab_rule(&lab, 2, &fallback));
	selected(0);
	for (rule.type = 1; rule.type <= 5; rule.type++) {
		rule.remove = 1;
		assert(!lab_rule(&lab, 2, &rule));
		selected(0);
		rule.remove = 3;
		assert(!lab_rule(&lab, 2, &rule));
		many_closed(&lab);
		clear_row(2, &rule);
		selected(0);
	}
	rule.type = 0;
	rule.remove = 1;
	rule.inner_vid = ANY;
	for (rule.tpid = 6; rule.tpid <= 7; rule.tpid++) {
		assert(!lab_rule(&lab, 2, &rule));
		selected(0);
		/* A partial pass cannot replace a missing default, nor
		 * extend a different treatment to the whole VLAN. */
		clear_row(2, &fallback);
		many_closed(&lab);
		fallback.add = 5;
		assert(!lab_rule(&lab, 2, &fallback));
		many_closed(&lab);
		fallback.add = 8;
		assert(!lab_rule(&lab, 2, &fallback));
		selected(0);
		clear_row(2, &rule);
	}
}

/* G.988 9.3.13. A rule for one untagged protocol precedes the default,
 * even when the default sorts first. The driver cannot filter by protocol. */
static void test_unmarked_protocol(void)
{
	const unsigned int tables[] = { 2, 9 };
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule plain = { 15, ANY, 15, ANY, 0, 0, 0, 15, 15, 0, 0 };
	struct lab_rule rule = plain;
	unsigned int i;

	split_mapper(0, map);
	assert(!LAB(&lab, SET, 84, 3, W(0x4000), 1) && !lab_rule(&lab, 2, &plain));
	for (i = 0; i < 2; i++) {
		unsigned int id = tables[i];

		if (id == 9)
			assert(!many_drop(&lab, 171, 1) && !LAB(&lab, CREATE, 171, 9, 0, W(3)));
		selected(0);
		for (rule.type = 1; rule.type <= 5; rule.type++) {
			rule.remove = 0;
			assert(!lab_rule(&lab, id, &rule));
			selected(0);
			rule.remove = 3;
			assert(!lab_rule(&lab, id, &rule));
			many_closed(&lab);
			clear_row(id, &rule);
			selected(0);
		}
		rule = (struct lab_rule){ 15, ANY, 15, ANY, 0, 3, 0, 15, 0, VID, 4 };
		assert(!lab_rule(&lab, id, &rule));
		many_closed(&lab);
		clear_row(id, &rule);
		selected(0);
		rule = plain;
	}
}

/* The ANI sees the priority produced by the UNI, even when the owner
 * sends priority zero. Do not assume that a rewrite for PCP 5 is idle. */
static void test_ani_after_uni(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	const struct lab_rule moved = tagged(ANY, 5, 2, ANY);
	const struct lab_rule copy = tagged(ANY, 5, 8, ANY);
	struct lab_rule same = tagged(ANY, 5, 5, ANY);

	split_mapper(VID, map);
	assert(!lab_rule(&lab, 2, &service));
	assert(!many_drop(&lab, 171, 1) && !LAB(&lab, CREATE, 171, 9, 0, W(3)));
	selected(1);
	assert(!lab_rule(&lab, 9, &copy));
	selected(1);
	/* A fixed PCP written back to the same filtered PCP is a copy.
	 * The same holds for a literal VID selected by the filter. */
	same.kind = 0;
	assert(!lab_rule(&lab, 9, &same));
	selected(1);
	same.kind = 6;
	assert(!lab_rule(&lab, 9, &same));
	many_closed(&lab);
	assert(!lab_rule(&lab, 9, &moved));
	many_closed(&lab);
	clear_row(9, &moved);
	selected(1);
	same = tagged(VID, 5, 8, VID);
	same.kind = 0;
	assert(!lab_rule(&lab, 9, &same));
	selected(1);
	same.add = 5;
	assert(!lab_rule(&lab, 9, &same));
	selected(1);
	same.vid++;
	assert(!lab_rule(&lab, 9, &same));
	many_closed(&lab);
	clear_row(9, &same);
	selected(1);
	/* Identity still holds when the owner's priority already matched
	 * the final value before the subscriber table ran. */
	lab.b.ch.profile.service_prio = 5;
	same.vid = VID;
	assert(!lab_rule(&lab, 9, &same));
	selected(1);
	same.add = 2;
	assert(!lab_rule(&lab, 9, &same));
	many_closed(&lab);
	clear_row(9, &same);
	selected(1);
}

/* G.988 9.3.13. PCP 8 is a wildcard, not a request to write a PCP.
 * An ANI row can select only a VID, protocol or DEI and still pass the
 * entire tag unmodified. The default must still cover the other frames. */
static void test_ani_tag_subset(void)
{
	const unsigned int map[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x31, 0x30, 0x30 };
	const struct lab_rule service = tagged(VID, 8, 5, VID);
	struct lab_rule rule = tagged(VID, 8, 8, VID);
	struct lab_rule fallback = tagged(ANY, 14, 8, ANY);

	split_mapper(VID, map);
	assert(!lab_rule(&lab, 2, &service));
	assert(!many_drop(&lab, 171, 1) && !LAB(&lab, CREATE, 171, 9, 0, W(3)));
	selected(1);
	rule.kind = 0;
	assert(!lab_rule(&lab, 9, &rule));
	selected(1);
	rule.add = 5; /* A wildcard does not prove PCP 5. */
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	rule.add = 8;
	rule.vid++;
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	rule.vid = ANY;
	assert(!lab_rule(&lab, 9, &rule));
	selected(1);
	fallback.remove = 3;
	assert(!lab_rule(&lab, 9, &fallback));
	many_closed(&lab);
	fallback.remove = 1;
	assert(!lab_rule(&lab, 9, &fallback));
	selected(1);
	clear_row(9, &rule);
	rule.inner_vid = ANY;
	for (rule.type = 1; rule.type <= 5; rule.type++) {
		rule.remove = 1;
		assert(!lab_rule(&lab, 9, &rule));
		selected(1);
		rule.remove = 3;
		assert(!lab_rule(&lab, 9, &rule));
		many_closed(&lab);
		clear_row(9, &rule);
		selected(1);
	}
	rule.type = 0;
	rule.remove = 1;
	for (rule.tpid = 6; rule.tpid <= 7; rule.tpid++) {
		rule.kind = 0;
		assert(!lab_rule(&lab, 9, &rule));
		selected(1);
		rule.kind = rule.tpid; /* Set the DEI selected by the filter. */
		assert(!lab_rule(&lab, 9, &rule));
		selected(1);
		assert(!LAB(&lab, SET, 171, 9, W(0x1000), W(0x88a8)));
		many_closed(&lab);
		assert(!LAB(&lab, SET, 171, 9, W(0x1000), W(0x8100)));
		selected(1);
		rule.kind = rule.tpid == 6 ? 7 : 6;
		assert(!lab_rule(&lab, 9, &rule));
		many_closed(&lab);
		clear_row(9, &rule);
		selected(1);
	}
	rule.tpid = 0;
	rule.type = 3;
	rule.remove = 0;
	rule.add = 15; /* No tag removed or added. */
	assert(!lab_rule(&lab, 9, &rule));
	selected(1);
	rule.add_outer = 3;
	assert(!lab_rule(&lab, 9, &rule));
	many_closed(&lab);
	clear_row(9, &rule);
	selected(1);
}

int main(void)
{
	test_stamp();
	test_who_states();
	test_match();
	test_open();
	test_mapper();
	test_auto_mapper();
	test_limits();
	for (lab.ext = 0; lab.ext < 2; lab.ext++) {
		test_filtered_mapper(0);
		test_filtered_mapper(VID);
		test_unmarked_mapper();
		test_unmarked_protocol();
		test_stacked_defaults();
		test_port_after_veip();
		test_uni_tag_subset();
		test_ani_after_uni();
		test_ani_tag_subset();
		test_mapper_other_ani();
		test_mapper_offers();
		test_disjoint_priorities();
		test_secondary_priority();
		for (unsigned int i = 0; i < 2; i++) {
			unsigned int vid = i ? VID : 0;

			test_transparent_pair(vid);
			test_mapper_default(vid);
			test_first_output_priority(vid);
			test_linux_pcp(vid);
			test_uni_dei(vid);
			test_mapper_grant(vid);
			test_mapper_native(vid);
			test_mapper_preferred(vid);
			test_mapper_ethernet(vid);
			test_ani_remark(vid);
		}
	}
	puts("802.1p: OLT before owner, rows for one priority, one connection for each");
	return 0;
}
