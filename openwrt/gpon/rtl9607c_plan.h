/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_PLAN_H
#define UF_RTL9607C_PLAN_H

#include "rtl9607c_bridge.h"
#include "rtl9607c_data.h"

/* What the board owner releases to the PON data path. Every number is the
 * owner's. Nothing here has a default. The OLT chooses CTP instances and
 * VLANs, so they never appear: the committed path supplies them. */
struct uf_plan_slot { unsigned int slot, local_us; };
struct uf_plan_queue { unsigned int id, selector_ds; };
struct uf_data_plan {
	const struct uf_plan_slot *slot;	/* order in which Alloc-IDs take them */
	const struct uf_plan_queue *queue;	/* downstream Priority Queue instances */
	unsigned int slots, queues, rx_sid, tx_sid, traffic, parked_us, parked_ds;
	unsigned int management_slot, management_sid;
	unsigned int shared_us;	/* data queue on the management slot, ~0 refuses */
	unsigned int bare;	/* serve a MIB without bridge entities */
	struct uf_service_vlans vlans;	/* only where the OLT leaves the choice */
};
#define UF_PLAN_SLOTS 8U

/* Alloc-ID of each plan slot. Zero is empty: explicit IDs start at 256.
 * The table of the MAC has the same entries, so a T-CONT answers its
 * grants from the assignment on, before any service uses it. */
struct uf_plan_allocs { unsigned int id[UF_PLAN_SLOTS]; };

static inline int uf_plan_valid(const struct uf_data_plan *p, const struct uf_mib_profile *mib)
{
	unsigned int i, j;

	if (!p || !p->slot || !p->slots || p->slots > UF_PLAN_SLOTS || !p->queue || !p->queues ||
	    p->rx_sid > UF_MAX_SID || p->tx_sid > UF_MAX_SID || p->management_slot >= 32 ||
	    p->rx_sid == p->management_sid || p->tx_sid == p->management_sid ||
	    (p->traffic & ~0x11U) != 2 || p->parked_us > 127 || p->parked_ds > 2 ||
	    (p->shared_us != ~0U && p->shared_us > 31) ||
	    ((p->vlans.native || p->vlans.count) && !uf_vlans_valid(&p->vlans)))
		return 0;
	for (i = 0; i < p->slots; i++) {
		const struct uf_plan_slot *a = &p->slot[i];

		if (a->slot >= 32 || a->local_us > 31 || a->slot == p->management_slot ||
		    (a->slot >= 24 && a->local_us == 31) ||
		    (p->shared_us != ~0U && a->slot / 8 == p->management_slot / 8 &&
		     a->local_us == p->shared_us))
			return 0;
		for (j = 0; j < i; j++)
			if (a->slot == p->slot[j].slot ||
			    (a->slot / 8 == p->slot[j].slot / 8 && a->local_us == p->slot[j].local_us))
				return 0;
	}
	/* Without bridge entities there may be no queue table to check. */
	if (!mib->queue)
		return p->queues == 1 && p->queue[0].selector_ds <= 2 && p->bare;
	for (i = 0; i < p->queues; i++) {
		if (p->queue[i].selector_ds > 2)
			return 0;
		for (j = 0; j < i; j++)
			if (p->queue[i].id == p->queue[j].id)
				return 0;
		for (j = 0; p->queue[i].id && j < mib->queues && mib->queue[j].id != p->queue[i].id; j++)
			;
		if (p->queue[i].id && j == mib->queues)
			return 0;
	}
	for (i = 0; i < mib->queues; i++)
		if (mib->queue[i].id & 0x8000)
			return 1;
	return 0;
}

static inline unsigned int uf_plan_find(const struct uf_data_plan *p, const struct uf_plan_allocs *a,
					unsigned int alloc)
{
	unsigned int i;

	for (i = 0; i < p->slots; i++)
		if (a->id[i] == alloc)
			break;
	return i;
}

/* The Alloc-ID keeps its slot until the OLT withdraws it. A T-CONT of the
 * MIB has no slot of its own, it uses the slot of its Alloc-ID. */
static inline int uf_plan_layout(const struct uf_data_plan *p, const struct uf_plan_allocs *a,
				 unsigned int onu_id, unsigned int tcont, const struct uf_path *path,
				 struct uf_queue_layout *out, unsigned int *local_us,
				 unsigned int *selector_ds)
{
	unsigned int i, q, down = path->downstream == 0xffff ? 0 : path->downstream;

	*out = (struct uf_queue_layout){ 0 };
	for (q = 0; q < p->queues && p->queue[q].id != down; q++)
		;
	/* An OLT can name a queue that this unit does not have. */
	for (i = 0; q == p->queues && i < p->queues; i++)
		if (!p->queue[i].id)
			q = i;
	if (q == p->queues)
		return -EACCES;
	if (path->alloc == onu_id) {
		if (p->shared_us == ~0U)
			return -EACCES;
		out->tcont_slot = p->management_slot;
		*local_us = p->shared_us;
	} else {
		i = path->alloc >= 256 ? uf_plan_find(p, a, path->alloc) : p->slots;
		if (i == p->slots)
			return -ENOENT;
		out->tcont_slot = p->slot[i].slot;
		*local_us = p->slot[i].local_us;
	}
	*selector_ds = p->queue[q].selector_ds;
	out->tcont = tcont;
	out->ctp = path->ctp;
	out->upstream = path->upstream;
	out->downstream = path->downstream;
	out->us_descriptor = path->us_descriptor;
	out->ds_descriptor = path->ds_descriptor;
	out->rx_sid = p->rx_sid;
	out->tx_sid = p->tx_sid;
	out->traffic = p->traffic;
	return 0;
}

/* The OLT's VLANs where it states them, the owner's where it does not. */
static inline int uf_plan_vlans(const struct uf_data_plan *p, const struct uf_path *path,
				struct uf_service_vlans *out)
{
	if (path->handoff == UF_HANDOFF_EXACT)
		*out = path->grant;
	else if (path->handoff == UF_HANDOFF_OPEN || (path->handoff == UF_HANDOFF_NONE && p->bare))
		*out = p->vlans;
	else
		return -EACCES;
	return uf_vlans_valid(out) && uf_handoff_permits(path, out) ? 0 : -EACCES;
}
#endif
