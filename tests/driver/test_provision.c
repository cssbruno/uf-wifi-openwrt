// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The plan, the provisioning worker and the route
 * rules are real. The controller and RX2 are small models that refuse
 * whatever the real ones would. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_plan.h"
#include "rtl9607c_offers.h"

typedef uint32_t u32;
typedef uint64_t u64;
#define U32_MAX UINT32_MAX
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define ASSERT_RTNL() assert(sim.locked)
#define netdev_warn(dev, ...) do { \
	(void)(dev); \
	snprintf(sim.warning, sizeof(sim.warning), __VA_ARGS__); \
	sim.warnings++; \
} while (0)

struct work_struct { int unused; };
struct delayed_work { struct work_struct work; void (*fn)(struct work_struct *); };
struct net_device { int id; };
struct uf_rx2 { int unused; };
#include "provision_types.h"

struct uf_stream {
	unsigned long long epoch;
	unsigned int revision, generation, rx_sid, tx_sid;
	enum uf_encryption encryption;
	struct uf_service_vlans vlans;
};
struct regmap;
struct uf_controller {
	struct regmap *map;
	struct uf_channel gtc;
	struct uf_activation state;
	struct uf_stream stream;
	unsigned int retry_generation;
	struct {
		void *conduit, *pon;
		struct { unsigned int generation; bool blocked; } bank;
		int (*live)(void *, unsigned int);
		void (*retire)(void *, unsigned int);
	} net;
	struct { bool running, power_fault; } io;
	struct { bool active; } omcc;
	int (*offer)(struct uf_controller *, const struct uf_stream *);
};

static struct {
	bool locked, busy, expired;
	struct delayed_work *work;
	unsigned int queued, wait, warnings, offers, routes;
	char warning[128];
	unsigned int table[32], fail_table;	/* the Alloc-ID table of the MAC */
	int offer_error, route_error;
	struct uf_queue_route route;
	struct uf_qmap_pair pair;
	enum uf_encryption expected;
} sim;

static int uf_tables_alloc(struct regmap *m, unsigned int slot, unsigned int alloc)
{
	assert(sim.locked && !m && (slot == 9 || slot == 17 || slot == 18) && alloc >= 256);
	if (sim.fail_table && !--sim.fail_table)
		return -EIO;
	sim.table[slot] = alloc;
	return 0;
}
static int uf_tables_unalloc(struct regmap *m, unsigned int slot)
{
	return uf_tables_alloc(m, slot, 256) ?: (sim.table[slot] = 0, 0);
}
static u32 msecs_to_jiffies(u32 ms) { return ms; }
static struct delayed_work *to_delayed_work(struct work_struct *w)
{
	return container_of(w, struct delayed_work, work);
}
#define INIT_DELAYED_WORK(w, f) ((w)->fn = (f))
#define mod_delayed_work(wq, w, wait) queue(w, wait)
static void queue(struct delayed_work *w, u32 wait)
{
	sim.work = w;
	sim.wait = wait;
	sim.queued = 1;
}
static void schedule_delayed_work(struct delayed_work *w, u32 wait)
{
	assert(!sim.queued);
	queue(w, wait);
}
static void cancel_delayed_work_sync(struct delayed_work *w)
{
	assert(sim.locked && (!sim.queued || sim.work == w));
	sim.queued = 0;
}
static bool uf_rtnl_poll(struct uf_controller *c, const bool *wanted)
{
	assert(c && wanted && !sim.locked);
	return !sim.busy && (sim.locked = true);
}
static void rtnl_unlock(void) { assert(sim.locked); sim.locked = false; }
static int uf_rx2_route(struct uf_rx2 *b, struct uf_controller *c, const struct uf_queue_route *route,
			const struct uf_qmap_pair *pair);

#include "provision_code.h"

static const struct uf_queue_profile queues[] = {
	{ 0x8000, 0x8001, 0, 64 }, { 0x8001, 0x8002, 0, 64 }, { 0x23, 0x101, 0, 64 },
};
static const struct uf_mib_profile mib = {
	.queue = queues, .queues = 3, .ethernet = 0x101, .tconts = 2,
};
static const struct uf_plan_slot slots[] = { { 17, 11 }, { 18, 12 }, { 9, 11 } };
static const struct uf_plan_queue down[] = { { 0, 1 }, { 0x23, 2 } };
static const struct uf_data_plan plan = {
	.slot = slots, .slots = 3, .queue = down, .queues = 2, .rx_sid = 53, .tx_sid = 87,
	.traffic = 2, .parked_us = 40, .management_slot = 16, .management_sid = 126,
	.shared_us = ~0U, .vlans = { .count = 1, .vid = { 600 } },
};
static struct uf_controller c;
static struct uf_provision p;
static struct uf_rx2 rx2;

static int uf_rx2_route(struct uf_rx2 *b, struct uf_controller *ctl, const struct uf_queue_route *route,
			const struct uf_qmap_pair *pair)
{
	assert(b == &rx2 && ctl == &c && sim.locked && !c.net.bank.generation);
	if (sim.route_error)
		return sim.route_error;
	assert(uf_queue_routes_valid(route, 1, 0x8001, 2, plan.management_sid));
	assert(pair->local_us < 32 && pair->selector_ds < 3 && pair->parked_us == 40);
	sim.route = *route;
	sim.pair = *pair;
	sim.routes++;
	return 0;
}

static int live(void *ctx, unsigned int generation)
{
	assert(ctx == &c);
	return generation && !sim.expired && generation == c.stream.generation;
}

static void retire(void *ctx, unsigned int generation)
{
	assert(ctx == &c && sim.locked && !c.retry_generation);
	sim.expired |= generation == c.stream.generation;
}

/* The controller's own match against the row that is now in place. */
static int offer(struct uf_controller *ctl, const struct uf_stream *s)
{
	const struct uf_path *path = &c.gtc.path;
	struct uf_queue_layout found, key = {
		.tcont = path->tcont, .ctp = path->ctp, .upstream = path->upstream,
		.downstream = path->downstream, .us_descriptor = path->us_descriptor,
		.ds_descriptor = path->ds_descriptor, .rx_sid = s->rx_sid, .tx_sid = s->tx_sid,
	};

	assert(ctl == &c && sim.locked && c.gtc.operational && !c.gtc.fault);
	assert(s->epoch == c.gtc.epoch && s->revision == c.gtc.revision);
	assert(s->generation == c.stream.generation + 1 && s->encryption == sim.expected);
	assert(uf_vlans_valid(&s->vlans) && uf_handoff_permits(path, &s->vlans));
	assert(!uf_queue_select(&sim.route, 1, &key, &s->vlans, plan.management_slot,
				path->alloc == c.state.id, &found));
	sim.offers++;
	c.stream = *s;
	/* As in the controller, a refusal alone leaves the generation live. */
	sim.expired = false;
	c.retry_generation = sim.offer_error == -EINPROGRESS ? s->generation : 0;
	return sim.offer_error;
}

static void fresh(void)
{
	memset(&sim, 0, sizeof(sim));
	memset(&c, 0, sizeof(c));
	c.net.conduit = c.net.pon = &c;
	c.net.live = live;
	c.net.retire = retire;
	c.offer = offer;
	c.io.running = c.omcc.active = true;
	c.gtc.epoch = 7;
	c.gtc.revision = 3;
	c.gtc.operational = 1;
	c.gtc.profile = mib;
	c.state.phase = UF_OPERATION;
	c.state.id = 3;
	c.gtc.assignments.configured = 1;
	c.gtc.assignments.omcc = 427;
	c.gtc.path = (struct uf_path){
		.assigned = 1, .created = 1, .alloc = 1025, .ctp = 0x146, .gem = 1700, .tcont = 0x8002,
		.upstream = 0x8001, .downstream = 0x23, .handoff = UF_HANDOFF_EXACT,
		.grant = { .count = 1, .vid = { 600 } },
	};
	p = (struct uf_provision){ .c = &c, .rx2 = &rx2, .inventory = &mib, .plan = plan,
				   .settle_ms = 50, .retry_ms = 200, .retries = 2 };
	assert(!uf_provision_init(&p) && !sim.queued);
}

static int assign(unsigned int alloc, bool enable)
{
	struct uf_change change = {
		.type = UF_ASSIGN_ALLOC, .id = alloc, .enable = enable,
		.changed = uf_allocated(&c.gtc.assignments, 3, alloc) != enable,
	};
	int err;

	sim.locked = true;
	err = uf_provision_apply(&p, c.gtc.epoch, &change);
	sim.locked = false;
	if (!err)
		uf_o5_commit(&c.gtc.assignments, &change);
	return err;
}

static void revised(void)
{
	sim.locked = true;
	uf_provision_revised(&p);
	sim.locked = false;
}

static void run(void)
{
	assert(sim.queued);
	sim.queued = 0;
	sim.work->fn(&sim.work->work);
	assert(!sim.locked);
}

static void check_plan(void)
{
	struct uf_plan_slot row[3];
	struct uf_plan_queue wrong[] = { { 0x23, 2 }, { 0x23, 1 } };
	struct uf_plan_allocs a = { { 1024, 1025, 1026 } };
	struct uf_data_plan bad;
	struct uf_path path;
	struct uf_queue_layout l;
	struct uf_service_vlans v;
	unsigned int us, ds, i;

	fresh();
	path = c.gtc.path;
	assert(uf_plan_valid(&plan, &mib) && !uf_plan_valid(NULL, &mib));
	for (i = 0; i < 16; i++) {
		bad = plan;
		memcpy(row, slots, sizeof(row));
		bad.slot = row;
		switch (i) {
		case 0: bad.slots = 0; break;
		case 1: bad.slots = UF_PLAN_SLOTS + 1; break;
		case 2: bad.queues = 0; break;
		case 3: bad.rx_sid = UF_MAX_SID + 1; break;
		case 4: bad.tx_sid = plan.management_sid; break;
		case 5: bad.management_slot = 18; break;
		case 6: bad.traffic = 1; break;
		case 7: bad.parked_us = 128; break;
		case 8: bad.shared_us = 11; break;	/* used beside the management slot */
		case 9: row[1].slot = 17; break;
		case 10: row[1].local_us = 11; break;	/* same group of eight */
		case 11: row[0] = (struct uf_plan_slot){ 24, 31 }; break;
		case 12: row[0].slot = 32; break;
		case 13: bad.queue = wrong; break;
		case 14: wrong[1].id = 0x24; bad.queue = wrong; break;	/* not in the inventory */
		case 15: bad.vlans = (struct uf_service_vlans){ .count = 1, .vid = { 0xfff } }; break;
		}
		assert(!uf_plan_valid(&bad, &mib));
	}
	assert(!uf_plan_layout(&plan, &a, 3, 0x8002, &path, &l, &us, &ds) && l.tcont_slot == 18 &&
	       us == 12 && ds == 2 && l.ctp == 0x146 && l.tcont == 0x8002);
	/* Neither an unknown Alloc-ID nor zero finds a slot, not even a free one. */
	a.id[2] = 0;
	path.alloc = 1027;
	assert(uf_plan_layout(&plan, &a, 3, 0x8002, &path, &l, &us, &ds) == -ENOENT);
	path.alloc = 0;
	assert(uf_plan_layout(&plan, &a, 3, 0x8002, &path, &l, &us, &ds) == -ENOENT);
	/* Data on the management T-CONT only if the owner names a queue. */
	path.alloc = 3;
	assert(uf_plan_layout(&plan, &a, 3, 0x8002, &path, &l, &us, &ds) == -EACCES);
	bad = plan;
	bad.shared_us = 9;
	assert(uf_plan_valid(&bad, &mib) && !uf_plan_layout(&bad, &a, 3, 0x8002, &path, &l, &us, &ds) &&
	       l.tcont_slot == 16 && us == 9);
	path.alloc = 1025;
	path.downstream = 0x24;
	/* A queue that is not here takes the default queue, if there is one. */
	assert(!uf_plan_layout(&plan, &a, 3, 0x8002, &path, &l, &us, &ds) && ds == 1 && l.downstream == 0x24);
	bad.queue = wrong;
	bad.queues = 1;
	assert(uf_plan_layout(&bad, &a, 3, 0x8002, &path, &l, &us, &ds) == -EACCES);
	bad = plan;
	bad.shared_us = 9;
	/* The VLANs of the OLT where it states them, else those of the owner. */
	path.grant.vid[0] = 700;
	assert(!uf_plan_vlans(&plan, &path, &v) && v.vid[0] == 700);
	path.handoff = UF_HANDOFF_OPEN;
	assert(!uf_plan_vlans(&plan, &path, &v) && v.vid[0] == 600);
	path.grant.vid[0] = 600;
	assert(uf_plan_vlans(&plan, &path, &v) == -EACCES);
	path.handoff = UF_HANDOFF_WAIT;
	assert(uf_plan_vlans(&plan, &path, &v) == -EACCES);
	path.handoff = UF_HANDOFF_NONE;
	assert(uf_plan_vlans(&plan, &path, &v) == -EACCES);
	bad.bare = 1;
	assert(!uf_plan_vlans(&bad, &path, &v) && v.vid[0] == 600);
	/* No queue table in the inventory: only for a bare MIB. */
	bad.queues = 1;
	assert(uf_plan_valid(&bad, &(struct uf_mib_profile){ .queues = 8 }));
	bad.bare = 0;
	assert(!uf_plan_valid(&bad, &(struct uf_mib_profile){ .queues = 8 }));
	bad.bare = 1;
	bad.queues = 2;
	bad.vlans = (struct uf_service_vlans){ .count = 0 };
	assert(uf_plan_valid(&bad, &mib) && uf_plan_vlans(&bad, &path, &v) == -EACCES);
}

/* Five Alloc-IDs over three slots, in any order. */
static void check_allocs(void)
{
	unsigned int held[5] = { 0 }, waiting[5], count = 0, steps, i, j, used, refused = 0, refilled = 0;

	fresh();
	srand(1);
	for (steps = 0; steps < 20000; steps++) {
		unsigned int which = rand() % 5, id = 1024 + which, at, before = p.refused;
		bool enable = rand() & 1;

		assert(!assign(id, enable));
		at = uf_plan_find(&p.plan, &p.allocs, id);
		if (!enable) {
			assert(at == plan.slots);
			/* The oldest one without a slot gets the free one. */
			if (held[which] && count) {
				held[waiting[0]] = held[which];
				held[which] = 0;
				which = waiting[0];
				refilled++;
			} else {
				held[which] = 0;
			}
			for (i = 0; i < count && waiting[i] != which; i++)
				;
			if (i < count)
				for (count--; i < count; i++)
					waiting[i] = waiting[i + 1];
		} else if (held[which]) {
			assert(at == held[which] - 1); /* Never moves. */
		} else if (at < plan.slots) {
			held[which] = at + 1;
		} else {
			refused++;
			assert(p.refused == before + 1);
			for (i = 0; i < count && waiting[i] != which; i++)
				;
			if (i == count)
				waiting[count++] = which;
		}
		for (used = i = 0; i < 5; i++) {
			assert(uf_plan_find(&p.plan, &p.allocs, 1024 + i) == (held[i] ? held[i] - 1 : plan.slots));
			for (j = 0; held[i] && j < i; j++)
				assert(held[i] != held[j]);
			used += !!held[i];
		}
		/* The MAC answers the grants of exactly these, from the
		 * assignment on and not one moment after the withdrawal. */
		for (i = 0; i < plan.slots; i++)
			assert(sim.table[plan.slot[i].slot] == p.allocs.id[i]);
		assert(used <= plan.slots && (at < plan.slots || !enable || used == plan.slots));
	}
	assert(refused && refilled && sim.warnings == 1);
	/* A new epoch starts empty. A bound service keeps its slot. */
	c.gtc.epoch++;
	c.gtc.assignments = (struct uf_assignments){ .configured = 1, .omcc = 427 };
	assert(!assign(1030, true) && p.allocs.id[0] == 1030 && !p.allocs.id[1]);
	assert(!p.refused);
	p.pinned = true;
	assert(assign(1030, false) == -EBUSY && p.allocs.id[0] == 1030);
	p.pinned = false;
	c.net.bank.generation = 4;
	assert(assign(1030, false) == -EBUSY);
	c.net.bank.generation = 0;
	assert(!assign(1030, false) && !p.allocs.id[0]);
	/* A table that does not follow is never acknowledged. */
	sim.fail_table = 1;
	assert(assign(1030, true) == -EIO && !p.allocs.id[0]);
	sim.fail_table = 0;
	assert(!assign(1030, true) && p.allocs.id[0] == 1030);
	sim.fail_table = 1;
	assert(assign(1030, false) == -EIO && p.allocs.id[0] == 1030);
	sim.fail_table = 0;
	assert(!assign(1030, false));
	/* The withdrawal is not acknowledged either when the slot could not
	 * be given on. Nothing opens on the one that still waits. */
	assert(!assign(1030, true) && !assign(1031, true) && !assign(1032, true) && !assign(1033, true));
	assert(p.refused == 1 && sim.warnings == 2);
	assert(uf_plan_find(&p.plan, &p.allocs, 1033) == plan.slots);
	sim.fail_table = 2;
	assert(assign(1031, false) == -EIO && uf_plan_find(&p.plan, &p.allocs, 1033) == plan.slots);
	sim.fail_table = 0;
	assert(assign(3, true) == -ENOLINK);
	p.ready = false;
	assert(assign(1031, true) == -ENOLINK);
}

/* More grants than the MAC can track in order. A queued grant that
 * survives all the withdrawals must still be usable without a repeat. */
static void check_excess_grants(void)
{
	struct uf_assignments *set = &c.gtc.assignments;
	struct uf_path bound = {};
	unsigned int i;

	fresh();
	for (i = 0; i < UF_ALLOC_ORDER; i++)
		assert(!assign(1024 + i, true));
	assert(!assign(4095, true) && !assign(256, true) && !assign(703, true));
	assert(!assign(256, false));
	for (i = 0; i < UF_ALLOC_ORDER; i++) {
		assert(set->order[0] == 1024 + i);
		assert(!assign(1024 + i, false));
		assert(uf_plan_find(&p.plan, &p.allocs, 256) == plan.slots);
	}
	assert(uf_allocated(set, 3, 4095) && uf_allocated(set, 3, 703));
	assert(uf_plan_find(&p.plan, &p.allocs, 4095) < plan.slots);
	assert(uf_plan_find(&p.plan, &p.allocs, 703) < plan.slots);
	assert(!assign(703, false));
	uf_path_bind(set, &bound);
	assert(bound.assigned && bound.alloc == 4095);
	c.gtc.path.alloc = bound.alloc;
	revised();
	run();
	assert(!p.last && sim.offers == 1 && sim.routes == 1);
	assert(!assign(4095, false) && !set->count);
	for (i = 0; i < plan.slots; i++)
		assert(!p.allocs.id[i] && !sim.table[plan.slot[i].slot]);
}

static void check_offers(void)
{
	static const int again[] = { -EBUSY, -ENOLINK, -ENODATA, -ETIMEDOUT, -EAGAIN, -ESTALE };
	static const int ends[] = { -EACCES, -EIO, -EINVAL, -ERANGE };
	unsigned int i, generation;

	fresh();
	assert(!assign(1024, true) && !assign(1025, true));
	revised();
	assert(sim.queued && sim.wait == 50 && !sim.offers);
	/* Copies of a revision neither offer nor extend the wait. */
	sim.wait = 0;
	revised();
	assert(!sim.wait);
	run();
	assert(sim.offers == 1 && c.stream.generation == 1 && !sim.queued && !p.last && !p.armed);
	assert(sim.route.layout.tcont_slot == 18 && sim.pair.local_us == 12 && sim.pair.selector_ds == 2);
	/* Another CTP instance is another revision, not another plan. */
	c.gtc.path.ctp = 0x999;
	c.gtc.revision++;
	revised();
	run();
	assert(sim.offers == 2 && c.stream.generation == 2 && sim.route.layout.ctp == 0x999);
	/* With a reader the offer states what the OLT ordered. */
	p.reader = true;
	for (i = 0; i < 2; i++) {
		sim.expected = i ? UF_ENCRYPTION_ACTIVE : UF_ENCRYPTION_CLEAR;
		uf_port_state(&c.gtc.oam.ports, c.gtc.path.gem, i);
		c.gtc.revision++;
		revised();
		run();
		assert(sim.offers == 3 + i && !p.last);
	}
	p.reader = false;
	sim.expected = UF_ENCRYPTION_UNKNOWN;
	sim.offers = 2;
	/* The controller repeats this generation on its own. */
	sim.offer_error = -EINPROGRESS;
	c.gtc.revision++;
	revised();
	run();
	for (i = 0; i < 5; i++) {
		assert(sim.queued && sim.wait == 200 && p.last == -EINPROGRESS);
		run();
	}
	assert(sim.offers == 3);
	c.retry_generation = 0;
	run();
	assert(sim.offers == 3 && !sim.queued && !p.last);

	for (i = 0; i < 6; i++) {
		fresh();
		assert(!assign(1025, true));
		sim.offer_error = again[i];
		revised();
		do
			run();
		while (p.last != -ETIME);
		assert(sim.offers == p.retries + 1 && c.stream.generation == 3 && sim.warnings == 1);
		/* A pause, then another round. The OLT may never write again. */
		assert(sim.queued && sim.wait == 200 * 30);
		revised();
		assert(sim.wait == 200 * 30);
		do
			run();
		while (p.last != -ETIME);
		assert(sim.offers == 6 && sim.warnings == 1);
		sim.offer_error = 0;
		if (i & 1) {
			c.gtc.revision++;
			revised();
			assert(sim.wait == 50);
		}
		run();
		assert(sim.offers == 7 && !p.last && !sim.queued);
	}
	for (i = 0; i < 4; i++) {
		fresh();
		assert(!assign(1025, true));
		sim.offer_error = ends[i];
		revised();
		run();
		assert(!sim.queued && sim.offers == 1 && p.last == ends[i] && sim.warnings == 1);
	}
	/* The IW arrives after the service opened. It has no bearing on the
	 * path revision, the retry budget or the current offer. */
	fresh();
	assert(!assign(1025, true));
	c.gtc.links.path[3] = (struct uf_path){ .created = 1, .passive = 1, .gem = 0x556 };
	revised();
	run();
	assert(!sim.warnings && sim.offers == 1);
	c.gtc.links.path[3].iw_present = 1;
	for (i = 0; i < 3; i++)
		revised();
	assert(sim.warnings == 1 && strstr(sim.warning, "broadcast GEM port 1366 "));
	assert(!sim.queued && !p.armed && p.tries == 1 && sim.offers == 1);
	c.gtc.links.path[4] = c.gtc.links.path[3];
	c.gtc.links.path[4].gem = UF_PORT_LIMIT - 1;
	revised();
	assert(sim.warnings == 2 && strstr(sim.warning, "broadcast GEM port 4095 "));
	c.gtc.links.path[4].iw_present = 0;
	for (i = 0; i < 3; i++) {
		c.gtc.revision++;
		revised();
		run();
		assert(sim.warnings == 2 && sim.offers == 2 + i && !p.last);
	}
	c.gtc.epoch++;
	c.gtc.assignments = (struct uf_assignments){ .configured = 1, .omcc = 427 };
	assert(!assign(1025, true));
	revised();
	run();
	assert(sim.warnings == 3 && sim.offers == 5 && !p.last);
	assert(strstr(sim.warning, "broadcast GEM port 1366 "));
	/* The same for a GEM port of another priority. */
	fresh();
	memset(&c.gtc.links, 0, sizeof(c.gtc.links));
	assert(!assign(1025, true));
	c.gtc.path.iw = 0x30;
	c.gtc.path.iw_present = c.gtc.path.mapper = 1;
	c.gtc.path.bridge = 0x40;
	c.gtc.links.path[0] = c.gtc.path;
	c.gtc.links.path[1] = (struct uf_path){
		.created = 1, .iw_present = 1, .iw = 0x31, .gem = 0x91, .mapper = 1, .bridge = 0x40,
	};
	c.gtc.links.me[0] = (struct uf_me){ .present = 1, .entity = 47, .id = 3, .value = { 0, 1, 3, 3, 0, 0x40 } };
	c.gtc.links.me[1] = (struct uf_me){ .present = 1, .entity = 130, .id = 0x40,
		.value = { 0xff, 0xff, 0, 0x30, 0, 0x30, 0, 0x31, 0, 0x31, 0xff, 0xff, 0xff, 0xff, 0, 0x30, 0, 0x30 } };
	for (unsigned int round = 0; round < 3; round++) {
		c.gtc.revision++;
		revised();
		run();
		assert(sim.warnings == 1 && p.offers.lost == 1 && p.offers.gem[0] == 0x91 && !p.last);
	}
	assert(strstr(sim.warning, "GEM port 145 of the OLT for other priorities "));
	/* A second priority GEM after a revision, then a third one without
	 * revising the selected path. Neither polling nor a returning port
	 * spends another warning, nor does either trigger a new offer. */
	c.gtc.links.path[1].gem = 0x92;
	c.gtc.revision++;
	revised();
	run();
	assert(sim.warnings == 2 && strstr(sim.warning, "GEM port 146 "));
	c.gtc.links.path[1].gem = 0x93;
	for (i = 0; i < 3; i++)
		revised();
	assert(sim.warnings == 3 && strstr(sim.warning, "GEM port 147 "));
	assert(p.offers.lost == 1 && p.offers.gem[0] == 0x93);
	c.gtc.links.path[1].iw_present = 0;
	revised();
	assert(!p.offers.lost && sim.warnings == 3);
	c.gtc.links.path[1].iw_present = 1;
	c.gtc.links.path[1].gem = 0x91;
	revised();
	assert(sim.warnings == 3 && p.offers.lost == 1 && p.offers.gem[0] == 0x91);
	assert(!sim.queued && !p.armed && p.tries == 1 && sim.offers == 4 && !p.last);
	c.gtc.epoch++;
	c.gtc.assignments = (struct uf_assignments){ .configured = 1, .omcc = 427 };
	assert(!assign(1025, true));
	revised();
	run();
	assert(sim.warnings == 4 && p.offers.lost == 1 && !p.last);
	assert(strstr(sim.warning, "GEM port 145 "));
	/* No slot, no service, and the session goes on. */
	fresh();
	assert(!assign(1024, true) && !assign(1026, true) && !assign(1027, true) && !assign(1025, true));
	revised();
	run();
	assert(!sim.offers && !sim.routes && p.last == -ENOENT && c.io.running);
	/* A row still in use is only contention. */
	fresh();
	assert(!assign(1025, true));
	sim.route_error = -EBUSY;
	revised();
	run();
	assert(sim.queued && !sim.offers);
	sim.route_error = 0;
	run();
	assert(sim.offers == 1);

	for (i = 0; i < 10; i++) {
		fresh();
		assert(!assign(1025, true));
		revised();
		switch (i) {
		case 0: c.io.running = false; break;
		case 1: c.omcc.active = false; break;
		case 2: c.gtc.fault = 1; break;
		case 3: c.gtc.operational = 0; break;
		case 4: c.net.conduit = NULL; break;
		case 5: c.gtc.path.created = 0; break;
		case 6: c.gtc.path.handoff = UF_HANDOFF_WAIT; break;
		case 7: c.io.power_fault = true; break;
		case 8: c.net.bank.blocked = true; break;
		case 9: c.stream.generation = U32_MAX; break;
		}
		run();
		assert(!sim.offers && !sim.queued && (i < 7) == !p.last);
	}
	/* Slots of an earlier session never serve the next one. */
	fresh();
	assert(!assign(1025, true));
	generation = c.stream.generation;
	c.gtc.epoch++;
	revised();
	run();
	assert(!sim.offers && p.last == -ENOENT && c.stream.generation == generation);
}

/* Test the plan default, both OLT overrides and a new generation
 * retaining the last override. A policy alone proves nothing. */
static void check_encryption_offers(void)
{
	unsigned int reader, initial, mode;

	for (reader = 0; reader < 2; reader++) {
		for (initial = 0; initial < 2; initial++) {
			fresh();
			assert(!assign(1025, true));
			p.reader = reader;
			if (initial)
				p.plan.traffic |= UF_DECRYPT;
			for (mode = 0; mode < 4; mode++) {
				bool active = mode ? mode >= 2 : initial;

				if (mode == 1 || mode == 2)
					uf_port_state(&c.gtc.oam.ports, c.gtc.path.gem, mode == 2);
				sim.expected = !reader ? UF_ENCRYPTION_UNKNOWN :
					       active ? UF_ENCRYPTION_ACTIVE : UF_ENCRYPTION_CLEAR;
				c.gtc.revision++;
				revised();
				run();
				assert(!p.last && c.stream.generation == mode + 1);
			}
		}
	}
}

static void check_reservation(void)
{
	struct uf_pon_service s = { .epoch = 7, .revision = 3, .generation = 9,
				    .queues = { .tcont = 0x8002, .tcont_slot = 18 } };
	struct uf_queue_stage out;
	struct uf_queue_route route;
	struct uf_qmap_pair pair;

	fresh();
	sim.locked = true;
	assert(uf_provision_stage(&p, &out) == -ENOLINK && uf_provision_drop(&p, &s) == -ESTALE);
	assert(!uf_provision_claim(&p, &s) && uf_provision_claim(&p, &s) == -EBUSY);
	assert(!uf_provision_stage(&p, &out) && out.epoch == 7 && out.revision == 3 &&
	       out.generation == 9 && uf_queue_layout_equal(&out.layout, &s.queues));
	s.generation++;
	assert(uf_provision_drop(&p, &s) == -ESTALE && p.pinned);
	s.generation--;
	assert(!uf_provision_drop(&p, &s) && uf_provision_stage(&p, &out) == -ENOLINK);
	/* The first row is valid for the attachment and matches no path. */
	uf_provision_row(&p, 0x8001, &route, &pair);
	assert(uf_queue_routes_valid(&route, 1, 0x8001, 2, plan.management_sid) &&
	       route.layout.ctp == 0xffff && pair.local_us == 11 && pair.parked_us == 40);
	/* RTNL held elsewhere, and a withdrawal that leaves nothing behind. */
	sim.locked = false;
	revised();
	sim.busy = true;
	run();
	assert(sim.queued && sim.wait == 1);
	sim.locked = true;
	uf_provision_stop(&p);
	assert(!sim.queued && !p.armed && !p.epoch && !p.allocs.id[0]);
	sim.locked = false;
}

static void check_owner(void)
{
	unsigned int i;

	for (i = 0; i < 6; i++) {
		fresh();
		switch (i) {
		case 0: p.c = NULL; break;
		case 1: p.rx2 = NULL; break;
		case 2: p.inventory = NULL; break;
		case 3: p.plan.slots = 0; break;
		case 4: p.settle_ms = 0; break;
		case 5: p.retry_ms = 0; break;
		}
		assert(uf_provision_init(&p) == -EINVAL);
	}
}

int main(void)
{
	check_plan();
	check_allocs();
	check_excess_grants();
	check_offers();
	check_encryption_offers();
	check_reservation();
	check_owner();
	puts("Provisioning: fixed slots per Alloc-ID, one row per offer and bounded generations");
	return 0;
}
