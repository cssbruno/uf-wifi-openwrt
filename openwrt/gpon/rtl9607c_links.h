/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_LINKS_H
#define UF_RTL9607C_LINKS_H

#include "rtl9607c_bridge.h"

/* Several GEM connections. Many OLTs provision one per service, each with
 * its own T-CONT, mapper, bridge port and VLAN filter, plus one or more
 * for multicast. This ONU carries a single service. Keep them all in the
 * MIB, so that the OLT can finish, and hand only one to the driver.
 *
 * Each command works on a view that holds just the instance it names. The
 * single-connection code validates that view. `path` in the channel stays
 * the selected connection, or none.
 */
#define UF_LINKS 12U     /* GEM CTPs, each with at most one interworking TP. */
#define UF_LINK_GALS 4U
#define UF_LINK_MES 48U
#define UF_LINK_TAGS 2U

struct uf_links {
	struct {
		unsigned short alloc;
		unsigned char assigned, chosen;
	} tcont[UF_TCONT_LIMIT];
	struct uf_path path[UF_LINKS];
	struct {
		unsigned short present, id, payload;
	} gal[UF_LINK_GALS];
	struct uf_me me[UF_LINK_MES];
	struct {
		unsigned short id, present, rules;
		unsigned char rule[UF_TAG_RULES][16];
	} tags[UF_LINK_TAGS];
};

static inline unsigned int uf_links_owner(const struct uf_links *l, unsigned int alloc)
{
	unsigned int i;

	for (i = 0; i < UF_TCONT_LIMIT; i++)
		if (l->tcont[i].assigned && l->tcont[i].alloc == alloc)
			break;
	return i;
}

/* The instance a command names, and the T-CONT it belongs to. */
struct uf_link_view {
	struct uf_path path;
	unsigned int tcont, slot;
};

/* G.984.3 5.5.4 and G.988 9.2.2: a grant belongs to the ONU. Only
 * an OMCI Set names the user T-CONT. A withdrawal suspends that explicit
 * choice until the same grant returns. Alloc-ID zero belongs to ONU 0
 * only when explicitly assigned, never to an empty or released slot. */
static inline void uf_links_bind(const struct uf_mib_profile *p, const struct uf_assignments *set,
				 unsigned int onu_id, struct uf_links *l)
{
	unsigned int i;

	for (i = 0; i < p->tconts && i < UF_TCONT_LIMIT; i++)
		l->tcont[i].assigned = l->tcont[i].chosen &&
			(l->tcont[i].assigned || l->tcont[i].alloc) &&
			uf_allocated(set, onu_id, l->tcont[i].alloc);
}

static inline unsigned int uf_links_path(const struct uf_links *l, unsigned int entity,
					 unsigned int id)
{
	unsigned int i;

	for (i = 0; i < UF_LINKS; i++)
		if (entity == 268 ? l->path[i].created && l->path[i].ctp == id :
		    l->path[i].iw_present && l->path[i].iw == id)
			break;
	return i;
}

static inline unsigned int uf_links_gal(const struct uf_links *l, unsigned int id)
{
	unsigned int i;

	for (i = 0; i < UF_LINK_GALS; i++)
		if (l->gal[i].present && l->gal[i].id == id)
			break;
	return i;
}

/* G.988 9.2.3, 9.2.5 and 9.2.7. Multicast IWs are stored separately
 * from the CTP's Ethernet IW. Their first attribute names the CTP and
 * their optional legacy association uses the GAL pointer (attribute 7). */
static inline int uf_links_multicast_ref(const struct uf_links *l, unsigned int entity,
					 unsigned int id)
{
	unsigned int i, offset = entity == 268 ? 0 : uf_me_offset(uf_me_class(281), 0x0200);

	for (i = 0; i < UF_LINK_MES; i++)
		if (l->me[i].present && l->me[i].entity == 281 &&
		    uf_be16(l->me[i].value + offset) == id)
			return 1;
	return 0;
}

/* Load the instance named by a normalized command. For a Create, load
 * what the new instance points to. An unknown instance leaves the view
 * empty and refers to the first T-CONT, so that the checks refuse it. */
static inline void uf_links_view(const struct uf_mib_profile *p, const struct uf_links *l,
				 unsigned int tcont, const unsigned char *m,
				 struct uf_link_view *v)
{
	unsigned int entity = uf_be16(m + 4), id = uf_be16(m + 6), create = m[2] == 0x44, i, g;

	memset(v, 0, sizeof(*v));
	v->tcont = tcont;
	v->slot = ~0U;
	switch (entity) {
	case 262:
		if (id < tcont || id - tcont >= p->tconts)
			return;
		v->slot = id - tcont;
		v->tcont = id;
		v->path.assigned = l->tcont[v->slot].assigned;
		v->path.alloc = l->tcont[v->slot].alloc;
		v->path.chosen = l->tcont[v->slot].chosen;
		return;
	case 272:
		g = uf_links_gal(l, id);
		for (i = 0; g == UF_LINK_GALS && create && i < UF_LINK_GALS; i++)
			if (!l->gal[i].present)
				g = i;
		if (g == UF_LINK_GALS)
			return;
		v->slot = g;
		v->path.gal_present = l->gal[g].present;
		v->path.gal = l->gal[g].id;
		v->path.payload = l->gal[g].payload;
		for (i = 0; i < UF_LINKS; i++)
			v->path.iw_present |= l->path[i].iw_present && l->gal[g].present &&
					      l->path[i].gal == id;
		return;
	case 266:
	case 268:
		i = uf_links_path(l, entity, id);
		if (i == UF_LINKS && create && entity == 266)
			i = uf_links_path(l, 268, uf_be16(m + 8));
		for (g = 0; i == UF_LINKS && create && entity == 268 && g < UF_LINKS; g++)
			if (!l->path[g].created)
				i = g;
		if (i == UF_LINKS)
			return;
		v->slot = i;
		v->path = l->path[i];
		if (v->path.created && !v->path.passive)
			v->tcont = v->path.tcont;
		if (create && entity == 268 && !v->path.created) {
			id = uf_be16(m + 10);
			if (id >= tcont && id - tcont < p->tconts)
				v->tcont = id;
		}
		/* The IW TP keeps its profile. A new one names it. */
		if (entity == 266 && !v->path.iw_present && create) {
			g = uf_links_gal(l, uf_be16(m + 15));
			v->path.gal_present = g < UF_LINK_GALS;
			v->path.gal = g < UF_LINK_GALS ? l->gal[g].id : 0;
		}
		return;
	}
}

/* Downstream-only connections. Direction 2 belongs to multicast and to
 * interworking option 6, downstream broadcast. Neither is ever carried,
 * so only the downstream queue pointer needs validation. */
static inline int uf_links_passive(const struct uf_assignments *set, const unsigned char *m,
				   struct uf_path *path)
{
	unsigned int id = uf_be16(m + 8);

	if (uf_be16(m + 4) == 268) {
		if (path->created)
			return -EEXIST;
		if (id >= UF_PORT_LIMIT || (set->configured && id == set->omcc))
			return -EINVAL;
		*path = (struct uf_path){
			.created = 1, .passive = 1, .ctp = uf_be16(m + 6), .gem = id,
			.upstream = uf_be16(m + 13), .us_descriptor = uf_be16(m + 15),
			.downstream = uf_be16(m + 17), .ds_descriptor = uf_be16(m + 19),
			.keyring = m[21],
		};
		return 0;
	}
	if (path->iw_present)
		return -EEXIST;
	if (m[10] != 6)
		return -EINVAL;
	path->iw_present = 1;
	path->iw = uf_be16(m + 6);
	path->bridge = uf_be16(m + 11);
	path->iw_tp = uf_be16(m + 13);
	path->gal = uf_be16(m + 15);
	return 0;
}

/* Change a draft. The caller discards it on any error. */
static inline int uf_links_request(const struct uf_mib_profile *p, const struct uf_assignments *set,
				   unsigned int onu_id, struct uf_links *l, unsigned int tcont,
				   const unsigned char *m, size_t len, struct uf_link_view *v)
{
	unsigned int entity = uf_be16(m + 4), id = uf_be16(m + 6), create = m[2] == 0x44;
	int err, passive;

	uf_links_view(p, l, tcont, m, v);
	passive = create && ((entity == 268 && m[12] == 2) ||
			     (entity == 266 && v->path.passive && !v->path.iw_present));
	if (create && v->slot == ~0U && entity != 266)
		return -ENOSPC;
	if (passive)
		err = uf_links_passive(set, m, &v->path);
	else
		err = uf_path_request(set, onu_id, v->tcont, 1, m, len, &v->path);
	if (err)
		return err;
	if (v->slot == ~0U)
		return -ENOENT;
	if (m[2] == 0x46 && (entity == 268 || entity == 272) && uf_links_multicast_ref(l, entity, id))
		return -EBUSY;
	switch (entity) {
	case 262:
		/* A second T-CONT cannot take an Alloc-ID already in use. */
		if (v->path.assigned) {
			unsigned int owner = uf_links_owner(l, v->path.alloc);

			if (owner < UF_TCONT_LIMIT && owner != v->slot)
				return -EINVAL;
		}
		l->tcont[v->slot].assigned = v->path.assigned;
		l->tcont[v->slot].chosen = v->path.chosen;
		l->tcont[v->slot].alloc = v->path.alloc;
		return 0;
	case 272:
		memset(&l->gal[v->slot], 0, sizeof(l->gal[0]));
		if (!v->path.gal_present)
			return 0;
		l->gal[v->slot].present = 1;
		l->gal[v->slot].id = id;
		l->gal[v->slot].payload = v->path.payload;
		return 0;
	case 266:
		if (!v->path.iw_present)
			v->path.gal_present = v->path.gal = 0;
		break;
	case 268:
		if (create && !passive)
			v->path.tcont = v->tcont;
		if (!v->path.created)
			memset(&v->path, 0, sizeof(v->path));
		break;
	default:
		return -EOPNOTSUPP;
	}
	l->path[v->slot] = v->path;
	return 0;
}

static inline const struct uf_me *uf_links_me(const struct uf_links *l, unsigned int entity,
					      unsigned int id)
{
	unsigned int i;

	for (i = 0; i < UF_LINK_MES; i++)
		if (l->me[i].present && l->me[i].entity == entity && l->me[i].id == id)
			return &l->me[i];
	return NULL;
}

static inline void uf_links_place(const struct uf_links *l, struct uf_bridge_mib *b,
				  unsigned int slot, const struct uf_me *me)
{
	unsigned int i;

	if (!me)
		return;
	b->me[slot] = *me;
	for (i = 0; me->entity == 171 && i < UF_LINK_TAGS; i++)
		if (l->tags[i].present && l->tags[i].id == me->id) {
			memcpy(b->rule, l->tags[i].rule, sizeof(b->rule));
			b->rules = l->tags[i].rules;
		}
}

/* Show one created instance to the single-connection code. The instances
 * the ONU itself creates always stay in the bridge. */
static inline void uf_links_stage(const struct uf_links *l, unsigned int entity, unsigned int id,
				  struct uf_bridge_mib *b)
{
	unsigned int i;

	for (i = UF_SLOT_BRIDGE; i < UF_SLOTS; i++) {
		unsigned int kind = b->me[i].entity;

		memset(&b->me[i], 0, sizeof(b->me[i]));
		b->me[i].entity = kind;
	}
	memset(b->rule, 0, sizeof(b->rule));
	b->rules = 0;
	for (i = UF_SLOT_BRIDGE; i < UF_SLOTS; i++)
		if (b->me[i].entity == entity) {
			uf_links_place(l, b, i, uf_links_me(l, entity, id));
			return;
		}
}

/* Store the staged instance again. Clear it from the bridge. Return an
 * OMCI result code. */
static inline unsigned int uf_links_keep(struct uf_links *l, unsigned int entity, unsigned int id,
					 struct uf_bridge_mib *b)
{
	const struct uf_me *me = uf_me_find(b, entity, id);
	unsigned int i, at = UF_LINK_MES, tag = UF_LINK_TAGS;

	for (i = UF_LINK_MES; i--; )
		if (l->me[i].present ? l->me[i].entity == entity && l->me[i].id == id :
		    at == UF_LINK_MES || !l->me[at].present)
			at = i;
	for (i = UF_LINK_TAGS; entity == 171 && i--; )
		if (l->tags[i].present ? l->tags[i].id == id :
		    tag == UF_LINK_TAGS || !l->tags[tag].present)
			tag = i;
	if (me && (at == UF_LINK_MES || (entity == 171 && tag == UF_LINK_TAGS)))
		return 1;
	if (at < UF_LINK_MES)
		memset(&l->me[at], 0, sizeof(l->me[at]));
	if (tag < UF_LINK_TAGS)
		memset(&l->tags[tag], 0, sizeof(l->tags[tag]));
	if (me) {
		l->me[at] = *me;
		if (entity == 171) {
			l->tags[tag].id = id;
			l->tags[tag].present = 1;
			l->tags[tag].rules = b->rules;
			memcpy(l->tags[tag].rule, b->rule, sizeof(b->rule));
		}
	}
	uf_links_stage(l, 0, 0, b);
	return 0;
}

static inline int uf_links_grants(const struct uf_path *path, unsigned int vid)
{
	int listed = vid ? uf_vid_listed(&path->grant, vid) : !!path->grant.native;

	if (path->handoff == UF_HANDOFF_EXACT)
		return listed;
	return path->handoff == UF_HANDOFF_OPEN && (vid ? !listed : listed);
}

/* The tagging table that belongs to one subscriber port. */
static inline const struct uf_me *uf_links_tags(const struct uf_links *l, const struct uf_me *uni)
{
	unsigned int i;

	for (i = 0; i < UF_LINK_MES; i++) {
		const struct uf_me *t = &l->me[i];
		unsigned int id = uf_be16(t->value + 8);

		if (t->present && t->entity == 171 &&
		    (t->value[0] ? (t->value[0] == 2) == (uni->value[3] == 1) &&
				   id == uf_be16(uni->value + 4) : id == uni->id))
			return t;
	}
	return NULL;
}

/* Judge one pair of ports. Return 2 when the MIB alone grants the VLAN.
 *
 * Return 1 when only the PON side does: the VLAN filter of the connection
 * lists the VLAN, but the tagging table of the subscriber port drops it.
 * Several OLTs provision exactly that and leave the tag to the router in
 * the ONU. The vendor's software then takes the VLAN from its own settings
 * and only the filter from the OLT. Do the same, for that one VLAN. */
static inline int uf_links_judge(const struct uf_mib_profile *p, const struct uf_links *l,
				 const struct uf_me *uni, const struct uf_me *ani,
				 struct uf_bridge_mib *view, struct uf_path *path)
{
	unsigned int pointer = uf_be16(ani->value + 4), i, vid = p->service_vid;
	const struct uf_me *mapper = NULL, *filter = uf_links_me(l, 84, ani->id);

	if (ani->value[3] == 3) {
		mapper = uf_links_me(l, 130, pointer);
		if (!mapper)
			return 0;
		pointer = uf_be16(mapper->value + 2);
	}
	i = uf_links_path(l, 266, pointer);
	if (i == UF_LINKS || l->path[i].passive)
		return 0;
	uf_links_stage(l, 0, 0, view);
	uf_links_place(l, view, UF_SLOT_BRIDGE, uf_links_me(l, 45, uf_be16(uni->value)));
	uf_links_place(l, view, UF_SLOT_PORT, uni);
	uf_links_place(l, view, UF_SLOT_OTHER_PORT, ani);
	uf_links_place(l, view, UF_SLOT_FILTER, filter);
	uf_links_place(l, view, UF_SLOT_MAPPER, mapper);
	uf_links_place(l, view, UF_SLOT_TAGS, uf_links_tags(l, uni));
	*path = l->path[i];
	if (!uf_bridge_derive(p, view, path) && uf_links_grants(path, vid))
		return 2;
	if (!vid || !filter || !(uf_filter_kind(filter->value[24]) & 4))
		return 0;
	view->me[UF_SLOT_TAGS].present = 0;
	*path = l->path[i];
	if (uf_bridge_derive(p, view, path) || path->handoff != UF_HANDOFF_EXACT ||
	    !uf_vid_listed(&path->grant, vid))
		return 0;
	memset(&path->grant, 0, sizeof(path->grant));
	uf_vid_add(&path->grant, vid);
	return 1;
}

/* Find the connection that carries the configured VLAN. Two candidates
 * are a configuration this ONU cannot decide, so none is taken. */
static inline void uf_links_resolve(const struct uf_mib_profile *p, const struct uf_links *l,
				    unsigned int tcont, const struct uf_path *now,
				    struct uf_bridge_mib *view, struct uf_path *next)
{
	unsigned int i, j, pass, hits[3] = { 0 };
	struct uf_path found, best = { 0 };

	for (i = 0; i < UF_LINK_MES; i++) {
		const struct uf_me *ani = &l->me[i];
		int rank = 0;

		if (!ani->present || ani->entity != 47 || (ani->value[3] != 3 && ani->value[3] != 5))
			continue;
		/* The service ends in the router, so ask the virtual port first. */
		for (pass = 0; pass < 2 && rank < 2; pass++)
			for (j = 0; j < UF_LINK_MES; j++) {
				const struct uf_me *uni = &l->me[j];
				int rc;

				if (!uni->present || uni->entity != 47 ||
				    uni->value[3] != (pass ? 1 : 11) ||
				    uf_be16(uni->value) != uf_be16(ani->value))
					continue;
				rc = uf_links_judge(p, l, uni, ani, view, &found);
				if (rc <= rank)
					continue;
				rank = rc;
				if (!hits[2] || rc == 2)
					best = found;
				/* Still check the other ANIs for an ambiguous choice. */
				if (rank == 2)
					break;
			}
		hits[rank]++;
	}
	uf_links_stage(l, 0, 0, view);
	*next = (struct uf_path){ 0 };
	if (hits[2] ? hits[2] == 1 : hits[1] == 1) {
		*next = best;
		i = best.tcont - tcont;
		next->assigned = l->tcont[i].assigned;
		next->alloc = l->tcont[i].alloc;
		next->chosen = l->tcont[i].chosen;
	}
	next->admin = now->admin;
	next->battery = now->battery;
	next->expected_type = now->expected_type;
	next->block = now->block;
	next->sf = now->sf;
	next->sd = now->sd;
}

/* Rows of the MIB Upload after those of the fixed inventory. */
static inline unsigned int uf_links_rows(const struct uf_mib_profile *p, const struct uf_links *l,
					 unsigned int tcont, int ext, unsigned int seq,
					 unsigned int *entity, unsigned int *id, unsigned int *mask)
{
	unsigned int i, count = 0;

#define UF_LINK_ROW(me, inst, bits) do { if (count++ == seq) { *entity = (me); *id = (inst); *mask = (bits); } } while (0)
	for (i = 1; i < p->tconts; i++) /* The first is in the fixed inventory. */
		UF_LINK_ROW(262, tcont + i, 0xe000);
	for (i = 0; i < UF_LINK_GALS; i++)
		if (l->gal[i].present)
			UF_LINK_ROW(272, l->gal[i].id, 0x8000);
	for (i = 0; i < UF_LINKS; i++) {
		if (l->path[i].created)
			UF_LINK_ROW(268, l->path[i].ctp, 0xfa80);
		if (l->path[i].iw_present)
			UF_LINK_ROW(266, l->path[i].iw, 0xf300);
	}
	for (i = 0; i < UF_LINK_MES; i++) {
		unsigned int rest = 0, first;

		if (!l->me[i].present)
			continue;
		first = uf_me_split(l->me[i].entity, ext, &rest);
		UF_LINK_ROW(l->me[i].entity, l->me[i].id, first);
		if (rest)
			UF_LINK_ROW(l->me[i].entity, l->me[i].id, rest);
	}
#undef UF_LINK_ROW
	return count;
}
#endif
