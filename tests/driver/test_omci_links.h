/* SPDX-License-Identifier: GPL-2.0-only */
/* An OLT that provisions one GEM connection per service, plus multicast.
 * The order of the commands is common to several real OLTs. All values
 * are invented. */

#define MANY_TCONTS 6U
#define MANY 5U
#define MANY_VID(n) (110U + 10U * (n))
#define MANY_GEM(n) (0x400U + 0x80U * (n))
#define MANY_CTP(n) (0x20U + (n))
#define MANY_ALLOC(n) (0x300U + 0x10U * (n))

static struct uf_queue_profile many_queue[8 * MANY_TCONTS + 2];
static struct uf_mib_profile many_profile;

/* The router images add olt-answers.patch and those that follow it in
 * openwrt/build.sh. test_fuzz.py runs these tests with them, and
 * test_monitor.py runs them without. */
static int many_answers(void)
{
	return !!uf_me_class(280);
}

static int map_many(void *ctx, unsigned long long epoch, unsigned int revision,
		    const struct uf_path *path)
{
	struct bench *b = ctx;

	assert(epoch == 11 && revision == b->ch.revision && !b->ch.operational);
	assert(!path->created || (!path->passive && path->tcont >= 0x8001));
	b->maps++;
	return 0;
}

static int many_drop(struct lab *l, unsigned int entity, unsigned int id)
{
	return lab_send(l, DELETE, entity, id, lab_empty, 0);
}

static void many_alloc(struct lab *l, unsigned int id, unsigned int type)
{
	const unsigned int message[] = { (l->b.a.id << 8) | UF_ASSIGN_ALLOC, id << 4, type << 8, 0, 0, 0 };

	l->b.message = message;
	assert(!attempt(&l->b, 0));
	l->b.message = NULL;
}

static void many_open(struct lab *l, unsigned int vid, unsigned int allocs)
{
	unsigned int i;

	many_profile = lab_profile;
	for (i = 0; i < 8 * MANY_TCONTS; i++)
		many_queue[i] = (struct uf_queue_profile){ 0x8000 + i, 0x8001 + i / 8, i % 8, 64 };
	many_queue[i++] = (struct uf_queue_profile){ 1, LAB_UNI, 0, 32 };
	many_queue[i++] = (struct uf_queue_profile){ 2, LAB_VEIP, 0, 32 };
	many_profile.queue = many_queue;
	many_profile.queues = i;
	many_profile.tconts = MANY_TCONTS;
	many_profile.service_vid = vid;
	assert(uf_inventory_valid(&many_profile) && uf_subscriber_tcont(&many_profile, 0x8001));
	lab_open(l, &many_profile);
	l->b.ch.map_path = map_many;
	/* The bench has assigned 0x100 already. */
	many_alloc(l, 0x100, 0xff);
	for (i = 0; i < allocs; i++) {
		many_alloc(l, MANY_ALLOC(i), 1);
		assert(!LAB(l, SET, 262, 0x8001 + i, W(0x8000), W(MANY_ALLOC(i))));
	}
	assert(l->b.ch.assignments.count == allocs);
}

/* Both subscriber ports drop every frame by default, as many OLTs do. */
static void many_base(struct lab *l)
{
	static const struct lab_rule drop_untagged = { 15, 4096, 15, 4096, 0, 0, 3, 15, 15, 0, 0 };
	unsigned int i;

	assert(!LAB(l, SET, 256, 0, 4, 0, 1));
	assert(!LAB(l, CREATE, 45, 1, 1, 1, 0, W(0x8000), W(0x1400), W(0x200), W(0xf00), 0, 0, 0, 0, 0));
	assert(!lab_port(l, 1, 1, 1, 1, LAB_UNI) && !lab_port(l, 2, 1, 2, 11, LAB_VEIP));
	for (i = 1; i <= 2; i++) {
		assert(!LAB(l, CREATE, 171, i, i == 1 ? 2 : 10, W(i == 1 ? LAB_UNI : LAB_VEIP)));
		assert(!lab_rule(l, i, &drop_untagged) && !lab_rule(l, i, &drop_single));
	}
	/* Multicast. Downstream only, with the reserved port ID. */
	assert(!LAB(l, CREATE, 268, 1, W(0xfff), W(0), 2, W(0), W(0), W(0), W(0), 0));
	assert(!LAB(l, CREATE, 272, 1, W(1600)));
	assert(!LAB(l, CREATE, 281, 1, W(1), 0, W(0), W(0), W(1), 0));
	assert(!LAB(l, SET, 281, 1, 0, 0x80, W(0xfff), W(0), 0xe0, 0, 0, 0, 0xef, 0xff, 0xff, 0xff));
	assert(lab_port(l, 0xffff, 1, 0xff, 3, 1) == 3 && !lab_port(l, 0xffff, 1, 0xff, 6, 1));
	assert(lab_port(l, 0xffff, 1, 0xff, 6, 1) == 7 && !lab_port(l, 0, 1, 0xfe, 6, 1));
	assert(!many_drop(l, 47, 0));
	assert(!LAB(l, CREATE, 272, 5, W(1600)));
}

/* One command of connection n. Seven steps, in the OLT's order. */
static int many_step(struct lab *l, unsigned int n, unsigned int step)
{
	const unsigned int vid[] = { MANY_VID(n) }, iw = 0x30 + n, map = 0x40 + n, port = 3 + n;

	switch (step) {
	case 0: return LAB(l, CREATE, 268, MANY_CTP(n), W(MANY_GEM(n)), W(0x8001 + n), 3,
			   W(0x8000 + 8 * n + 6), W(0), W(0), W(0), 0);
	case 1: return LAB(l, CREATE, 130, map, W(0xffff), W(0xffff), W(0xffff), W(0xffff), W(0xffff),
			   W(0xffff), W(0xffff), W(0xffff), W(0xffff), 0, 0, 0);
	case 2: return lab_port(l, port, 1, port, 3, map);
	case 3: return lab_filter(l, port, 0x10, 1, vid);
	case 4: return LAB(l, CREATE, 266, iw, W(MANY_CTP(n)), 5, W(map), W(0), W(5));
	case 5: return LAB(l, SET, 130, map, 0x7f, 0x80, W(iw), W(iw), W(iw), W(iw), W(iw), W(iw),
			   W(iw), W(iw));
	}
	assert(0);
	return -1;
}
#define MANY_STEPS 6U

static void many_all(struct lab *l)
{
	unsigned int n, step;

	many_base(l);
	for (n = 0; n < MANY; n++)
		for (step = 0; step < MANY_STEPS; step++)
			assert(!many_step(l, n, step));
}

static void many_expect(struct lab *l, unsigned int n)
{
	const struct uf_path *p = &l->b.ch.path;
	const unsigned int vid[] = { MANY_VID(n) };

	assert(p->created && p->ctp == MANY_CTP(n) && p->gem == MANY_GEM(n) &&
	       p->alloc == MANY_ALLOC(n) && uf_channel_tcont(&l->b.ch) == 0x8001 + n && p->battery);
	lab_expect(l, UF_HANDOFF_EXACT, 0, 1, vid);
}

static void many_closed(struct lab *l)
{
	const struct uf_path *p = &l->b.ch.path;

	assert(!p->created && !p->gem && !p->grant.count && !p->handoff);
	assert(!uf_path_ready(&l->b.ch.assignments, 42, p));
}

/* Each service has its own explicit OMCI mapping. */
static void test_many_services(struct lab *l)
{
	unsigned int n, i, maps, step;

	for (n = 0; n < MANY; n++) {
		many_open(l, MANY_VID(n), MANY);
		maps = l->b.maps;
		many_all(l);
		many_expect(l, n);
		/* Battery request, then the service. Nothing for the others. The
		 * router images need no map for the battery. */
		assert(l->b.maps == maps + 2 - many_answers());
		assert(lab_audit(l) > 60);
		maps = l->b.maps;
		for (i = 0; i < MANY; i++) {
			if (i == n)
				continue;
			assert(many_drop(l, 268, MANY_CTP(i)) == 6);
			assert(!many_drop(l, 266, 0x30 + i) && !many_drop(l, 268, MANY_CTP(i)));
			assert(!many_drop(l, 47, 3 + i) && !many_drop(l, 84, 3 + i));
			many_expect(l, n);
		}
		assert(l->b.maps == maps);
		assert(!many_drop(l, 130, 0x40 + n));
		many_closed(l);
		assert(l->b.maps == maps + 1);
	}
	many_open(l, 4000, MANY); /* No connection for this one. */
	many_all(l);
	many_closed(l);
	many_open(l, 0, MANY); /* Untagged, which every table drops. */
	many_all(l);
	many_closed(l);
	/* MIB Reset clears the bindings, retaining only the PLOAM grants. */
	many_open(l, MANY_VID(3), MANY);
	many_all(l);
	assert(!lab_send(l, 0x4f, 2, 0, lab_empty, 0));
	many_closed(l);
	assert(!l->b.ch.path.battery && !l->b.ch.links.tcont[3].assigned);
	assert(!LAB(l, GET, 262, 0x8004, W(0x8000)) &&
	       uf_be16(l->r + (l->ext ? 7 : 3)) == 0xffff);
	for (step = 0; step < UF_LINK_MES; step++)
		assert(!l->b.ch.links.me[step].present);
	many_all(l);
	assert(!uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	assert(!LAB(l, SET, 262, 0x8004, W(0x8000), W(MANY_ALLOC(3))));
	many_expect(l, 3);
}

/* The commands of a connection in any order. Each refused one is sent
 * again later, as its dependencies appear. */
static unsigned int test_many_orders(struct lab *l, unsigned int runs)
{
	unsigned int state = 77 + l->ext, run, i, left, order[MANY * MANY_STEPS];

	for (run = 0; run < runs; run++) {
		many_open(l, MANY_VID(run % MANY), MANY);
		many_base(l);
		for (i = 0; i < MANY * MANY_STEPS; i++) {
			unsigned int j = lab_random(&state) % (i + 1);

			order[i] = order[j];
			order[j] = i;
		}
		for (left = MANY * MANY_STEPS; left; ) {
			unsigned int kept = 0;

			for (i = 0; i < left; i++)
				if (many_step(l, order[i] / MANY_STEPS, order[i] % MANY_STEPS))
					order[kept++] = order[i];
			assert(kept < left);
			left = kept;
		}
		many_expect(l, run % MANY);
	}
	return run;
}

static void test_many_binding(struct lab *l)
{
	unsigned int revision;

	/* Assignments that arrive after the MIB, one by one. */
	many_open(l, MANY_VID(2), 0);
	many_all(l);
	assert(l->b.ch.path.created && !l->b.ch.path.assigned);
	many_alloc(l, MANY_ALLOC(0), 1);
	many_alloc(l, MANY_ALLOC(1), 1);
	assert(!uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	many_alloc(l, MANY_ALLOC(2), 1);
	assert(!l->b.ch.path.assigned && !uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	assert(!LAB(l, GET, 262, 0x8003, W(0x8000)) &&
	       uf_be16(l->r + (l->ext ? 7 : 3)) == 0xffff);
	assert(!LAB(l, SET, 262, 0x8003, W(0x8000), W(MANY_ALLOC(2))));
	many_expect(l, 2);
	/* Another T-CONT's Set does not touch the service. */
	revision = l->b.ch.revision;
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(MANY_ALLOC(1))));
	assert(l->b.ch.revision == revision);
	assert(LAB(l, SET, 262, 0x8003, 0x80, 0, W(0x7ff)) == 3);
	assert(!LAB(l, SET, 262, 0x8003, 0x80, 0, W(MANY_ALLOC(0))));
	assert(l->b.ch.revision == revision + 1 && l->b.ch.path.alloc == MANY_ALLOC(0));
	/* Set stays in force, however the assignments change. */
	many_alloc(l, 0x700, 1);
	assert(l->b.ch.path.alloc == MANY_ALLOC(0));
	/* None, and an instance that does not exist. */
	assert(!LAB(l, SET, 262, 0x8003, 0x80, 0, 0xff, 0xff) && !l->b.ch.path.assigned);
	assert(LAB(l, SET, 262, 0x8007, 0x80, 0, W(MANY_ALLOC(0))) == 5);
	assert(LAB(l, SET, 262, 0x8000, 0x80, 0, W(MANY_ALLOC(0))) == 5);
	/* The Alloc-ID of another service goes away, then the own one. */
	many_open(l, MANY_VID(1), MANY);
	many_all(l);
	assert(!LAB(l, SET, 262, 0x8002, 0x80, 0, W(MANY_ALLOC(1))));
	assert(!LAB(l, SET, 262, 0x8005, 0x80, 0, W(MANY_ALLOC(4))));
	many_alloc(l, MANY_ALLOC(4), 0xff);
	many_expect(l, 1);
	assert(l->b.ch.links.tcont[4].chosen && !l->b.ch.links.tcont[4].assigned);
	many_alloc(l, MANY_ALLOC(1), 0xff);
	if (!many_answers()) {
		many_closed(l);
		return;
	}
	/* Closed, with the whole MIB. The next assignment opens it again. */
	assert(l->b.ch.path.created && !l->b.ch.path.assigned);
	assert(!uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	assert(!LAB(l, GET, 262, 0x8002, 0x80, 0) && uf_be16(l->r + (l->ext ? 7 : 3)) == 0xffff);
	assert(lab_audit(l) > 60);
	revision = l->b.ch.revision;
	many_alloc(l, MANY_ALLOC(1), 1);
	assert(l->b.ch.revision == revision + 1);
	many_expect(l, 1);
}

/* Same ACK checks as the 42 fixture, with ONU-ID zero. */
static int many_configure_zero(void *ctx, unsigned long long epoch, const struct uf_change *c)
{
	struct bench *b = ctx;

	assert(epoch == 11 && !b->low && b->rx && !b->a.id && c->type == UF_ASSIGN_ALLOC);
	assert(c->ack.data[0] == 9 && c->ack.data[1] == (UF_ASSIGN_ALLOC << 8));
	b->acks++;
	return 0;
}

/* G.984.3 5.5.4. The first explicit Set owns the Alloc-ID until released.
 * lab_send retries both successful and failed requests and checks MIB sync. */
static void test_many_exclusive(struct lab *l)
{
	const struct uf_links *links = &l->b.ch.links;
	unsigned int maps, revision;

	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(MANY_ALLOC(0))));
	maps = l->b.maps;
	revision = l->b.ch.revision;
	assert(LAB(l, SET, 262, 0x8002, 0x80, 0, W(MANY_ALLOC(0))) == 3);
	assert(l->b.maps == maps && l->b.ch.revision == revision);
	assert(links->tcont[1].chosen && links->tcont[1].alloc == MANY_ALLOC(1));
	many_expect(l, 0);
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(MANY_ALLOC(0))));
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(0xffff)));
	assert(!LAB(l, SET, 262, 0x8002, 0x80, 0, W(MANY_ALLOC(0))));

	/* Grant order does not select a T-CONT. */
	many_open(l, MANY_VID(2), 0);
	many_alloc(l, MANY_ALLOC(0), 1);
	assert(!LAB(l, SET, 262, 0x8002, 0x80, 0, W(MANY_ALLOC(0))));
	assert(!links->tcont[0].assigned && !links->tcont[0].chosen);
	many_alloc(l, MANY_ALLOC(1), 1);
	assert(!links->tcont[0].assigned || links->tcont[0].alloc != MANY_ALLOC(0));
	assert(links->tcont[1].assigned && links->tcont[1].alloc == MANY_ALLOC(0));
	assert(LAB(l, SET, 262, 0x8001, 0x80, 0, W(MANY_ALLOC(0))) == 3);

	/* Zero is the default Alloc-ID of ONU 0. Both unbind values must stay
	 * unbound when an unrelated additional grant causes a fresh lookup. */
	many_open(l, MANY_VID(2), 0);
	l->b.a.id = 0;
	l->b.ch.configure = many_configure_zero;
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(0)));
	assert(!LAB(l, SET, 262, 0x8002, 0x80, 0, W(0xff)));
	assert(!LAB(l, SET, 262, 0x8003, 0x80, 0, W(0xffff)));
	many_alloc(l, MANY_ALLOC(0), 1);
	assert(links->tcont[0].assigned && !links->tcont[0].alloc);
	assert(!links->tcont[1].assigned && !links->tcont[2].assigned);
	assert(LAB(l, SET, 262, 0x8002, 0x80, 0, W(0)) == 3);
	assert(!LAB(l, GET, 262, 0x8001, 0x80, 0) && !uf_be16(l->r + (l->ext ? 7 : 3)));
	assert(!LAB(l, GET, 262, 0x8002, 0x80, 0) && uf_be16(l->r + (l->ext ? 7 : 3)) == 0xffff);
}

/* The Alloc-IDs of the services come and go one by one. */
static void test_many_assignments(struct lab *l)
{
	unsigned int i, n, revision, maps;

	/* Withdrawal of the first grant cannot move a different service. */
	for (n = 1; n < MANY; n++) {
		many_open(l, MANY_VID(n), MANY);
		many_all(l);
		/* After POPUP the OMCC may still be waiting for its first
		 * frame. Only an already retained binding may survive. */
		revision = l->b.ch.revision;
		l->b.ch.popup_revision = n == 1 ? 0 : n == 2 ? revision - 1 : revision;
		many_alloc(l, MANY_ALLOC(0), 0xff);
		many_expect(l, n);
		assert(l->b.ch.revision == revision + 1);
		assert(l->b.ch.popup_revision == (n > 2 ? revision + 1 : 0));
		many_alloc(l, MANY_ALLOC(0), 0xff);
		assert(l->b.ch.revision == revision + 1);
		assert(l->b.ch.popup_revision == (n > 2 ? revision + 1 : 0));
		many_alloc(l, 0x700, 1);
		assert(!l->b.ch.links.tcont[0].assigned && l->b.ch.links.tcont[0].alloc == MANY_ALLOC(0));
		many_expect(l, n);
	}
	/* That of the service leaves, and returns with another number. */
	many_open(l, MANY_VID(2), MANY);
	many_all(l);
	l->b.ch.popup_revision = l->b.ch.revision;
	many_alloc(l, MANY_ALLOC(2), 0xff);
	assert(!l->b.ch.popup_revision);
	assert(l->b.ch.path.created && !l->b.ch.path.assigned);
	assert(!uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	many_alloc(l, 0x701, 1);
	assert(!l->b.ch.path.assigned && !uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	assert(!LAB(l, SET, 262, 0x8003, W(0x8000), W(0x701)));
	assert(l->b.ch.path.alloc == 0x701 && uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	/* One more Alloc-ID, or a value without a use here, does not stop it. */
	revision = l->b.ch.revision;
	maps = l->b.maps;
	for (i = 0; i < 10; i++) {
		many_alloc(l, 0x710 + i, 1);
		assert(l->b.ch.operational);
		assert(!l->b.ch.links.tcont[MANY].assigned);
	}
	assert(!LAB(l, SET, 256, 0, 4, 0, 0) && !l->b.ch.path.battery);
	assert(!LAB(l, SET, 262, 0x8003, 0x80, 0, W(0x701)) && l->b.ch.path.chosen);
	assert(l->b.ch.revision == revision && l->b.maps == maps && l->b.ch.path.alloc == 0x701);
	/* A new grant needs an explicit Set to start the service. */
	many_open(l, MANY_VID(4), 4);
	many_all(l);
	revision = l->b.ch.revision;
	assert(l->b.ch.path.created && !l->b.ch.path.assigned);
	many_alloc(l, MANY_ALLOC(4), 1);
	assert(!l->b.ch.path.assigned && l->b.ch.revision == revision);
	assert(!LAB(l, SET, 262, 0x8005, W(0x8000), W(MANY_ALLOC(4))));
	assert(l->b.ch.revision == revision + 1);
	many_expect(l, 4);
	/* A withdrawal always makes a revision. The table changes with it. */
	many_alloc(l, MANY_ALLOC(1), 0xff);
	assert(l->b.ch.revision == revision + 2);
	many_expect(l, 4);
}

/* Rows for one priority or Ethertype have no equivalent here. The OLT may
 * write them and go on. They grant nothing, and close what they name. */
static void test_many_rows(struct lab *l)
{
	const struct lab_rule pppoe = { 15, 4096, 15, 4096, 0, 1, 0, 15, 0, MANY_VID(2), 4 };
	const struct lab_rule third = { 15, 4096, 3, 4096, 0, 0, 1, 15, 3, 900, 4 };
	const struct lab_rule zero = { 15, 4096, 0, 700, 0, 0, 1, 15, 0, 900, 4 };
	const struct lab_rule typed = { 15, 4096, 8, 701, 0, 2, 1, 15, 8, 900, 4 };
	const struct lab_rule all = { 15, 4096, 0, 4096, 0, 0, 1, 15, 0, 900, 4 };
	const struct lab_rule pass = { 15, 4096, 8, MANY_VID(1), 0, 0, 1, 15, 8, MANY_VID(1), 0 };
	const struct lab_rule *row[] = { &pppoe, &third, &zero, &typed, &all };
	const unsigned int closed[] = { 700, 701 };
	unsigned int i;

	many_open(l, MANY_VID(1), MANY);
	many_all(l);
	for (i = 0; i < sizeof(row) / sizeof(row[0]); i++) {
		assert(!lab_rule(l, 1, row[i]) && !lab_rule(l, 2, row[i]));
		many_expect(l, 1);
	}
	assert(!lab_rule(l, 2, &pass));
	many_expect(l, 1);
	assert(lab_audit(l) > 60);
	/* A fresh table forwards every tag, but not those two. */
	many_open(l, MANY_VID(1), MANY);
	many_all(l);
	assert(!many_drop(l, 171, 2) && !LAB(l, CREATE, 171, 2, 10, W(LAB_VEIP)));
	assert(!LAB(l, SET, 84, 4, 0x40, 0, 0x02));
	assert(l->b.ch.path.ctp == MANY_CTP(1) && l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	assert(!lab_rule(l, 2, &zero) && !lab_rule(l, 2, &typed) && !lab_rule(l, 2, &third));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN && l->b.ch.path.grant.count == 2 &&
	       !memcmp(l->b.ch.path.grant.vid, (unsigned short[]){ closed[0], closed[1] },
		       2 * sizeof(l->b.ch.path.grant.vid[0])));
	assert(!lab_rule(l, 2, &all));
	assert(l->b.ch.path.handoff != UF_HANDOFF_OPEN);
}

static void test_many_choice(struct lab *l)
{
	const struct lab_rule pass = { 15, 4096, 8, MANY_VID(1), 0, 0, 1, 15, 8, MANY_VID(1), 0 };
	const struct lab_rule stacked = { 8, 4096, 8, 4096, 0, 0, 0, 15, 15, 0, 0 };
	const unsigned int same[] = { MANY_VID(1) }, own[] = { MANY_VID(2) }, later[] = { 0, MANY_VID(4) };
	unsigned int i;

	/* Two connections with one VLAN. Neither can be preferred. */
	many_open(l, MANY_VID(1), MANY);
	many_all(l);
	assert(!many_drop(l, 84, 5) && !lab_filter(l, 5, 0x10, 1, same));
	many_closed(l);
	assert(!many_drop(l, 84, 5));
	many_expect(l, 1);
	/* The table of the virtual port may also grant it by itself. Then a
	 * connection without a filter carries it too. */
	assert(!lab_rule(l, 2, &pass) && !lab_rule(l, 2, &stacked));
	many_closed(l);
	assert(!lab_filter(l, 5, 0x10, 1, own));
	many_expect(l, 1);
	/* An operation that lists no VLAN needs that grant. */
	assert(!LAB(l, SET, 84, 4, 0x40, 0, 0x02));
	many_expect(l, 1);
	assert(!many_drop(l, 171, 2));
	assert(l->b.ch.path.ctp == MANY_CTP(1) && l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	assert(!many_drop(l, 84, 5));
	many_closed(l); /* Any VLAN now, on this and on the unfiltered one. */
	/* A priority without a connection would lose frames. The router images
	 * need only the one for the priority that they send. */
	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	assert(!LAB(l, SET, 130, 0x40, 2, 0, W(0xffff)));
	if (many_answers())
		many_expect(l, 0);
	else
		many_closed(l);
	assert(!LAB(l, SET, 130, 0x40, 2, 0, W(0x30)));
	many_expect(l, 0);
	/* A lock of the virtual port leaves the Ethernet port, and back. */
	assert(!LAB(l, SET, 329, LAB_VEIP, 0x80, 0, 1));
	many_expect(l, 0);
	assert(!LAB(l, SET, 11, LAB_UNI, 8, 0, 1));
	many_closed(l);
	assert(!LAB(l, SET, 329, LAB_VEIP, 0x80, 0, 0));
	many_expect(l, 0);
	/* The second VID of a filter can come later. */
	many_open(l, MANY_VID(4), MANY);
	many_all(l);
	assert(!many_drop(l, 84, 7) && !lab_filter(l, 7, 0x10, 2, later));
	many_expect(l, 4);
	/* A downstream-only connection never becomes the service. */
	assert(!many_drop(l, 84, 7));
	many_closed(l);
	assert(!LAB(l, CREATE, 268, 0x7e, W(0x7fe), W(0), 2, W(0), W(0), W(0), W(0), 0));
	assert(LAB(l, CREATE, 266, 0x7e, W(0x7e), 5, W(0), W(0), W(5)) == 3);
	assert(!LAB(l, CREATE, 266, 0x7e, W(0x7e), 6, W(0), W(0), W(0)));
	assert(!lab_port(l, 0x7e, 1, 0x7e, 5, 0x7e) && !lab_filter(l, 0x7e, 0x10, 2, later));
	many_closed(l);
	for (i = 0; i < 2; i++)
		assert(lab_audit(l) > 60);
}

/* Full stores answer with a processing error and keep what they have. */
static void test_many_limits(struct lab *l)
{
	unsigned int i, n;

	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	for (n = 1 + MANY; n < UF_LINKS; n++)
		assert(!LAB(l, CREATE, 268, 0x100 + n, W(0x100 + n), W(0x8001), 3, W(0x8000), W(0), W(0),
			    W(0), 0));
	assert(LAB(l, CREATE, 268, 0x100 + n, W(0x100 + n), W(0x8001), 3, W(0x8000), W(0), W(0),
		   W(0), 0) == 1);
	assert(LAB(l, CREATE, 268, MANY_CTP(0), W(0x100), W(0x8001), 3, W(0x8000), W(0), W(0),
		   W(0), 0) == 7);
	for (i = 2; i < UF_LINK_GALS; i++)
		assert(!LAB(l, CREATE, 272, 0x50 + i, W(48)));
	assert(LAB(l, CREATE, 272, 0x60, W(48)) == 1 && LAB(l, CREATE, 272, 5, W(48)) == 7);
	assert(many_drop(l, 272, 5) == 6 && !many_drop(l, 272, 0x52));
	assert(LAB(l, CREATE, 171, 3, 2, W(LAB_UNI)) == 1 && LAB(l, CREATE, 171, 2, 2, W(LAB_UNI)) == 7);
	/* Bridge, three ports, two tables, one multicast TP and three each. */
	for (i = 7 + 3 * MANY; i < UF_LINK_MES; i++)
		assert(!lab_mapper(l, 0x200 + i, 0xffff));
	assert(lab_mapper(l, 0x300, 0xffff) == 1);
	assert(!many_drop(l, 130, 0x200 + i - 1) && !lab_mapper(l, 0x300, 0xffff));
	many_expect(l, 0);
	assert(lab_audit(l) > 80);
	/* References that must exist, and the queue of another T-CONT. */
	assert(!many_drop(l, 268, 0x100 + UF_LINKS - 1));
	assert(LAB(l, CREATE, 268, 9, W(0x99), W(0x8007), 3, W(0x8000), W(0), W(0), W(0), 0) == 3 &&
	       l->r[1] == 0x40);
	assert(LAB(l, CREATE, 268, 9, W(0x99), W(0x8002), 3, W(0x8000), W(0), W(0), W(0), 0) == 3 &&
	       l->r[1] == 0x10);
	assert(LAB(l, CREATE, 268, 9, W(0x123), W(0), 2, W(0), W(0), W(0), W(0), 0) == 3);
	assert(LAB(l, CREATE, 268, 9, W(0x99), W(0x8002), 1, W(0x8008), W(0), W(0), W(0), 0) == 3);
	assert(LAB(l, CREATE, 266, 9, W(0x99), 5, W(0x40), W(0), W(5)) == 3 && l->r[1] == 0x80);
	assert(LAB(l, CREATE, 266, 0x30, W(0x106), 5, W(0x40), W(0), W(5)) == 7);
	assert(LAB(l, CREATE, 266, 9, W(0x106), 5, W(0x40), W(0), W(9)) == 3 && l->r[1] == 2);
	assert(LAB(l, GET, 268, 9, 0x80, 0) == 5 && LAB(l, GET, 262, 0x8007, 0x80, 0) == 5);
	assert(LAB(l, GET, 281, 2, 0x80, 0) == 5 && LAB(l, GET, 281, 1, 0, 0x80) == 9);
	many_expect(l, 0);
}

/* A multicast IW lives in the bridge inventory, outside the CTP's IW
 * slot. Deleting its targets must still honour the current references. */
static void test_many_multicast_refs(struct lab *l)
{
	const unsigned int value = l->ext ? 7 : 3;
	unsigned int maps, revision;

	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	maps = l->b.maps;
	revision = l->b.ch.revision;
	assert(many_drop(l, 268, 1) == 6);
	assert(many_drop(l, 272, 1) == 6);
	assert(!LAB(l, GET, 268, 1, W(0x8000)) && uf_be16(l->r + value) == 0xfff);
	assert(!LAB(l, GET, 272, 1, W(0x8000)) && uf_be16(l->r + value) == 1600);
	assert(!LAB(l, CREATE, 268, 0x123, W(0x701), W(0), 2, W(0), W(0), W(0), W(0), 0));
	assert(!LAB(l, CREATE, 272, 0x234, W(1500)));
	/* G.988 9.2.5 reserves option 3 and requires the unused fields to be
	 * zero. Keep the earlier bridge and mapper options, including a legacy
	 * service pointer. A failed Set must not move the multicast binding. */
	assert(LAB(l, CREATE, 281, 2, W(0x123), 3, W(1), W(256), W(0x234), 1) == 3);
	assert(uf_be16(l->r + 1) == 0x5100 && LAB(l, GET, 281, 2, W(0x8000)) == 5);
	assert(LAB(l, SET, 281, 1, W(0xc000), W(0x123), 3) == 3);
	assert(LAB(l, SET, 281, 1, W(0x1000), W(1)) == 3);
	assert(LAB(l, SET, 281, 1, W(0x0100), 1) == 3);
	assert(!LAB(l, GET, 281, 1, W(0x8000)) && uf_be16(l->r + value) == 1);
	assert(!LAB(l, SET, 281, 1, W(0x6000), 1, W(1)));
	assert(!LAB(l, SET, 281, 1, W(0x6000), 5, W(0x40)));
	assert(!LAB(l, SET, 281, 1, W(0x6000), 0, W(0)));
	assert(!LAB(l, SET, 281, 1, W(0x8200), W(0x123), W(0x234)));
	assert(!many_drop(l, 268, 1) && !many_drop(l, 272, 1));
	assert(many_drop(l, 268, 0x123) == 6 && many_drop(l, 272, 0x234) == 6);
	assert(!LAB(l, SET, 281, 1, W(0x0200), W(0)));
	assert(!many_drop(l, 272, 0x234));
	assert(many_drop(l, 268, 0x123) == 6);
	assert(!many_drop(l, 47, 0xffff) && !many_drop(l, 281, 1));
	assert(!many_drop(l, 268, 0x123) && many_drop(l, 268, 0x123) == 5);
	assert(l->b.maps == maps && l->b.ch.revision == revision);
	many_expect(l, 0);
	assert(lab_audit(l) > 50);
}

/* G.988 clause 9 discourages ID zero without reserving it. Distinguish
 * a data IW's real GAL 0 from the unused pointer in broadcast/multicast. */
static void test_many_zero_ids(struct lab *l)
{
	const unsigned int value = l->ext ? 7 : 3;
	unsigned int step;

	many_open(l, MANY_VID(0), 1);
	many_base(l);
	for (step = 0; step < 4; step++)
		assert(!many_step(l, 0, step));
	assert(LAB(l, CREATE, 266, 0, W(MANY_CTP(0)), 5, W(0x40), W(0), W(0)) == 3);
	assert(uf_be16(l->r + 1) == 0x0200);
	assert(LAB(l, CREATE, 272, 0, W(0)) == 3);
	assert(!LAB(l, CREATE, 272, 0, W(1500)));
	assert(LAB(l, CREATE, 272, 0, W(1510)) == 7);
	assert(!LAB(l, CREATE, 266, 0, W(MANY_CTP(0)), 5, W(0x40), W(0), W(0)));
	many_closed(l); /* All mapper pointers are still 0xffff. */
	assert(!LAB(l, SET, 130, 0x40, W(0x7f80), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0)));
	many_expect(l, 0);
	assert(!LAB(l, SET, 272, 0, W(0x8000), W(1518)));
	assert(!LAB(l, GET, 272, 0, W(0x8000)) && uf_be16(l->r + value) == 1518);
	assert(!LAB(l, GET, 266, 0, W(0x8200)) && uf_be16(l->r + value) == MANY_CTP(0) &&
	       !uf_be16(l->r + value + 2));
	assert(many_drop(l, 272, 0) == 6 && lab_audit(l) > 50);
	if (many_answers()) {
		assert(!LAB(l, SET, 266, 0, W(0x0200), W(5)));
		assert(!many_drop(l, 272, 0));
		assert(LAB(l, SET, 266, 0, W(0x0200), W(0)) == 3);
		assert(!LAB(l, GET, 266, 0, W(0x0200)) && uf_be16(l->r + value) == 5);
		assert(!LAB(l, CREATE, 272, 0, W(1550)));
		assert(!LAB(l, SET, 266, 0, W(0x0200), W(0)));
		assert(many_drop(l, 272, 0) == 6);
		many_expect(l, 0);
	}
	assert(!many_drop(l, 266, 0));
	many_closed(l);
	/* A multicast CTP pointer of zero still names a real CTP. */
	assert(!LAB(l, CREATE, 268, 0, W(0x701), W(0), 2, W(0), W(0), W(0), W(0), 0));
	assert(!LAB(l, SET, 281, 1, W(0x8200), W(0), W(0)));
	assert(many_drop(l, 268, 0) == 6);
	assert(LAB(l, CREATE, 266, 2, W(1), 6, W(1), W(3), W(5)) == 3);
	assert(uf_be16(l->r + 1) == 0x3200);
	assert(!LAB(l, CREATE, 266, 2, W(1), 6, W(0), W(0), W(0)));
	/* Repeating a broadcast option is valid on both builds. Neither
	 * a bridge nor a mapper can replace it on a downstream-only CTP. */
	assert(!LAB(l, SET, 266, 2, W(0x4000), 6));
	assert(LAB(l, SET, 266, 2, W(0x4000), 1) == 3);
	assert(LAB(l, SET, 266, 2, W(0x4000), 5) == 3);
	assert(!LAB(l, GET, 266, 2, W(0x4000)) && l->r[value] == 6);
	assert(!LAB(l, SET, 266, 2, W(0x7200), 6, W(0xffff), W(0xffff), W(0xffff)));
	assert(LAB(l, SET, 266, 2, W(0x2000), W(1)) == 3);
	assert(LAB(l, SET, 266, 2, W(0x0200), W(5)) == 3);
	assert(!LAB(l, GET, 266, 2, W(0x0200)) && uf_be16(l->r + value) == 0xffff);
	assert(!LAB(l, SET, 266, 2, W(0x7200), 6, W(0), W(0), W(0)));
	assert(!many_drop(l, 272, 0));
	assert(LAB(l, GET, 272, 0, W(0x8000)) == 5 && LAB(l, GET, 266, 0, W(0x8000)) == 5);
	assert(lab_audit(l) > 50);
}

/* G.988 9.2.3 and 9.2.10. Even a downstream-only CTP needs a valid
 * downstream queue or a null pointer. Reuse the slot with a new direction. */
static void test_many_queues(struct lab *l)
{
	const unsigned int value = l->ext ? 7 : 3;
	unsigned int i, maps, revision, rows, slot;
	static const unsigned int invalid[] = { 0x8000, 9 };

	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	maps = l->b.maps;
	revision = l->b.ch.revision;
	for (i = 0; i < 2; i++) {
		assert(LAB(l, CREATE, 268, 0x91, W(0x91), W(0), 2, W(0), W(0), W(invalid[i]), W(0), 0) == 3);
		assert(uf_be16(l->r + 1) == 0x0200);
	}
	assert(LAB(l, GET, 268, 0x91, W(0x0200)) == 5);
	/* The OLT may include a real T-CONT even for downstream only.
	 * Get and Upload must echo it, without binding that T-CONT. */
	rows = lab_audit(l);
	assert(!LAB(l, CREATE, 268, 0x91, W(0x91), W(0x8002), 2, W(0), W(0), W(1), W(0), 0));
	assert(!LAB(l, GET, 268, 0x91, W(0x6000)) && uf_be16(l->r + value) == 0x8002 &&
	       l->r[value + 2] == 2);
	assert(lab_audit(l) == rows + 1);
	assert(!LAB(l, SET, 268, 0x91, W(0x2000), 2));
	assert(!LAB(l, SET, 268, 0x91, W(0x6000), W(0x8002), 2));
	assert(!LAB(l, SET, 268, 0x91, W(0x4000), W(0x8002)));
	assert(LAB(l, SET, 268, 0x91, W(0x4000), W(0x8001)) == 3);
	slot = uf_links_path(&l->b.ch.links, 268, 0x91);
	assert(slot < UF_LINKS && l->b.ch.links.path[slot].passive && !l->b.ch.links.path[slot].assigned);
	for (i = 0; i < 2; i++)
		assert(LAB(l, SET, 268, 0x91, W(0x8200), W(0x92), W(invalid[i])) == 3);
	assert(!LAB(l, GET, 268, 0x91, W(0x8200)) && uf_be16(l->r + value) == 0x91 &&
	       uf_be16(l->r + value + 2) == 1);
	assert(!LAB(l, SET, 268, 0x91, W(0x0200), W(0xffff)));
	assert(!LAB(l, SET, 268, 0x91, W(0x0200), W(0)));
	assert(!LAB(l, SET, 268, 0x91, W(0x0200), W(2)));
	assert(!LAB(l, GET, 268, 0x91, W(0x6000)) && uf_be16(l->r + value) == 0x8002 &&
	       l->r[value + 2] == 2);
	if (many_answers()) {
		/* The saved pointer never authorizes an upstream by itself. */
		assert(LAB(l, SET, 268, 0x91, W(0x3000), 3, W(0x8008)) == 3);
		assert(!LAB(l, SET, 268, 0x91, W(0x7000), W(0x8001), 3, W(0x8000)));
		assert(!LAB(l, SET, 268, 0x91, W(0x6000), W(0x8002), 2));
		assert(!LAB(l, GET, 268, 0x91, W(0x6000)) && uf_be16(l->r + value) == 0x8002 &&
		       l->r[value + 2] == 2);
	}
	assert(!many_drop(l, 268, 0x91));
	assert(!LAB(l, CREATE, 268, 0x91, W(0x92), W(0x8002), 3, W(0x8008), W(0), W(1), W(0), 0));
	assert(!LAB(l, GET, 268, 0x91, W(0x1200)) && uf_be16(l->r + value) == 0x8008 &&
	       uf_be16(l->r + value + 2) == 1);

	/* A fixed related port is read-only, even at the current value. */
	assert(LAB(l, SET, 277, 0x8000, W(0x0500), W(0x8001), W(0), 11) == 3);
	assert(LAB(l, SET, 277, 1, W(0x0400), W(LAB_UNI), W(0)) == 3);
	assert(!LAB(l, GET, 277, 0x8000, W(0x0500)) && uf_be16(l->r + value) == 0x8001 &&
	       !uf_be16(l->r + value + 2) && l->r[value + 4] == 1);
	assert(l->b.maps == maps && l->b.ch.revision == revision);
	many_expect(l, 0);
}

/* A mapper pointer of each priority. */
static int many_map(struct lab *l, unsigned int map, const unsigned int tp[8])
{
	return LAB(l, SET, 130, map, 0x7f, 0x80, W(tp[0]), W(tp[1]), W(tp[2]), W(tp[3]), W(tp[4]),
		   W(tp[5]), W(tp[6]), W(tp[7]));
}

/* What other OLTs send, from recorded sessions. Each command was refused,
 * or accepted without ever giving a service. */
static void test_many_answers(struct lab *l)
{
	static const unsigned int none = 0xffff;
	const unsigned int split[] = { 0x91, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30, 0x30 };
	const unsigned int voice[] = { none, none, none, none, none, 0x30, none, none };
	const unsigned int two[] = { none, none, none, 0x91, none, 0x30, none, none };
	unsigned int i, value = l->ext ? 7 : 3;

	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	many_expect(l, 0);
	/* Stored traffic descriptors, and a GEM that names them. */
	assert(!LAB(l, CREATE, 280, 0x1102, W(0), W(1000), W(1), W(0), W(0), W(0), W(0), W(0), 0, 0, 0, 0));
	assert(LAB(l, CREATE, 280, 0x1102, W(0), W(1000), W(1), W(0), W(0), W(0), W(0), W(0), 0, 0, 0, 0) == 7);
	assert(!LAB(l, CREATE, 268, 0x90, W(0x90), W(0x8001), 3, W(0x8001), W(0x1102), W(0), W(0x1102), 0));
	/* Wrong direction, unknown queue, and the wrong T-CONT are refused. */
	assert(LAB(l, CREATE, 268, 0x91, W(0x91), W(0x8002), 3, W(0x8042), W(0), W(8), W(0), 0) == 3);
	assert(uf_be16(l->r + 1) == 0x1200);
	assert(!LAB(l, CREATE, 268, 0x91, W(0x91), W(0x8002), 3, W(0x8008), W(0), W(1), W(0), 0));
	assert(LAB(l, SET, 268, 0x91, W(0x1000), W(1)) == 3);
	assert(LAB(l, SET, 268, 0x91, W(0x0200), W(0x8008)) == 3);
	assert(!LAB(l, GET, 268, 0x91, W(0x1200)) && uf_be16(l->r + value) == 0x8008 &&
	       uf_be16(l->r + value + 2) == 1);
	assert(!LAB(l, CREATE, 266, 0x91, W(0x91), 5, W(0x40), W(0), W(5)));
	many_expect(l, 0);
	/* Several GEMs behind one mapper. Priority 0 has the service. */
	assert(!many_map(l, 0x40, split));
	assert(l->b.ch.path.created && l->b.ch.path.gem == 0x91 &&
	       uf_channel_tcont(&l->b.ch) == 0x8002);
	lab_expect(l, UF_HANDOFF_EXACT, 0, 1, (const unsigned int[]){ MANY_VID(0) });
	/* A null PCP 0 pointer means discard, even with only one GEM left. */
	assert(!many_map(l, 0x40, voice));
	many_closed(l);
	assert(!many_map(l, 0x40, two));
	many_closed(l);
	assert(!many_step(l, 0, 5)); /* Restore the original eight pointers. */
	many_expect(l, 0);
	/* The VLAN filter decides as before. */
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 1, (const unsigned int[]){ 900 }));
	many_closed(l);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 1, (const unsigned int[]){ MANY_VID(0) }));
	many_expect(l, 0);
	/* A jumbo frame size arrives with the unlock of the port. */
	assert(!LAB(l, SET, 11, LAB_UNI, 9, 0, 0, W(2000)));
	assert(LAB(l, SET, 11, LAB_UNI, 9, 0, 0, W(1000)) == 3);
	/* The scheduler of a queue, with a weight. Nothing else may change. */
	assert(LAB(l, SET, 277, 0x8000, 0x03, 0, W(0x8007), 10) == 3);
	assert(!LAB(l, GET, 277, 0x8000, 0x03, 0) && !uf_be16(l->r + value) &&
	       l->r[value + 2] == 1);
	assert(!LAB(l, SET, 277, 0x8000, 0x03, 0, W(0), 10));
	assert(!LAB(l, GET, 277, 0x8000, 0x03, 0) && !uf_be16(l->r + value) &&
	       l->r[value + 2] == 10);
	assert(!LAB(l, GET, 277, 0x8000, 0x04, 0));
	unsigned int related = uf_be32(l->r + value);

	assert(LAB(l, SET, 277, 0x8000, 0x04, 0, W(0x8002), W(0)) == 3);
	assert(!LAB(l, GET, 277, 0x8000, 0x04, 0) && uf_be32(l->r + value) == related);
	/* No global queues when the PON pack owns the upstream inventory. */
	assert(!LAB(l, GET, 257, 0, W(0x0400)) && !uf_be16(l->r + value));
	/* Cardholders and circuit packs: Ethernet, virtual port and PON. */
	for (i = 0; i < 3; i++) {
		unsigned int id = 0x100 | (!i ? LAB_UNI >> 8 : i == 1 ? LAB_VEIP >> 8 : 0x80);

		assert(!LAB(l, GET, 5, id, 0x80, 0) && !LAB(l, GET, 6, id, 0x80, 0));
		assert(!LAB(l, SET, 5, id, 0x40, 0, l->r[value]));
		assert(!LAB(l, GET, 6, id, W(0x3010)));
		assert(!memcmp(l->r + value, l->b.a.serial.bytes, 8));
		assert(!memcmp(l->r + value + 8, l->b.ch.profile.version, 14));
		assert(l->r[value + 22] == (i == 2 ? MANY_TCONTS * 8 : 1));
		assert(LAB(l, SET, 6, id, 0x04, 0, 1) == 3 && !LAB(l, SET, 6, id, 0x04, 0, 0));
	}
	assert(LAB(l, GET, 5, 0x100, 0x80, 0) == 5 && LAB(l, SET, 5, 0x177, 0x40, 0, 47) == 5);
	assert(!LAB(l, GET, 263, 0x8001, 0x80, 0) && LAB(l, GET, 263, 0x8002, 0x80, 0) == 5);
	assert(LAB(l, GET, 263, 1, W(0x2000)) == 5);
	assert(LAB(l, SET, 263, 1, W(0x2000), W(64)) == 5);
	assert(!LAB(l, GET, 263, 0x8001, W(0x2000)) && uf_be16(l->r + value) == 48);
	assert(!LAB(l, SET, 263, 0x8001, W(0x2000), W(64)));
	assert(!LAB(l, GET, 263, 0x8001, W(0x2000)) && uf_be16(l->r + value) == 64);
	/* Multicast profiles are kept. No multicast is forwarded. */
	assert(!LAB(l, CREATE, 310, 5, 0, W(0x309), W(0), W(0), W(0), 0) && !LAB(l, CREATE, 311, 5, 0));
	/* OLT-G tolerates an empty Set in either format. This is not a
	 * general exemption for other managed entities. */
	assert(!LAB(l, SET, 131, 0, W(0)));
	assert(LAB(l, SET, 11, LAB_UNI, W(0)) == 3);
	many_expect(l, 0);
	assert(lab_audit(l) > 80);
}

static void test_many_inventory(void)
{
	struct uf_mib_profile p = many_profile;
	static struct lab fixed;

	for (fixed.ext = 0; fixed.ext < 2; fixed.ext++) {
		many_open(&fixed, 0, 0);
		assert(!LAB(&fixed, SET, 11, LAB_UNI, W(0x0800), 1));
		assert(!LAB(&fixed, SET, 329, LAB_VEIP, W(0x8000), 1));
		assert(!uf_links_me(&fixed.b.ch.links, 11, LAB_UNI));
		assert(!uf_links_me(&fixed.b.ch.links, 329, LAB_VEIP));
		assert(lab_audit(&fixed) > MANY_TCONTS * 8);
	}

	assert(uf_inventory_valid(&p) && uf_subscriber_tcont(&p, 0x8001) &&
	       !uf_subscriber_tcont(&p, 0x8000) && !uf_subscriber_tcont(&p, 0x8002));
	p.tconts = UF_TCONT_LIMIT + 1;
	assert(!uf_inventory_valid(&p));
	p = many_profile;
	p.tconts--;
	assert(!uf_subscriber_tcont(&p, 0x8001));
	p = many_profile;
	p.service_vid = UF_DSA_FIRST_VID;
	assert(!uf_inventory_valid(&p));
	if (many_answers()) {
		struct uf_queue_profile queues[sizeof(many_queue) / sizeof(many_queue[0])];

		p = many_profile;
		memcpy(queues, many_queue, sizeof(queues));
		p.queue = queues;
		queues[p.queues - 1].port = p.veip = LAB_UNI + 1;
		assert(!uf_inventory_valid(&p));
		queues[p.queues - 1].port = p.veip = 0x8002;
		assert(!uf_inventory_valid(&p));
	}
	p = lab_profile;
	p.service_vid = 10;
	assert(!uf_inventory_valid(&p));
	/* A single connection keeps its strict inventory. */
	assert(uf_inventory_valid(&lab_profile));
}

/* Random commands, valid or not. The selected path must always be what
 * the stored connections give, and the two passes must agree. */
static unsigned int test_many_random(struct lab *l, unsigned int rounds)
{
	static const unsigned int entity[] = { 45, 47, 84, 130, 171, 262, 266, 268, 272, 281, 329, 11, 277, 256 };
	static struct uf_bridge_mib view;
	unsigned int state = 5 + l->ext, applied = 0, i, j;

	many_open(l, MANY_VID(2), MANY);
	many_all(l);
	for (i = 0; i < rounds; i++) {
		static const unsigned int op[] = { CREATE, DELETE, SET, SET, GET };
		unsigned int target = entity[lab_random(&state) % 14], sync = l->b.ch.mib.sync;
		unsigned int command = op[lab_random(&state) % 5], id, revision = l->b.ch.revision;
		unsigned char body[32];
		struct uf_path path, before = l->b.ch.path;

		for (j = 0; j < sizeof(body); j++)
			body[j] = lab_random(&state) % 4 ? 0 : lab_random(&state) % 8;
		id = lab_random(&state) % 2 ? lab_random(&state) % 8 : 0x20 + lab_random(&state) % 0x28;
		j = lab_random(&state) % (4 * MANY * MANY_STEPS);
		if (j < MANY * MANY_STEPS)
			many_step(l, j / MANY_STEPS, j % MANY_STEPS);
		else
			lab_send(l, command, target, target == 262 ? 0x8001 + id % 8 : id, body, sizeof(body));
		if (many_answers() && !(lab_random(&state) % 8)) {
			id = MANY_ALLOC(lab_random(&state) % (MANY + 3));
			many_alloc(l, id, uf_allocated(&l->b.ch.assignments, 42, id) ? 0xff : 1);
		}
		applied += l->b.ch.mib.sync != sync;
		view = l->b.ch.bridge;
		uf_links_resolve(&many_profile, &l->b.ch.links, 0x8001, &l->b.ch.path, &view, &path);
		assert(uf_path_equal(&path, &l->b.ch.path));
		/* No change of the service without a new revision. */
		lab_stored(&before, &path);
		assert(l->b.ch.revision != revision || uf_path_equal(&path, &before));
		assert(!memcmp(&view, &l->b.ch.bridge, sizeof(view)));
	}
	assert(applied > rounds / 50);
	return applied;
}

/* Reconfigure existing MEs without a Delete/Create cycle. lab_send also
 * checks retries and that refused requests change neither MIB nor path. */
static void test_many_reconfigure(struct lab *l)
{
	struct uf_channel *ch = &l->b.ch;
	const unsigned int value = l->ext ? 7 : 3;
	unsigned int step, maps, rev;

	many_open(l, MANY_VID(0), 2);
	many_base(l);
	/* Broadcast and multicast references cannot turn into unicast. */
	assert(LAB(l, SET, 268, 1, W(0x7000), W(0x8001), 3, W(0x8006)) == 6);
	assert(!LAB(l, CREATE, 268, 0x20, W(0x400), W(0), 2, W(0), W(0), W(1), W(0), 0));
	assert(LAB(l, CREATE, 266, 0x30, W(0x20), 6, W(0), W(0), W(5)) == 3);
	assert(uf_be16(l->r + 1) == 0x0200);
	assert(LAB(l, CREATE, 266, 0x30, W(0x20), 5, W(0), W(0), W(0)) == 3);
	assert(uf_be16(l->r + 1) == 0x4000);
	assert(LAB(l, CREATE, 266, 0x30, W(0x20), 6, W(4), W(3), W(5)) == 3);
	assert(uf_be16(l->r + 1) == 0x3200);
	assert(!LAB(l, CREATE, 266, 0x30, W(0x20), 6, W(0), W(0), W(0)));
	assert(!LAB(l, SET, 266, 0x30, W(0x4200), 6, W(0)));
	assert(LAB(l, SET, 266, 0x30, W(0x4000), 5) == 3);
	assert(LAB(l, SET, 266, 0x30, W(0x0200), W(5)) == 3);
	assert(LAB(l, SET, 268, 0x20, W(0x7000), W(0x8001), 3, W(0x8006)) == 6);
	assert(!many_drop(l, 266, 0x30));
	assert(LAB(l, SET, 268, 0x20, W(0x4000), W(0x8001)) == 3);
	assert(LAB(l, SET, 268, 0x20, W(0x3000), 3, W(0x8006)) == 3);
	assert(LAB(l, SET, 268, 0x20, W(0x7000), W(0x8002), 3, W(0x8006)) == 3);
	assert(!LAB(l, GET, 268, 0x20, W(0x7000)) && !uf_be16(l->r + value) &&
	       l->r[value + 2] == 2 && !uf_be16(l->r + value + 3));
	assert(!LAB(l, SET, 268, 0x20, W(0x7000), W(0x8001), 3, W(0x8006)));
	assert(!LAB(l, GET, 268, 0x20, W(0x7000)) && uf_be16(l->r + value) == 0x8001 &&
	       l->r[value + 2] == 3 && uf_be16(l->r + value + 3) == 0x8006);
	assert(LAB(l, SET, 268, 0x20, W(0x6200), W(0), 2, W(0x8006)) == 3);
	assert(!LAB(l, GET, 268, 0x20, W(0x6200)) && uf_be16(l->r + value) == 0x8001 &&
	       l->r[value + 2] == 3 && uf_be16(l->r + value + 3) == 1);
	assert(!LAB(l, SET, 268, 0x20, W(0x6000), W(0), 2));
	assert(!LAB(l, GET, 268, 0x20, W(0x6000)) && !uf_be16(l->r + value) && l->r[value + 2] == 2);
	assert(!LAB(l, SET, 268, 0x20, W(0xf000), W(0x400), W(0x8001), 3, W(0x8006)));
	for (step = 1; step < MANY_STEPS; step++)
		assert(!many_step(l, 0, step));
	many_expect(l, 0);
	assert(LAB(l, SET, 268, 0x20, W(0x2000), 2) == 6);
	/* Once the IW is gone, a direction-only Set keeps the T-CONT in
	 * Get and Upload. Restoring the upstream still needs an explicit Set. */
	assert(!many_drop(l, 266, 0x30));
	many_closed(l);
	maps = l->b.maps;
	rev = ch->revision;
	assert(!LAB(l, SET, 268, 0x20, W(0x2000), 2));
	assert(!LAB(l, GET, 268, 0x20, W(0x6000)) && uf_be16(l->r + value) == 0x8001 &&
	       l->r[value + 2] == 2);
	assert(lab_audit(l) > 60);
	assert(!LAB(l, SET, 268, 0x20, W(0x4000), W(0x8001)));
	assert(LAB(l, SET, 268, 0x20, W(0x2000), 3) == 3);
	assert(!LAB(l, SET, 268, 0x20, W(0x6000), W(0x8001), 3));
	assert(l->b.maps == maps && ch->revision == rev);
	many_closed(l);
	assert(!many_step(l, 0, 4));
	many_expect(l, 0);
	assert(!many_step(l, 1, 0));
	assert(!LAB(l, CREATE, 272, 6, W(1550)));
	maps = l->b.maps;
	rev = ch->revision;
	/* A move must resolve both targets before publishing either change. */
	assert(LAB(l, SET, 266, 0x30, W(0x8200), W(0x21), W(0x99)) == 3);
	assert(LAB(l, SET, 266, 0x30, W(0x8000), W(0x1234)) == 3);
	assert(LAB(l, SET, 266, 0x30, W(0x8000), W(1)) == 3);
	assert(LAB(l, SET, 266, 0x30, W(0x8300), W(0x21), W(6), 1) == 3);
	assert(!LAB(l, CREATE, 266, 0x31, W(0x21), 5, W(0x41), W(0), W(5)));
	assert(LAB(l, SET, 266, 0x30, W(0x8000), W(0x21)) == 6);
	assert(!many_drop(l, 266, 0x31));
	assert(l->b.maps == maps && ch->revision == rev);
	many_expect(l, 0);
	assert(!LAB(l, SET, 266, 0x30, W(0x8000), W(0x21)));
	assert(ch->path.gem == 0x480 && ch->path.gal == 5 && ch->path.upstream == 0x800e &&
	       ch->path.alloc == MANY_ALLOC(1) && uf_channel_tcont(ch) == 0x8002);
	assert(!LAB(l, SET, 266, 0x30, W(0x0200), W(6)));
	assert(!LAB(l, GET, 266, 0x30, W(0x8200)) && uf_be16(l->r + value) == 0x21 &&
	       uf_be16(l->r + value + 2) == 6);
	assert(ch->path.gal == 6 && many_drop(l, 272, 6) == 6 && many_drop(l, 268, 0x21) == 6);
	assert(l->b.maps == maps + 2 && ch->revision == rev + 2);
	assert(!LAB(l, SET, 266, 0x30, W(0xf300), W(0x20), 5, W(0x40), W(0), W(5), 0));
	many_expect(l, 0);
	assert(!many_drop(l, 272, 6) && !many_drop(l, 268, 0x21));
	assert(lab_audit(l) > 60);
}

/* An OLT moves the port of a service to another T-CONT, alone or together
 * with another port ID, and then withdraws the old Alloc-ID. */
static void test_many_moves(struct lab *l)
{
	unsigned int n, revision, maps;

	for (n = 0; n < MANY; n++) {
		const unsigned int to = (n + 1) % MANY, vid[] = { MANY_VID(n) };
		const struct uf_path *p = &l->b.ch.path;

		many_open(l, MANY_VID(n), MANY);
		many_all(l);
		revision = l->b.ch.revision;
		maps = l->b.maps;
		assert(LAB(l, SET, 268, MANY_CTP(n), 0x40, 0, W(0x8001 + to)) == 3);
		assert(!LAB(l, SET, 268, MANY_CTP(n), W(0x5000), W(0x8001 + to), W(0x8006 + 8 * to)));
		assert(l->b.ch.revision == revision + 1 && l->b.maps == maps + 1);
		assert(p->gem == MANY_GEM(n) && p->alloc == MANY_ALLOC(to) && uf_path_ready(&l->b.ch.assignments, 42, p));
		assert(uf_channel_tcont(&l->b.ch) == 0x8001 + to);
		lab_expect(l, UF_HANDOFF_EXACT, 0, 1, vid);
		assert(!LAB(l, GET, 268, MANY_CTP(n), 0x40, 0) &&
		       uf_be16(l->r + (l->ext ? 7 : 3)) == 0x8001 + to);
		/* The old one is of no use now. */
		many_alloc(l, MANY_ALLOC(n), 0xff);
		assert(p->alloc == MANY_ALLOC(to) && uf_path_ready(&l->b.ch.assignments, 42, p));
		/* The same value changes nothing. */
		revision = l->b.ch.revision;
		assert(!LAB(l, SET, 268, MANY_CTP(n), 0x40, 0, W(0x8001 + to)) && l->b.ch.revision == revision);
		/* The other service on that T-CONT leaves this one alone. */
		assert(many_drop(l, 268, MANY_CTP(to)) == 6 && !many_drop(l, 266, 0x30 + to));
		assert(l->b.ch.revision == revision && p->alloc == MANY_ALLOC(to));
		/* A new port ID at the same time, and back. */
		many_alloc(l, MANY_ALLOC(n), 1);
		assert(!LAB(l, SET, 268, MANY_CTP(n), W(0xd000), W(0x5a0), W(0x8001 + n), W(0x8006 + 8 * n)));
		assert(p->gem == 0x5a0 && uf_channel_tcont(&l->b.ch) == 0x8001 + n);
		/* Every instance that the ONU has not declared is refused. */
		revision = l->b.ch.revision;
		assert(LAB(l, SET, 268, MANY_CTP(n), 0x40, 0, W(0x8001 + many_profile.tconts)) == 3);
		assert(LAB(l, SET, 268, MANY_CTP(n), 0xc0, 0, W(MANY_GEM(n)), W(0x8000)) == 3);
		assert(LAB(l, SET, 268, MANY_CTP(n), 0x40, 0, W(0)) == 3 && l->b.ch.revision == revision);
		assert(uf_channel_tcont(&l->b.ch) == 0x8001 + n && p->gem == 0x5a0);
		/* Multicast has no T-CONT. */
		assert(LAB(l, SET, 268, 1, 0x40, 0, W(0x8002)) == 3);
		assert(lab_audit(l) > 60);
	}
}

/* The first services of the OLT, with the VLAN of the owner or none. */
static void many_some(struct lab *l, unsigned int vid, unsigned int services)
{
	unsigned int n, step;

	many_open(l, vid, MANY);
	many_base(l);
	for (n = 0; n < services; n++)
		for (step = 0; step < MANY_STEPS; step++)
			assert(!many_step(l, n, step));
}

/* An owner that states no VLAN gets the only one that the OLT names. */
static void test_many_automatic(struct lab *l)
{
	const struct lab_rule add = { 15, 4096, 15, 4096, 0, 0, 0, 15, 0, MANY_VID(0), 4 };
	const struct lab_rule bare = { 15, 4096, 15, 4096, 0, 0, 0, 15, 15, 0, 0 };
	const struct lab_rule other = { 15, 4096, 8, 900, 0, 0, 0, 15, 15, 0, 0 };
	const unsigned int two[] = { MANY_VID(0), 777 }, one[] = { MANY_VID(0) };
	unsigned int services;

	/* The tables drop every frame and the filter lists the VLAN. */
	many_some(l, 0, 1);
	many_expect(l, 0);
	/* The tables add the VLAN, with the filter and without. */
	assert(!lab_rule(l, 1, &add) && !lab_rule(l, 2, &add));
	many_expect(l, 0);
	assert(!many_drop(l, 84, 3));
	many_expect(l, 0);
	/* Any VLAN at all is not one VLAN. */
	assert(!many_drop(l, 171, 1) && !many_drop(l, 171, 2));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN && l->b.ch.path.grant.native);
	assert(!LAB(l, CREATE, 84, 3, W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), W(0), 2, 0));
	many_closed(l);
	/* Two VLANs, on one connection or on two or more. */
	many_some(l, 0, 1);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 2, two));
	many_closed(l);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 1, one));
	many_expect(l, 0);
	for (services = 2; services <= MANY; services++) {
		many_some(l, 0, services);
		many_closed(l);
	}
	/* Two VLANs on one connection must not make the other look unique. */
	many_some(l, 0, 2);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 2, two));
	many_closed(l);
	assert(!many_drop(l, 84, 3));
	many_expect(l, 1);
	many_some(l, MANY_VID(0), 2);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 2, two));
	many_expect(l, 0);
	many_some(l, MANY_VID(1), 2);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 2, two));
	many_expect(l, 1);
	/* The filter lets untagged frames through and the tables drop them. */
	many_some(l, 0, 1);
	assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x03, 1, one));
	many_closed(l);
	/* Untagged frames come before a VLAN. */
	many_some(l, 0, 2);
	assert(!lab_rule(l, 2, &bare) && !many_drop(l, 84, 3) && !lab_filter(l, 3, 0x03, 0, NULL));
	assert(l->b.ch.path.ctp == MANY_CTP(0));
	lab_expect(l, UF_HANDOFF_EXACT, 1, 0, NULL);
	assert(!many_drop(l, 84, 4) && !lab_filter(l, 4, 0x10, 2, two));
	assert(l->b.ch.path.ctp == MANY_CTP(0));
	lab_expect(l, UF_HANDOFF_EXACT, 1, 0, NULL);
	/* The tables let another VLAN through than the filter. */
	many_some(l, 0, 1);
	assert(!lab_rule(l, 1, &other) && !lab_rule(l, 2, &other));
	many_closed(l);
	/* What the owner states still counts. */
	many_some(l, 999, 1);
	many_closed(l);
}

/* Rules in places where other OLTs put them. None may be stored and ignored. */
static void test_many_places(struct lab *l)
{
	static const struct lab_rule pass = { 15, 4096, 14, 4096, 0, 0, 0, 15, 15, 0, 0 };
	static const struct lab_rule drop_untagged = { 15, 4096, 15, 4096, 0, 0, 3, 15, 15, 0, 0 };
	const unsigned int high[] = { 4084, 4090, 4094, 4095 }, mine[] = { 777 }, other[] = { 900 };
	const unsigned int both[] = { 777, 4090 }, several[] = { 30, 777, 800 };
	unsigned int i, port;

	/* A filter on the subscriber port. The tables pass every tag and the
	 * GEM side has no filter, so without it any VLAN would open. */
	for (i = 0; i < 8; i++) {
		many_some(l, 777, 1);
		assert(!many_drop(l, 84, 3) && !lab_rule(l, 1, &pass) && !lab_rule(l, 2, &pass));
		assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
		for (port = 1; port <= 2; port++)
			switch (i) {
			case 0: assert(!lab_filter(l, port, 0x10, 1, other)); break;
			case 1: assert(!lab_filter(l, port, 0x10, 1, mine)); break;
			case 2: assert(!lab_filter(l, port, 0x03, 3, several)); break;
			case 3: assert(!lab_filter(l, port, 0x01, 0, NULL)); break;
			case 4: assert(!lab_filter(l, port, 0x00, 0, NULL)); break;
			case 5: assert(!lab_filter(l, port, 0x02, 0, NULL)); break;
			case 6: assert(!lab_filter(l, port, 0x10, 1, high)); break;
			case 7: assert(!lab_filter(l, port, 0x10, 2, both)); break;
			}
		if (i == 0 || i == 3 || i == 6)
			many_closed(l);
		else if (i == 4 || i == 5)
			assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
		else
			lab_expect(l, UF_HANDOFF_EXACT, 0, 1, mine);
		/* It goes away again. */
		assert(!many_drop(l, 84, 1) && !many_drop(l, 84, 2));
		assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	}
	/* Both sides have one. Only the common VLAN is left. */
	many_some(l, 777, 1);
	assert(!lab_rule(l, 1, &pass) && !lab_rule(l, 2, &pass) && !many_drop(l, 84, 3));
	assert(!lab_filter(l, 3, 0x10, 3, several));
	lab_expect(l, UF_HANDOFF_EXACT, 0, 3, several);
	assert(!lab_filter(l, 1, 0x10, 1, mine) && !lab_filter(l, 2, 0x10, 2, both));
	lab_expect(l, UF_HANDOFF_EXACT, 0, 1, mine);
	assert(!many_drop(l, 84, 1) && !lab_filter(l, 1, 0x10, 1, other));
	lab_expect(l, UF_HANDOFF_EXACT, 0, 1, mine); /* The virtual port still has it. */
	assert(!many_drop(l, 84, 2) && !lab_filter(l, 2, 0x10, 1, other));
	many_closed(l);
	/* A table on the port of the GEM side. */
	many_some(l, 777, 1);
	assert(!many_drop(l, 84, 3) && !many_drop(l, 171, 1) && !many_drop(l, 171, 2));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	/* A new one passes everything as it is, and so does nothing. */
	assert(!LAB(l, CREATE, 171, 9, 0, W(3)));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	assert(!lab_rule(l, 9, &drop_untagged) && !lab_rule(l, 9, &drop_single));
	many_closed(l);
	assert(!many_drop(l, 171, 9));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	/* VIDs that this switch needs itself, on another service. */
	for (i = 0; i < 4; i++) {
		many_open(l, MANY_VID(0), MANY);
		many_all(l);
		assert(!lab_rule(l, 1, &pass) && !lab_rule(l, 2, &pass));
		assert(!many_drop(l, 84, 4) && !lab_filter(l, 4, 0x10, 1, high + i));
		many_expect(l, 0);
		assert(!LAB(l, GET, 84, 4, 0x80, 0) && uf_be16(l->r + (l->ext ? 7 : 3)) == high[i]);
		/* On the own one, beside the VLAN of the owner and alone. */
		assert(!many_drop(l, 84, 3) &&
		       !lab_filter(l, 3, 0x10, 2, (const unsigned int[]){ MANY_VID(0), high[i] }));
		many_expect(l, 0);
		assert(!many_drop(l, 84, 3) && !lab_filter(l, 3, 0x10, 1, high + i));
		many_closed(l);
	}
	assert(lab_audit(l) > 60);
}

static void offered(struct lab *l, unsigned int connections, unsigned int open, unsigned int count,
		    const unsigned int *vid)
{
	struct uf_offers want = { .connections = connections, .open = open }, got;
	unsigned int i;

	for (i = 0; i < count; i++)
		want.vid[vid[i] / 32] |= 1U << vid[i] % 32;
	memset(&got, 0xff, sizeof(got));
	uf_links_offers(&l->b.ch.links, &l->b.ch.path, &got);
	assert(got.connections == connections && got.open == open && !memcmp(got.vid, want.vid, sizeof(got.vid)));
}

static unsigned int lost_ports(struct lab *l, unsigned int *gem)
{
	struct uf_offers got;

	uf_links_offers(&l->b.ch.links, &l->b.ch.path, &got);
	*gem = got.gem[0];
	return got.lost;
}

/* What the owner is told. It never depends on the VLAN of the owner. */
static void test_many_offers(struct lab *l)
{
	const struct lab_rule add = { 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 35, 4 };
	const struct lab_rule keep = { 15, 4096, 8, 20, 0, 0, 0, 15, 15, 0, 0 };
	const struct lab_rule move = { 15, 4096, 8, 21, 0, 0, 1, 15, 8, 22, 4 };
	const struct lab_rule drop = { 15, 4096, 8, 23, 0, 0, 3, 15, 15, 0, 0 };
	const unsigned int all[] = { 110, 120, 130, 140, 150 }, rows[] = { 20, 22, 35 }, mine[] = { 777 };
	const unsigned int owner[] = { 0, MANY_VID(2), 999 };
	const unsigned int split[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x91, 0x91, 0xffff };
	unsigned int i, n, gem;

	for (i = 0; i < 3; i++) {
		many_open(l, owner[i], MANY);
		offered(l, 0, 0, 0, NULL);
		many_base(l); /* Multicast alone is no offer. */
		offered(l, 0, 0, 0, NULL);
		for (n = 0; n < MANY; n++) {
			offered(l, n, 0, n, all);
			many_step(l, n, 0), many_step(l, n, 1), many_step(l, n, 2);
			many_step(l, n, 3), many_step(l, n, 4), many_step(l, n, 5);
		}
		offered(l, MANY, 0, MANY, all);
		assert(!lost_ports(l, &gem));
		/* Without lists, the numbers of the tables. */
		for (n = 0; n < MANY; n++)
			assert(!many_drop(l, 84, 3 + n));
		offered(l, MANY, MANY, 0, NULL);
		assert(!lab_rule(l, 1, &add) && !lab_rule(l, 2, &keep) && !lab_rule(l, 2, &move) &&
		       !lab_rule(l, 2, &drop));
		offered(l, MANY, 0, 3, rows);
		assert(!many_drop(l, 171, 1) && !many_drop(l, 171, 2) && !lab_filter(l, 1, 0x10, 1, mine));
		/* The Ethernet filter says nothing about the unfiltered VEIP. */
		offered(l, MANY, MANY, 1, mine);
		assert(!many_drop(l, 47, 2));
		offered(l, MANY, 0, 1, mine);
		assert(!lab_send(l, 0x4f, 2, 0, lab_empty, 0));
		offered(l, 0, 0, 0, NULL);
	}
	/* A named pass is not an allowlist when the default passes all
	 * other VIDs. Losing the allocation must not blame the owner's VID. */
	many_some(l, mine[0], 1);
	assert(!many_drop(l, 47, 2) && !many_drop(l, 84, 3));
	assert(!many_drop(l, 171, 1) && !many_drop(l, 171, 2));
	assert(!LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)) && !lab_rule(l, 1, &keep));
	assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	offered(l, 1, 1, 1, rows);
	if (many_answers()) {
		many_alloc(l, MANY_ALLOC(0), 0xff);
		offered(l, 1, 1, 1, rows);
		many_alloc(l, MANY_ALLOC(0), 1);
		assert(uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
	}
	assert(!lab_rule(l, 1, &drop_single));
	offered(l, 1, 0, 1, rows);
	/* A dangling ANI filter is still inventory, not a finished bridge. */
	many_some(l, all[0], 1);
	assert(!many_drop(l, 45, 1));
	offered(l, 1, 1, 1, all);
	assert(!lab_bridge(l, 1));
	offered(l, 1, 0, 1, all);
	assert(!many_drop(l, 47, 1) && !many_drop(l, 47, 2));
	offered(l, 1, 1, 1, all);
	/* A second GEM port for the priorities 5 and 6 of the service. */
	many_open(l, MANY_VID(0), MANY);
	many_all(l);
	assert(!LAB(l, CREATE, 268, 0x91, W(0x91), W(0x8001), 3, W(0x8000), W(0), W(0), W(0), 0));
	assert(!LAB(l, CREATE, 266, 0x91, W(0x91), 5, W(0x40), W(0), W(5)));
	assert(!many_map(l, 0x40, split));
	offered(l, MANY + 1, 0, MANY, all);
	if (many_answers()) {
		many_expect(l, 0);
		assert(lost_ports(l, &gem) == 1 && gem == 0x91);
	} else {
		assert(!l->b.ch.path.created && !lost_ports(l, &gem));
	}
}

/* A port number belongs to a bridge, not just to the two ports that
 * happen to be carrying the service. Validate the final pair on Set. */
static void test_many_port_numbers(struct lab *l)
{
	struct uf_channel *ch = &l->b.ch;
	unsigned int revision, sync;

	many_some(l, MANY_VID(0), 1);
	assert(!many_drop(l, 47, 1));
	many_expect(l, 0);
	revision = ch->revision;
	sync = ch->mib.sync;
	assert(LAB(l, SET, 47, 3, W(0x4000), 2) == 3);
	assert(lab_port(l, 4, 1, 3, 3, 0x41) == 3 && uf_be16(l->r + 1) == 0x4000);
	assert(lab_port(l, 4, 1, 255, 3, 0x41) == 3 && uf_be16(l->r + 1) == 0x4000);
	assert(!LAB(l, GET, 47, 3, W(0xc000)) && uf_be16(l->r + (l->ext ? 7 : 3)) == 1 &&
	       l->r[l->ext ? 9 : 5] == 3);
	assert(ch->revision == revision && ch->mib.sync == sync);
	many_expect(l, 0);
	assert(!lab_bridge(l, 2) && !lab_port(l, 4, 2, 3, 3, 0x41));
	assert(LAB(l, SET, 47, 4, W(0x8000), W(1)) == 3);
	assert(!LAB(l, SET, 47, 4, W(0xc000), W(1), 4));
	assert(!LAB(l, SET, 47, 4, W(0x4000), 4));
	assert(!many_drop(l, 47, 4) && !lab_port(l, 5, 1, 4, 3, 0x41));
	assert(ch->revision == revision);
	many_expect(l, 0);
}

/* Port 0xffff is the OLT's multicast exception. Turning it into a second
 * port on the active mapper would make the service ambiguous. */
static void test_many_reserved_port(struct lab *l)
{
	static const unsigned int other[][2] = { { 3, 0x40 }, { 5, 0x30 }, { 1, LAB_UNI }, { 11, LAB_VEIP } };
	const unsigned int value = l->ext ? 7 : 3;
	struct uf_channel *ch = &l->b.ch;
	unsigned int rows, rev, maps, sync, i;

	many_open(l, 0, 1);
	assert(!lab_bridge(l, 1) && !lab_port(l, 2, 1, 2, 11, LAB_VEIP));
	assert(!LAB(l, CREATE, 268, 1, W(0xfff), W(0), 2, W(0), W(0), W(0), W(0), 0));
	assert(!LAB(l, CREATE, 281, 1, W(1), 0, W(0), W(0), W(0), 0));
	assert(!LAB(l, CREATE, 272, 5, W(1600)));
	assert(!many_step(l, 0, 0) && !many_step(l, 0, 4));
	assert(!lab_mapper(l, 0x40, 0x30) && !lab_port(l, 3, 1, 3, 3, 0x40));
	assert(uf_path_ready(&ch->assignments, 42, &ch->path));
	rev = ch->revision;
	maps = l->b.maps;
	rows = lab_audit(l);
	assert(lab_port(l, 0xffff, 1, 255, 3, 0x40) == 3);
	assert(!lab_port(l, 0xffff, 1, 255, 6, 1));
	assert(!LAB(l, SET, 47, 0xffff, W(0x7000), 254, 6, W(1)));
	sync = ch->mib.sync;
	for (i = 0; i < sizeof(other) / sizeof(other[0]); i++)
		assert(LAB(l, SET, 47, 0xffff, W(0x3000), other[i][0], W(other[i][1])) == 3);
	assert(LAB(l, SET, 47, 0xffff, W(0x2000), 3) == 3);
	assert(!LAB(l, GET, 47, 0xffff, W(0x7000)) && l->r[value] == 254 &&
	       l->r[value + 1] == 6 && uf_be16(l->r + value + 2) == 1);
	assert(lab_audit(l) == rows + 1);
	assert(ch->mib.sync == sync && ch->revision == rev && l->b.maps == maps);
	assert(uf_path_ready(&ch->assignments, 42, &ch->path) && ch->path.iw == 0x30);
	/* The same change on an ordinary port still switches the service. */
	assert(!LAB(l, SET, 47, 3, W(0x3000), 6, W(1)));
	many_closed(l);
	assert(!LAB(l, SET, 47, 3, W(0x3000), 3, W(0x40)));
	assert(uf_path_ready(&ch->assignments, 42, &ch->path) && ch->path.iw == 0x30);
}

static void test_many_tag_targets(struct lab *l)
{
	unsigned int order;

	for (order = 0; order < 2; order++) {
		many_some(l, MANY_VID(0), 1);
		assert(!many_drop(l, 47, 2) && !many_drop(l, 84, 3));
		assert(!many_drop(l, 171, 1) && !many_drop(l, 171, 2));
		assert(!LAB(l, CREATE, 171, 11, 2, W(LAB_UNI)));
		assert(LAB(l, CREATE, 171, 12, 2, W(LAB_UNI)) == 3 && uf_be16(l->r + 1) == 0x0200);
		assert(!many_drop(l, 171, 11));
		/* Distinct attachments on the same path. The bridge port discards
		 * tagged frames even when the Ethernet table was created first. */
		if (!order)
			assert(!LAB(l, CREATE, 171, 11, 2, W(LAB_UNI)));
		assert(!LAB(l, CREATE, 171, 12, 0, W(1)));
		if (order)
			assert(!LAB(l, CREATE, 171, 11, 2, W(LAB_UNI)));
		assert(LAB(l, SET, 171, 12, W(0x8200), 2, W(LAB_UNI)) == 3);
		assert(l->b.ch.path.handoff == UF_HANDOFF_OPEN);
		assert(!lab_rule(l, 12, &drop_single));
		many_closed(l);
		assert(!many_drop(l, 171, 11));
		many_closed(l);
		assert(!many_drop(l, 171, 12) && l->b.ch.path.handoff == UF_HANDOFF_OPEN);
	}
}

/* Both null encodings leave the installed route alone. Keep the
 * exact value for the OLT, even across a new resolution of that route. */
static void test_many_null_pointers(struct lab *l)
{
	struct uf_channel *ch = &l->b.ch;
	const unsigned int value = l->ext ? 7 : 3;
	unsigned int revision, maps;

	many_some(l, MANY_VID(0), 1);
	revision = ch->revision;
	maps = l->b.maps;
	assert(!LAB(l, SET, 266, 0x30, W(0x1000), W(0xffff)));
	assert(!LAB(l, GET, 266, 0x30, W(0x1000)) && uf_be16(l->r + value) == 0xffff);
	assert(!ch->path.iw_tp && ch->revision == revision && l->b.maps == maps);
	assert(!LAB(l, SET, 268, MANY_CTP(0), W(0x0200), W(0xffff)));
	assert(!LAB(l, GET, 268, MANY_CTP(0), W(0x0200)) && uf_be16(l->r + value) == 0xffff);
	assert(lab_audit(l) > 60);
	if (many_answers())
		many_alloc(l, 0x700, 1);
	assert(!ch->path.downstream && ch->revision == revision && l->b.maps == maps);
	assert(!LAB(l, SET, 266, 0x30, W(0x1000), W(0)));
	assert(!LAB(l, GET, 266, 0x30, W(0x1000)) && !uf_be16(l->r + value));
	assert(!LAB(l, SET, 268, MANY_CTP(0), W(0x0200), W(0)));
	assert(!LAB(l, GET, 268, MANY_CTP(0), W(0x0200)) && !uf_be16(l->r + value));
	assert(ch->revision == revision && l->b.maps == maps);
	assert(!LAB(l, SET, 268, MANY_CTP(0), W(0x0200), W(1)));
	assert(ch->path.downstream == 1 && ch->revision == revision + 1 && l->b.maps == maps + 1);
	assert(!LAB(l, SET, 268, MANY_CTP(0), W(0x0200), W(0xffff)));
	assert(!ch->path.downstream && ch->revision == revision + 2 && l->b.maps == maps + 2);
	many_expect(l, 0);
}

/* Two CTPs and IWs on the same GEM. A priority may use the other IW only
 * while both directions share the same transport and mapper. */
static void test_many_mapper_alias(struct lab *l)
{
	const unsigned int split[] = { 0x30, 0x30, 0x30, 0x30, 0x30, 0x91, 0x30, 0x30 };
	const unsigned char dscp[26] = { 0, 0x20, 0xa0 }; /* DSCP 0 uses PCP 5, the rest PCP 0. */
	const unsigned int tci = (5U << 13) | MANY_VID(0);
	struct uf_channel *ch = &l->b.ch;
	const struct uf_path *p = &ch->path;
	unsigned int native, revision;

	for (native = 0; native < 2; native++) {
		many_some(l, native ? 0 : MANY_VID(0), 1);
		if (native)
			assert(!many_drop(l, 84, 3) && !many_drop(l, 171, 1) && !many_drop(l, 171, 2));
		assert(!LAB(l, CREATE, 268, 0x91, W(MANY_GEM(0)), W(0x8001), 3,
			    W(0x8006), W(0), W(0xffff), W(0), 0));
		assert(!LAB(l, CREATE, 266, 0x91, W(0x91), 5, W(0x40), W(0), W(5)));
		revision = ch->revision;
		assert(!many_map(l, 0x40, split));
		assert(ch->revision == revision && p->iw == 0x30);
		if (native)
			assert(!lab_send(l, SET, 130, 0x40, dscp, sizeof(dscp)));
		/* The IW TP pointer is unused here. Both null encodings must
		 * survive readback without changing the selected transport. */
		revision = ch->revision;
		for (unsigned int i = 0; i < 2; i++) {
			unsigned int tp = i ? 0 : 0xffff, maps = l->b.maps;

			assert(!LAB(l, SET, 266, 0x91, W(0x1000), W(tp)));
			assert(!LAB(l, GET, 266, 0x91, W(0x1000)) &&
			       uf_be16(l->r + (l->ext ? 7 : 3)) == tp);
			assert(uf_path_ready(&ch->assignments, 42, p));
			assert(native ? !!p->grant.native : uf_tx_vlan_permitted(&p->grant, 1, tci));
			assert(ch->revision == revision && l->b.maps == maps);
		}
		if (native) {
			assert(p->iw == 0x91 && p->ctp == 0x91 && p->grant.native &&
			       uf_path_ready(&ch->assignments, 42, p));
			assert(!LAB(l, SET, 268, 0x91, W(0x5000), W(0x8002), W(0x800e)));
			many_closed(l);
			assert(!LAB(l, SET, 268, 0x91, W(0x5000), W(0x8001), W(0x8006)));
			assert(p->iw == 0x91 && p->grant.native);
			assert(!many_step(l, 0, 5) && p->iw == 0x30);
			continue;
		}
		assert(uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 268, 0x91, W(0x1000), W(0x8005)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 268, 0x91, W(0x1200), W(0x8006), W(1)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 268, 0x91, W(0x0280), W(0), W(7)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 268, 0x91, W(0x0880), W(7), W(0)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 268, 0x91, W(0x0800), W(0)));
		assert(uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 266, 0x91, W(0x0200), W(1)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 266, 0x91, W(0x2200), W(0x41), W(5)));
		assert(!uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!LAB(l, SET, 266, 0x91, W(0x2000), W(0x40)));
		assert(uf_tx_vlan_permitted(&p->grant, 1, tci));
		assert(!many_drop(l, 266, 0x91) && !uf_tx_vlan_permitted(&p->grant, 1, tci));
		many_expect(l, 0);
	}
}

static void test_many_model(void)
{
	static struct lab l;
	unsigned int orders = 0, applied = 0, sent = 0, refused = 0;

	for (l.ext = 0; l.ext < 2; l.ext++) {
#define RUN(call) do { call; sent += l.sent; refused += l.refused; } while (0)
		RUN(test_many_services(&l));
		RUN(orders += test_many_orders(&l, 60));
		RUN(test_many_binding(&l));
		RUN(test_many_exclusive(&l));
		RUN(test_many_rows(&l));
		RUN(test_many_choice(&l));
		RUN(test_many_limits(&l));
		RUN(test_many_port_numbers(&l));
		RUN(test_many_reserved_port(&l));
		RUN(test_many_tag_targets(&l));
		RUN(test_many_multicast_refs(&l));
		RUN(test_many_zero_ids(&l));
		RUN(test_many_queues(&l));
		RUN(test_many_null_pointers(&l));
		RUN(test_many_offers(&l));
		if (many_answers()) {
			RUN(test_many_answers(&l));
			RUN(test_many_mapper_alias(&l));
			RUN(test_many_assignments(&l));
			RUN(test_many_automatic(&l));
			RUN(test_many_places(&l));
			RUN(test_many_moves(&l));
			RUN(test_many_reconfigure(&l));
		}
		RUN(applied += test_many_random(&l, 6000));
#undef RUN
	}
	test_many_inventory();
	printf("OMCI connections: %u of %u selected in %u orders, %u random changes, %u requests, %u refused\n",
	       1U, MANY, orders, applied, sent, refused);
}
