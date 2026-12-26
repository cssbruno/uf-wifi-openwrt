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
	assert(uf_vlan_priority(&v, VID) == v.priority[0] && !uf_vlan_priority(&v, VID + 1));
	return v.priority[0];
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
	}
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

int main(void)
{
	test_stamp();
	test_who_states();
	test_match();
	test_open();
	test_mapper();
	test_limits();
	puts("802.1p: OLT before owner, rows for one priority, one connection for each");
	return 0;
}
