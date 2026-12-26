/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_OFFERS_H
#define UF_RTL9607C_OFFERS_H

#include "rtl9607c_links.h"

/* What the OLT stored and the owner may need to know. For messages only.
 * Nothing here grants a VLAN, and the choice of the service never reads it. */
struct uf_offers {
	unsigned int connections;	/* GEM ports in both directions that lead to a bridge */
	unsigned int open;		/* ports of the bridge towards them that name no VLAN */
	unsigned int vid[128];		/* one bit for each VLAN that the others name */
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

/* The VLANs that a tagging table writes or lets through by number. */
static inline unsigned int uf_offers_table(struct uf_offers *o, const struct uf_links *l,
					   const struct uf_me *table)
{
	unsigned int i, j, named = 0;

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
			if (add == 15)
				named += w2 >> 30 ? 0 : uf_offers_vid(o, match);
			else
				named += uf_offers_vid(o, vid == UF_ANY_VID ? match : vid);
		}
	}
	return named;
}

/* The n-th GEM port behind a port of the bridge, or UF_LINKS. */
static inline unsigned int uf_offers_link(const struct uf_links *l, const struct uf_me *ani,
					  unsigned int n)
{
	const struct uf_me *mapper;
	unsigned int at, tp = uf_be16(ani->value + 4);

	if (ani->value[3] == 3) {
		mapper = uf_links_me(l, 130, tp);
		if (!mapper)
			return UF_LINKS;
		tp = uf_be16(mapper->value + 2 + 2 * n);
	} else if (n) {
		return UF_LINKS;
	}
	at = tp == 0xffff ? UF_LINKS : uf_links_path(l, 266, tp);
	return at == UF_LINKS || l->path[at].passive ? UF_LINKS : at;
}

static inline void uf_links_offers(const struct uf_links *l, const struct uf_path *path,
				   struct uf_offers *o)
{
	unsigned int i, j, n, at, seen, own, named;

	memset(o, 0, sizeof(*o));
	for (i = 0; i < UF_LINK_MES; i++) {
		const struct uf_me *ani = &l->me[i], *uni;

		if (!ani->present || ani->entity != 47 || (ani->value[3] != 3 && ani->value[3] != 5))
			continue;
		/* Only a mapper has eight priority entries. */
		for (n = seen = own = 0; n < (ani->value[3] == 3 ? 8 : 1); n++) {
			at = uf_offers_link(l, ani, n);
			if (at == UF_LINKS)
				continue;
			seen |= 1U << at;
			own |= path->created && l->path[at].iw == path->iw;
		}
		if (!seen)
			continue;
		for (at = 0; at < UF_LINKS; at++) {
			if (!(seen & (1U << at)))
				continue;
			o->connections++;
			if (own && l->path[at].iw != path->iw)
				o->gem[o->lost++] = l->path[at].gem;
		}
		named = uf_offers_filter(o, uf_links_me(l, 84, ani->id));
		/* Without a list of its own, the ports on the other side count. */
		for (j = 0, n = named; !n && j < UF_LINK_MES; j++) {
			uni = &l->me[j];
			if (!uni->present || uni->entity != 47 ||
			    (uni->value[3] != 1 && uni->value[3] != 11) ||
			    uf_be16(uni->value) != uf_be16(ani->value))
				continue;
			named += uf_offers_filter(o, uf_links_me(l, 84, uni->id));
			named += uf_offers_table(o, l, uf_links_tags(l, uni));
		}
		o->open += !named;
	}
}
#endif
