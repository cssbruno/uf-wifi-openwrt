// SPDX-License-Identifier: GPL-2.0-only
/* Memory-only. Compile the guest's actual tables into the PC and MIPS
 * tests and report the selected pair for every route, active or not. */
#include "test_qmap_bus.h"
#include "guest_profile.h"

#define ROWS (sizeof(guest_routes) / sizeof(*guest_routes))

/* Emit only accepted offers and the final number of decisions. Exercise
 * the controller's match first, then the scheduler's physical selection. */
static unsigned int decisions;

static void offer(const struct uf_queue_route *routes, const struct uf_qmap_pair *pairs,
		  const struct uf_queue_route *request, bool implicit)
{
	struct uf_queue_layout match;
	unsigned int i;

	decisions++;
	if (!uf_qmap_profile_valid(routes, pairs, ROWS, 0x8001, 1, 64) ||
	    uf_queue_select(routes, ROWS, &request->layout, &request->vlans, 0, implicit, &match))
		return;
	setup(match.tcont_slot, match.tx_sid, 0);
	scheduler.routes = ctl.routes = routes;
	scheduler.count = ctl.route_count = ROWS;
	scheduler.pairs = pairs;
	ctl.gtc.automatic = true;
	ctl.omcc.ops.sid = 64;
	ctl.queues_bound = svc.queues = match;
	svc.rx_sid = match.rx_sid;
	svc.tx_sid = match.tx_sid;
	svc.vlans = request->vlans;
	if (implicit)
		svc.alloc = svc.onu_id;
	assert(!uf_qmap_select(&scheduler, &svc, &scheduler.pair) && !sim.calls);
	scheduler.held = svc;
	for (i = 0; i < ROWS; i++)
		if (uf_queue_layout_equal(&match, &routes[i].layout) &&
		    uf_vlans_equal(&request->vlans, &routes[i].vlans))
			break;
	assert(i < ROWS);
	printf("%u %u %u %u %u %u\n", decisions, i + 1, uf_qmap_upstream(&scheduler),
	       scheduler.pair.selector_ds, match.tcont_slot, match.traffic);
}

static void compare_offers(void)
{
	struct uf_queue_route request, routes[ROWS];
	struct uf_qmap_pair pairs[ROWS];
	unsigned int i;

	assert(ROWS == 3);
	request = guest_routes[1];
	for (i = 0; i < 128 * 128; i++) {
		request.layout.rx_sid = i / 128;
		request.layout.tx_sid = i % 128;
		offer(guest_routes, guest_pairs, &request, false);
	}
	request = guest_routes[0];
	for (i = 0; i < 4096; i++) {
		request.vlans.vid[0] = i;
		offer(guest_routes, guest_pairs, &request, false);
	}
	/* Sweep each group and local queue. Two rows can then contend for
	 * membership, and the implicit Alloc-ID changes the allowed slot. */
	memcpy(routes, guest_routes, sizeof(routes));
	memcpy(pairs, guest_pairs, sizeof(pairs));
	for (i = 0; i < 32 * 32; i++) {
		routes[1].layout.tcont_slot = i / 32;
		pairs[1].local_us = i % 32;
		offer(routes, pairs, &guest_routes[1], false);
		offer(routes, pairs, &guest_routes[1], true);
	}
	printf("total %u\n", decisions);
}

int main(int argc, char **argv)
{
	const unsigned int n = sizeof(guest_routes) / sizeof(*guest_routes);

	assert(n == sizeof(guest_pairs) / sizeof(*guest_pairs));
	assert(uf_qmap_profile_valid(guest_routes, guest_pairs, n, 0x8001, 1, 64));
	if (argc == 2 && !strcmp(argv[1], "--offers")) {
		compare_offers();
		return 0;
	}
	assert(argc == 1);
	for (unsigned int i = 0; i < n; i++) {
		const struct uf_queue_route *r = guest_routes + i;
		const struct uf_queue_layout *l = &r->layout;
		struct uf_qmap_pair p;

		setup(l->tcont_slot, l->tx_sid, 0);
		scheduler.routes = ctl.routes = guest_routes;
		scheduler.count = ctl.route_count = n;
		scheduler.pairs = guest_pairs;
		ctl.gtc.automatic = true;
		ctl.omcc.ops.sid = 64;
		ctl.omcc.ops.tcont_slot = 0;
		ctl.queues_bound = svc.queues = *l;
		svc.rx_sid = l->rx_sid;
		svc.tx_sid = l->tx_sid;
		svc.vlans = r->vlans;
		svc.lower = &other;
		assert(uf_qmap_select(&scheduler, &svc, &p) == -ESTALE && !sim.calls);
		svc.lower = &lower;
		assert(!uf_qmap_select(&scheduler, &svc, &p) && !sim.calls);
		printf("%u %u %u %u %u %u %u %u %u %u %u %u %u %u %u",
		       l->tcont, l->ctp, l->upstream, l->downstream, l->us_descriptor,
		       l->ds_descriptor, l->rx_sid, l->tx_sid, l->tcont_slot, l->traffic,
		       p.local_us, p.selector_ds, p.parked_us, p.parked_ds, r->vlans.native);
		for (unsigned int j = 0; j < r->vlans.count; j++)
			printf(" %u", r->vlans.vid[j]);
		puts("");
	}
	return 0;
}
