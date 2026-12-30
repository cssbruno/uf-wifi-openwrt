/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_BRIDGE_H
#define UF_RTL9607C_BRIDGE_H

#include "rtl9607c_service.h"

/* Layer 2 side of the MIB, G.988 (11/2022) clauses 9.2.10, 9.3, 9.5.1,
 * 9.5.5 and 9.12. One bridge joins the single GEM interworking TP to one
 * Ethernet handoff. pon0 carries the tags of the PON side, so the model
 * never rewrites a frame. It only decides which tags the service may use.
 * A combination this path cannot honour is refused by its own command.
 * An incomplete one is accepted in any order and keeps the service closed.
 */
#define UF_TAG_RULES 12U
#define UF_FILTER_VIDS 12U
#define UF_ANY_VID 4096U
#define UF_ME_TABLE 0x0400U /* Received frame VLAN tagging operation table. */

enum uf_me_slot {
	UF_SLOT_OLT, UF_SLOT_UNI, UF_SLOT_VIRTUAL_UNI, UF_SLOT_ETHERNET, UF_SLOT_VEIP,
	/* Created by the OLT from here on. */
	UF_SLOT_BRIDGE, UF_SLOT_PORT, UF_SLOT_OTHER_PORT, UF_SLOT_FILTER,
	UF_SLOT_MAPPER, UF_SLOT_TAGS, UF_SLOT_MULTICAST, UF_SLOTS
};

/* Attributes are kept in wire order. No member needs padding. */
struct uf_me {
	unsigned short entity, id, present;
	unsigned char value[46];
};

struct uf_bridge_mib {
	struct uf_me me[UF_SLOTS];
	unsigned char rule[UF_TAG_RULES][16];
	struct {
		unsigned char weight, pressure;
	} queue[UF_QUEUE_LIMIT];
	unsigned short rules;
	unsigned short several; /* An inventory with several connections. */
};

/* A Get of a table latches a copy for the following Get Next commands. */
struct uf_table_copy {
	unsigned long long last_ns;
	unsigned int id, size, valid;
	unsigned char data[UF_TAG_RULES * 16];
};

/* Widths follow the attribute order of G.988, including the optional
 * attributes left out of `known`. Their size is needed to skip them. */
struct uf_me_class {
	unsigned short entity, known, create, write;
	unsigned char size[16];
};

static inline const struct uf_me_class *uf_me_class(unsigned int entity)
{
	static const struct uf_me_class table[] = {
		/* PPTP Ethernet UNI, without operational state and pause time. */
		{ 11, 0xfb80, 0, 0xb980, { 1, 1, 1, 1, 1, 1, 1, 2, 1, 2, 1, 1, 1, 1, 1 } },
		/* MAC bridge service profile, without learning depth and ageing. */
		{ 45, 0xff00, 0xffc0, 0xff00, { 1, 1, 1, 2, 2, 2, 2, 1, 1, 4 } },
		/* MAC bridge port, without MAC address, descriptors and depth. */
		{ 47, 0xff80, 0xff8c, 0xff80, { 2, 1, 1, 2, 2, 2, 1, 1, 1, 6, 2, 2, 1, 2 } },
		{ 84, 0xe000, 0xe000, 0xe000, { 24, 1, 1 } },
		{ 130, 0xfff8, 0xffd8, 0xfff8, { 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 24, 1, 1 } },
		/* OLT-G, without time of day. Never used to select a behaviour. */
		{ 131, 0xe000, 0, 0xe000, { 4, 20, 14, 14 } },
		/* Extended VLAN tagging, without DSCP map and enhanced mode. */
		{ 171, 0xfe00, 0x8280, 0xbe00, { 1, 2, 2, 2, 1, 16, 2, 24, 1, 28 } },
		{ 264, 0xc000, 0, 0xc000, { 2, 1, 1, 2, 2 } },
		/* Priority queue, without discard counters and drop curves. */
		/* Multicast GEM interworking TP, without its address tables. */
		{ 281, 0xfb00, 0xf300, 0xf300, { 2, 1, 2, 2, 1, 1, 2, 1, 12, 24 } },
		{ 277, 0xe7f0, 0, 0x27f0, { 1, 2, 2, 2, 2, 4, 2, 1, 2, 4, 2, 2, 8, 2, 1, 1 } },
		/* VEIP, without operational state, name and TCP/UDP pointer. */
		{ 329, 0x8800, 0, 0x8000, { 1, 1, 25, 2, 2 } },
	};
	unsigned int i;

	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++)
		if (table[i].entity == entity)
			return &table[i];
	return NULL;
}

static inline int uf_me_table(const struct uf_me_class *c, unsigned int bit)
{
	return c->entity == 171 && bit == UF_ME_TABLE;
}

/* Offset of an attribute in the stored value. Tables live elsewhere. */
static inline unsigned int uf_me_offset(const struct uf_me_class *c, unsigned int bit)
{
	unsigned int i, at = 0;

	for (i = 0; (0x8000U >> i) != bit; i++)
		if ((c->known & (0x8000U >> i)) && !uf_me_table(c, 0x8000U >> i))
			at += c->size[i];
	return at;
}

/* A table contributes its four-byte size, never its contents (A.1.2). */
static inline unsigned int uf_me_size(const struct uf_me_class *c, unsigned int mask)
{
	unsigned int i, size = 0;

	for (i = 0; i < 16; i++)
		if (mask & c->known & (0x8000U >> i))
			size += uf_me_table(c, 0x8000U >> i) ? 4 : c->size[i];
	return size;
}

/* G.988 9.3.4 and 9.3.13. Compare the complete proposed instance with
 * its peers, even if the service does not currently select either port. */
static inline unsigned int uf_me_conflict(const struct uf_me *me, const struct uf_me *peers,
					  unsigned int count)
{
	unsigned int i;

	for (i = 0; me && i < count; i++) {
		const struct uf_me *other = &peers[i];

		if (!other->present || other->entity != me->entity || other->id == me->id)
			continue;
		if (me->entity == 47 && !memcmp(me->value, other->value, 3))
			return 0x4000; /* Port number within this bridge. */
		if (me->entity == 171 && me->value[0] == other->value[0] &&
		    uf_be16(me->value + 8) == uf_be16(other->value + 8))
			return 0x0200; /* Associated ME pointer within this type. */
	}
	return 0;
}

static inline struct uf_me *uf_me_find(struct uf_bridge_mib *b, unsigned int entity,
				       unsigned int id)
{
	unsigned int i;

	for (i = 0; i < UF_SLOTS; i++)
		if (b->me[i].present && b->me[i].entity == entity && b->me[i].id == id)
			return &b->me[i];
	return NULL;
}

/* The state after power-up and MIB Reset. The ONU creates the UNI, OLT-G
 * and queue instances. Defaults are those of the ME definitions. */
static inline void uf_bridge_reset(struct uf_bridge_mib *b, const struct uf_mib_profile *p)
{
	static const unsigned short entity[UF_SLOTS] = {
		131, 264, 264, 11, 329, 45, 47, 47, 84, 130, 171, 281
	};
	unsigned int i;

	memset(b, 0, sizeof(*b));
	b->several = !!p->tconts;
	if (!uf_bridged(p))
		return;
	for (i = 0; i < UF_SLOTS; i++)
		b->me[i].entity = entity[i];
	b->me[UF_SLOT_OLT].present = 1;
	memset(b->me[UF_SLOT_OLT].value, ' ', 24);
	b->me[UF_SLOT_OLT].value[24] = '0';
	b->me[UF_SLOT_UNI].id = b->me[UF_SLOT_ETHERNET].id = p->ethernet;
	b->me[UF_SLOT_UNI].present = b->me[UF_SLOT_ETHERNET].present = !!p->ethernet;
	b->me[UF_SLOT_ETHERNET].value[1] = p->ethernet_type;
	uf_put16(b->me[UF_SLOT_ETHERNET].value + 6, 1518);
	b->me[UF_SLOT_VIRTUAL_UNI].id = b->me[UF_SLOT_VEIP].id = p->veip;
	b->me[UF_SLOT_VIRTUAL_UNI].present = b->me[UF_SLOT_VEIP].present = !!p->veip;
	uf_put16(b->me[UF_SLOT_VEIP].value + 1, 0xffff);
	for (i = 0; i < p->queues && i < UF_QUEUE_LIMIT; i++)
		b->queue[i].weight = 1;
}

/* Fixed queues. Each has its own buffer, no scheduler ME and no pause time. */
static inline void uf_queue_value(const struct uf_queue_profile *q, unsigned int weight,
				  unsigned int pressure, unsigned char value[46])
{
	memset(value, 0, 46);
	uf_put16(value + 1, q->size);
	uf_put16(value + 3, q->size);
	uf_put16(value + 5, q->port);
	uf_put16(value + 7, q->priority);
	value[11] = weight;
	uf_put16(value + 12, pressure);
}

/* Copy one instance, including a queue assembled from the inventory. */
static inline int uf_me_read(const struct uf_mib_profile *p, const struct uf_bridge_mib *b,
			     unsigned int entity, unsigned int id, struct uf_me *out)
{
	unsigned int i;

	if (entity == 277) {
		for (i = 0; i < p->queues && i < UF_QUEUE_LIMIT; i++) {
			if (p->queue[i].id != id)
				continue;
			out->entity = entity;
			out->id = id;
			out->present = i + 1;
			uf_queue_value(&p->queue[i], b->queue[i].weight, b->queue[i].pressure,
				       out->value);
			return 1;
		}
		return 0;
	}
	for (i = 0; i < UF_SLOTS; i++)
		if (b->me[i].present && b->me[i].entity == entity && b->me[i].id == id) {
			*out = b->me[i];
			return 1;
		}
	return 0;
}

static inline unsigned int uf_me_values(const struct uf_me_class *c, const struct uf_me *me,
					unsigned int rules, unsigned int mask, unsigned char *dst)
{
	const unsigned char *v = me->value;
	unsigned int i, n = 0;

	for (i = 0; i < 16; i++) {
		unsigned int bit = 0x8000U >> i;

		if (!(c->known & bit))
			continue;
		if (uf_me_table(c, bit)) {
			if (mask & bit) {
				uf_put16(dst + n, 0);
				uf_put16(dst + n + 2, rules * 16);
				n += 4;
			}
			continue;
		}
		if (mask & bit) {
			memcpy(dst + n, v, c->size[i]);
			n += c->size[i];
		}
		v += c->size[i];
	}
	return n;
}

/* G.988 9.1.6: integrated circuit packs report the ONU-G identity.
 * Populate only the local reply view, never a second persistent copy. */
static inline void uf_pack_identity(const struct uf_mib_profile *p,
				    const struct uf_onu_serial *sn, struct uf_me *me)
{
	if (me->entity == 6 && (me->id >> 8) == 1) {
		memcpy(me->value + 2, sn->bytes, 8);
		memcpy(me->value + 10, p->version, 14);
	}
}

/* Same reply layout as uf_mib_get(). Return the extended content length. */
static inline unsigned int uf_bridge_get(const struct uf_mib_profile *p, const struct uf_onu_serial *sn,
					 const struct uf_bridge_mib *b, struct uf_table_copy *copy,
					 unsigned long long now, const struct uf_me_class *c,
					 unsigned int id, unsigned int mask, unsigned char *r, int ext)
{
	struct uf_me me;
	unsigned int size;

	if (!uf_me_read(p, b, c->entity, id, &me)) {
		r[0] = 5;
		return 7;
	}
	size = uf_me_size(c, mask);
	if (!mask || (!ext && size > 25)) {
		r[0] = 3;
		return 7;
	}
	if (mask & ~c->known) {
		r[0] = 9;
		uf_put16(r + (ext ? 3 : 28), mask & ~c->known);
	}
	uf_put16(r + 1, mask & c->known);
	uf_pack_identity(p, sn, &me);
	uf_me_values(c, &me, b->rules, mask, r + (ext ? 7 : 3));
	if (c->entity == 171 && (mask & UF_ME_TABLE)) {
		copy->last_ns = now;
		copy->id = id;
		copy->size = b->rules * 16U;
		copy->valid = 1;
		memcpy(copy->data, b->rule, sizeof(copy->data));
	}
	return 7 + size;
}

/* A.2.37 and A.3.37. An extended reply has room for the whole table. */
static inline unsigned int uf_bridge_next(const struct uf_mib_profile *p,
					  const struct uf_bridge_mib *b, struct uf_table_copy *copy,
					  unsigned long long now, const struct uf_me_class *c,
					  const unsigned char *m, unsigned char *r, int ext)
{
	unsigned int id = uf_be16(m + 6), mask = uf_be16(m + 8), seq = uf_be16(m + 10);
	unsigned int chunk = ext ? sizeof(copy->data) : 29, size;
	int table = c->entity == 171 && mask == UF_ME_TABLE;

	/* Table 11.2.2-1 and Figure A.1.2-1. A Delete can remove the live
	 * instance while Get Next is still reading the snapshot. */
	if (!table || !copy->valid || copy->id != id) {
		struct uf_me me;

		/* Queues are generated from the inventory, outside b->me. */
		r[0] = !uf_me_read(p, b, c->entity, id, &me) ? 5 : table ? 1 : 3;
		return 3;
	}
	/* A.1.2: a continuation of an expired table is a parameter error. */
	if (now < copy->last_ns || now - copy->last_ns >= 60000000000ULL) {
		copy->size = 0;
		r[0] = 3;
		return 3;
	}
	if (seq >= sizeof(copy->data) || seq * chunk >= copy->size) {
		r[0] = 3;
		return 3;
	}
	copy->last_ns = now;
	size = copy->size - seq * chunk;
	if (size > chunk)
		size = chunk;
	uf_put16(r + 1, mask);
	memcpy(r + 3, copy->data + seq * chunk, size);
	return 3 + size;
}

enum uf_tag_action { UF_TAG_DROP, UF_TAG_PASS, UF_TAG_STRIP, UF_TAG_SET };

struct uf_tag_rule {
	unsigned int tags, vid, last, result;
	enum uf_tag_action action;
};

static inline unsigned int uf_be32(const unsigned char *p)
{
	return (uf_be16(p) << 16) | uf_be16(p + 2);
}

/* G.988 9.3.13. Decode one rule that maps to a single PON-side VID with
 * normal 802.1Q framing. The host cannot stamp fixed P bits, classify by
 * priority or Ethertype, or carry two tags, so these are all refused.
 * TPID code points that use the special values need them to be 0x8100. */
static inline int uf_tag_rule(const unsigned char *row, unsigned int input, unsigned int output,
			      struct uf_tag_rule *r)
{
	unsigned int w0 = uf_be32(row), w1 = uf_be32(row + 4);
	unsigned int w2 = uf_be32(row + 8), w3 = uf_be32(row + 12);
	unsigned int outer = w0 >> 28, inner = w1 >> 28, tpid = (w1 >> 12) & 7;
	unsigned int add = (w3 >> 16) & 15, vid = (w3 >> 3) & 0x1fff, kind = w3 & 7;

	*r = (struct uf_tag_rule){ 0 };
	/* Padding, extended criteria, Ethertype. */
	if ((w0 & 0xfff) || (w1 & 0xfff) || (w2 & 0x3ff00000) || (w3 & 0xfff00000))
		return -EINVAL;
	if (outer != 15) {
		/* Stacked frames never reach pon0. Accept only a rule that drops
		 * them and the predefined default, which has nothing to match. */
		if ((outer > 8 && outer != 14) || (inner > 8 && inner != 14))
			return -EINVAL;
		r->tags = 2;
		r->last = outer == 14 && inner == 14;
		return (w2 >> 30) == 3 || (r->last && !(w2 >> 30) &&
			((w2 >> 16) & 15) == 15 && add == 15) ? 0 : -EINVAL;
	}
	if (inner == 15) {
		r->last = w0 == 0xf8000000 && w1 == 0xf8000000;
	} else {
		r->tags = 1;
		r->vid = (w1 >> 15) & 0x1fff;
		r->last = inner == 14;
		if ((inner != 8 && inner != 14) || (r->last && r->vid != UF_ANY_VID) ||
		    !r->vid || r->vid == 4095 || r->vid > UF_ANY_VID ||
		    (tpid && tpid != 4 && (tpid != 5 || input != 0x8100)))
			return -EINVAL;
	}
	if ((w2 >> 30) == 3)
		return 0;
	if (((w2 >> 16) & 15) != 15)
		return -EINVAL;
	r->action = UF_TAG_PASS;
	if (!(w2 >> 30) && add == 15)
		return r->vid < UF_DSA_FIRST_VID || r->vid == UF_ANY_VID ? 0 : -EINVAL;
	if ((w2 >> 30) != r->tags)
		return -EINVAL;
	if (add == 15) {
		r->action = UF_TAG_STRIP;
		return 0;
	}
	if (r->tags ? add && add != 8 : add)
		return -EINVAL;
	if (kind != 4 && !(r->tags && !kind) &&
	    ((kind != 6 && !(r->tags && kind == 2)) || output != 0x8100))
		return -EINVAL;
	if (r->tags && vid == UF_ANY_VID)
		vid = r->vid;
	if (vid == UF_ANY_VID && r->tags)
		return 0;
	if (!vid || vid >= UF_DSA_FIRST_VID)
		return -EINVAL;
	r->action = UF_TAG_SET;
	r->result = vid;
	return 0;
}

/* Sorted insertion. Both sources hold at most twelve distinct VIDs. */
static inline void uf_vid_add(struct uf_service_vlans *v, unsigned int id)
{
	unsigned int i, at = 0;

	while (at < v->count && v->vid[at] < id)
		at++;
	if ((at < v->count && v->vid[at] == id) || v->count == UF_SERVICE_VIDS)
		return;
	for (i = v->count++; i > at; i--)
		v->vid[i] = v->vid[i - 1];
	v->vid[at] = id;
}

static inline int uf_vid_listed(const struct uf_service_vlans *v, unsigned int id)
{
	unsigned int i;

	for (i = 0; i < v->count; i++)
		if (v->vid[i] == id)
			return 1;
	return 0;
}

/* Tags that upstream frames can have after the tagging rules. */
struct uf_tag_range {
	unsigned int any; /* Every VID except those in `not`. */
	struct uf_service_vlans to, not;
};

/* List order is a sort on the first eight bytes. Defaults come last. */
static inline int uf_tag_range(const struct uf_bridge_mib *b, struct uf_tag_range *out)
{
	const unsigned char *v = b->me[UF_SLOT_TAGS].value;
	struct uf_tag_rule r;
	unsigned int i, pass, word, id, plain = 0, tagged = 0;

	*out = (struct uf_tag_range){ 0 };
	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < b->rules && i < UF_TAG_RULES; i++) {
			/* An OLT that provisions for any ONU also states what to do
			 * with stacked frames. There are none, so nothing to refuse. */
			if (uf_tag_rule(b->rule[i], uf_be16(v + 3), uf_be16(v + 5), &r)) {
				if (!b->several)
					return -EINVAL;
				/* Nor may a row for one priority or Ethertype end the
				 * session. It grants nothing. What it names stays closed
				 * to later rows, unless its priority is never sent. */
				word = uf_be32(b->rule[i] + 4);
				id = (word >> 15) & 0x1fff;
				if (pass || b->rule[i][0] >> 4 != 15 || word >> 28 == 15 ||
				    (word >> 28 && word >> 28 < 8))
					continue;
				if (id == UF_ANY_VID)
					tagged = 1;
				else if (!uf_vid_listed(&out->to, id))
					uf_vid_add(&out->not, id);
				continue;
			}
			if (r.last != pass || r.tags > 1 || (r.tags ? tagged : plain))
				continue;
			if (!r.tags)
				plain = 1;
			else if (r.vid == UF_ANY_VID)
				tagged = 1;
			else if (uf_vid_listed(&out->not, r.vid))
				continue;
			else
				uf_vid_add(&out->not, r.vid);
			if (r.action == UF_TAG_SET)
				uf_vid_add(&out->to, r.result);
			else if (r.action == UF_TAG_STRIP || (r.action == UF_TAG_PASS && !r.tags))
				out->to.native = 1;
			else if (r.action == UF_TAG_PASS && r.vid == UF_ANY_VID)
				out->any = 1;
			else if (r.action == UF_TAG_PASS)
				uf_vid_add(&out->to, r.vid);
		}
	return 0;
}

/* Table 9.3.11-1. Bit 0 passes untagged frames, bit 1 passes every tagged
 * frame and bit 2 passes the listed VIDs in both directions. Filters on
 * priority or on the whole TCI, one-way denial and no-flood are absent. */
static inline unsigned int uf_filter_kind(unsigned int operation)
{
	switch (operation) {
	case 0x00: return 3;
	case 0x01: return 1;
	case 0x02: case 0x15: return 2;
	case 0x03: case 0x0f: case 0x1c: return 5;
	case 0x04: case 0x10: case 0x1d: return 4;
	default: return 0;
	}
}

/* Mask of the attributes with a value this ONU cannot honour. */
static inline unsigned int uf_me_refused(const struct uf_mib_profile *p,
					 const struct uf_bridge_mib *b, const struct uf_me *me)
{
	const unsigned char *v = me->value;
	struct uf_tag_range range;
	unsigned int bad = 0, i, vid;

#define UF_REFUSE(bit, cond) do { if (cond) bad |= (bit); } while (0)
	switch (me->entity) {
	case 11:
		UF_REFUSE(0x8000, v[0] && v[0] != p->ethernet_type);
		UF_REFUSE(0x2000, v[2]);
		UF_REFUSE(0x1000, v[3]);
		UF_REFUSE(0x0800, v[4] > 1);
		/* A tagged frame with its FCS. pon0 has a fixed 1500-byte MTU. */
		UF_REFUSE(0x0100, uf_be16(v + 6) < 1518 || uf_be16(v + 6) > 1522);
		UF_REFUSE(0x0080, v[8]);
		break;
	case 45:
		/* No spanning tree. The other bridge settings have no effect
		 * between two ports with a single host behind one of them. */
		/* Real OLTs enable it anyway. A bridge without a loop has
		 * nothing for it to do. */
		UF_REFUSE(0x8000, v[0] > !!p->tconts);
		UF_REFUSE(0x4000, v[1] > 1);
		UF_REFUSE(0x2000, v[2] > 1);
		UF_REFUSE(0x0100, v[11] > 1);
		break;
	case 47:
		UF_REFUSE(0x2000, v[3] != 1 && v[3] != 3 && v[3] != 5 && v[3] != 11 &&
				  (v[3] != 6 || !p->tconts));
		UF_REFUSE(0x1000, (v[3] == 1 && (!p->ethernet || uf_be16(v + 4) != p->ethernet)) ||
				  (v[3] == 11 && (!p->veip || uf_be16(v + 4) != p->veip)));
		UF_REFUSE(0x0200, v[10] > 1);
		break;
	case 84:
		UF_REFUSE(0x4000, !uf_filter_kind(v[24]));
		UF_REFUSE(0x2000, v[25] > UF_FILTER_VIDS);
		for (i = 0; (uf_filter_kind(v[24]) & 4) && i < v[25] && i < UF_FILTER_VIDS; i++) {
			vid = uf_be16(v + 2 * i) & 4095;
			/* An OLT can fill in the second VID later. */
			UF_REFUSE(0x8000, (!vid && !p->tconts) || vid >= UF_DSA_FIRST_VID);
		}
		break;
	case 130:
		UF_REFUSE(0x8000, uf_be16(v) != 0xffff);
		UF_REFUSE(0x0040, v[18] > 1);
		UF_REFUSE(0x0010, v[43] > 7);
		UF_REFUSE(0x0008, v[44]);
		break;
	case 171:
		UF_REFUSE(0x8000, v[0] && v[0] != 2 && v[0] != 10);
		UF_REFUSE(0x0200, (v[0] == 2 && (!p->ethernet || uf_be16(v + 8) != p->ethernet)) ||
				  (v[0] == 10 && (!p->veip || uf_be16(v + 8) != p->veip)));
		UF_REFUSE(0x0800, v[7]);
		UF_REFUSE(UF_ME_TABLE, uf_tag_range(b, &range));
		break;
	case 264:
		UF_REFUSE(0x4000, v[2] > 1);
		break;
	case 281:
		/* G.988 9.2.5. Legacy bridge and mapper options remain valid.
		 * The two unused attributes are zero even with a legacy GAL. */
		UF_REFUSE(0x4000, v[2] != 0 && v[2] != 1 && v[2] != 5);
		UF_REFUSE(0x1000, uf_be16(v + 5));
		UF_REFUSE(0x0100, v[10]);
		break;
	case 329:
		UF_REFUSE(0x8000, v[0] > 1);
		break;
	}
#undef UF_REFUSE
	return bad;
}

/* The first eight bytes identify a row. All ones in the rest delete it. */
static inline int uf_tag_store(struct uf_bridge_mib *b, const unsigned char *row)
{
	unsigned int at = 0, i;
	int order = 1;

	while (at < b->rules && (order = memcmp(b->rule[at], row, 8)) < 0)
		at++;
	for (i = 8; i < 16 && row[i] == 0xff; i++)
		;
	if (i == 16) {
		if (at == b->rules || order)
			return 0;
		b->rules--;
		memmove(b->rule[at], b->rule[at + 1], (b->rules - at) * 16U);
		memset(b->rule[b->rules], 0, 16);
		return 0;
	}
	if (at == b->rules || order) {
		if (b->rules == UF_TAG_RULES)
			return 1;
		memmove(b->rule[at + 1], b->rule[at], (b->rules - at) * 16U);
		b->rules++;
	}
	memcpy(b->rule[at], row, 16);
	return 0;
}

/* The three rules every new table starts with. Forward unchanged. */
static const unsigned char uf_tag_defaults[3][16] = {
	{ 0xe8, 0, 0, 0, 0xe8, 0, 0, 0, 0, 15, 0, 0, 0, 15 },
	{ 0xf8, 0, 0, 0, 0xe8, 0, 0, 0, 0, 15, 0, 0, 0, 15 },
	{ 0xf8, 0, 0, 0, 0xf8, 0, 0, 0, 0, 15, 0, 0, 0, 15 },
};

/* Some OLTs use the reserved instance ID for a multicast bridge port.
 * The port must stay multicast when a Set changes its termination point. */
static inline int uf_bridge_reserved(const struct uf_mib_profile *p, const struct uf_me *me)
{
	return me->id == 0xffff && (!p->tconts || me->entity != 47 || me->value[3] != 6);
}

static inline unsigned int uf_bridge_create(const struct uf_mib_profile *p, struct uf_bridge_mib *b,
					    const struct uf_me_class *c, unsigned int id,
					    const unsigned char *v, size_t len, unsigned int *bad)
{
	struct uf_me *me = NULL;
	unsigned int i, reserved;

	if (uf_me_find(b, c->entity, id))
		return 7;
	for (i = UF_SLOT_BRIDGE; i < UF_SLOTS && !me; i++)
		if (b->me[i].entity == c->entity && !b->me[i].present)
			me = &b->me[i];
	if (!me)
		return 1;
	me->id = id;
	me->present = 1;
	for (i = 0; i < 16; i++) {
		unsigned int bit = 0x8000U >> i;

		if (!(c->create & bit))
			continue;
		if (c->known & bit)
			memcpy(me->value + uf_me_offset(c, bit), v, c->size[i]);
		else if (len < c->size[i])
			break; /* Trailing optional attributes, not stored. */
		v += c->size[i];
		len -= c->size[i];
	}
	if (c->entity == 171) {
		uf_put16(me->value + 1, UF_TAG_RULES);
		uf_put16(me->value + 3, 0x8100);
		uf_put16(me->value + 5, 0x8100);
		memcpy(b->rule, uf_tag_defaults, sizeof(uf_tag_defaults));
		b->rules = 3;
	}
	reserved = uf_bridge_reserved(p, me);
	*bad = reserved ? 0 : uf_me_refused(p, b, me);
	return *bad || reserved ? 3 : 0;
}

/* Unsupported optional attributes are skipped and reported. The rest of
 * the command is applied as a whole or refused as a whole. */
static inline int uf_bridge_set(const struct uf_mib_profile *p, struct uf_bridge_mib *b,
				const struct uf_me_class *c, unsigned int id,
				const unsigned char *v, size_t len, unsigned int *bad)
{
	unsigned int mask = uf_be16(v), i;
	struct uf_me *me, queue, before;

	v += 2;
	len -= 2;
	if (c->entity == 277) {
		if (!uf_me_read(p, b, 277, id, &queue))
			return 5;
		me = &queue;
	} else {
		me = uf_me_find(b, c->entity, id);
		if (!me)
			return 5;
	}
	before = *me;
	if (!mask || (mask & c->known & ~c->write))
		return 3;
	for (i = 0; i < 16; i++) {
		unsigned int bit = 0x8000U >> i;

		if (!(mask & bit))
			continue;
		if (len < c->size[i])
			return -EMSGSIZE;
		if (!(c->known & bit))
			;
		else if (!uf_me_table(c, bit))
			memcpy(me->value + uf_me_offset(c, bit), v, c->size[i]);
		else if (uf_tag_store(b, v))
			return 1;
		v += c->size[i];
		len -= c->size[i];
	}
	if (c->entity == 277) {
		/* G.988 9.2.10 note 4. No profile advertises flexible port
		 * or priority assignment, even for a Set of the current value. */
		if (mask & 0x0400)
			return 3;
		/* The scheduler is fixed. With one data GEM a queue competes
		 * with no other, so any nonzero weight is already honoured. */
		if ((!queue.value[11] && !p->tconts) || queue.value[12] || queue.value[13] > 1)
			return 3;
		before.value[11] = queue.value[11];
		before.value[13] = queue.value[13];
		if (memcmp(before.value, queue.value, sizeof(before.value)))
			return 3;
		b->queue[queue.present - 1].weight = queue.value[11];
		b->queue[queue.present - 1].pressure = queue.value[13];
	} else if (uf_bridge_reserved(p, me) || uf_me_refused(p, b, me)) {
		return 3;
	}
	*bad = mask & ~c->known;
	/* Multicast is never forwarded here. Take its address tables and
	 * drop them, since an OLT can abandon the session at a refusal. */
	if (c->entity == 281)
		*bad &= ~0x00c0U;
	return *bad ? 9 : 0;
}

/* Change a draft. The caller discards it unless the result is 0 or 9. */
static inline int uf_bridge_request(const struct uf_mib_profile *p, struct uf_bridge_mib *b,
				    const struct uf_me_class *c, unsigned int operation,
				    unsigned int id, const unsigned char *v, size_t len,
				    unsigned int *bad)
{
	unsigned int i, need = 0;
	struct uf_me *me;

	*bad = 0;
	switch (operation) {
	case 0x44:
		if (!c->create)
			return 2;
		for (i = 0; i < 16; i++)
			if (c->create & c->known & (0x8000U >> i))
				need += c->size[i];
		return len < need ? -EMSGSIZE : (int)uf_bridge_create(p, b, c, id, v, len, bad);
	case 0x46:
		if (!c->create)
			return 2;
		me = uf_me_find(b, c->entity, id);
		if (!me)
			return 5;
		me->id = me->present = 0;
		memset(me->value, 0, sizeof(me->value));
		if (c->entity == 171) {
			memset(b->rule, 0, sizeof(b->rule));
			b->rules = 0;
		}
		return 0;
	case 0x48:
		return len < 2 ? -EMSGSIZE : uf_bridge_set(p, b, c, id, v, len, bad);
	default:
		return 2;
	}
}

/* Derive the service from the pointers. A dangling pointer or a missing ME
 * keeps it waiting. A combination with no equivalent here is an error. */
static inline int uf_bridge_derive(const struct uf_mib_profile *p, const struct uf_bridge_mib *b,
				   struct uf_path *path)
{
	const struct uf_me *me = b->me, *uni = NULL, *ani = NULL;
	const struct uf_me *filter = &me[UF_SLOT_FILTER], *mapper = &me[UF_SLOT_MAPPER];
	const struct uf_me *tags = &me[UF_SLOT_TAGS];
	struct uf_tag_range range = { .any = 1, .to = { .native = 1 } };
	unsigned int i, id, kind = 3, ready;

	path->handoff = UF_HANDOFF_NONE;
	memset(&path->grant, 0, sizeof(path->grant));
	if (!uf_bridged(p))
		return 0;
	for (i = UF_SLOT_PORT; i <= UF_SLOT_OTHER_PORT; i++) {
		const struct uf_me **side = me[i].value[3] == 1 || me[i].value[3] == 11 ? &uni : &ani;

		if (!me[i].present)
			continue;
		if (*side)
			return -EINVAL;
		*side = &me[i];
	}
	if (uni && ani && !memcmp(uni->value, ani->value, 3))
		return -EINVAL; /* Same port number on the same bridge. */
	if (uni && filter->present && filter->id == uni->id)
		return -EINVAL;
	if (tags->present && tags->value[0] ?
	    uni && (tags->value[0] == 2) != (uni->value[3] == 1) :
	    tags->present && ani && uf_be16(tags->value + 8) == ani->id)
		return -EINVAL;
	if (!path->created)
		return 0;
	path->handoff = UF_HANDOFF_WAIT;
	ready = me[UF_SLOT_BRIDGE].present && uni && ani && path->iw_present &&
		uf_be16(uni->value) == me[UF_SLOT_BRIDGE].id &&
		uf_be16(ani->value) == me[UF_SLOT_BRIDGE].id &&
		(!filter->present || filter->id == ani->id) &&
		(!tags->present || tags->value[0] || uf_be16(tags->value + 8) == uni->id);
	if (!ready)
		return 0;
	/* A lock in the UNI-G or in the matching termination point. */
	if (uni->value[3] == 1 ? me[UF_SLOT_UNI].value[2] || me[UF_SLOT_ETHERNET].value[4] :
	    me[UF_SLOT_VIRTUAL_UNI].value[2] || me[UF_SLOT_VEIP].value[0])
		return 0;
	id = uf_be16(ani->value + 4);
	if (ani->value[3] == 5) {
		if (path->mapper || id != path->iw || path->bridge != me[UF_SLOT_BRIDGE].id)
			return 0;
	} else {
		if (!path->mapper || !mapper->present || id != mapper->id || path->bridge != id)
			return 0;
		/* A null pointer discards a priority. This path cannot. */
		for (i = 0; i < 8; i++)
			if (uf_be16(mapper->value + 2 + 2 * i) != path->iw)
				return 0;
	}
	if (tags->present && uf_tag_range(b, &range))
		return -EINVAL;
	if (filter->present)
		kind = uf_filter_kind(filter->value[24]);
	path->grant.native = range.to.native && (kind & 1);
	if ((kind & 2) && range.any) {
		for (i = 0; i < range.not.count; i++)
			if (!uf_vid_listed(&range.to, range.not.vid[i]))
				uf_vid_add(&path->grant, range.not.vid[i]);
		path->handoff = UF_HANDOFF_OPEN;
		return 0;
	}
	if (kind & 2)
		for (i = 0; i < range.to.count; i++)
			uf_vid_add(&path->grant, range.to.vid[i]);
	for (i = 0; (kind & 4) && i < filter->value[25] && i < UF_FILTER_VIDS; i++) {
		id = uf_be16(filter->value + 2 * i) & 4095;
		if (!id)
			continue;
		if (uf_vid_listed(&range.to, id) || (range.any && !uf_vid_listed(&range.not, id)))
			uf_vid_add(&path->grant, id);
	}
	if (path->grant.native || path->grant.count)
		path->handoff = UF_HANDOFF_EXACT;
	return 0;
}

/* G.988 9.2.3: validate both queue directions even on a single-GEM data path. */
static inline unsigned int uf_queues_refused(const struct uf_mib_profile *p, unsigned int tcont,
					     const struct uf_path *path)
{
	unsigned int i, up = 0x1000, down = 0x0200, bad = 0;

	if (!uf_bridged(p) || !path->created)
		return 0;
	if (!path->downstream || path->downstream == 0xffff)
		down = 0;
	for (i = 0; i < p->queues; i++) {
		if (p->queue[i].id == path->upstream && (path->upstream & 0x8000) &&
		    p->queue[i].port == tcont)
			up = 0;
		if (p->queue[i].id == path->downstream && !(path->downstream & 0x8000))
			down = 0;
	}
	if (path->passive)
		return down;
	if (p->tconts && uf_me_class(280))
		return up | down;
	if (path->us_descriptor && path->us_descriptor != 0xffff)
		bad |= 0x0800;
	if (path->ds_descriptor && path->ds_descriptor != 0xffff)
		bad |= 0x0080;
	return bad | up | down;
}

/* A baseline row has room for 26 value bytes. Tables stay out. */
static inline unsigned int uf_me_split(unsigned int entity, int ext, unsigned int *rest)
{
	unsigned int first = uf_me_class(entity)->known;

	if (entity == 171)
		first &= ~UF_ME_TABLE;
	*rest = ext ? 0 : entity == 131 ? 0x2000 : entity == 130 ? 0x0020 : 0;
	return first & ~*rest;
}

/* Rows of the MIB Upload, after those of uf_mib_rows(). */
static inline unsigned int uf_bridge_rows(const struct uf_mib_profile *p,
					  const struct uf_bridge_mib *b, int ext,
					  unsigned int seq, unsigned int *entity,
					  unsigned int *id, unsigned int *mask)
{
	unsigned int i, count = 0;

	if (!uf_bridged(p))
		return 0;
	for (i = 0; i < UF_SLOTS + p->queues; i++) {
		unsigned int slot = i < UF_SLOTS;
		unsigned int me = slot ? b->me[i].entity : 277, rest, first;

		if (slot && !b->me[i].present)
			continue;
		first = uf_me_split(me, ext, &rest);
		for (; first; first = rest, rest = 0) {
			if (count++ != seq)
				continue;
			*entity = me;
			*id = slot ? b->me[i].id : p->queue[i - UF_SLOTS].id;
			*mask = first;
		}
	}
	return count;
}
#endif
