/* SPDX-License-Identifier: GPL-2.0-only */
/* Provisioning sequences against the compiled handler. The inventory, the
 * identifiers and the VLANs are invented. No OLT was recorded or copied. */

#define LAB_UNI 0x0101U
#define LAB_VEIP 0x0601U
static const struct uf_queue_profile lab_queue[] = {
	{ 0x8000, 0x8001, 0, 64 }, { 0x8001, 0x8001, 1, 64 },
	{ 0x8002, 0x8001, 2, 64 }, { 0x8003, 0x8001, 3, 64 },
	{ 1, LAB_UNI, 0, 32 }, { 2, LAB_UNI, 1, 32 }, { 3, LAB_VEIP, 0, 32 },
};
static const struct uf_mib_profile lab_profile = {
	.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 7,
	.version = "TEST", .image = { { "LAB-A", 1, 1, 1 }, { "LAB-B", 0, 0, 1 } },
	.ethernet = LAB_UNI, .ethernet_type = 47, .veip = LAB_VEIP, .queue = lab_queue,
};

static const unsigned char lab_empty[1];

struct lab {
	struct bench b;
	struct uf_omci_frame reply;
	unsigned int tci, ext, sent, refused;
	unsigned char *r; /* Result code and what follows it. */
};

static void lab_open(struct lab *l, const struct uf_mib_profile *profile)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	unsigned int ext = l->ext;

	memset(l, 0, sizeof(*l));
	l->ext = ext;
	operational(&l->b);
	l->b.ch.profile = *profile;
	l->b.message = alloc;
	assert(!attempt(&l->b, 0));
	/* A new management GEM clears the MIB with this inventory in place. */
	l->b.message = config;
	assert(!attempt(&l->b, 0));
	l->b.message = NULL;
}

/* Build one request. A baseline body is padded, an extended one is exact. */
static unsigned int lab_wire(struct lab *l, unsigned int op, unsigned int entity, unsigned int id,
			     const unsigned char *body, unsigned int len, unsigned char *m)
{
	unsigned int crc;

	uf_put16(m, 1 + l->tci++ % 0x7fff);
	m[2] = op;
	m[3] = l->ext ? 11 : 10;
	uf_put16(m + 4, entity);
	uf_put16(m + 6, id);
	if (!l->ext) {
		assert(len <= 32);
		memset(m + 8, 0, 40);
		memcpy(m + 8, body, len);
		uf_omci_finish(m);
		return 48;
	}
	uf_put16(m + 8, len);
	memcpy(m + 10, body, len);
	crc = uf_omci_crc_n(m, 10 + len);
	uf_put16(m + 10 + len, crc >> 16);
	uf_put16(m + 12 + len, crc);
	return 14 + len;
}

static int lab_wire_send(struct lab *l, const unsigned char *m, unsigned int len)
{
	return uf_channel_frame(&l->b.ch, &l->b.a, 11, l->b.ch.revision, 0x123, m, len, &l->reply);
}

static void lab_stored(struct uf_path *to, const struct uf_path *from)
{
	to->chosen = from->chosen;
	to->battery = from->battery;
	to->expected_type = from->expected_type;
	to->block = from->block;
	to->sf = from->sf;
	to->sd = from->sd;
}

/* Every request is repeated. A refusal must leave no trace and only a real
 * change may advance the MIB data sync counter (I.1.2). */
static int lab_send(struct lab *l, unsigned int op, unsigned int entity, unsigned int id,
		    const unsigned char *body, unsigned int len)
{
	static struct uf_bridge_mib before;
	static struct uf_links links;
	struct uf_channel *ch = &l->b.ch;
	struct uf_path path = ch->path;
	struct uf_omci_frame first;
	unsigned char m[128];
	unsigned int n, sync = ch->mib.sync, revision = ch->revision, crc;
	int err, changed;

	memcpy(&before, &ch->bridge, sizeof(before));
	memcpy(&links, &ch->links, sizeof(links));
	n = lab_wire(l, op, entity, id, body, len, m);
	err = lab_wire_send(l, m, n);
	changed = !!memcmp(&before, &ch->bridge, sizeof(before)) || !uf_path_equal(&path, &ch->path) ||
		  !!memcmp(&links, &ch->links, sizeof(links));
	assert(!ch->fault && ch->operational);
	/* alloc-ids.patch: a value that the data path never uses makes no revision. */
	if (uf_me_class(280) && ch->profile.tconts)
		lab_stored(&path, &ch->path);
	assert((ch->revision != revision) == !uf_path_equal(&path, &ch->path));
	if (err) {
		assert(!changed && ch->mib.sync == sync && !l->reply.len);
		return err;
	}
	l->sent++;
	first = l->reply;
	l->r = l->reply.bytes + (l->ext ? 10 : 8);
	assert(first.len >= 14 && !memcmp(first.bytes, m, 2));
	assert(first.bytes[2] == op - 0x20 && !memcmp(first.bytes + 3, m + 3, 5));
	assert(l->ext ? first.bytes[8] * 256U + first.bytes[9] + 14 == first.len : first.len == 48);
	crc = uf_omci_crc_n(first.bytes, first.len - 4);
	assert(uf_be32(first.bytes + first.len - 4) == crc);
	revision = ch->revision;
	/* Every write the OLT was told succeeded counts, whether or not it
	 * changed a value. Of a partly refused one only a stored part does. */
	if (op != 0x4f && entity != 2) {
		int written = (op == 0x44 || op == 0x46 || op == 0x48 || op == 0x5d ||
			       op == 0x53 || (op >= 0x55 && op <= 0x57)) && !l->r[0];

		assert(ch->mib.sync == (changed || written ? uf_mib_increment(sync) : sync));
	}
	sync = ch->mib.sync;
	assert(!lab_wire_send(l, m, n) && !memcmp(&first, &l->reply, sizeof(first)));
	assert(ch->mib.sync == sync && ch->revision == revision);
	if ((op == 0x44 || op == 0x46 || op == 0x48 || op == 0x5d) && l->r[0] && l->r[0] != 9) {
		assert(!changed);
		l->refused++;
	}
	return op == 0x4d || op == 0x4e || op == 0x4b || op == 0x4c ? 0 : l->r[0];
}

#define LAB(l, op, entity, id, ...) \
	lab_send(l, op, entity, id, (const unsigned char[]){ __VA_ARGS__ }, \
		 sizeof((const unsigned char[]){ __VA_ARGS__ }))
#define W(v) ((v) >> 8) & 255, (v) & 255
#define CREATE 0x44
#define DELETE 0x46
#define SET 0x48
#define GET 0x49
#define NEXT 0x5a

/* GEM side. T-CONT, GEM CTP, GAL profile and one interworking TP. */
static void lab_gem(struct lab *l, unsigned int option, unsigned int profile)
{
	assert(!LAB(l, SET, 262, 0x8001, 0x80, 0, W(0x100)));
	assert(!LAB(l, CREATE, 268, 7, W(0x555), W(0x8001), 3, W(0x8002), 0, 0, W(1), 0, 0, 0));
	assert(!LAB(l, CREATE, 272, 9, W(48)));
	assert(!LAB(l, CREATE, 266, 8, W(7), option, W(profile), W(0xffff), W(9)));
}

static int lab_bridge(struct lab *l, unsigned int id)
{
	return LAB(l, CREATE, 45, id, 0, 1, 1, W(0x8000), W(0x1400), W(0x200), W(0xf00), 0, 0,
		   0, 0, 1, 0x2c);
}

static int lab_port(struct lab *l, unsigned int id, unsigned int bridge, unsigned int number,
		    unsigned int type, unsigned int tp)
{
	return LAB(l, CREATE, 47, id, W(bridge), number, type, W(tp), W(128), W(100), 1, 0, 0, 0, 0, 0);
}

static int lab_mapper(struct lab *l, unsigned int id, unsigned int iw)
{
	return LAB(l, CREATE, 130, id, W(0xffff), W(iw), W(iw), W(iw), W(iw), W(iw), W(iw), W(iw),
		   W(iw), 1, 0, 0);
}

static int lab_filter(struct lab *l, unsigned int id, unsigned int operation, unsigned int count,
		      const unsigned int *vid)
{
	unsigned char body[26] = { 0 };
	unsigned int i;

	for (i = 0; i < count && i < 12; i++)
		uf_put16(body + 2 * i, vid[i]);
	body[24] = operation;
	body[25] = count;
	return lab_send(l, CREATE, 84, id, body, sizeof(body));
}

struct lab_rule {
	unsigned int outer, outer_vid, inner, inner_vid, tpid, type;
	unsigned int remove, add_outer, add, vid, kind;
};

static void lab_pack(const struct lab_rule *f, unsigned char *row)
{
	const unsigned long long top = ((unsigned long long)(f->outer << 28 | f->outer_vid << 15) << 32) |
				       f->inner << 28 | f->inner_vid << 15 | f->tpid << 12 | f->type;
	const unsigned long long low = ((unsigned long long)(f->remove << 30 | f->add_outer << 16) << 32) |
				       f->add << 16 | f->vid << 3 | f->kind;
	unsigned int i;

	for (i = 0; i < 8; i++) {
		row[i] = top >> (56 - 8 * i);
		row[8 + i] = low >> (56 - 8 * i);
	}
}

static int lab_rule(struct lab *l, unsigned int id, const struct lab_rule *f)
{
	unsigned char body[18] = { 4, 0 };

	lab_pack(f, body + 2);
	return lab_send(l, SET, 171, id, body, sizeof(body));
}

static void lab_expect(struct lab *l, enum uf_handoff state, unsigned int native,
		       unsigned int count, const unsigned int *vid)
{
	const struct uf_path *path = &l->b.ch.path;
	struct uf_service_vlans v = path->grant; /* test_priority.c looks at the priorities */
	unsigned int i;

	v.native = native;
	v.count = count;
	assert(path->handoff == state);
	assert(uf_path_ready(&l->b.ch.assignments, 42, path) == (state != UF_HANDOFF_WAIT));
	if (state == UF_HANDOFF_WAIT)
		return;
	for (i = 0; i < count; i++)
		v.vid[i] = vid[i];
	assert(uf_vlans_equal(&path->grant, &v));
	if (state != UF_HANDOFF_EXACT)
		return;
	assert(uf_vlans_valid(&v) && uf_handoff_permits(path, &v));
	v.native ^= 1;
	assert(!uf_handoff_permits(path, &v));
	v.native ^= 1;
	v.vid[v.count++] = 4000;
	assert(!uf_handoff_permits(path, &v));
}
#define WAITS(l) lab_expect(l, UF_HANDOFF_WAIT, 0, 0, NULL)
#define EXACT(l, native, ...) lab_expect(l, UF_HANDOFF_EXACT, native, \
	sizeof((const unsigned int[]){ __VA_ARGS__ }) / sizeof(int), (const unsigned int[]){ __VA_ARGS__ })

static const struct lab_rule untagged_600 = { 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 600, 4 };
static const struct lab_rule drop_single = { 15, 4096, 14, 4096, 0, 0, 3, 15, 15, 0, 0 };
static const struct lab_rule drop_double = { 14, 4096, 14, 4096, 0, 0, 3, 15, 15, 0, 0 };

static void test_set_table(void)
{
	struct lab l = { .ext = 1 };
	unsigned char rows[50] = { 4, 0 }, snapshot[48];
	struct lab_rule updated = untagged_600;

	lab_open(&l, &lab_profile);
	lab_pack(&untagged_600, rows + 2);
	lab_pack(&drop_single, rows + 18);
	lab_pack(&drop_double, rows + 34);
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, sizeof(rows)) == 5);
	assert(!LAB(&l, CREATE, 171, LAB_UNI, 2, W(LAB_UNI)));
	assert(!LAB(&l, GET, 171, LAB_UNI, W(UF_ME_TABLE)));
	memcpy(snapshot, l.b.ch.bridge.rule, sizeof(snapshot));
	assert(!lab_send(&l, 0x5d, 171, LAB_UNI, rows, sizeof(rows)) && l.reply.len == 15);
	assert(!LAB(&l, NEXT, 171, LAB_UNI, W(UF_ME_TABLE), W(0)));
	assert(!memcmp(l.r + 3, snapshot, sizeof(snapshot)));
	assert(!LAB(&l, GET, 171, LAB_UNI, W(UF_ME_TABLE)));
	assert(!LAB(&l, NEXT, 171, LAB_UNI, W(UF_ME_TABLE), W(0)));
	assert(memcmp(l.r + 3, snapshot, sizeof(snapshot)));
	updated.vid = 601;
	lab_pack(&updated, rows + 18);
	assert(!lab_send(&l, 0x5d, 171, LAB_UNI, rows, 34));
	assert(!memcmp(l.b.ch.bridge.rule[2], rows + 18, 16));
	rows[21] |= 1;
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, 34) == 3);
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, 33) == 3);
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, 2) == 3);
	rows[0] = 6;
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, 18) == 3);
	rows[0] = 4;
	l.ext = 0;
	assert(lab_send(&l, 0x5d, 171, LAB_UNI, rows, 18) == 2);
}

/* The fixed inventory and GEMs have no bridge class descriptor. */
static unsigned int lab_upload_size(unsigned int entity, unsigned int mask)
{
	unsigned int i, j, size = 0;

	if (uf_me_class(entity))
		return uf_me_size(uf_me_class(entity), mask);
	for (i = 0; i < sizeof(inventory_layout) / sizeof(inventory_layout[0]); i++) {
		if (inventory_layout[i].entity != entity)
			continue;
		for (j = 0; j < 16; j++)
			if (mask & (0x8000U >> j)) {
				assert(inventory_layout[i].width[j]);
				size += inventory_layout[i].width[j];
			}
		return size;
	}
	return 0;
}

/* A MIB audit. Read every row twice, from the frozen upload and by Get. */
static unsigned int lab_audit(struct lab *l)
{
	struct uf_mib_row seen[256];
	unsigned int rows, i, seen171 = 0;

	assert(!lab_send(l, 0x4d, 2, 0, lab_empty, 0));
	rows = uf_be16(l->r);
	assert(rows && rows <= sizeof(seen) / sizeof(seen[0]));
	for (i = 0; i < rows; i++) {
		unsigned int entity, id, mask, size, limit = l->ext ? 0 : 26, n;
		unsigned char value[46], *row;

		assert(!LAB(l, 0x4e, 2, 0, W(i)));
		row = l->r + (l->ext ? 2 : 0);
		entity = uf_be16(row);
		id = uf_be16(row + 2);
		mask = uf_be16(row + 4);
		assert(entity && mask);
		/* Split rows must not repeat an attribute of the same instance. */
		for (n = 0; n < i; n++)
			if (seen[n].entity == entity && seen[n].id == id)
				assert(!(seen[n].mask & mask));
		seen[i] = (struct uf_mib_row){ entity, id, mask };
		size = lab_upload_size(entity, mask);
		assert(size && size <= sizeof(value) && (l->ext ? uf_be16(l->r) == size : size <= limit));
		if (l->ext)
			assert(l->reply.len == 14 + 8 + size);
		else
			for (n = size; n < limit; n++)
				assert(!row[6 + n]);
		assert(entity != 171 || !(mask & UF_ME_TABLE));
		seen171 += entity == 171;
		memcpy(value, row + 6, size);
		/* One attribute at a time. A filter exceeds a baseline Get. */
		for (n = 0; mask; mask &= mask - 1) {
			unsigned int bit = mask & -mask, width = lab_upload_size(entity, bit);

			assert(!LAB(l, GET, entity, id, W(bit)) && uf_be16(l->r + 1) == bit);
			n += width;
			assert(!memcmp(l->r + (l->ext ? 7 : 3), value + size - n, width));
		}
		assert(n == size);
	}
	assert(!LAB(l, 0x4e, 2, 0, W(rows)));
	if (l->ext)
		assert(l->reply.len == 14);
	else
		for (i = 0; i < 32; i++)
			assert(!l->r[i]);
	if (l->b.ch.profile.tconts)
		assert(seen171 == l->b.ch.links.tags[0].present + l->b.ch.links.tags[1].present);
	else
		assert(seen171 == l->b.ch.bridge.me[UF_SLOT_TAGS].present);
	return rows;
}

/* Bridge with a VLAN filter, single GEM, Ethernet UNI. */
static void test_bridge_filter(struct lab *l)
{
	static const unsigned int vid[] = { 600 }, more[] = { 0xe000 | 303, 202, 600, 202 };
	unsigned int fixed;

	lab_open(l, &lab_profile);
	assert(!LAB(l, 0x4f, 2, 0, 0) && !l->b.ch.mib.sync && l->b.maps == 0);
	fixed = lab_audit(l);
	assert(fixed == (l->ext ? 8U + 5 + 7 : 10U + 6 + 7));
	assert(!LAB(l, 0x4b, 2, 0, 0) && !uf_be16(l->r));
	assert(!LAB(l, 0x4c, 2, 0, W(0)) && (l->ext ? l->reply.len == 14 : !uf_be32(l->r)));
	assert(!lab_bridge(l, 1));
	lab_gem(l, 1, 1);
	WAITS(l);
	assert(!lab_port(l, 0x2102, 1, 2, 5, 8));
	assert(!lab_filter(l, 0x2102, 0x10, 1, vid));
	WAITS(l);
	assert(!lab_port(l, 0x2101, 1, 1, 1, LAB_UNI));
	EXACT(l, 0, 600);
	assert(lab_audit(l) == fixed + 7);
	/* Priorities in a filtered TCI are not part of a VID investigation. */
	assert(!LAB(l, SET, 84, 0x2102, 0xe0, 0, W(more[0]), W(more[1]), W(more[2]), W(more[3]),
		    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x0f, 4));
	EXACT(l, 1, 202, 303, 600);
	/* A Get sees the change immediately. Upload Next still uses the copy
	 * from lab_audit(), including its original VID and entry count. */
	assert(!LAB(l, GET, 84, 0x2102, W(0x2000)) && l->r[l->ext ? 7 : 3] == 4);
	for (unsigned int i = 0; ; i++) {
		unsigned char *row;

		assert(i < fixed + 7);
		assert(!LAB(l, 0x4e, 2, 0, W(i)));
		row = l->r + (l->ext ? 2 : 0);
		if (uf_be16(row) != 84 || uf_be16(row + 2) != 0x2102)
			continue;
		assert(uf_be16(row + 4) == 0xe000 && uf_be16(row + 6) == 600);
		assert(row[30] == 0x10 && row[31] == 1);
		break;
	}
	assert(!LAB(l, SET, 84, 0x2102, 0x40, 0, 1));
	lab_expect(l, UF_HANDOFF_EXACT, 1, 0, NULL);
	assert(!LAB(l, SET, 84, 0x2102, 0x40, 0, 0x15));
	lab_expect(l, UF_HANDOFF_OPEN, 0, 0, NULL);
	/* An empty list with a VID investigation blocks the port. */
	assert(!LAB(l, SET, 84, 0x2102, 0x60, 0, 0x10, 0));
	WAITS(l);
	assert(!LAB(l, SET, 84, 0x2102, 0x60, 0, 0x10, 1));
	EXACT(l, 0, 303);
	/* A lock in either place closes the service without touching the MIB. */
	assert(!LAB(l, SET, 264, LAB_UNI, 0x40, 0, 1));
	WAITS(l);
	assert(!LAB(l, SET, 11, LAB_UNI, 0x08, 0, 1) && !LAB(l, SET, 264, LAB_UNI, 0x40, 0, 0));
	WAITS(l);
	assert(!LAB(l, SET, 11, LAB_UNI, 0x08, 0, 0));
	EXACT(l, 0, 303);
	assert(!LAB(l, SET, 264, LAB_VEIP, 0x40, 0, 1) && !LAB(l, SET, 329, LAB_VEIP, 0x80, 0, 1));
	EXACT(l, 0, 303);
	assert(LAB(l, DELETE, 268, 7, 0) == 6);
	assert(!LAB(l, DELETE, 84, 0x2102, 0));
	lab_expect(l, UF_HANDOFF_OPEN, 1, 0, NULL);
	/* A filter for a port that does not exist yet must not be ignored. */
	assert(!lab_filter(l, 0x2103, 0x10, 1, vid));
	WAITS(l);
	assert(!LAB(l, DELETE, 84, 0x2103, 0));
	lab_expect(l, UF_HANDOFF_OPEN, 1, 0, NULL);
	assert(!LAB(l, DELETE, 47, 0x2101, 0));
	WAITS(l);
	assert(LAB(l, DELETE, 47, 0x2101, 0) == 5);
	assert(!LAB(l, DELETE, 47, 0x2102, 0) && !LAB(l, DELETE, 45, 1, 0));
	assert(!LAB(l, DELETE, 266, 8, 0) && !LAB(l, DELETE, 268, 7, 0) && !LAB(l, DELETE, 272, 9, 0));
	assert(!l->b.ch.path.handoff && !l->b.ch.path.created);
	assert(!LAB(l, 0x4f, 2, 0, 0) && lab_audit(l) == fixed);
}

/* Mapper between the bridge and the GEM, virtual Ethernet interface. */
static void test_mapper_veip(struct lab *l)
{
	static const unsigned int vid[] = { 303, 202 };
	unsigned int i;

	lab_open(l, &lab_profile);
	assert(!lab_bridge(l, 0) && !lab_mapper(l, 0x1101, 0xffff));
	assert(!lab_port(l, 2, 0, 2, 3, 0x1101) && !lab_filter(l, 2, 0x10, 2, vid));
	lab_gem(l, 5, 0x1101);
	assert(!lab_port(l, 1, 0, 1, 11, LAB_VEIP));
	for (i = 0; i < 8; i++) {
		WAITS(l);
		assert(!LAB(l, SET, 130, 0x1101, W(0x4000 >> i), W(8)));
	}
	EXACT(l, 0, 202, 303);
	assert(l->b.ch.path.mapper);
	assert(!LAB(l, GET, 266, 8, W(0x7000)));
	assert(l->r[l->ext ? 7 : 3] == 5 && uf_be16(l->r + (l->ext ? 8 : 4)) == 0x1101 &&
	       uf_be16(l->r + (l->ext ? 10 : 6)) == 0xffff);
	/* A priority without a GEM must be discarded, so nothing may pass. */
	assert(!LAB(l, SET, 130, 0x1101, W(0x0200), W(0xffff)));
	WAITS(l);
	assert(!LAB(l, SET, 130, 0x1101, W(0x0200), W(8)));
	assert(!LAB(l, SET, 130, 0x1101, 0, 0x20, 0, 0, 0, 0x24, 0x92, 0x49, 0x49, 0x24, 0x92, 0x6d,
		    0xb6, 0xdb, 0x92, 0x49, 0x24, 0xb6, 0xdb, 0x6d, 0xdb, 0x6d, 0xb6, 0xff, 0xff, 0xff));
	EXACT(l, 0, 202, 303);
	assert(!LAB(l, SET, 329, LAB_VEIP, 0x80, 0, 1));
	WAITS(l);
	assert(!LAB(l, SET, 329, LAB_VEIP, 0x80, 0, 0) && !LAB(l, SET, 264, LAB_VEIP, 0x40, 0, 1));
	WAITS(l);
	assert(!LAB(l, SET, 264, LAB_VEIP, 0x40, 0, 0));
	EXACT(l, 0, 202, 303);
	lab_audit(l);
	/* The interworking TP must name the mapper that carries the port. */
	assert(!LAB(l, SET, 266, 8, 0x40, 0, 1));
	WAITS(l);
	assert(!LAB(l, SET, 266, 8, 0x60, 0, 5, W(0x1102)));
	WAITS(l);
	assert(!LAB(l, SET, 266, 8, 0x20, 0, W(0x1101)));
	EXACT(l, 0, 202, 303);
	assert(!LAB(l, DELETE, 130, 0x1101, 0));
	WAITS(l);
}

/* Extended VLAN tagging on the subscriber side, with and without filter. */
static void test_tagging(struct lab *l)
{
	static const unsigned int vid[] = { 600, 601 };
	static const struct lab_rule cross = { 15, 4096, 8, 300, 5, 0, 1, 15, 8, 303, 6 };
	static const struct lab_rule block = { 15, 4096, 8, 301, 4, 0, 3, 15, 15, 0, 0 };
	static const struct lab_rule keep = { 15, 4096, 14, 4096, 0, 0, 0, 15, 15, 0, 0 };
	static const struct lab_rule strip = { 15, 4096, 8, 302, 4, 0, 1, 15, 15, 0, 0 };
	struct lab_rule gone = cross;
	unsigned char body[18] = { 4, 0 };

	lab_open(l, &lab_profile);
	lab_gem(l, 1, 1);
	assert(!lab_bridge(l, 1) && !lab_port(l, 1, 1, 1, 1, LAB_UNI) && !lab_port(l, 2, 1, 2, 5, 8));
	lab_expect(l, UF_HANDOFF_OPEN, 1, 0, NULL);
	assert(!LAB(l, CREATE, 171, 0x101, 2, W(LAB_UNI)));
	/* The predefined rules forward everything unchanged. */
	lab_expect(l, UF_HANDOFF_OPEN, 1, 0, NULL);
	assert(!LAB(l, GET, 171, 0x101, W(0xfe00)));
	assert(l->r[l->ext ? 7 : 3] == 2 && uf_be16(l->r + (l->ext ? 8 : 4)) == UF_TAG_RULES &&
	       uf_be32(l->r + (l->ext ? 15 : 11)) == 48);
	assert(!lab_rule(l, 0x101, &untagged_600));
	lab_expect(l, UF_HANDOFF_OPEN, 0, 0, NULL);
	assert(!lab_rule(l, 0x101, &drop_single) && !lab_rule(l, 0x101, &drop_double));
	EXACT(l, 0, 600);
	assert(l->b.ch.bridge.rules == 3);
	assert(!lab_rule(l, 0x101, &cross) && !lab_rule(l, 0x101, &block));
	EXACT(l, 0, 303, 600);
	assert(!lab_rule(l, 0x101, &strip));
	EXACT(l, 1, 303, 600);
	/* With an open default only the rewritten and dropped VIDs are out. */
	assert(!lab_rule(l, 0x101, &keep));
	{
		static const unsigned int out[] = { 300, 301, 302 };
		struct uf_service_vlans v = { .count = 1, .vid = { 500 } };

		lab_expect(l, UF_HANDOFF_OPEN, 1, 3, out);
		assert(uf_handoff_permits(&l->b.ch.path, &v));
		v.native = 1;
		assert(uf_handoff_permits(&l->b.ch.path, &v));
		v.vid[0] = 301;
		assert(!uf_handoff_permits(&l->b.ch.path, &v));
	}
	assert(!lab_filter(l, 2, 0x10, 2, vid));
	EXACT(l, 0, 600, 601);
	assert(!lab_rule(l, 0x101, &drop_single));
	EXACT(l, 0, 600);
	/* Eight bytes of ones delete the row. Deleting it again is harmless. */
	lab_pack(&gone, body + 2);
	memset(body + 10, 255, 8);
	assert(!lab_send(l, SET, 171, 0x101, body, sizeof(body)) && l->b.ch.bridge.rules == 5);
	assert(!lab_send(l, SET, 171, 0x101, body, sizeof(body)) && l->b.ch.bridge.rules == 5);
	/* The special TPIDs matter only to the rules that use them. */
	assert(!LAB(l, SET, 171, 0x101, 0x30, 0, W(0x88a8), W(0x88a8)));
	assert(lab_rule(l, 0x101, &cross) == 3);
	assert(!LAB(l, SET, 171, 0x101, 0x30, 0, W(0x8100), W(0x8100)) && !lab_rule(l, 0x101, &cross));
	assert(LAB(l, SET, 171, 0x101, 0x20, 0, W(0x88a8)) == 3);
	assert(LAB(l, SET, 171, 0x101, 0x10, 0, W(0x9100)) == 3);
	assert(!LAB(l, SET, 171, 0x101, 0x82, 0, 0, W(1)));
	EXACT(l, 0, 600);
	assert(!LAB(l, SET, 171, 0x101, 0x82, 0, 0, W(9)));
	WAITS(l);
	assert(LAB(l, SET, 171, 0x101, 0x82, 0, 0, W(2)) == 3);
	assert(!LAB(l, SET, 171, 0x101, 0x82, 0, 2, W(LAB_UNI)));
	EXACT(l, 0, 600);
	lab_audit(l);
	assert(!LAB(l, DELETE, 171, 0x101, 0) && !l->b.ch.bridge.rules);
	EXACT(l, 0, 600, 601);
}

/* The OLT chooses the order. Every order must end in the same service. */
static unsigned int test_orders(struct lab *l)
{
	static const unsigned int vid[] = { 600 };
	unsigned int order[6] = { 0, 1, 2, 3, 4, 5 }, count = 0, i, j, k;

	for (;;) {
		unsigned int placed = 0;

		lab_open(l, &lab_profile);
		for (i = 0; i < 6; i++) {
			switch (order[i]) {
			case 0: assert(!lab_bridge(l, 3)); break;
			case 1: assert(!lab_port(l, 1, 3, 1, 11, LAB_VEIP)); break;
			case 2: assert(!lab_port(l, 2, 3, 2, 3, 4)); break;
			case 3: assert(!lab_filter(l, 2, 0x1d, 1, vid)); break;
			case 4: lab_gem(l, 5, 4); assert(!lab_mapper(l, 4, 8)); break;
			default:
				assert(!LAB(l, CREATE, 171, 1, 10, W(LAB_VEIP)) &&
				       !lab_rule(l, 1, &untagged_600) && !lab_rule(l, 1, &drop_single));
			}
			placed |= 1U << order[i];
			/* Filter and tagging rules only narrow a working bridge. */
			assert((placed & 0x17) == 0x17 ||
			       !uf_path_ready(&l->b.ch.assignments, 42, &l->b.ch.path));
		}
		EXACT(l, 0, 600);
		count++;
		for (i = 5; i && order[i - 1] > order[i]; i--)
			;
		if (!i)
			return count;
		for (j = 5; order[j] < order[i - 1]; j--)
			;
		k = order[i - 1];
		order[i - 1] = order[j];
		order[j] = k;
		for (j = 5; i < j; i++, j--) {
			k = order[i];
			order[i] = order[j];
			order[j] = k;
		}
	}
}

/* An independent model of clauses 9.3.11 and 9.3.13. Push one upstream
 * frame through the rules, then the filter. `tag` is 0 for untagged.
 * Return the tag on the PON, or -1 for a discarded frame. */
static int lab_forward(const struct lab_rule *rules, unsigned int count, unsigned int operation,
		       const unsigned int *list, unsigned int listed, unsigned int tag)
{
	const struct lab_rule *hit = NULL, *last = NULL;
	unsigned int i;
	int out = tag;

	for (i = 0; i < count; i++) {
		const struct lab_rule *f = &rules[i];
		int match = tag ? f->outer == 15 && f->inner != 15 &&
				  (f->inner_vid == 4096 || f->inner_vid == tag) :
				  f->outer == 15 && f->inner == 15;

		if (!match)
			continue;
		if (f->inner == 14 || !tag)
			last = f;
		else if (!hit || f->inner_vid < hit->inner_vid)
			hit = f;
	}
	if (!hit)
		hit = last;
	if (count) {
		if (!hit || hit->remove == 3)
			return -1;
		if (hit->remove == 1)
			out = 0;
		if (hit->add != 15)
			out = hit->vid == 4096 ? tag : hit->vid;
	}
	switch (operation) {
	case 0: return out;
	case 1: return out ? -1 : 0;
	case 2: case 0x15: return out ? out : -1;
	}
	if (!out)
		return operation == 4 || operation == 0x10 || operation == 0x1d ? -1 : 0;
	for (i = 0; i < listed; i++)
		if ((list[i] & 4095) == (unsigned int)out)
			return out;
	return -1;
}

static unsigned int lab_random(unsigned int *state)
{
	*state = *state * 1103515245U + 12345;
	return (*state >> 16) & 0x7fff;
}

/* Compare the derived grant with every tag the frame model lets through.
 * The first 20 VIDs are used by the rules. One more stands for the rest. */
static unsigned int test_derivation(struct lab *l)
{
	static const unsigned int operation[] = { 0, 1, 2, 3, 4, 0x0f, 0x10, 0x15, 0x1c, 0x1d };
	unsigned int state = 988, round, i, open = 0, exact = 0, closed = 0;

	lab_open(l, &lab_profile);
	lab_gem(l, 1, 1);
	assert(!lab_bridge(l, 1) && !lab_port(l, 1, 1, 1, 1, LAB_UNI) && !lab_port(l, 2, 1, 2, 5, 8));
	for (round = 0; round < 400; round++) {
		struct lab_rule rule[UF_TAG_RULES];
		unsigned int count = 0, list[12], listed = lab_random(&state) % 13;
		unsigned int op = operation[lab_random(&state) % 10], passed[22] = { 0 };
		const struct uf_path *path = &l->b.ch.path;
		struct uf_service_vlans v = { 0 };

		if (lab_random(&state) % 5) {
			unsigned int extra = lab_random(&state) % 9;

			assert(!LAB(l, CREATE, 171, 5, 0, W(1)));
			for (i = 0; i < 2 + extra; i++) {
				struct lab_rule f = { 15, 4096, 8, 1 + lab_random(&state) % 20, 0, 0,
						      1, 15, 0, 1 + lab_random(&state) % 20, 4 };
				unsigned int kind = lab_random(&state) % 4, j;

				if (i < 2) {
					f.inner = 15 - i;
					f.inner_vid = 4096;
				} else if (i == 2 && kind) {
					f.inner_vid = 4096;
					kind = lab_random(&state) % 4;
				}
				if (!i)
					f.remove = 0;
				if (!kind) {
					f.remove = 3;
				} else if (kind == 1) {
					f.add = 15;
					f.remove = 0;
				} else if (kind == 2 && i) {
					if (lab_random(&state) & 1)
						f.add = 15;
					else
						f.vid = 4096;
				}
				for (j = 0; j < count; j++)
					if (rule[j].inner == f.inner && rule[j].inner_vid == f.inner_vid)
						break;
				rule[j] = f;
				count += j == count;
				assert(!lab_rule(l, 5, &f));
			}
			assert(l->b.ch.bridge.rules == count + 1);
		}
		for (i = 0; i < 12; i++) {
			unsigned int priority = lab_random(&state) & 7;

			list[i] = priority << 13 | (1 + lab_random(&state) % 21);
		}
		assert(!lab_filter(l, 2, op, listed, list));
		for (i = 0; i < 22; i++) {
			int out = lab_forward(rule, count, op, list, listed, i);

			if (out >= 0)
				passed[out] = 1;
		}
		/* VID 21 can only pass unlisted when every other VID can. */
		v = path->grant;
		v.count = 0;
		v.native = passed[0];
		if (path->handoff == UF_HANDOFF_EXACT) {
			for (i = 1; i < 22; i++)
				if (passed[i])
					v.vid[v.count++] = i;
			assert(uf_vlans_equal(&path->grant, &v) && uf_vlans_valid(&v));
			exact++;
		} else if (path->handoff == UF_HANDOFF_OPEN) {
			assert(path->grant.native == passed[0] && passed[21]);
			for (i = 1; i < 22; i++)
				assert(uf_vlan_permitted(&path->grant, i) == !passed[i]);
			open++;
		} else {
			for (i = 0; i < 22; i++)
				assert(!passed[i]);
			closed++;
		}
		assert(!LAB(l, DELETE, 84, 2, 0));
		if (count)
			assert(!LAB(l, DELETE, 171, 5, 0));
	}
	assert(open > 20 && exact > 100 && closed > 5);
	return round;
}

/* What this ONU cannot do is refused when it is asked for, never later. */
static void test_refusals(struct lab *l)
{
	static const struct lab_rule bad[] = {
		{ 15, 4096, 15, 4096, 0, 1, 0, 15, 0, 600, 4 },  /* Ethertype. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 5, 600, 4 },  /* Fixed P bits. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 10, 600, 4 }, /* P bits from DSCP. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 0, 0, 600, 4 },   /* Two tags. */
		{ 15, 4096, 15, 4096, 0, 0, 1, 15, 0, 600, 4 },  /* No tag to remove. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 4096, 4 }, /* No VID to copy. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 4084, 4 }, /* Reserved by DSA. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 0, 4 },    /* Priority tag. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 600, 7 },  /* DEI. */
		{ 15, 4096, 15, 4096, 0, 0, 0, 15, 0, 600, 5 },  /* Reserved. */
		{ 15, 4096, 3, 300, 4, 0, 1, 15, 8, 600, 4 },    /* Priority filter. */
		{ 15, 4096, 8, 300, 6, 0, 1, 15, 8, 600, 4 },    /* DEI filter. */
		{ 15, 4096, 8, 300, 4, 0, 0, 15, 8, 600, 4 },    /* Second tag. */
		{ 15, 4096, 8, 300, 4, 0, 1, 15, 9, 600, 4 },    /* No outer tag. */
		{ 15, 4096, 8, 300, 4, 0, 2, 15, 8, 600, 4 },
		{ 15, 4096, 8, 4090, 4, 0, 0, 15, 15, 0, 0 },    /* Reserved, unchanged. */
		{ 15, 4096, 8, 4095, 4, 0, 3, 15, 15, 0, 0 },
		{ 15, 4096, 8, 4097, 4, 0, 3, 15, 15, 0, 0 },
		{ 15, 4096, 9, 300, 4, 0, 3, 15, 15, 0, 0 },     /* Reserved. */
		{ 15, 4096, 14, 300, 0, 0, 3, 15, 15, 0, 0 },    /* Default with a VID. */
		{ 8, 100, 8, 200, 4, 0, 0, 15, 15, 0, 0 },       /* Stacked frame. */
		{ 14, 4096, 14, 4096, 0, 0, 1, 15, 15, 0, 0 },
		{ 8, 100, 15, 200, 4, 0, 3, 15, 15, 0, 0 },
	};
	static const unsigned int vid[] = { 600, 4084, 0x2000 };
	static const unsigned int range[] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12 };
	struct uf_path path;
	unsigned int i, filter;

	lab_open(l, &lab_profile);
	lab_gem(l, 1, 1);
#define MASK(v) assert(uf_be16(l->r + 1) == (v))
	assert(LAB(l, CREATE, 45, 1, 1, 1, 1, W(0), W(0x1400), W(0x200), W(0xf00), 0, 0) == 3);
	MASK(0x8000);
	assert(LAB(l, CREATE, 45, 1, 0, 2, 3, W(0), W(0x1400), W(0x200), W(0xf00), 4, 0) == 3);
	MASK(0x6100);
	assert(!lab_bridge(l, 1) && lab_bridge(l, 1) == 7 && lab_bridge(l, 2) == 1);
	assert(LAB(l, SET, 45, 1, 0x80, 0, 1) == 3);
	assert(lab_port(l, 1, 1, 1, 4, 1) == 3);       /* IP host config data. */
	MASK(0x2000);
	assert(lab_port(l, 1, 1, 1, 6, 1) == 3);       /* Multicast interworking. */
	MASK(0x2000);
	assert(lab_port(l, 1, 1, 1, 1, LAB_VEIP) == 3); /* No such Ethernet UNI. */
	MASK(0x1000);
	assert(lab_port(l, 1, 1, 1, 11, 0) == 3);
	MASK(0x1000);
	assert(!lab_port(l, 1, 1, 1, 1, LAB_UNI) && lab_port(l, 1, 1, 9, 5, 8) == 7);
	assert(lab_port(l, 2, 1, 2, 11, LAB_VEIP) == 3); /* Second subscriber port. */
	MASK(0x2000);
	assert(lab_port(l, 2, 1, 1, 5, 8) == 3);         /* Repeated port number. */
	MASK(0x4000);
	assert(!lab_port(l, 2, 1, 2, 5, 8) && lab_port(l, 3, 1, 3, 5, 8) == 1);
	assert(LAB(l, SET, 47, 2, W(0x4000), 1) == 3);
	assert(LAB(l, SET, 47, 2, 0x20, 0, 1) == 3);
	assert(LAB(l, SET, 47, 1, 0x30, 0, 11, W(LAB_VEIP)) == 0);
	assert(LAB(l, SET, 47, 1, 0x30, 0, 1, W(LAB_UNI)) == 0);
	lab_expect(l, UF_HANDOFF_OPEN, 1, 0, NULL);
	path = l->b.ch.path;
	for (i = 0, filter = 0; i < 256; i++) {
		int code = lab_filter(l, 2, i, 1, vid);

		if (code) {
			assert(code == 3);
			MASK(0x4000);
			continue;
		}
		filter++;
		assert(!LAB(l, DELETE, 84, 2, 0));
	}
	assert(filter == 10 && uf_path_equal(&path, &l->b.ch.path));
	assert(lab_filter(l, 1, 0x10, 1, vid) == 3 && lab_filter(l, 2, 0x10, 2, vid) == 3);
	MASK(0x8000);
	assert(lab_filter(l, 2, 0x10, 1, vid + 2) == 3 && lab_filter(l, 2, 0x10, 13, range) == 3);
	MASK(0x2000);
	assert(!lab_filter(l, 2, 0x10, 12, range) && l->b.ch.path.grant.count == 12);
	assert(lab_filter(l, 3, 0x10, 12, range) == 1);
	path = l->b.ch.path;
	assert(LAB(l, CREATE, 130, 4, W(LAB_UNI), W(8), W(8), W(8), W(8), W(8), W(8), W(8), W(8),
		   1, 0, 1) == 3);
	MASK(0x8008);
	assert(LAB(l, CREATE, 130, 0xffff, W(0xffff), W(8), W(8), W(8), W(8), W(8), W(8), W(8), W(8),
		   1, 0, 0) == 3);
	assert(!lab_mapper(l, 4, 8) && lab_mapper(l, 5, 8) == 1);
	assert(LAB(l, SET, 130, 4, 0, 0x50, 2, 8) == 3 && LAB(l, SET, 130, 5, 0, 0x40, 0) == 5);
	assert(LAB(l, CREATE, 171, 1, 5, W(8)) == 3);    /* GEM side tagging. */
	MASK(0x8000);
	assert(LAB(l, CREATE, 171, 1, 2, W(LAB_VEIP)) == 3 && LAB(l, CREATE, 171, 1, 10, W(1)) == 3);
	MASK(0x0200);
	assert(LAB(l, CREATE, 171, 1, 10, W(LAB_VEIP)) == 3); /* The bridge uses the other UNI. */
	MASK(0x0200);
	assert(LAB(l, CREATE, 171, 1, 0, W(2)) == 3);
	assert(!LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)) && LAB(l, CREATE, 171, 2, 2, W(LAB_UNI)) == 1);
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		assert(lab_rule(l, 1, &bad[i]) == 3);
	for (i = 1; i < 256; i++)
		assert(LAB(l, SET, 171, 1, 8, 0, i) == 3);
	assert(LAB(l, SET, 171, 1, 0x40, 0, W(3)) == 3 && LAB(l, SET, 171, 2, 8, 0, 0) == 5);
	/* A row with bits in a padding or extended criteria field. */
	for (i = 0; i < 128; i++) {
		unsigned char body[18] = { 4, 0 };
		static const unsigned int pad[4] = { 0xfff, 0xff0, 0x3ff00000, 0xfff00000 };

		if (!(pad[i / 32] >> (31 - i % 32) & 1))
			continue;
		lab_pack(&untagged_600, body + 2);
		body[2 + i / 8] ^= 128 >> i % 8;
		assert(lab_send(l, SET, 171, 1, body, sizeof(body)) == 3);
	}
	assert(uf_path_equal(&path, &l->b.ch.path) && l->b.ch.bridge.rules == 3);
	/* Interface settings that this port does not offer. */
	assert(!LAB(l, SET, 11, LAB_UNI, 0x80, 0, 47) && LAB(l, SET, 11, LAB_UNI, 0x80, 0, 24) == 3);
	assert(LAB(l, SET, 11, LAB_UNI, 0x20, 0, 1) == 3 && LAB(l, SET, 11, LAB_UNI, 0x10, 0, 3) == 3);
	assert(!LAB(l, SET, 11, LAB_UNI, 1, 0, W(1522)) && LAB(l, SET, 11, LAB_UNI, 1, 0, W(2000)) == 3);
	assert(LAB(l, SET, 11, LAB_UNI, 0, 0x80, 1) == 3 && LAB(l, SET, 11, LAB_UNI, 0x40, 0, 1) == 3);
	assert(LAB(l, SET, 11, 0x0102, 8, 0, 0) == 5 && LAB(l, SET, 264, 1, 0x40, 0, 0) == 5);
	assert(LAB(l, SET, 329, LAB_VEIP, 8, 0, W(80)) == 3 && LAB(l, SET, 264, LAB_UNI, 0x40, 0, 2) == 3);
	/* Optional attributes are named in the reply. The others still apply. */
	assert(LAB(l, SET, 47, 2, 0xe, 0x0c, W(5), W(6), 1, 1, W(8)) == 9);
	assert(uf_be16(l->r + 1) == 0x000c && !uf_be16(l->r + 3));
	assert(!LAB(l, GET, 47, 2, 8, 0) && uf_be16(l->r + (l->ext ? 7 : 3)) == 5);
	assert(LAB(l, SET, 45, 1, 0, 0x40, 0, 0, 1, 44) == 9 && LAB(l, SET, 45, 1, 0, 0, 0) == 3);
	assert(LAB(l, SET, 47, 2, 0x88, 1, W(1), W(1), 0) == 9 && uf_be16(l->r + 1) == 1);
	/* Queues are fixed. Only a weight and an unused signal can change. */
	assert(!LAB(l, SET, 277, 0x8002, 1, 0x80, 9, W(1)));
	assert(!LAB(l, GET, 277, 0x8002, W(0xe7f0)));
	{
		static const unsigned char queue[] = { 0, 0, 64, 0, 64, 0x80, 1, 0, 2, 0, 0, 9, 0, 1 };

		assert(!memcmp(l->r + (l->ext ? 7 : 3), queue, sizeof(queue)));
	}
	assert(LAB(l, SET, 277, 0x8002, 0x26, 0, W(64), W(0x8001), W(2), W(0)) == 3);
	assert(!LAB(l, SET, 277, 0x8002, 0x22, 0, W(64), W(0)));
	assert(LAB(l, SET, 277, 0x8002, 0x20, 0, W(32)) == 3 && LAB(l, SET, 277, 0x8002, 1, 0, 0) == 3);
	assert(LAB(l, SET, 277, 0x8002, 4, 0, W(0x8001), W(1)) == 3 && LAB(l, SET, 277, 9, 1, 0, 1) == 5);
	assert(LAB(l, SET, 268, 7, 0x10, 0, W(0x8007)) == 3 && LAB(l, SET, 268, 7, 0x10, 0, W(2)) == 3);
	assert(LAB(l, SET, 268, 7, 8, 0, W(1)) == 3 && LAB(l, SET, 268, 7, 2, 0, W(9)) == 3);
	assert(!LAB(l, SET, 268, 7, 0x12, 0, W(0x8000), W(3)));
	assert(!LAB(l, DELETE, 266, 8, 0) && !LAB(l, DELETE, 268, 7, 0));
	assert(LAB(l, CREATE, 268, 7, W(0x555), W(0x8001), 3, W(0x8004), W(5), W(9), W(6), 0) == 3);
	MASK(0x1a80);
	assert(LAB(l, CREATE, 266, 8, W(7), 5, W(4), W(1), W(9)) == 3);
	/* Classes and actions outside the model get an answer, not silence. */
	{
		static const unsigned int absent[] = { 6, 46, 48, 49, 50, 78, 79, 134, 278, 280, 281,
						       309, 310, 311, 65535 };
		static const unsigned int ops[] = { 0x52, 0x53, 0x57, 0x59, 0x5d };

		for (i = 0; i < sizeof(absent) / sizeof(absent[0]); i++) {
			assert(LAB(l, GET, absent[i], 0, W(0x8000)) == 4);
			assert(LAB(l, CREATE, absent[i], 1, 0) == 4 && LAB(l, DELETE, absent[i], 1, 0) == 4);
			assert(LAB(l, SET, absent[i], 1, W(0x8000), 0) == 4);
			assert(LAB(l, NEXT, absent[i], 1, W(0x8000), W(0)) == 4);
		}
		for (i = 0; i < sizeof(ops) / sizeof(ops[0]); i++)
			assert(LAB(l, ops[i], 256, 0, 0) == 2);
		/* Synchronize Time, A.3.33. lab_send() checks that the repeat
		 * matches and that the MIB data sync does not move. */
		assert(!LAB(l, 0x58, 256, 0, W(2026), 12, 23, 23, 59, 59) && !l->r[1]);
		assert(!l->ext || uf_be16(l->reply.bytes + 8) == 2);
		assert(LAB(l, 0x58, 256, 1, W(2026), 12, 23, 23, 59, 59) == 5);
		assert(!l->ext || uf_be16(l->reply.bytes + 8) == 1);
		assert(LAB(l, 0x58, 257, 0, 0) == 2 && LAB(l, 0x18, 256, 0, 0) == -EOPNOTSUPP);
		assert(LAB(l, CREATE, 131, 1, 0) == 2 && LAB(l, DELETE, 11, LAB_UNI, 0) == 2 &&
		       LAB(l, CREATE, 264, 5, 0) == 2 && LAB(l, 0x5d, 171, 1, 4, 0) == (l->ext ? 3 : 2));
	}
	/* These replies carry no result code, or none was requested. */
	assert(LAB(l, 0x4d, 45, 1, 0) == -EOPNOTSUPP && LAB(l, 0x4b, 2, 1, 0) == -EOPNOTSUPP);
	assert(LAB(l, 0x18, 256, 0, 0) == -EOPNOTSUPP && LAB(l, 0x29, 45, 1, 0) == -EOPNOTSUPP);
#undef MASK
}

/* A.1.2, A.2.37 and A.3.37. Latched copy, byte order, limits and timeout. */
static void test_table(struct lab *l)
{
	unsigned char want[UF_TAG_RULES * 16], got[UF_TAG_RULES * 16];
	unsigned int i, n, chunk = l->ext ? sizeof(got) : 29;
	struct lab_rule f = { 15, 4096, 8, 0, 4, 0, 1, 15, 8, 0, 4 };

	lab_open(l, &lab_profile);
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 5);
	assert(!LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)));
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 1);
	/* Store in descending order. Read back in ascending order. */
	for (i = UF_TAG_RULES - 3; i; i--) {
		f.inner_vid = i * 100;
		f.vid = i;
		assert(!lab_rule(l, 1, &f));
		lab_pack(&f, want + (i - 1) * 16);
	}
	f.inner_vid = 2000;
	assert(lab_rule(l, 1, &f) == 1 && l->b.ch.bridge.rules == UF_TAG_RULES);
	f.inner_vid = 100;
	f.vid = 77;
	assert(!lab_rule(l, 1, &f));
	lab_pack(&f, want);
	{
		static const struct lab_rule fixed[] = {
			{ 14, 4096, 14, 4096, 0, 0, 0, 15, 15, 0, 0 },
			{ 15, 4096, 14, 4096, 0, 0, 0, 15, 15, 0, 0 },
			{ 15, 4096, 15, 4096, 0, 0, 0, 15, 15, 0, 0 },
		};

		memmove(want + 16, want, (UF_TAG_RULES - 3) * 16);
		lab_pack(&fixed[0], want);
		lab_pack(&fixed[1], want + (UF_TAG_RULES - 2) * 16);
		lab_pack(&fixed[2], want + (UF_TAG_RULES - 1) * 16);
	}
	assert(!LAB(l, GET, 171, 1, 4, 0) && uf_be32(l->r + (l->ext ? 7 : 3)) == sizeof(want));
	for (i = n = 0; n < sizeof(got); i++, n += chunk) {
		unsigned int size = sizeof(got) - n < chunk ? sizeof(got) - n : chunk;

		/* Later commands do not reach the copy that is being read. */
		f.vid = 200 + i;
		assert(!lab_rule(l, 1, &f));
		assert(!LAB(l, NEXT, 171, 1, 4, 0, W(i)) && uf_be16(l->r + 1) == 0x0400);
		assert(!l->ext || l->reply.len == 17 + size);
		memcpy(got + n, l->r + 3, size);
	}
	assert(!memcmp(got, want, sizeof(want)));
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(i)) == 3 && LAB(l, NEXT, 171, 1, 4, 0, W(0xffff)) == 3);
	assert(LAB(l, NEXT, 171, 1, 0x80, 0, W(0)) == 3 && LAB(l, NEXT, 171, 1, 0x84, 0, W(0)) == 3);
	assert(LAB(l, NEXT, 45, 1, 0x80, 0, W(0)) == 5 && LAB(l, NEXT, 171, 2, 4, 0, W(0)) == 5);
	l->b.end += 59999999999ULL;
	assert(!LAB(l, NEXT, 171, 1, 4, 0, W(0)));
	l->b.end += 60000000000ULL;
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 3);
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 3);
	assert(!LAB(l, GET, 171, 1, 4, 0) && !LAB(l, NEXT, 171, 1, 4, 0, W(0)));
	/* MIB Reset clears the copy along with the inventory. */
	assert(!LAB(l, 0x4f, 2, 0, 0) && !LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)));
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 1);
}

/* Figure A.1.2-1. Even a Delete during retrieval changes only the live
 * inventory. The next table Get replaces the copy. */
static void test_table_delete(struct lab *l)
{
	unsigned char want[48];
	unsigned int offset = l->ext ? 0 : 29;

	lab_open(l, &lab_profile);
	assert(!LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)));
	assert(!LAB(l, GET, 171, 1, 4, 0) && uf_be32(l->r + (l->ext ? 7 : 3)) == sizeof(want));
	memcpy(want, l->b.ch.bridge.rule, sizeof(want));
	if (!l->ext)
		assert(!LAB(l, NEXT, 171, 1, 4, 0, W(0)) && !memcmp(l->r + 3, want, offset));
	assert(!LAB(l, DELETE, 171, 1, 0));
	assert(LAB(l, GET, 171, 1, 4, 0) == 5);
	assert(LAB(l, NEXT, 171, 2, 4, 0, W(0)) == 5);
	assert(!LAB(l, NEXT, 171, 1, 4, 0, W(!l->ext)));
	assert(uf_be16(l->r + 1) == UF_ME_TABLE && !memcmp(l->r + 3, want + offset, sizeof(want) - offset));
	assert(!LAB(l, CREATE, 171, 2, 2, W(LAB_UNI)) && !LAB(l, GET, 171, 2, 4, 0));
	assert(LAB(l, NEXT, 171, 1, 4, 0, W(0)) == 5 && !LAB(l, NEXT, 171, 2, 4, 0, W(0)));
}

/* Every shorter body, for each class and command. Nothing may change. */
static unsigned int test_truncated(void)
{
	static const struct {
		unsigned int op, entity, id, need;
	} item[] = {
		{ CREATE, 45, 1, 12 }, { CREATE, 47, 1, 13 }, { CREATE, 84, 1, 26 },
		{ CREATE, 130, 1, 21 }, { CREATE, 171, 1, 3 }, { CREATE, 268, 7, 11 },
		{ SET, 131, 0, 40 }, { SET, 11, LAB_UNI, 9 }, { SET, 277, 0x8001, 21 },
		{ SET, 264, LAB_UNI, 5 }, { SET, 329, LAB_VEIP, 3 }, { NEXT, 171, 1, 4 },
		{ GET, 131, 0, 2 },
	};
	struct lab l = { .ext = 1 };
	unsigned int i, n, count = 0;

	lab_open(&l, &lab_profile);
	for (i = 0; i < sizeof(item) / sizeof(item[0]); i++) {
		const struct uf_me_class *c = uf_me_class(item[i].entity);
		unsigned char body[48] = { 0 };

		if (item[i].op == SET)
			uf_put16(body, c->write);
		for (n = 0; n < item[i].need; n++, count++)
			assert(lab_send(&l, item[i].op, item[i].entity, item[i].id, body, n) == -EMSGSIZE);
		assert(lab_send(&l, item[i].op, item[i].entity, item[i].id, body, n) >= 0);
	}
	/* A downstream descriptor is optional but cannot be half present. */
	assert(LAB(&l, CREATE, 268, 7, W(0x555), W(0x8001), 3, W(0), W(0), W(0), 1) == -EMSGSIZE);
	assert(!l.b.ch.path.created);
	/* A baseline message is always whole. Its mask can still ask for more. */
	l.ext = 0;
	lab_open(&l, &lab_profile);
	assert(LAB(&l, SET, 131, 0, 0xe0, 0) == 3 && LAB(&l, SET, 277, 0x8000, 0xff, 0xff) == 3);
	return count;
}

/* Attribute widths typed again from the ME definitions. Zero is absent. */
static void test_bridge_masks(void)
{
	static const struct {
		unsigned int entity, id;
		unsigned char width[16];
	} layout[] = {
		{ 11, LAB_UNI, { 1, 1, 1, 1, 1, 0, 1, 2, 1 } },
		{ 45, 1, { 1, 1, 1, 2, 2, 2, 2, 1 } },
		{ 47, 2, { 2, 1, 1, 2, 2, 2, 1, 1, 1 } },
		{ 84, 2, { 24, 1, 1 } },
		{ 130, 4, { 2, 2, 2, 2, 2, 2, 2, 2, 2, 1, 24, 1, 1 } },
		{ 131, 0, { 4, 20, 14 } },
		{ 171, 1, { 1, 2, 2, 2, 1, 4, 2 } },
		{ 264, LAB_VEIP, { 2, 1 } },
		{ 277, 0x8003, { 1, 2, 2, 0, 0, 4, 2, 1, 2, 4, 2, 2 } },
		{ 329, LAB_VEIP, { 1, 0, 0, 0, 2 } },
	};
	static const unsigned int vid[] = { 600 };
	struct uf_table_copy copy;
	struct lab l = { 0 };
	unsigned int i, j, mask;

	lab_open(&l, &lab_profile);
	assert(!lab_bridge(&l, 1) && !lab_port(&l, 2, 1, 2, 3, 4) && !lab_filter(&l, 2, 0x10, 1, vid));
	assert(!lab_mapper(&l, 4, 8) && !LAB(&l, CREATE, 171, 1, 2, W(LAB_UNI)));
	for (i = 0; i < sizeof(layout) / sizeof(layout[0]); i++)
		for (mask = 0; mask <= 0xffff; mask++) {
			const struct uf_me_class *c = uf_me_class(layout[i].entity);
			unsigned char basic[32] = { 0 }, ext[128] = { 0 };
			unsigned int known = 0, bytes = 0;

			for (j = 0; j < 16; j++)
				if ((mask & (0x8000U >> j)) && layout[i].width[j]) {
					known |= 0x8000U >> j;
					bytes += layout[i].width[j];
				}
			uf_bridge_get(&lab_profile, &l.b.a.serial, &l.b.ch.bridge, &copy, 1, c, layout[i].id, mask,
				      basic, 0);
			assert(uf_bridge_get(&lab_profile, &l.b.a.serial, &l.b.ch.bridge, &copy, 1, c, layout[i].id,
					     mask, ext, 1) == 7 + bytes || !mask);
			assert(ext[0] == (!mask ? 3 : mask != known ? 9 : 0) && !ext[7 + bytes]);
			assert(uf_be16(ext + 1) == known && uf_be16(ext + 3) == (mask ^ known) &&
			       !uf_be16(ext + 5));
			if (bytes > 25)
				assert(basic[0] == 3 && !uf_be16(basic + 1));
			else
				assert(!memcmp(basic, ext, 3) && !memcmp(basic + 3, ext + 7, bytes) &&
				       !memcmp(basic + 28, ext + 3, 4));
		}
}

/* Reset, a new management channel and a new session all start over. */
static void test_restart(struct lab *l)
{
	static const unsigned int disable[] = { 0x2a0e, 0x0012, 0x3000, 0, 0, 0 };
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int stop[] = { 0x2a05, 0, 0, 0, 0, 0 };
	static struct uf_bridge_mib pristine;
	unsigned int phase;

	for (phase = 0; phase < 3; phase++) {
		struct uf_channel *ch = &l->b.ch;

		lab_open(l, &lab_profile);
		memcpy(&pristine, &ch->bridge, sizeof(pristine));
		assert(!LAB(l, SET, 131, 0, 0x80, 0, 'L', 'A', 'B', '1') && ch->mib.sync == 1);
		assert(!LAB(l, SET, 131, 0, 0x80, 0, 'L', 'A', 'B', '1') && ch->mib.sync == 2);
		lab_gem(l, 1, 1);
		assert(!lab_bridge(l, 1) && !lab_port(l, 1, 1, 1, 1, LAB_UNI) && !lab_port(l, 2, 1, 2, 5, 8));
		assert(!LAB(l, CREATE, 171, 1, 2, W(LAB_UNI)) && !lab_rule(l, 1, &untagged_600));
		assert(!LAB(l, SET, 277, 0x8000, 1, 0, 7) && !LAB(l, GET, 171, 1, 4, 0));
		assert(ch->mib.sync == 12 && ch->table.valid && ch->path.handoff == UF_HANDOFF_OPEN);
		/* Resync without a reset. The OLT writes N and expects N + 1. */
		assert(!LAB(l, SET, 2, 0, 0x80, 0, 254) && ch->mib.sync == 255);
		assert(!LAB(l, SET, 277, 0x8000, 1, 0, 8) && ch->mib.sync == 1);
		if (!phase) {
			assert(!LAB(l, 0x4f, 2, 0, 0));
		} else if (phase == 1) {
			l->b.message = disable;
			assert(!attempt(&l->b, 0));
			l->b.message = config;
			assert(!attempt(&l->b, 0));
		} else {
			l->b.message = stop;
			assert(!attempt(&l->b, 0) && !ch->operational);
		}
		assert(!memcmp(&pristine, &ch->bridge, sizeof(pristine)) && !ch->table.valid);
		assert(!ch->mib.sync && !ch->path.handoff && !ch->path.created && !ch->path.grant.count);
	}
	/* The owner loses the commit. The channel faults with the old MIB. */
	lab_open(l, &lab_profile);
	lab_gem(l, 1, 1);
	assert(!lab_bridge(l, 1) && !lab_port(l, 1, 1, 1, 1, LAB_UNI));
	l->b.fail_configure = 1;
	{
		unsigned char m[128];
		static const unsigned char port[13] = { 0, 1, 2, 5, 0, 8, 0, 0, 0, 1 };
		unsigned int n = lab_wire(l, CREATE, 47, 2, port, sizeof(port), m);

		assert(lab_wire_send(l, m, n) == -EIO && l->b.ch.fault && !l->reply.len);
		assert(!l->b.ch.bridge.me[UF_SLOT_OTHER_PORT].present);
		assert(l->b.ch.path.handoff == UF_HANDOFF_WAIT);
	}
}

static void test_inventory_rules(void)
{
	static const struct uf_queue_profile downstream[] = { { 1, LAB_UNI, 0, 32 } };
	struct uf_queue_profile queue[7];
	struct uf_mib_profile p = lab_profile;
	struct lab l = { 0 };
	unsigned int i;

	assert(uf_inventory_valid(&p) && uf_subscriber_tcont(&p, 0x8001) && !uf_subscriber_tcont(&p, 0x8002));
#define BAD(field, value) do { p = lab_profile; p.field = value; assert(!uf_inventory_valid(&p)); } while (0)
	BAD(ethernet, LAB_VEIP); BAD(ethernet, 0x0100); BAD(ethernet, 0xffff); BAD(ethernet, 0x10101);
	BAD(veip, 0x0600); BAD(veip, 0xffff); BAD(ethernet_type, 255); BAD(traffic, 2); BAD(schedulers, 1);
	BAD(queue, NULL); BAD(queues, 0); BAD(queues, UF_QUEUE_LIMIT + 1); BAD(ethernet, 0);
#undef BAD
	for (i = 0; i < 6; i++) {
		p = lab_profile;
		p.queue = queue;
		memcpy(queue, lab_queue, sizeof(queue));
		assert(uf_inventory_valid(&p));
		if (!i)
			queue[1].id = 0x8000;
		else if (i == 1)
			queue[4].port = 0x8001;
		else if (i == 2)
			queue[2].size = 0;
		else if (i == 3)
			queue[2].priority = 0x1000;
		else if (i == 4)
			queue[2].id = 0x18002;
		else
			queue[0].size = 0x10000;
		assert(!uf_inventory_valid(&p));
	}
	p = lab_profile;
	p.queue = downstream;
	p.queues = 1;
	assert(!uf_inventory_valid(&p));
	/* The common control operations do not need a subscriber side.
	 * Its bridge entities must still report unknown class. */
	p = lab_profile;
	p.ethernet = p.ethernet_type = p.veip = 0;
	assert(!uf_inventory_valid(&p));
	p.queue = NULL;
	assert(uf_inventory_valid(&p));
	lab_open(&l, &p);
	assert(lab_bridge(&l, 1) == 4 && !LAB(&l, 0x58, 256, 0, 0));
	assert(LAB(&l, CREATE, 134, 1, 0) == 4 && LAB(&l, DELETE, 134, 1, 0) == 4);
	assert(LAB(&l, SET, 134, 1, 0x80, 0, 0) == 4 && !l.b.ch.mib.sync);
	assert(LAB(&l, GET, 45, 1, 0x80, 0) == 4 && !LAB(&l, 0x4b, 2, 0, 0));
	assert(!LAB(&l, SET, 262, 0x8001, 0x80, 0, W(0x100)));
	assert(!LAB(&l, CREATE, 268, 7, W(0x555), W(0x8001), 3, W(0), 0, 0, W(1), 0, 0, 0));
	assert(!LAB(&l, CREATE, 272, 9, W(48)));
	assert(LAB(&l, CREATE, 266, 8, W(7), 5, W(3), W(0), W(9)) == 3);
	assert(!LAB(&l, CREATE, 266, 8, W(7), 1, W(3), W(0), W(9)));
	assert(!l.b.ch.path.handoff && uf_path_ready(&l.b.ch.assignments, 42, &l.b.ch.path));
	l.ext = 1;
	lab_open(&l, &p);
	assert(lab_bridge(&l, 1) == 4 && LAB(&l, NEXT, 171, 1, 4, 0, 0, 0) == 4);
	assert(l.reply.len == 17 && !uf_be16(l.r + 1));
}

/* Random commands with a correct CRC. lab_send() checks that a refusal has
 * no effect. The stored model must stay one that the driver can explain. */
static unsigned int test_random(struct lab *l, unsigned int rounds)
{
	static const unsigned int entity[] = { 11, 45, 47, 84, 130, 131, 171, 262, 264, 266, 268, 277, 329, 281 };
	static const unsigned int id[] = { 0, 1, 2, 7, 8, 0x8001, LAB_UNI, LAB_VEIP };
	static const unsigned int op[] = { CREATE, CREATE, CREATE, CREATE, SET, SET, DELETE, GET, NEXT };
	static const unsigned int word[] = { 0, 1, 0x0101, 0x0205, 0x0203, 7, 8, 0x100, LAB_UNI, LAB_VEIP,
					     0x8001, 0xffff };
	unsigned int state = 2022, i, n, applied = 0;

	for (n = 0; n < rounds; n++) {
		unsigned char body[60];
		unsigned int len = l->ext ? lab_random(&state) % 61 : 32, sync = l->b.ch.mib.sync;
		unsigned int command, target;
		struct uf_path path;

		if (!(n % 400)) {
			lab_open(l, &lab_profile);
			lab_gem(l, 1, 1);
			sync = l->b.ch.mib.sync;
		}
		for (i = 0; i < sizeof(body); i += 2)
			uf_put16(body + i, lab_random(&state) % 4 ? word[lab_random(&state) % 12] :
				 lab_random(&state) << 1);
		if (lab_random(&state) % 3)
			uf_put16(body, 0x8000U >> lab_random(&state) % 12);
		command = op[lab_random(&state) % 9];
		target = entity[lab_random(&state) % 14];
		/* The fixture expects one GEM port for the whole test. */
		if (target == 268)
			command = GET;
		lab_send(l, command, target, id[lab_random(&state) % 8], body, len);
		applied += l->b.ch.mib.sync != sync;
		path = l->b.ch.path;
		path.handoff = 77;
		assert(l->b.ch.bridge.rules <= UF_TAG_RULES);
		assert(!uf_bridge_derive(&lab_profile, &l->b.ch.bridge, &path) &&
		       uf_path_equal(&path, &l->b.ch.path));
	}
	assert(applied > rounds / 100);
	return applied;
}

static void test_bridge_model(void)
{
	static struct lab l;
	unsigned int orders = 0, rounds = 0, applied = 0, cuts, sent = 0, refused = 0;

	for (l.ext = 0; l.ext < 2; l.ext++) {
#define RUN(call) do { call; sent += l.sent; refused += l.refused; } while (0)
		RUN(test_bridge_filter(&l));
		RUN(test_mapper_veip(&l));
		RUN(test_tagging(&l));
		RUN(orders += test_orders(&l));
		RUN(rounds += test_derivation(&l));
		RUN(test_refusals(&l));
		RUN(test_table(&l));
		RUN(test_table_delete(&l));
		RUN(test_restart(&l));
		RUN(applied += test_random(&l, 20000));
#undef RUN
	}
	cuts = test_truncated();
	test_bridge_masks();
	test_inventory_rules();
	printf("OMCI bridge: %u orders, %u random services, %u cuts, %u random changes, %u requests, %u refused\n",
	       orders, rounds, cuts, applied, sent, refused);
}
