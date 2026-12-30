// SPDX-License-Identifier: GPL-2.0-only
/* Damaged and hostile input from the provider: PLOAM, OMCI and tagging rows.
 * Fixed seeds. The corpus is what the other protocol tests send. Every answer
 * is compared with a second model, written from the standards and not from
 * the driver. Each message ends at a page without access, so one byte read
 * too many stops the test. No bus, no light. */
#define _GNU_SOURCE
#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/mman.h>
#include <unistd.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_mac.h"
#include "rtl9607c_plan.h"
#include "test_fuzz_model.h"

/* Collect the frames of the channel test on their way to the driver. */
#define FRAMES 6000U
static struct { unsigned int len; unsigned char wire[UF_OMCI_MAX + 8]; } sample[FRAMES];
static unsigned int samples;

static void keep_frame(const unsigned char *wire, size_t len)
{
	unsigned int i, same = 0;

	if (!wire || len < 8 || len > UF_OMCI_MAX || samples == FRAMES)
		return;
	for (i = 0; i < samples; i++) {
		if (memcmp(sample[i].wire + 2, wire + 2, 4) || sample[i].len / 64 != len / 64)
			continue;
		/* A few of each command, and none that differs only in its TCI. */
		if (++same == 3 || (sample[i].len == len && !memcmp(sample[i].wire + 2, wire + 2, len - 6)))
			return;
	}
	sample[samples].len = len;
	memcpy(sample[samples++].wire, wire, len);
}

static int tapped(struct uf_channel *ch, const struct uf_activation *a, unsigned long long epoch,
		  unsigned int revision, unsigned int omcc, const unsigned char *wire, size_t len,
		  struct uf_omci_frame *reply)
{
	keep_frame(wire, len);
	return uf_channel_frame(ch, a, epoch, revision, omcc, wire, len, reply);
}
#define uf_channel_frame tapped
#define main channel_main
#include "test_channel.c"
#undef main
#undef uf_channel_frame

/* The other tests are separate objects. The linker leads their PLOAM here. */
int activation_main(void);
int keys_main(void);
int oam_main(void);
struct uf_ploam_words ploam[1024];
unsigned int ploams;
static unsigned int collecting;

int __real_uf_activation_rx(struct uf_activation *a, const struct uf_ploam_words *in, int crc_ok);
int __wrap_uf_activation_rx(struct uf_activation *a, const struct uf_ploam_words *in, int crc_ok);
int __wrap_uf_activation_rx(struct uf_activation *a, const struct uf_ploam_words *in, int crc_ok)
{
	unsigned int i;

	for (i = 0; collecting && i < ploams && memcmp(&ploam[i], in, sizeof(*in)); i++)
		;
	if (collecting && i == ploams && i < ROWS(ploam))
		ploam[ploams++] = *in;
	return __real_uf_activation_rx(a, in, crc_ok);
}

static void collect(void)
{
	int out, null = open("/dev/null", O_WRONLY);

	fflush(stdout);
	out = dup(1);
	assert(null >= 0 && out >= 0 && dup2(null, 1) == 1);
	collecting = 1;
	assert(!channel_main(1, NULL) && !activation_main() && !keys_main() && !oam_main());
	collecting = 0;
	fflush(stdout);
	assert(dup2(out, 1) == 1);
	close(out);
	close(null);
	assert(ploams > 60 && samples > 150);
}

/* A copy whose last byte is the last one that may be read. */
static const unsigned char *flush_copy(const unsigned char *data, size_t len)
{
	static unsigned char *base;
	static size_t page;

	if (!base) {
		page = sysconf(_SC_PAGESIZE);
		assert(page >= UF_OMCI_MAX + 64);
		base = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		assert(base != MAP_FAILED && !mprotect(base + page, page, PROT_NONE));
	}
	memcpy(base + page - len, data, len);
	return base + page - len;
}

static struct line {
	struct uf_channel ch;
	struct uf_activation a;
	struct onu onu;
	struct effects did;
	unsigned int word[6], consumed, low, head_reads, wide, moved, dark, frame, lom, full;
	unsigned long long clock;
	unsigned int armed_frame;
	struct uf_ploam_words last;
} line;

static int reg_read(void *ctx, unsigned int reg, unsigned int *v)
{
	struct line *l = ctx;

	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = UF_MODE_GPON; break;
	case UF_RESET: *v = UF_RST_DONE; break;
	case UF_STATE: *v = (l->a.id << 8) | l->a.phase; break;
	case UF_UPSTREAM_ID: *v = l->a.id << 8; break;
	case UF_DS_CONFIG: *v = 0x600; break;
	case UF_DS_PLOAM: *v = 0x700; break;
	case UF_US_PLOAM: *v = 3; break;
	case UF_US_STATUS: *v = 0xa0; break;
	case UF_SUPERFRAME: *v = l->frame; break;
	case UF_DS_STATUS: *v = l->dark | (l->lom ? UF_DS_LOM : 0); break;
	case UF_RX_HEAD: *v = l->moved && l->head_reads++ ? 1 : 0; break;
	case UF_DIG02: case UF_DIG03: case UF_LOS: case UF_RX_DATA(6): case UF_US_PROC: case UF_DIG1D:
	case UF_US_CONFIG: case UF_DIG00: case UF_DIG18: case UF_FORCE_BEN: *v = 0; break;
	default:
		assert(reg >= UF_RX_DATA(0) && reg <= UF_RX_DATA(5) && !(reg % 4));
		*v = l->word[(reg - UF_RX_DATA(0)) / 4];
		if (l->wide && reg == UF_RX_DATA(l->wide - 1))
			*v |= 0x10000;
	}
	return 0;
}

static unsigned long long clock_read(void *ctx) { return ((struct line *)ctx)->clock += 100; }

static int fifo_pop(void *ctx, unsigned long long epoch, unsigned int level)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && level == l->low);
	l->low = !level;
	l->consumed += level;
	return 0;
}

static int stage(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && l->a.phase == UF_STANDBY && sn->payload.data[0] == 0xff01);
	assert((sn->payload.data[5] & ~3U) == 4 && (sn->payload.data[5] & 3) < 3);
	l->did.template++;
	return 0;
}

static int assign(void *ctx, unsigned long long epoch, const struct uf_change *c)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && l->a.phase == UF_OPERATION && c->id < 4096);
	l->last = c->ack;
	l->did.acks++;
	return 0;
}

static int assign_room(void *ctx, unsigned long long epoch)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch);
	return l->full ? -ENOSPC : 0;
}

/* The owner must never see a path that the OLT did not grant. */
static int take_path(void *ctx, unsigned long long epoch, unsigned int revision, const struct uf_path *p)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && revision == l->ch.revision && !l->ch.operational);
	assert(l->a.phase == UF_OPERATION && p->gem < 4096 && p->alloc < 4096 && !p->passive);
	assert(!p->assigned || l->onu.alloc[p->alloc] || p->alloc == l->onu.id);
	if (p->handoff == UF_HANDOFF_EXACT)
		assert(uf_vlans_valid(&p->grant));
	l->did.maps++;
	return 0;
}

static int password(void *ctx, unsigned long long epoch, unsigned int id, unsigned char out[10])
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && id == l->onu.id);
	memset(out, 7, 10);
	return 10;
}

static int password_send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *m, unsigned int copies)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && copies == 3 && m->data[0] == (l->onu.id << 8 | 2));
	l->did.passwords++;
	return 0;
}

static int key_draw(void *ctx, unsigned char key[UF_KEY_SIZE])
{
	((struct line *)ctx)->did.keys++;
	memset(key, 0x5a, UF_KEY_SIZE);
	return 0;
}

static int key_load(void *ctx, unsigned long long epoch, const unsigned char key[UF_KEY_SIZE])
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && key[0] == 0x5a && !l->ch.key.staged && !l->ch.key.armed);
	l->did.loads++;
	return 0;
}

static int key_arm(void *ctx, unsigned long long epoch, unsigned int frame)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && frame <= UF_FRAME_MASK);
	l->armed_frame = frame;
	l->did.arms++;
	return 0;
}

static int reply_send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *m,
		      unsigned int count, unsigned int copies)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && l->a.phase == UF_OPERATION && count * copies <= 6);
	assert(m->data[0] >> 8 == l->onu.id);
	l->last = *m;
	l->did.sent++;
	return 0;
}

static int watch_errors(void *ctx, unsigned long long epoch, unsigned int interval)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && interval != l->ch.oam.interval);
	l->did.watches++;
	return 0;
}

static int port_decrypt(void *ctx, unsigned long long epoch, unsigned int port, unsigned int on)
{
	struct line *l = ctx;

	assert(epoch == l->ch.epoch && l->onu.configured && port == l->onu.omcc && on < 2);
	l->did.decrypts++;
	return 0;
}

static void plug(struct line *l)
{
	l->ch.ctx = l;
	l->ch.automatic = 1;
	l->ch.read = reg_read;
	l->ch.now = clock_read;
	l->ch.dequeue = fifo_pop;
	l->ch.prepare = stage;
	l->ch.submit = NULL;
	l->ch.configure = assign;
	l->ch.room = assign_room;
	l->ch.map_path = take_path;
	l->ch.registration = (struct uf_registration_ops){ password, password_send };
	l->ch.keys = (struct uf_key_ops){ key_draw, key_load, key_arm, reply_send };
	l->ch.oam_ops = (struct uf_oam_ops){ port_decrypt, watch_errors, reply_send };
	l->ch.tcont = 0x8001;
}

static void nothing_left(const struct uf_channel *ch)
{
	static const struct uf_assignments assignments;
	static const struct uf_path path;
	static const struct uf_key_state key;
	static const struct uf_oam_state oam;
	static const struct uf_mib mib;
	static const struct uf_links links;
	unsigned int i;

	assert(!memcmp(&ch->assignments, &assignments, sizeof(assignments)));
	assert(!memcmp(&ch->path, &path, sizeof(path)) && !memcmp(&ch->key, &key, sizeof(key)));
	assert(!memcmp(&ch->oam, &oam, sizeof(oam)) && !memcmp(&ch->mib, &mib, sizeof(mib)));
	assert(!memcmp(&ch->links, &links, sizeof(links)) && !ch->table.valid && !ch->operational);
	for (i = 0; i < 3; i++)
		assert(!ch->retry[i].valid);
	for (i = UF_SLOT_BRIDGE; i < UF_SLOTS; i++)
		assert(!ch->bridge.me[i].present);
}

static void new_session(struct line *l)
{
	l->a = (struct uf_activation){ .phase = UF_STANDBY, .id = UF_UNASSIGNED };
	l->dark = l->low = 0;
	assert(uf_channel_begin(&l->ch, &l->a, &identity, l->ch.epoch) == -ESTALE);
	assert(!uf_channel_begin(&l->ch, &l->a, &identity, l->ch.epoch + 1 + rnd(3)));
	nothing_left(&l->ch);
	assert(!l->ch.revision && !l->ch.expires && !l->ch.fault && l->ch.granted == UF_INITIAL);
	memset(&l->onu, 0, sizeof(l->onu));
	l->onu.phase = UF_STANDBY;
	l->onu.id = UF_UNASSIGNED;
}

static void compare(const struct line *l)
{
	const struct onu *o = &l->onu;
	const struct uf_activation *a = &l->a;
	unsigned int i;

	assert(a->phase == o->phase && a->id == o->id);
	if (o->phase == UF_STANDBY || o->phase == UF_STOP) {
		assert(!a->eqd_bits && !a->extended && !a->requested && !a->pre_delay);
		nothing_left(&l->ch);
		return;
	}
	assert(a->eqd_bits == o->eqd && a->extended == o->extended && a->preamble_before == o->before &&
	       a->preamble_after == o->after && a->power == o->power && a->pre_delay == o->delay);
	assert(!memcmp(a->overhead, o->head, 7));
	assert(l->ch.assignments.configured == o->configured && l->ch.assignments.omcc == o->omcc);
	assert(l->ch.key.staged == o->staged && l->ch.key.armed == o->armed);
	assert(!o->armed || (l->ch.key.frame == o->frame && l->armed_frame == o->frame));
	assert(l->ch.oam.interval == o->interval);
	for (i = l->consumed % 4; i < 4096; i += 4) {
		assert(uf_allocated(&l->ch.assignments, a->id, i) == (i < 256 ? i == o->id && i < 254 : o->alloc[i]));
		assert(!!uf_port_stated(&l->ch.oam.ports, i) == o->stated[i] &&
		       !!uf_port_encrypted(&l->ch.oam.ports, i) == o->secret[i]);
	}
}

/* The transport and the activation alone, also in POPUP, on both wires. */
static unsigned int fuzz_activation(unsigned int rounds)
{
	static struct onu o;
	struct uf_activation a, b, before;
	unsigned int n, i, acted = 0, popups = 0;

	assert(uf_activation_init(&a, &(struct uf_onu_serial){ { 0 }, 0 }) == -ENODATA);
	a.phase = UF_SERIAL;
	for (n = 0; n < ploams; n++) {
		before = a;
		assert(uf_activation_rx(&a, &ploam[n], 1) < 0 && !memcmp(&a, &before, sizeof(a)));
	}
	assert(!uf_activation_init(&a, &identity));
	memset(&o, 0, sizeof(o));
	o.phase = UF_INITIAL;
	o.id = 255;
	for (n = 0; n < rounds; n++) {
		struct uf_ploam_words w = { { 0 } };
		struct effects want = { 0 };
		unsigned char m[16];
		unsigned int len = rnd(8) ? 13 : rnd(17), bad = !rnd(8);
		int err, other, takes;

		if (o.phase == UF_INITIAL) {
			forge(&o, 0, m);
			m[12] = uf_crc8(m, 12);
			before = a;
			if (m[1] != 6 || rnd(2))
				assert(uf_activation_ploam(&a, flush_copy(m, 13), 13) &&
				       !memcmp(&a, &before, sizeof(a)));
			uf_activation_sync(&a, 1);
			o.phase = UF_STANDBY;
		} else if (o.phase == UF_OPERATION && !rnd(20)) {
			uf_activation_sync(&a, 0);
			o.phase = UF_POPUP;
			popups++;
		} else if (o.phase == UF_POPUP && !rnd(20)) {
			uf_activation_elapsed(&a, UF_TO2_US);
			memset(&o, 0, sizeof(o));
			o.id = 255;
			o.phase = UF_INITIAL;
			assert(a.phase == UF_INITIAL && a.id == 255 && !a.eqd_bits && !a.extended);
			continue;
		}
		forge(&o, 0, m);
		m[12] = uf_crc8(m, 12) ^ (bad ? 1 + rnd(255) : 0);
		for (i = 0; i < 12; i++)
			w.data[i / 2] |= m[i] << (i % 2 ? 0 : 8);
		before = b = a;
		err = uf_activation_ploam(&a, flush_copy(m, len), len);
		if (len != 13 || bad) {
			assert(err == (len != 13 ? -EMSGSIZE : -EBADMSG) && !memcmp(&a, &before, sizeof(a)));
			assert(uf_activation_rx(&b, &w, rnd(2) * 2) == -EBADMSG);
			w.data[rnd(6)] |= 0x10000U << rnd(16);
			assert(uf_activation_rx(&b, &w, 1) == -EIO && !memcmp(&b, &before, sizeof(b)));
			continue;
		}
		other = uf_activation_rx(&b, &w, 1);
		assert(err == other && !memcmp(&a, &b, sizeof(a)));
		/* Later messages belong to other parsers. */
		takes = m[1] == 1 || m[1] == 20 || (m[1] >= 3 && m[1] <= 6) || m[1] == 12 ?
			onu_takes(&o, m, 1, 0, 0, &want) : 0;
		assert((!err) == takes);
		assert(takes || !memcmp(&a, &before, sizeof(a)));
		assert(a.phase == o.phase && a.id == o.id && a.eqd_bits == o.eqd && a.extended == o.extended);
		acted += takes;
		/* Grants of every length and content. Only the two that name this
		 * ONU and have the right size may lead to a reply. */
		for (i = 0; i < 4; i++) {
			unsigned int alloc = o.phase == UF_SERIAL ? 254 : o.id, start = rnd(20000), random = rnd(240);
			unsigned char g[12] = { alloc >> 4, alloc << 4 | 4, 0, start >> 8, start,
						(start + 12) >> 8, start + 12 };
			struct uf_response r;
			unsigned int size = rnd(8) ? 8 : rnd(13), hit = rnd(3);

			if (o.phase == UF_RANGING && rnd(4))
				random = 0;
			if (!hit)
				g[rnd(7)] ^= 1U << rnd(8);
			g[7] = uf_crc8(g, 7) ^ !rnd(8);
			before = a;
			err = uf_activation_grant(&a, flush_copy(g, size), size, random, &r);
			hit = size == 8 && uf_crc8(g, 7) == g[7] && (o.phase == UF_SERIAL || o.phase == UF_RANGING) &&
			      (g[0] << 4 | g[1] >> 4) == (int)alloc && (g[1] & 15) == 4 && !g[2] &&
			      (g[3] << 8 | g[4]) + 12 == (g[5] << 8 | g[6]) && (g[5] << 8 | g[6]) < 19440 &&
			      (o.phase == UF_SERIAL ? random <= 233 : !random);
			assert((!err) == (int)hit);
			if (err) {
				assert(!memcmp(&a, &before, sizeof(a)) && !r.start && !r.delay && !r.ploam[0]);
			} else {
				assert(r.ploam[0] == o.id && !uf_crc8(r.ploam, 13) && r.delay == a.pre_delay + random);
				o.asked = 1;
			}
		}
	}
	assert(acted > rounds / 20 && popups > 20);
	return acted;
}

static void omci_crc(unsigned char *m, unsigned int len)
{
	unsigned int crc = uf_omci_crc_n(m, len - 4);

	m[len - 4] = crc >> 24;
	m[len - 3] = crc >> 16;
	m[len - 2] = crc >> 8;
	m[len - 1] = crc;
}

/* What the MIB grants, derived again from the stored instances. */
static void check_path(struct line *l)
{
	static struct uf_bridge_mib view;
	struct uf_channel *ch = &l->ch;
	struct uf_path path = ch->path;
	struct uf_service_vlans vlans;
	const struct uf_data_plan plan = { .vlans = { .count = 1, .vid = { 77 } } };
	unsigned int i;

	assert(ch->bridge.rules <= UF_TAG_RULES);
	if (!uf_bridged(&ch->profile))
		return;
	path.handoff = 77;
	view = ch->bridge;
	if (ch->profile.tconts) {
		uf_links_resolve(&ch->profile, &ch->links, ch->tcont, &ch->path, &view, &path);
		assert(!memcmp(&view, &ch->bridge, sizeof(view)));
		for (i = 0; i < UF_LINK_TAGS; i++)
			assert(ch->links.tags[i].rules <= UF_TAG_RULES);
	} else {
		assert(!uf_bridge_derive(&ch->profile, &view, &path));
	}
	assert(uf_path_equal(&path, &ch->path) && !path.passive && path.gem < 4096);
	if (uf_path_ready(&ch->assignments, l->a.id, &path))
		assert(path.gem != l->onu.omcc && (l->onu.alloc[path.alloc] || path.alloc == l->onu.id));
	if (path.handoff == UF_HANDOFF_EXACT)
		assert(uf_vlans_valid(&path.grant));
	if (!uf_plan_vlans(&plan, &path, &vlans))
		assert(path.handoff == UF_HANDOFF_EXACT ? uf_vlans_equal(&vlans, &path.grant) :
		       path.handoff == UF_HANDOFF_OPEN && !uf_vlan_permitted(&path.grant, 77));
}

/* The parts of the channel that a message without a valid reply may not touch. */
struct memory {
	struct uf_assignments assignments;
	struct uf_path path;
	struct uf_mib mib;
	struct uf_bridge_mib bridge;
	struct uf_links links;
	struct uf_table_copy table;
	struct uf_omci_retry retry[3];
	struct uf_key_state key;
	struct uf_oam_state oam;
	unsigned int revision;
	int fault, operational;
};

static void remember(const struct uf_channel *ch, struct memory *m)
{
	memset(m, 0, sizeof(*m));
	memcpy(&m->assignments, &ch->assignments, sizeof(m->assignments));
	memcpy(&m->path, &ch->path, sizeof(m->path));
	memcpy(&m->mib, &ch->mib, sizeof(m->mib));
	memcpy(&m->bridge, &ch->bridge, sizeof(m->bridge));
	memcpy(&m->links, &ch->links, sizeof(m->links));
	memcpy(&m->table, &ch->table, sizeof(m->table));
	memcpy(&m->retry, &ch->retry, sizeof(m->retry));
	memcpy(&m->key, &ch->key, sizeof(m->key));
	memcpy(&m->oam, &ch->oam, sizeof(m->oam));
	m->revision = ch->revision;
	m->fault = ch->fault;
	m->operational = ch->operational;
}

static struct { unsigned int sent, damaged, answered, refused, changed, resets; } tally;

/* One frame. `wrong` names a stale epoch, revision or GEM port. */
static void omci_take(struct line *l, const unsigned char *data, unsigned int len, unsigned int wrong)
{
	static struct memory before, after;
	struct uf_channel *ch = &l->ch;
	struct uf_activation was = l->a;
	struct effects did = l->did;
	struct uf_omci_frame reply, again;
	const struct uf_omci_retry *last;
	const unsigned char *m = flush_copy(data, len);
	unsigned int ext = len > 3 && m[3] == 11, consumed = l->consumed, code, crc, revision;
	int intact, err;

	/* Clause 11.2 and annex A. Compare every MIC, including zero. */
	crc = len < 14 ? 0 : (unsigned int)m[len - 4] << 24 | m[len - 3] << 16 | m[len - 2] << 8 | m[len - 1];
	if (ext)
		intact = len >= 14 && len <= 1980 && m[8] * 256U + m[9] + 14 == len && ch->profile.extended &&
			 crc == uf_omci_crc_n(m, len - 4);
	else
		intact = len == 48 && m[3] == 10 && !m[42] && m[43] == 40 &&
			 crc == uf_omci_crc_n(m, 44);
	remember(ch, &before);
	revision = ch->revision;
	memset(&reply, 0xee, sizeof(reply));
	err = uf_channel_frame(ch, &l->a, ch->epoch - (wrong == 1), revision + (wrong == 2),
			       ch->assignments.omcc ^ (wrong == 3), m, len, &reply);
	tally.sent++;
	tally.damaged += !intact;
	remember(ch, &after);
	/* No frame may reach the activation, the key or the FIFO. */
	assert(!memcmp(&was, &l->a, sizeof(was)) && consumed == l->consumed);
	did.maps = l->did.maps;
	assert(!memcmp(&did, &l->did, sizeof(did)));
	assert(!memcmp(&before.key, &after.key, sizeof(after.key)) && !memcmp(&before.oam, &after.oam, sizeof(after.oam)));
	assert(!memcmp(&before.assignments, &after.assignments, sizeof(after.assignments)));
	assert(!ch->fault && ch->operational);
	if (err) {
		assert(!memcmp(&before, &after, sizeof(after)) && !reply.len && !reply.bytes[0] && !reply.bytes[211]);
		return;
	}
	assert(intact && !wrong);
	tally.answered++;
	assert(reply.len >= 14 && reply.len <= sizeof(reply.bytes) && !memcmp(reply.bytes, m, 2));
	last = &before.retry[ext ? 2 : m[0] >> 7];
	if (last->valid && !memcmp(last->reply.bytes, m, 2)) {
		assert(!memcmp(&last->reply, &reply, sizeof(reply)));
		assert(!memcmp(&before, &after, sizeof(after)));
	} else {
		assert(reply.bytes[2] == ((m[2] & 0x1f) | 0x20) && !memcmp(reply.bytes + 3, m + 3, 5));
	}
	assert(ext ? reply.bytes[8] * 256U + reply.bytes[9] + 14 == reply.len : reply.len == 48);
	crc = uf_omci_crc_n(reply.bytes, reply.len - 4);
	assert(uf_be32(reply.bytes + reply.len - 4) == crc);
	check_path(l);
	code = reply.bytes[ext ? 10 : 8];
	assert((ch->revision != revision) == !(ch->profile.tconts ? uf_path_same : uf_path_equal)
	       (&before.path, &after.path));
	if (((reply.bytes[2] >= 0x24 && reply.bytes[2] <= 0x29) || reply.bytes[2] == 0x3a) &&
	    code && code != 9) {
		assert(!memcmp(&before.path, &after.path, sizeof(after.path)) && ch->revision == revision);
		assert(!memcmp(&before.links, &after.links, sizeof(after.links)));
		assert(!memcmp(&before.bridge, &after.bridge, sizeof(after.bridge)));
		assert(before.mib.sync == after.mib.sync);
		tally.refused++;
	}
	tally.changed += ch->revision != revision;
	/* A repeat gets the same answer and does nothing. */
	if (!rnd(4)) {
		assert(!uf_channel_frame(ch, &l->a, ch->epoch, ch->revision, ch->assignments.omcc,
					 m, len, &again));
		remember(ch, &before);
		assert(!memcmp(&reply, &again, sizeof(reply)) && !memcmp(&before, &after, sizeof(after)));
	}
}

/* Take a frame of the corpus, damage it and let half of them look intact. */
static void omci_forge(struct line *l)
{
	static unsigned char m[UF_OMCI_MAX + 64];
	static const unsigned int word[] = { 0, 1, 2, 5, 7, 8, 0x100, 0x101, 0x601, 0x8001, 0x8000, 0xffff, 0xfff, 4095 };
	const unsigned int pick = rnd(samples);
	unsigned int len = sample[pick].len, i, end, ext, wrong = rnd(24);

	memset(m, 0, sizeof(m));
	memcpy(m, sample[pick].wire, len);
	ext = m[3] == 11;
	/* The MIB would never fill up. */
	if (m[2] == 0x4f && rnd(20))
		m[2] = 0x49;
	uf_put16(m, 1 + rnd(0xfffe));
	end = ext ? len - 4 : 40;
	for (i = rnd(3) ? rnd(2) : rnd(5); i; i--) {
		unsigned int at = 8 + rnd(end > 9 ? end - 8 : 1);

		switch (rnd(4)) {
		case 0: m[at] ^= 1U << rnd(8); break;
		case 1: m[at] = rnd(256); break;
		case 2: uf_put16(m + (at & ~1U), word[rnd(ROWS(word))]); break;
		case 3: m[2 + rnd(6)] ^= 1U << rnd(8); break;
		}
	}
	if (ext && len >= 14 && !rnd(6)) {
		len = 14 + (rnd(4) ? rnd(64) : rnd(1967));
		uf_put16(m + 8, len - 14);
	}
	if (rnd(6)) {
		if (m[3] != 11 && len == 48) {
			uf_put16(m + 42, 40);
			omci_crc(m, 48);
		} else if (len >= 14) {
			/* The length field alone can be wrong too. */
			uf_put16(m + 8, rnd(12) ? len - 14 : rnd(2) ? len - 14 + 1 + rnd(9) : rnd(0x10000));
			omci_crc(m, len);
		}
	}
	if (!rnd(10))
		len = rnd(3) ? rnd(len + 1) : rnd(sizeof(m));
	omci_take(l, m, len, wrong < 4 ? wrong : 0);
}

/* Every size of every kind of frame, with and without its old CRC. */
static unsigned int fuzz_sizes(struct line *l)
{
	static unsigned char m[UF_OMCI_MAX + 64];
	unsigned int i, len, step, count = 0;

	for (i = 0; i < samples; i++) {
		memset(m, 0, sizeof(m));
		memcpy(m, sample[i].wire, sample[i].len);
		if (m[2] == 0x4f)
			continue;
		for (len = 0; len < sizeof(m); len += step) {
			step = len < sample[i].len + 8 && len < 260 ? 1 : 37;
			uf_put16(m, 1 + count++ % 0xfffe);
			omci_take(l, m, len, 0);
			if (len < 14 || m[3] != 11 || rnd(4))
				continue;
			/* Truncated on purpose: the length and the CRC agree. */
			memcpy(m, sample[i].wire, sample[i].len);
			uf_put16(m + 8, len - 14);
			omci_crc(m, len);
			omci_take(l, m, len, 0);
			memset(m, 0, sizeof(m));
			memcpy(m, sample[i].wire, sample[i].len);
		}
	}
	return count;
}

/* Copy a service that the other tests provisioned, with the ONU's view. */
static void provisioned(struct line *l, unsigned int many)
{
	static struct lab lab;
	unsigned int i;

	memset(l, 0, sizeof(*l));
	lab.ext = 0;
	if (many) {
		many_open(&lab, MANY_VID(2), MANY);
		many_all(&lab);
	} else {
		const unsigned int list[] = { 600, 700 };

		lab_open(&lab, &lab_profile);
		lab_gem(&lab, 1, 1);
		assert(!lab_bridge(&lab, 1) && !lab_port(&lab, 1, 1, 1, 1, LAB_UNI) && !lab_port(&lab, 2, 1, 2, 5, 8));
		assert(!lab_filter(&lab, 2, 0x10, 2, list) && !LAB(&lab, CREATE, 171, 5, 0, W(1)));
	}
	memcpy(&l->ch, &lab.b.ch, sizeof(l->ch));
	l->a = lab.b.a;
	plug(l);
	l->clock = 5000;
	l->onu.phase = UF_OPERATION;
	l->onu.id = 42;
	l->onu.configured = 1;
	l->onu.omcc = 0x123;
	for (i = 256; i < 4096; i++)
		l->onu.alloc[i] = uf_allocated(&l->ch.assignments, 42, i);
	assert(l->ch.path.created);
	check_path(l);
}

/* PLOAM and OMCI on one line, through sessions that end in every way. */
static void fuzz_line(unsigned int rounds, unsigned int mode, unsigned int *acted, unsigned int *ignored)
{
	static struct uf_channel before;
	struct line *l = &line;
	unsigned int n, i, sessions = 0, reached = 0, seen = 0;

	if (mode) {
		provisioned(l, mode - 1);
	} else {
		memset(l, 0, sizeof(*l));
		plug(l);
		new_session(l);
	}
	for (n = 0; n < rounds; n++) {
		struct uf_activation was;
		struct effects want, zero = { 0 };
		unsigned int granted, consumed, fault = rnd(60), entered;
		unsigned char m[12];
		int err, takes;

		if (mode && !rnd(100)) {
			provisioned(l, mode - 1);
		} else if (!rnd(4000)) {
			new_session(l);
			sessions++;
		}
		consumed = l->consumed;
		entered = l->a.phase;
		l->frame = (l->frame + 1 + rnd(200)) & UF_FRAME_MASK;
		if (!rnd(5000))
			l->frame = UF_FRAME_MASK - rnd(400);
		l->lom = !rnd(30);
		if (l->a.phase == UF_OPERATION && l->onu.configured && rnd(3)) {
			omci_forge(l);
			continue;
		}
		/* receive_events() has seen a request of this phase. */
		l->a.fresh = 0;
		if ((l->a.phase == UF_SERIAL || l->a.phase == UF_RANGING) && !rnd(3)) {
			l->a.fresh = !l->a.requested && l->a.phase == UF_SERIAL;
			l->a.requested = 1;
			l->ch.granted = l->a.phase;
			l->onu.fresh = !l->onu.asked && l->a.phase == UF_SERIAL;
			l->onu.asked = 1;
		} else {
			l->onu.fresh = 0;
		}
		granted = l->ch.granted == l->a.phase;
		forge(&l->onu, l->frame, m);
		for (i = 0; i < 6; i++)
			l->word[i] = m[2 * i] << 8 | m[2 * i + 1];
		l->wide = fault == 1 ? 1 + rnd(6) : 0;
		l->moved = fault == 2;
		l->dark = fault == 3 ? 1 + rnd(2) : 0;
		l->head_reads = 0;
		if (fault == 4 && l->ch.expires)
			l->clock = l->ch.expires;
		memcpy(&before, &l->ch, sizeof(before));
		was = l->a;
		l->did = zero;
		if (fault && fault < 5 && (fault < 4 || l->ch.expires)) {
			err = uf_channel_rx(&l->ch, &l->a);
			assert(err < 0 && l->consumed == consumed && !memcmp(&l->did, &zero, sizeof(zero)));
			assert(!memcmp(&was, &l->a, sizeof(was)) && l->ch.fault == (fault > 2));
			if (l->ch.fault) {
				/* A failed session takes nothing more. */
				l->dark = 0;
				assert(uf_channel_rx(&l->ch, &l->a) == -ENOLINK && l->consumed == consumed);
				new_session(l);
				sessions++;
			}
			continue;
		}
		want = zero;
		takes = onu_takes(&l->onu, m, granted, l->frame, l->lom, &want);
		err = uf_channel_rx(&l->ch, &l->a);
		assert(l->consumed == consumed + 1 && !l->low && !l->ch.fault);
		seen |= 1U << l->onu.phase;
		if (!takes) {
			assert(uf_channel_ignored(err));
			/* A consumed message can increment one diagnostic counter.
			 * Keep every other byte, including the rest of the report,
			 * in the unchanged-state comparison. */
			if (before.automatic && entered == UF_OPERATION && m[0] == was.id) {
				unsigned int *count = m[1] == 8 ? &before.report.ignored_modes :
					m[1] == 9 ? &before.report.asked :
					err == -EOPNOTSUPP ? &before.report.others : NULL;

				if (count && *count < 9999)
					(*count)++;
			}
			assert(!memcmp(&before, &l->ch, sizeof(before)) && !memcmp(&was, &l->a, sizeof(was)));
			assert(!memcmp(&l->did, &zero, sizeof(zero)));
			(*ignored)++;
			continue;
		}
		assert(!err);
		(*acted)++;
		assert(l->did.maps <= 1);
		want.maps = l->did.maps;
		assert(!memcmp(&want, &l->did, sizeof(want)));
		if (l->did.acks || (l->did.sent && m[1] != 13)) {
			const unsigned char ack[12] = { l->onu.id, 9, m[1], m[0], m[1], m[2], m[3], m[4],
							m[5], m[6], m[7], m[8] };

			for (i = 0; i < 6; i++)
				assert(l->last.data[i] == (unsigned int)(ack[2 * i] << 8 | ack[2 * i + 1]));
		}
		/* commit_phase() */
		if (l->a.phase == UF_OPERATION) {
			if (entered != UF_OPERATION) {
				assert(!l->ch.operational);
				l->ch.expires = 0;
				reached++;
			}
			l->ch.operational = 1;
			check_path(l);
		}
		if (l->a.phase < UF_SERIAL || l->a.phase > UF_OPERATION)
			l->ch.expires = 0;
		compare(l);
		tally.resets += entered == UF_OPERATION && l->a.phase != UF_OPERATION;
	}
	assert(sessions > rounds / 1000 && reached > rounds / 2000);
	assert((seen & 0xbc) == 0xbc);
}

/* A full reply queue. The message is consumed and changes nothing, except
 * that a withdrawal never waits. */
static void fuzz_full(void)
{
	static struct uf_channel before;
	struct line *l = &line;
	unsigned int n, i, held = 0;

	provisioned(l, 0);
	l->full = 1;
	for (n = 0; n < 4000; n++) {
		struct effects zero = { 0 };
		unsigned int value = 0x100 + rnd(4), type = rnd(3), on = type == 1 || rnd(2);
		unsigned char m[12] = { l->onu.id, type == 0 ? 10 : type == 1 ? 13 : 14 };
		int err, enable = 1;

		if (type == 0) {
			m[2] = value >> 4;
			m[3] = value << 4;
			m[4] = on ? 1 : 255;
		} else if (type == 2) {
			m[2] = 1;
			m[3] = 0x12;
			m[4] = 0x30;
		}
		enable = type != 0 || on || !l->onu.alloc[value];
		if (!enable)
			continue;
		for (i = 0; i < 6; i++)
			l->word[i] = m[2 * i] << 8 | m[2 * i + 1];
		memcpy(&before, &l->ch, sizeof(before));
		l->did = zero;
		/* The O5 report counts the decoded request even when there
		 * is no room for an ACK. clock_read advances by 100. */
		if (type == 0 && before.report.allocs < 9999)
			before.report.allocs++;
		if (type == 2 && before.report.configs < 9999) {
			if (!before.report.configs)
				before.report.first_config = l->clock + 100;
			before.report.configs++;
		}
		err = uf_channel_rx(&l->ch, &l->a);
		assert(err == -EAGAIN && !memcmp(&before, &l->ch, sizeof(before)) && !memcmp(&l->did, &zero, sizeof(zero)));
		held++;
	}
	assert(held > 2000);
}

/* G.988 9.3.13 for one frame, on the bits of the rows as the OLT sent them.
 * Return the tag on the PON (0 for none), -1 for a discarded frame or -2 for
 * a row that this ONU cannot follow. `type` stands for the Ethertype. The
 * priority changes with the frame: 8 stays the same, 10 is left open. */
static int frame_out(unsigned char (*row)[16], unsigned int rows, unsigned int vid, unsigned int *prio,
		     unsigned int type, unsigned int *dei)
{
	unsigned int i, pass;

	for (pass = 0; pass < 2; pass++)
		for (i = 0; i < rows; i++) {
			const unsigned char *r = row[i];
			unsigned int outer = r[0] >> 4, inner = r[4] >> 4;
			unsigned int want = (r[4] & 15) << 9 | r[5] << 1 | r[6] >> 7, tpid = r[6] >> 4 & 7;
			unsigned int drop = r[8] >> 6, first = r[9] & 15, second = r[13] & 15;
			unsigned int to = r[14] << 5 | r[15] >> 3, kind = r[15] & 7, last;

			if (outer != 15 || (vid ? inner == 15 : inner != 15))
				continue;
			last = vid ? inner == 14 : r[4] == 0xf8 && !r[5] && !r[6] && !r[7] && r[0] == 0xf8 && !r[1] &&
						    !r[2] && !r[3];
			if (last != pass)
				continue;
			/* The service sends TPID 0x8100 with DEI clear. */
			if (vid && ((inner <= 7 && inner != *prio) || (want != 4096 && want != vid) || tpid == 7))
				continue;
			if ((r[7] & 15) && (r[7] & 15) != type)
				continue;
			if (drop == 3)
				return -1;
			*prio = 8;
			if (first != 15 || drop > (vid ? 1 : 0))
				return -2;
			if (second == 15)
				return drop ? 0 : vid;
			/* Two tags or another TPID. */
			if (drop != !!vid || (second > 7 && second != 10 && (second != 8 || !vid)) || kind == 5 ||
			    (!vid && kind < 4) || kind == 1 || kind == 3)
				return -2;
			*prio = second;
			*dei = kind >= 6 ? kind : 0;
			return to == 4096 && vid ? (int)vid : to < 4096 ? (int)to : -2;
		}
	return -1;
}

/* Whatever the driver takes from a tagging table, the OLT must have said. */
static unsigned int fuzz_rows(unsigned int rounds)
{
	static const unsigned char filter[] = { 15, 15, 15, 15, 15, 15, 14, 8, 0, 3, 12, 9 };
	static const unsigned char inner[] = { 8, 8, 8, 8, 14, 15, 15, 0, 5, 9, 13, 14 };
	static const unsigned int vids[] = { 1, 2, 3, 4, 5, 4096, 4096, 0, 4095, 4097, 4084, 6 };
	static struct uf_bridge_mib b;
	unsigned int n, i, granted = 0, refused = 0, open = 0, marked = 0;

	for (n = 0; n < rounds; n++) {
		struct uf_tag_range range;
		struct uf_mib_profile p = { .tconts = 1, .service_vid = rnd(3) ? 1 + rnd(6) : 0,
					    .service_prio = rnd(2) ? rnd(8) : 0 };
		unsigned int count = 1 + rnd(14), odd = rnd(3);

		memset(&b, 0, sizeof(b));
		b.several = p.tconts = n & 1;
		if (!p.tconts)
			p.service_vid = p.service_prio = 0;
		uf_put16(b.me[UF_SLOT_TAGS].value + 3, 0x8100);
		uf_put16(b.me[UF_SLOT_TAGS].value + 5, 0x8100);
		for (i = 0; i < count; i++) {
			unsigned char row[16] = { 0 };
			unsigned int treat = rnd(4) == 3 ? 3 : rnd(3);
			unsigned int in = rnd(6) ? inner[rnd(odd ? 6 : 12)] : p.service_prio;
			unsigned int vid = in > 13 ? 4096 : vids[rnd(odd ? 6 : 12)], to = vids[rnd(odd ? 6 : 12)];
			unsigned int add = rnd(3) ? (in == 15 ? 0 : 8 * rnd(2)) : rnd(2) ? 15 : rnd(16);
			unsigned int before = b.rules;
			unsigned int w1, w2, w3, w0 = (odd ? 15U : filter[rnd(12)]) << 28 | 4096 << 15;

			if (in == 15 && treat != 3 && rnd(8))
				treat = 0;
			else if (in != 15 && treat != 3 && add != 15 && rnd(8))
				treat = 1;
			w1 = in << 28 | vid << 15 | (rnd(4) ? 0 : rnd(8) << 12) | (odd ? 0 : rnd(3) ? 0 : 1 + rnd(4));
			w2 = treat << 30 | (rnd(20) ? 15U : rnd(16)) << 16;
			w3 = add << 16 | to << 3 | (rnd(5) ? 4 : rnd(8));
			uf_put16(row, w0 >> 16);
			uf_put16(row + 2, w0);
			uf_put16(row + 4, w1 >> 16);
			uf_put16(row + 6, w1);
			uf_put16(row + 8, w2 >> 16);
			uf_put16(row + 10, w2);
			uf_put16(row + 12, w3 >> 16);
			uf_put16(row + 14, w3);
			if (!rnd(12))
				row[rnd(16)] ^= 1U << rnd(8);
			if (!rnd(12))
				memset(row + 8, 255, 8);
			if (uf_tag_store(&b, flush_copy(row, 16)))
				assert(before == UF_TAG_RULES);
			assert(b.rules <= UF_TAG_RULES);
		}
		for (i = 1; i < b.rules; i++)
			assert(memcmp(b.rule[i - 1], b.rule[i], 8) < 0);
		if (uf_tag_range(&p, &b, &range)) {
			assert(!b.several);
			refused++;
			continue;
		}
		open += range.any;
		/* 7 stands for every VID that no row names. */
		for (i = 0; i < 9; i++) {
			unsigned int vid = i < 8 ? i : 4083, from, type, found = 0;
			unsigned int mark = uf_tag_mark(&p, &range, vid), stated = mark & UF_PCP_MASK;
			int says = !vid ? !!range.to.native : uf_vid_listed(&range.to, vid) ||
					  (range.any && !uf_vid_listed(&range.not, vid));

			if (!says)
				continue;
			granted++;
			marked += stated > 1;
			/* Untagged, the same VID, the owner's, one that no row names, and the rest. */
			for (from = 0; !found && from < b.rules + 4U; from++) {
				unsigned int tag = !from ? 0 : from == 1 ? vid : from == 2 ? p.service_vid : 4083;

				if (from > 3)
					tag = (uf_be32(b.rule[from - 4] + 4) >> 15) & 4095;
				for (type = 0; !found && type < 5; type++) {
					unsigned int sent = !p.service_vid || tag == p.service_vid ?
							    p.service_prio : 0, prio = sent, dei = 0;

					if (frame_out(b.rule, b.rules, tag, &prio, type, &dei) != (int)vid)
						continue;
					/* Copied: what this VLAN gets from its owner. */
					if (prio == 8)
						prio = stated && (!p.service_vid || vid == p.service_vid) ?
						       p.service_prio : 0;
					found = !vid || ((dei == 6) == !!(mark & UF_CLEAR_DEI) &&
							 (dei == 7) == !!(mark & UF_SET_DEI) &&
							 (prio == 10 || prio == stated - !!stated));
				}
			}
			assert(found);
		}
		for (i = 0; i < range.to.count; i++)
			assert(range.to.vid[i] && range.to.vid[i] < UF_DSA_FIRST_VID);
	}
	assert(granted > rounds / 4 && refused > rounds / 20 && open > rounds / 50 &&
	       marked > rounds / 10);
	return granted;
}

/* A filter that lists VLANs can only take away. */
static unsigned int fuzz_filters(unsigned int rounds)
{
	static struct uf_bridge_mib b;
	unsigned int n, i, hits = 0;

	for (n = 0; n < rounds; n++) {
		struct uf_path path = { .created = 1, .iw_present = 1, .iw = 8, .bridge = 1 };
		struct uf_mib_profile p = lab_profile;
		struct uf_me *me = b.me;
		unsigned char *f = me[UF_SLOT_FILTER].value;
		unsigned int id;

		p.tconts = rnd(2);
		uf_bridge_reset(&b, &p);
		me[UF_SLOT_BRIDGE].id = me[UF_SLOT_BRIDGE].present = 1;
		me[UF_SLOT_PORT].id = me[UF_SLOT_PORT].present = 1;
		me[UF_SLOT_OTHER_PORT].id = 2;
		me[UF_SLOT_OTHER_PORT].present = 1;
		memcpy(me[UF_SLOT_PORT].value, (unsigned char[]){ 0, 1, 1, 1, 1, 1 }, 6);
		memcpy(me[UF_SLOT_OTHER_PORT].value, (unsigned char[]){ 0, 1, 2, 5, 0, 8 }, 6);
		me[UF_SLOT_FILTER].present = 1;
		me[UF_SLOT_FILTER].id = 2;
		for (i = 0; i < 26; i++)
			f[i] = rnd(3) ? rnd(256) : 0;
		f[24] = rnd(4) ? rnd(0x22) : rnd(256);
		f[25] = rnd(6) ? rnd(13) : rnd(256);
		if (uf_me_refused(&p, &b, &me[UF_SLOT_FILTER]))
			continue;
		assert(f[25] <= 12 && !uf_bridge_derive(&p, &b, &path));
		if (path.handoff != UF_HANDOFF_EXACT)
			continue;
		assert(uf_vlans_valid(&path.grant));
		for (i = 0; i < path.grant.count; i++) {
			for (id = 0; id < f[25] && (((f[2 * id] & 15) << 8) | f[2 * id + 1]) != path.grant.vid[i]; id++)
				;
			assert(id < f[25]);
		}
		hits += path.grant.count;
	}
	assert(hits > rounds / 4);
	return hits;
}

/* Descriptors, tags and lengths that the hardware hands over with a frame,
 * and the delays and headers that come from the OLT. */
static void fuzz_edges(void)
{
	unsigned int n, i;

	for (n = 0; n < 200000; n++) {
		unsigned int sid = rnd(130), len = rnd(4) ? 48 + 4 * rnd(2) : rnd(2100), ext = rnd(2), ok;
		struct uf_gmac_rx d = { 0x30000000U | len, 0x80000000U | UF_OMCC_REASON << 21,
					sid << 22 | UF_PON_PORT << 16 };
		unsigned char f[96] = { 0 };
		const struct uf_service_vlans v = { .native = rnd(2), .count = 2, .vid = { 5, 600 } };

		if (rnd(2))
			((unsigned int *[]){ &d.opts1, &d.opts2, &d.opts3 })[rnd(3)][0] ^= 1U << rnd(32);
		ok = sid < 128 && (d.opts1 & 0xb9200000U) == 0x30000000U && (d.opts1 & 0x3fff) == len &&
		     (ext ? len >= 14 && len <= 1984 : len == 48 || len == 52) &&
		     (d.opts2 & 0xffe10000U) == (0x80000000U | UF_OMCC_REASON << 21) &&
		     (d.opts3 >> 16 & 15) == 5 && (d.opts3 >> 22 & 127) == sid;
		assert((!uf_gmac_mgmt_rx_size(&d, UF_OMCC_REASON, sid, len, ext)) == ok);

		len = rnd(4) ? 14 + rnd(60) : rnd(96);
		for (i = 0; i < sizeof(f); i++)
			f[i] = rnd(256);
		f[3] = rnd(2) ? 11 : 10;
		uf_put16(f + 8, len >= 18 && rnd(2) ? len - 18 : rnd(100));
		i = uf_omci_received(flush_copy(f, len), len);
		assert(i == len || i == len - 4);
		assert(i == len || (f[3] == 11 && len >= 14 ? i == 14U + uf_be16(f + 8) : i == 48));

		/* pon0 to the PON: only a VLAN of the grant, only one tag. */
		len = 60 + rnd(36);
		if (sid < 128)
			assert(!uf_tag_tx(f + 12, sid));
		uf_put16(f + 20, rnd(4) ? 0x8100 : rnd(2) ? 0x0800 : 0x88a8);
		uf_put16(f + 22, rnd(8) << 13 | (rnd(3) ? 600 : rnd(2) ? 0 : rnd(4096)));
		uf_put16(f + 24, rnd(8) ? 0x0800 : 0x8100);
		if (!rnd(4))
			f[12 + rnd(8)] ^= 1U << rnd(8);
		i = uf_be16(f + 20) == 0x8100 ? uf_be16(f + 22) & 4095 : 0;
		if (!uf_gmac_data_frame(flush_copy(f, len), len, sid, &v)) {
			unsigned int inside = uf_be16(f + (uf_be16(f + 20) == 0x8100 ? 24 : 20));

			assert(sid < 128 && len >= 68 && f[12] == 0x88 && f[13] == 0x99 && f[14] == 4 &&
			       f[15] == 32 && f[19] == sid);
			assert((i ? i == 5 || i == 600 : v.native) && inside != 0x8100 && inside != 0x88a8);
		}
		if (!uf_tag_rx(flush_copy(f + 12, 8), sid))
			assert(f[12] == 0x88 && f[13] == 0x99 && f[14] == 4 && (f[17] & 15) == 5 &&
			       ((f[16] & 31U) << 2 | f[17] >> 6) == sid && (f[15] == 202 || f[15] == 204));
	}
	for (n = 0; n < 100000; n++) {
		struct uf_activation a = { .phase = UF_SERIAL + rnd(3), .pre_delay = rnd(0x10000),
			.eqd_bits = rnd(2) ? rnd(155520 * 8) : rnd(0x10000) * 65536U + rnd(0x10000),
			.extended = rnd(2), .preamble_before = rnd(256), .preamble_after = rnd(256) };
		struct uf_mac_burst h;
		unsigned long long bits;
		unsigned int word = 77;
		int err;

		for (i = 0; i < 7; i++)
			a.overhead[i] = rnd(256);
		err = uf_mac_header(&a, &h);
		if (err) {
			const struct uf_mac_burst empty = {0};

			assert(err == -ERANGE && !memcmp(&h, &empty, sizeof(h)));
		} else {
			unsigned int prefix = a.overhead[0] + a.overhead[1] + a.overhead[2];
			unsigned int extra = a.phase == UF_OPERATION ? a.preamble_after : a.preamble_before;

			i = h.setup & 255;
			assert(h.bytes >= 4 && h.bytes <= 12 && h.setup < 0x1000 &&
			       h.setup >> 8 == h.bytes - 4 && i >= h.bytes && i <= 128);
			assert(a.extended ? 8 * (i - 3) == prefix + 8 * extra : i == 12 && prefix <= 72);
			assert(!memcmp(h.byte + h.bytes - 3, a.overhead + 4, 3));
		}
		err = uf_mac_delay(&a, &word);
		bits = (a.phase == UF_OPERATION ? a.eqd_bits : a.pre_delay * 256ULL) + 37120;
		assert((!err) == (bits < 8 * 155520ULL));
		assert(err ? word == 77 : (word >> 24) * 155520ULL + (word & 0xffffff) == bits &&
					  (word & 0xffffff) < 155520);
	}
}

/* PLOAM grants only refresh bindings made explicitly by the OLT. */
static void test_binding(void)
{
	struct uf_mib_profile profile = { .tconts = UF_TCONT_LIMIT };
	struct uf_assignments set = { .count = UF_TCONT_LIMIT };
	struct uf_links links = {};
	unsigned int i;

	for (i = 0; i < set.count; i++)
		set.order[i] = UF_FIRST_EXTRA + i;
	set.extra[0] = (1U << set.count) - 1;
	links.tcont[1].chosen = 1;
	links.tcont[1].alloc = UF_FIRST_EXTRA + set.count;
	links.tcont[set.count - 1].chosen = 1;
	links.tcont[set.count - 1].alloc = set.order[0];
	uf_links_bind(&profile, &set, 42, &links);
	assert(!links.tcont[1].assigned && links.tcont[1].alloc == UF_FIRST_EXTRA + set.count);
	assert(!links.tcont[0].assigned);
	for (i = 2; i < set.count - 1; i++)
		assert(!links.tcont[i].assigned && !links.tcont[i].alloc);
	assert(links.tcont[i].assigned && links.tcont[i].alloc == set.order[0]);
}

int main(void)
{
	unsigned int acted = 0, ignored = 0, mode, sizes = 0, own, rows, filters;

	test_binding();
	collect();
	state = 0x2f6e2b1;
	own = fuzz_activation(200000);
	for (mode = 0; mode < 3; mode++)
		fuzz_line(mode ? 60000 : 120000, mode, &acted, &ignored);
	fuzz_full();
	for (mode = 0; mode < 2; mode++) {
		provisioned(&line, mode);
		sizes += fuzz_sizes(&line);
	}
	rows = fuzz_rows(150000);
	filters = fuzz_filters(60000);
	fuzz_edges();
	fuzz_optics(60000);
	fuzz_tables(60000);
	assert(tally.answered > 20000 && tally.damaged > 20000 && tally.refused > 5000 && tally.changed > 100);
	printf("Fuzz corpus: %u PLOAM messages and %u OMCI frames of the other tests\n", ploams, samples);
	printf("Fuzz PLOAM: %u activation steps, %u messages taken, %u ignored without a trace, %u sessions lost\n",
	       own, acted, ignored, tally.resets);
	printf("Fuzz OMCI: %u frames, %u sizes, %u damaged, %u answered, %u refused, %u path changes\n",
	       tally.sent, sizes, tally.damaged, tally.answered, tally.refused, tally.changed);
	printf("Fuzz VLAN: %u granted tags explained by the rows, %u by the filters\n", rows, filters);
	return 0;
}
