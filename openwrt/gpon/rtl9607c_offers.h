/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_OFFERS_H
#define UF_RTL9607C_OFFERS_H

#include "rtl9607c_links.h"

/* What the OLT stored and the owner may need to know. For messages only.
 * Nothing here grants a VLAN, and the choice of the service never reads it. */
struct uf_offers {
	unsigned int connections;	/* GEM ports in both directions that lead to a bridge */
	unsigned int open;		/* ANI ports without a demonstrably complete list */
	unsigned int vid[128];		/* one bit for each VLAN named, even on an open port */
	/* GEM ports of the service's mapper for priorities that it does not
	 * have. Frames that the OLT sends there are lost. */
	unsigned int lost, gem[8];
};

static inline unsigned int uf_offers_vid(struct uf_offers *o, unsigned int id)
{
	if (!id || id > 4094)
		return 0;
	o->vid[id / 32] |= 1U << (id % 32);
	return 1;
}

static inline unsigned int uf_offers_filter(struct uf_offers *o, const struct uf_me *filter)
{
	unsigned int i, named = 0;

	if (!filter || !(uf_filter_kind(filter->value[24]) & 4))
		return 0;
	for (i = 0; i < filter->value[25] && i < UF_FILTER_VIDS; i++)
		named += uf_offers_vid(o, uf_be16(filter->value + 2 * i) & 4095);
	return named;
}

/* A table can name a VID and still let every other VID through. Only
 * claim a bound when every surviving tagged output has a known VID. */
static inline unsigned int uf_offers_table(struct uf_offers *o, const struct uf_links *l,
					   const struct uf_me *table, unsigned int *bounded)
{
	unsigned int i, j, named = 0, any = 0;

	for (i = 0; table && i < UF_LINK_TAGS; i++) {
		if (!l->tags[i].present || l->tags[i].id != table->id)
			continue;
		for (j = 0; j < l->tags[i].rules && j < UF_TAG_RULES; j++) {
			const unsigned char *row = l->tags[i].rule[j];
			unsigned int w1 = uf_be32(row + 4), w2 = uf_be32(row + 8), w3 = uf_be32(row + 12);
			unsigned int match = w1 >> 28 == 15 ? 0 : (w1 >> 15) & 0x1fff;
			unsigned int add = (w3 >> 16) & 15, vid = (w3 >> 3) & 0x1fff;

			if (row[0] >> 4 != 15 || w2 >> 30 == 3)
				continue; /* Two tags, or a row that drops. */
			if (add == 15 && w2 >> 30)
				continue; /* Tag stripped. */
			if (add == 15 || vid == UF_ANY_VID)
				vid = match;
			any |= vid == UF_ANY_VID;
			named += uf_offers_vid(o, vid);
		}
		*bounded |= !any;
		break;
	}
	return named;
}

/* The n-th GEM port behind a port of the bridge, or UF_LINKS. */
static inline unsigned int uf_offers_link(const struct uf_links *l, const struct uf_me *ani,
					  unsigned int n)
{
	const struct uf_me *mapper;
	unsigned int at, tp = uf_be16(ani->value + 4), mapped = ani->value[3] == 3;

	if (mapped) {
		mapper = uf_links_me(l, 130, tp);
		if (!mapper)
			return UF_LINKS;
		tp = uf_be16(mapper->value + 2 + 2 * n);
	} else if (n) {
		return UF_LINKS;
	}
	/* Only the mapper uses 0xffff to discard a priority. A direct
	 * bridge pointer names an IW instance, as in uf_bridge_derive(). */
	at = mapped && tp == 0xffff ? UF_LINKS : uf_links_path(l, 266, tp);
	/* An IW can be changed before the old pointer to it is cleared.
	 * Match both ends just as uf_bridge_derive() does for forwarding. */
	if (at == UF_LINKS || l->path[at].passive || l->path[at].mapper != mapped ||
	    l->path[at].bridge != uf_be16(ani->value + (mapped ? 4 : 0)))
		return UF_LINKS;
	return at;
}

static inline void uf_links_offers(const struct uf_links *l, const struct uf_path *path,
				   struct uf_offers *o)
{
	unsigned int i, j, n, at, seen, own, named, ports = 0, peers = 0;

	memset(o, 0, sizeof(*o));
	for (i = 0; i < UF_LINK_MES; i++) {
		const struct uf_me *ani = &l->me[i], *uni;
		unsigned int listed, subscribers = 0, open = 0;

		if (!ani->present || ani->entity != 47 || (ani->value[3] != 3 && ani->value[3] != 5))
			continue;
		/* Only a mapper has eight priority entries. */
		for (n = seen = own = 0; n < (ani->value[3] == 3 ? 8 : 1); n++) {
			at = uf_offers_link(l, ani, n);
			if (at == UF_LINKS)
				continue;
			seen |= 1U << at;
			own |= path->created && path->iw_present && path->mapper &&
			       l->path[at].mapper && l->path[at].bridge == path->bridge &&
			       l->path[at].iw == path->iw;
		}
		if (!seen)
			continue;
		ports |= seen;
		if (own)
			peers |= seen;
		listed = named = uf_offers_filter(o, uf_links_me(l, 84, ani->id));
		/* The ANI list applies to all UNIs. Without it, check each
		 * branch independently, including an unfiltered second UNI. */
		for (j = 0; j < UF_LINK_MES; j++) {
			unsigned int bounded;

			uni = &l->me[j];
			if (!uni->present || uni->entity != 47 ||
			    (uni->value[3] != 1 && uni->value[3] != 11) ||
			    uf_be16(uni->value) != uf_be16(ani->value))
				continue;
			subscribers++;
			if (listed)
				break;
			bounded = uf_offers_filter(o, uf_links_me(l, 84, uni->id));
			named += bounded;
			named += uf_offers_table(o, l, uf_links_table(l, uni, 0), &bounded);
			named += uf_offers_table(o, l, uf_links_table(l, uni, 1), &bounded);
			open |= !bounded;
		}
		o->open += !named || open || !subscribers || !uf_links_me(l, 45, uf_be16(ani->value));
	}
	/* A second bridge port can name the same mapper. Keep the VLANs
	 * from both filters, but count a GEM Port-ID only once, even when
	 * it belongs to multiple CTPs (G.988 9.2.3). Only the selected
	 * mapper, with at most eight entries, contributes lost ports. */
	for (i = 0; i < UF_LINKS; i++) {
		unsigned int aliases = 1U << i, gem = l->path[i].gem;

		if (!(ports & aliases))
			continue;
		for (j = i + 1; j < UF_LINKS; j++)
			if (l->path[j].gem == gem)
				aliases |= 1U << j;
		ports &= ~aliases;
		o->connections++;
		if ((peers & aliases) && gem != path->gem)
			o->gem[o->lost++] = gem;
	}
}
#endif
