// SPDX-License-Identifier: GPL-2.0-only
/* Port encryption, error reports and Alloc-ID order, G.984.3 9.2.3.8,
 * 9.2.3.10, 9.2.3.16, 9.2.3.18 and 9.2.4.8. */
#include <assert.h>
#include <stdio.h>
#include "rtl9607c_channel.h"

#define ENCRYPT(port)     { 0x2a08, 0x0300 | (port) >> 4, ((port) & 15) << 12 }
#define CLEAR(port)       { 0x2a08, 0x0200 | (port) >> 4, ((port) & 15) << 12 }
#define ALLOC(id)         { 0x2a0a, (id) << 4, 0x0100 }
#define WITHDRAW(id)      { 0x2a0a, (id) << 4, 0xff00 }

enum event { NONE, DECRYPT, WATCH, MAP, SEND, CONFIGURE };

struct bench {
	struct uf_channel ch;
	struct uf_activation a;
	const unsigned int *message;
	unsigned int rx, low, port, on, interval, watches, decrypts, maps, sent, applied;
	struct uf_path mapped;
	struct uf_ploam_words msg;
	enum event fail, last;
	int code;
};

static int read_word(void *ctx, unsigned int reg, unsigned int *v)
{
	struct bench *b = ctx;

	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = UF_MODE_GPON; break;
	case UF_RESET: *v = UF_RST_DONE; break;
	case UF_STATE: *v = (b->a.id << 8) | b->a.phase; break;
	case UF_UPSTREAM_ID: *v = b->a.id << 8; break;
	case UF_DS_CONFIG: *v = 0x600; break;
	case UF_DS_PLOAM: *v = 0x700; break;
	case UF_US_PLOAM: *v = 3; break;
	case UF_US_STATUS: *v = 0xa0; break;
	default:
		*v = reg >= UF_RX_DATA(0) && reg <= UF_RX_DATA(5) ? b->message[(reg - UF_RX_DATA(0)) / 4] : 0;
	}
	return 0;
}

static unsigned long long now(void *ctx)
{
	(void)ctx;
	return 1000;
}

static int dequeue(void *ctx, unsigned long long epoch, unsigned int level)
{
	struct bench *b = ctx;

	assert(epoch == 11 && level == b->low);
	b->low = !level;
	b->rx += level;
	return 0;
}

static int prepare(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn)
{
	(void)ctx, (void)epoch, (void)sn;
	return 0;
}

static int step(struct bench *b, enum event e)
{
	b->last = e;
	return b->fail == e ? b->code : 0;
}

static int configure(void *ctx, unsigned long long epoch, const struct uf_change *c)
{
	struct bench *b = ctx;

	assert(epoch == 11 && c->ack.data[0] == 0x2a09);
	b->applied++;
	b->msg = c->ack;
	return step(b, CONFIGURE);
}

static int map_path(void *ctx, unsigned long long epoch, unsigned int revision, const struct uf_path *p)
{
	struct bench *b = ctx;

	/* The old service is closed before the owner hears of a new one. */
	assert(epoch == 11 && revision == b->ch.revision && !b->ch.operational);
	b->maps++;
	b->mapped = *p;
	return step(b, MAP);
}

static int decrypt(void *ctx, unsigned long long epoch, unsigned int port, unsigned int on)
{
	struct bench *b = ctx;

	assert(epoch == 11);
	b->decrypts++;
	b->port = port;
	b->on = on;
	return step(b, DECRYPT);
}

static int watch(void *ctx, unsigned long long epoch, unsigned int interval)
{
	struct bench *b = ctx;

	assert(epoch == 11);
	b->watches++;
	b->interval = interval;
	return step(b, WATCH);
}

static int send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
		unsigned int count, unsigned int copies)
{
	struct bench *b = ctx;

	assert(epoch == 11 && count == 1 && copies == 1);
	b->sent++;
	b->msg = *msg;
	return step(b, SEND);
}

static int no_key(void *ctx, unsigned char key[UF_KEY_SIZE])
{
	(void)ctx, (void)key;
	return -EAGAIN;
}

static void begin(struct bench *b)
{
	static const struct uf_onu_serial sn = { { 'L','a','b','S',1,0xab,0,255 }, 1 };

	*b = (struct bench){0};
	b->ch = (struct uf_channel){ .ctx = b, .automatic = 1, .read = read_word, .now = now,
		.dequeue = dequeue, .prepare = prepare, .configure = configure, .map_path = map_path,
		.tcont = 0x8000, .keys = { .generate = no_key, .send = send },
		.oam_ops = { decrypt, watch, send } };
	b->a = (struct uf_activation){ .phase = UF_STANDBY, .id = UF_UNASSIGNED };
	assert(!uf_channel_begin(&b->ch, &b->a, &sn, 11));
	b->a.phase = UF_OPERATION;
	b->a.id = 42;
	b->ch.operational = 1;
}

static int take(struct bench *b, const unsigned int *message)
{
	unsigned int rx = b->rx;
	int err;

	b->message = message;
	err = uf_channel_rx(&b->ch, &b->a);
	assert(b->ch.fault || (b->rx == rx + 1 && (b->ch.operational || b->a.phase != UF_OPERATION)));
	assert(!err || b->ch.fault || uf_channel_ignored(err));
	return err;
}

static int omci(struct bench *b, unsigned int op, unsigned int entity, unsigned int id,
		const unsigned char *body, unsigned int len)
{
	unsigned char m[40] = { 0, 1, op, 10, entity >> 8, entity, id >> 8, id };

	if (len)
		memcpy(m + 8, body, len);
	return uf_channel_omci(&b->ch, &b->a, 11, b->ch.revision, b->ch.assignments.omcc, m, 40);
}

static int create(struct bench *b, unsigned int gem)
{
	const unsigned char ctp[] = { gem >> 8, gem, 0x80, 0, 3, 0, 1, 0, 0, 0, 2 };

	return omci(b, 0x44, 268, 7, ctp, sizeof(ctp));
}

static const unsigned int management[6] = { 0x2a0e, 0x0112, 0x3000 };

/* G.984.3 9.2.3.8, octet 3, including all values of the six don't-care bits.
 * Use wire values independently of the decoder and the helper macros. */
static void test_port_octet(void)
{
	struct bench b;
	unsigned int v;

	for (v = 0; v <= 255; v++) {
		const unsigned int request[6] = { 0x2a08, (v << 8) | 0x12, 0x3000 };
		const unsigned int initial[6] = ENCRYPT(0x123);
		int err;

		begin(&b);
		assert(!take(&b, management));
		if ((v % 4) < 2) {
			/* An ignored command must preserve even a live encrypted port. */
			assert(!take(&b, initial) && b.on && b.sent == 1);
			err = take(&b, request);
			assert(err == -EINVAL && b.sent == 1 && b.decrypts == 1 && b.on);
			assert(uf_port_encrypted(&b.ch.oam.ports, 0x123));
		} else {
			assert(!take(&b, request) && b.sent == 1 && b.decrypts == 1);
			assert(b.on == (v % 4 == 3) && b.port == 0x123);
			assert(b.msg.data[0] == 0x2a09 && b.msg.data[1] == 0x082a &&
			       b.msg.data[2] == (0x0800 | v) && b.msg.data[3] == 0x1230);
			assert(!take(&b, request) && b.sent == 2 && b.decrypts == 1);
		}
		assert(!b.ch.fault && b.ch.operational && b.ch.revision == 1);
		assert(b.ch.report.configs == 1 && b.ch.report.first_config == 1000);
		assert(b.ch.report.modes == (v % 4 < 2 ? 1U : 2U));
		assert(b.ch.report.ignored_modes == (v % 4 < 2));
	}
	puts("Encrypted_Port-ID: 256 octets, ignored commands preserve state, copies acknowledged");
}

static void test_encryption(void)
{
	static const unsigned int on[6] = ENCRYPT(0x555), off[6] = CLEAR(0x555), omcc[6] = ENCRYPT(0x123),
		stop[6] = { 0x2a05 };
	static const unsigned int refused[][6] = {
		{ 0x2b08, 0x0355, 0x5000 }, { 0xff08, 0x0355, 0x5000 }, /* another ONU, broadcast */
		{ 0x2a08, 0x0155, 0x5000 }, { 0x2a08, 0x0355, 0x5100 }, /* bit b, padding */
	};
	struct uf_port_security *p;
	struct bench b;
	unsigned int i, revision;

	begin(&b);
	p = &b.ch.oam.ports;
	for (i = 0; i < 4; i++)
		assert(take(&b, refused[i]) < 0 && !b.sent && !uf_port_stated(p, 0x555));
	assert(uf_port_traffic(p, 0x555, 2) == 2 && uf_port_traffic(p, 0x555, 0x12) == 0x12);
	/* Before OMCI creates the port. Every copy gets its reply. */
	for (i = 0; i < 3; i++)
		assert(!take(&b, on) && b.sent == i + 1 && !b.maps && !b.decrypts && !b.ch.revision);
	assert(b.msg.data[0] == 0x2a09 && b.msg.data[1] == 0x082a && b.msg.data[2] == 0x0803 &&
	       b.msg.data[3] == 0x5550 && !b.msg.data[4] && !b.msg.data[5]);
	assert(uf_port_traffic(p, 0x555, 2) == 0x12 && uf_port_traffic(p, 0x554, 2) == 2);
	/* The management port changes in place, without a new revision. */
	assert(!take(&b, omcc) && !b.decrypts && uf_port_traffic(p, 0x123, 4) == 0x14);
	assert(!take(&b, management) && b.ch.revision == 1);
	{
		static const unsigned int back[6] = CLEAR(0x123);

		assert(!take(&b, back) && b.decrypts == 1 && b.port == 0x123 && !b.on);
		assert(!take(&b, back) && b.decrypts == 1);
		assert(!take(&b, omcc) && b.decrypts == 2 && b.on && b.ch.revision == 1);
	}
	/* A MIB Reset after the messages must not forget them. */
	{
		static const unsigned int alloc[6] = ALLOC(256);
		const unsigned char sync = 0;

		assert(!take(&b, alloc) && !omci(&b, 0x4f, 2, 0, &sync, 0));
		assert(!create(&b, 0x555) && uf_port_traffic(p, b.ch.path.gem, 2) == 0x12);
	}
	/* On the port in use the owner has to offer the service again. */
	revision = b.ch.revision;
	b.maps = 0;
	assert(!take(&b, on) && b.ch.revision == revision && !b.maps);
	assert(!take(&b, off) && b.ch.revision == revision + 1 && b.maps == 1 && b.last == SEND);
	assert(b.mapped.gem == 0x555 && b.mapped.alloc == 256 && uf_port_traffic(p, 0x555, 0x12) == 2);
	assert(!take(&b, off) && b.maps == 1);
	/* A full reply queue costs one reply, not the session or the service. */
	b.fail = SEND;
	b.code = -ENOSPC;
	i = b.sent;
	assert(!take(&b, on) && b.sent == i + 1 && b.maps == 2 && b.ch.operational && !b.ch.fault);
	b.fail = NONE;
	/* Without a key engine only a port in the clear can be confirmed. */
	b.ch.keys = (struct uf_key_ops){0};
	i = b.sent;
	assert(!take(&b, off) && b.sent == i + 1);
	assert(take(&b, on) == -EOPNOTSUPP && b.sent == i + 1 && !uf_port_encrypted(p, 0x555));
	assert(!take(&b, stop) && b.a.phase == UF_STANDBY && !uf_port_stated(p, 0x555) &&
	       !uf_port_stated(p, 0x123));
	assert(b.ch.report.stopped == 1000 && !b.ch.report.broadcast && !b.ch.report.pending);
	assert(b.ch.report.configs == 1 && b.ch.report.allocs == 1);

	for (i = DECRYPT; i <= SEND; i++) {
		static const unsigned int alloc[6] = ALLOC(256);

		if (i == WATCH)
			continue;
		begin(&b);
		assert(!take(&b, management) && !take(&b, alloc) && !create(&b, 0x555));
		b.fail = i;
		b.code = -EIO;
		b.sent = 0;
		assert(take(&b, i == DECRYPT ? omcc : on) == -EIO && b.ch.fault && b.last == i);
		assert(b.sent == (i == SEND));
	}
	begin(&b);
	b.ch.oam_ops = (struct uf_oam_ops){0};
	assert(take(&b, on) == -EOPNOTSUPP && !b.ch.fault);
	puts("Port encryption before and after OMCI, management in place, copies, refusals and faults passed");
}

static void test_retained_port(void)
{
	static const unsigned int alloc[6] = ALLOC(256), other[6] = ALLOC(257);
	static const unsigned int on[6] = ENCRYPT(0x555), off[6] = CLEAR(0x555);
	struct bench b;
	unsigned int revision;

	begin(&b);
	assert(!take(&b, management) && !take(&b, alloc) && !create(&b, 0x555));
	b.ch.popup_revision = revision = b.ch.revision;
	assert(!take(&b, off) && b.ch.popup_revision == revision + 1);
	assert(!take(&b, off) && b.ch.popup_revision == revision + 1);
	assert(!take(&b, on) && b.ch.popup_revision == revision + 2);
	/* A different assignment ends the exception. A mode change cannot revive it. */
	assert(!take(&b, other) && !b.ch.popup_revision);
	assert(!take(&b, off) && !b.ch.popup_revision);
	b.ch.popup_revision = b.ch.revision;
	b.fail = MAP;
	b.code = -EIO;
	assert(take(&b, on) == -EIO && b.ch.fault && !b.ch.popup_revision);
}

static void test_errors(void)
{
	static const unsigned int second[6] = { 0xff12, 0, 0x1f40 }, slow[6] = { 0x2a12, 0x0102, 0x0304 },
		off[6] = { 0x2a12 }, foreign[6] = { 0x2b12, 0, 0x1f40 }, power[6] = { 0x2a10, 0x0200 };
	struct uf_ploam_words m;
	struct bench b;
	unsigned int i;

	begin(&b);
	assert(take(&b, foreign) == -ENOENT && !b.watches);
	for (i = 0; i < 3; i++)
		assert(!take(&b, second) && b.watches == 1 && b.interval == 8000 && b.sent == i + 1);
	assert(b.msg.data[0] == 0x2a09 && b.msg.data[1] == 0x12ff && b.msg.data[2] == 0x1200 &&
	       b.msg.data[3] == 0x001f && b.msg.data[4] == 0x4000);
	b.ch.oam.sequence = 9;
	assert(!take(&b, slow) && b.watches == 2 && b.interval == 0x01020304 && b.ch.oam.sequence == 9);
	assert(!take(&b, off) && b.watches == 3 && !b.interval && !b.ch.oam.interval);
	/* No reply and no change: only one laser level is calibrated. */
	i = b.sent;
	assert(take(&b, power) == -EOPNOTSUPP && b.sent == i && !b.ch.fault);
	for (i = WATCH; i <= SEND; i += SEND - WATCH) {
		begin(&b);
		b.fail = i;
		b.code = -EIO;
		assert(take(&b, second) == -EIO && b.ch.fault && b.sent == (i == SEND));
	}
	uf_remote_error(42, 0x01020304, 17, &m);
	assert(m.data[0] == 0x2a08 && m.data[1] == 0x0102 && m.data[2] == 0x0304 && m.data[3] == 0x0100 &&
	       !m.data[4] && !m.data[5]);
	puts("Error report interval, copies, stop, message layout and unchanged laser level passed");
}

static void test_order(void)
{
	static const unsigned int first[6] = ALLOC(1030), second[6] = ALLOC(1025), third[6] = ALLOC(4095),
		drop_first[6] = WITHDRAW(1030), drop_second[6] = WITHDRAW(1025), drop_third[6] = WITHDRAW(4095),
		implicit[6] = ALLOC(42), keep[6] = WITHDRAW(42);
	const unsigned char set[] = { 0x80, 0, 0x04, 0x01 }, none[] = { 0x80, 0, 0xff, 0xff };
	struct uf_path *p;
	struct bench b;
	unsigned int i, revision;

	begin(&b);
	p = &b.ch.path;
	assert(!take(&b, management));
	/* The default Alloc-ID is answered but never carries Ethernet. */
	revision = b.ch.revision;
	assert(!take(&b, implicit) && b.msg.data[2] == 0x0a02 && b.msg.data[3] == 0xa001);
	assert(!take(&b, keep) && b.msg.data[3] == 0xa0ff && b.ch.revision == revision);
	assert(uf_allocated(&b.ch.assignments, 42, 42) && !p->assigned);
	assert(!create(&b, 0x555) && b.maps == 1 && !uf_path_ready(&b.ch.assignments, 42, p));
	/* A later assignment opens a port that is already there. */
	assert(!take(&b, first) && b.maps == 2 && b.mapped.alloc == 1030 && !p->chosen);
	assert(uf_path_ready(&b.ch.assignments, 42, p));
	for (i = 0; i < 2; i++)
		assert(!take(&b, second) && !take(&b, third) && b.maps == 2 && p->alloc == 1030);
	assert(b.ch.assignments.count == 3);
	/* The OLT's own choice wins, survives new assignments and can be none. */
	assert(!omci(&b, 0x48, 262, 0x8000, set, 4) && p->chosen && p->alloc == 1025 && b.maps == 3);
	assert(!take(&b, drop_first) && p->alloc == 1025 && b.maps == 3 && b.ch.assignments.count == 2);
	assert(!take(&b, first) && p->alloc == 1025);
	assert(!omci(&b, 0x48, 262, 0x8000, none, 4) && !p->assigned && p->chosen);
	assert(!uf_path_ready(&b.ch.assignments, 42, p));
	assert(!omci(&b, 0x4f, 2, 0, NULL, 0) && !p->chosen && p->alloc == 1025);
	/* Withdrawing the one in use drops the service. The next takes over. */
	assert(!create(&b, 0x555) && uf_path_ready(&b.ch.assignments, 42, p));
	assert(!take(&b, drop_second) && !p->created && p->assigned && p->alloc == 4095);
	assert(!take(&b, drop_third) && p->alloc == 1030 && !take(&b, drop_first) && !p->assigned);
	assert(!b.ch.assignments.count && !b.ch.assignments.order[0]);
	/* The order list is as long as the MAC's T-CONT table. */
	for (i = 0; i < 40; i++) {
		unsigned int m[6] = ALLOC(256 + i);

		assert(!take(&b, m) && b.ch.assignments.count == (i < 32 ? i + 1 : 32));
	}
	for (i = 0; i < 40; i++) {
		unsigned int m[6] = WITHDRAW(295 - i);

		assert(!take(&b, m) && !uf_allocated(&b.ch.assignments, 42, 295 - i));
	}
	assert(!b.ch.assignments.count && !p->assigned);
	begin(&b);
	assert(!take(&b, management) && !create(&b, 0x555));
	b.fail = MAP;
	b.code = -EIO;
	assert(take(&b, first) == -EIO && b.ch.fault && !p->assigned);
	puts("Default Alloc-ID, assignment order, OLT choice, withdrawal and full list passed");
}

int main(void)
{
	test_port_octet();
	test_encryption();
	test_retained_port();
	test_errors();
	test_order();
	return 0;
}
