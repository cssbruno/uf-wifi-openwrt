/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. The last recovery gets its service from the owner's
 * plan and the provisioning worker, with the real controller, RX2 adapter
 * and queue map. The expected layout is the one of the exact routes. */
#include "rtl9607c_provision.h"

static struct uf_provision guest_provision;
static const struct uf_plan_slot guest_plan_slots[] = { { 25, 9 }, { 17, 11 } };
static const struct uf_plan_queue guest_plan_queue = { 0x23, 2 };

static int guest_plan_apply(void *ctx, unsigned long long session, const struct uf_change *change)
{
	int err = apply_assignment(ctx, session, change);

	return err ?: uf_provision_apply(&guest_provision, session, change);
}

static void guest_plan_revised(void *ctx)
{
	if (ctx == ctl)
		uf_provision_revised(&guest_provision);
}

static int guest_plan_init(struct uf_scheduler *request, struct uf_queue_route *route,
			   struct uf_rx2_profile *profile, struct uf_qmap_pair *pair)
{
	/* An unrelated Alloc-ID holds the first slot. */
	struct uf_change first = { .type = UF_ASSIGN_ALLOC, .id = 0x700, .enable = 1, .changed = 1 };
	int err;

	uf_provision_stop(&guest_provision);
	guest_provision = (struct uf_provision){
		.c = ctl, .rx2 = &guest_rx2, .inventory = request->inventory, .reader = true,
		.plan = {
			.slot = guest_plan_slots, .slots = ARRAY_SIZE(guest_plan_slots),
			.queue = &guest_plan_queue, .queues = 1, .rx_sid = 53, .tx_sid = 87,
			.traffic = 2, .management_slot = guest_management.tcont_slot,
			.management_sid = guest_management.sid, .shared_us = ~0U, .bare = 1,
			.vlans = { .count = 1, .vid = { 600 } },
		},
		/* Later than the checks between the provisioning steps. */
		.settle_ms = 3000, .retry_ms = 20, .retries = 3,
	};
	err = uf_provision_init(&guest_provision);
	if (err)
		return err;
	/* The session of the coming start. */
	guest_provision.epoch = ctl->gtc.epoch + 1;
	guest_provision.allocs.id[0] = first.id;
	uf_provision_row(&guest_provision, request->tcont, route, pair);
	request->routes = route;
	request->route_count = 1;
	request->apply = guest_plan_apply;
	request->revised = guest_plan_revised;
	profile->count = 1;
	profile->planned = true;
	return 0;
}

static void guest_plan_stop(void)
{
	uf_provision_stop(&guest_provision);
}

/* The caller holds RTNL, which the worker needs. */
static int guest_plan_offered(const struct uf_stream *expected)
{
	const struct uf_stream *s = &ctl->stream;
	const struct uf_provision *p = &guest_provision;
	unsigned int i;

	for (i = 0; i < 12000 && (p->armed || !p->seen_revision); i++) {
		rtnl_unlock();
		usleep_range(1000, 2000);
		rtnl_lock();
	}
	if (p->armed || !p->seen_revision || p->seen_revision != expected->revision ||
	    p->last || p->tries != 1 || p->refused || p->allocs.id[1] != ctl->gtc.path.alloc ||
	    s->generation != expected->generation || s->epoch != expected->epoch ||
	    s->revision != expected->revision || s->encryption != expected->encryption ||
	    ctl->route_count != 1 ||
	    !uf_queue_layout_equal(&ctl->queues_bound, &guest_routes[0].layout)) {
		pr_err("Guest plan: armed %u, last %d, tries %u, generation %u, slot %u\n", p->armed,
		       p->last, p->tries, s->generation, ctl->queues_bound.tcont_slot);
		return p->last ?: -EPROTO;
	}
	pr_info("Guest plan: revision %u served from slot %u after one offer\n", s->revision,
		ctl->queues_bound.tcont_slot);
	return 0;
}
