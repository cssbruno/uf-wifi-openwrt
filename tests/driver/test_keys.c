// SPDX-License-Identifier: GPL-2.0-only
/* Key exchange and repeated messages, G.984.3 9.2.3.13, 9.2.3.19 and 12. */
#include <assert.h>
#include <stdio.h>
#include "rtl9607c_channel.h"

struct engine {
	unsigned int frame, frame_step, sw, time, ind, data, slot[2][8];
	unsigned int log[64], n, reads, fail_read, fail_write, stuck, sticky_time;
};

static int engine_read(void *ctx, unsigned int reg, unsigned int *v)
{
	struct engine *e = ctx;

	if (++e->reads == e->fail_read)
		return -EIO;
	switch (reg) {
	case UF_SUPERFRAME: *v = e->frame; e->frame += e->frame_step; break;
	case UF_AES_SWITCH_TIME: *v = e->sticky_time ? e->sticky_time : e->time; break;
	case UF_AES_WORD_IND: *v = e->ind | (e->ind & UF_AES_REQUEST && !e->stuck ? UF_AES_DONE : 0); break;
	default: assert(0);
	}
	return 0;
}

static int engine_write(void *ctx, unsigned int reg, unsigned int v)
{
	struct engine *e = ctx;

	if (e->n + 1 == e->fail_write)
		return -EIO;
	assert(e->n < 64);
	e->log[e->n++] = reg << 16 | v;
	switch (reg) {
	case UF_AES_SWITCH: e->sw = v; break;
	case UF_AES_SWITCH_TIME: e->time = v; e->n--; break; /* 30 bits. Checked apart. */
	case UF_AES_WORD_DATA: assert(v <= 0xffff); e->data = v; break;
	case UF_AES_WORD_IND:
		e->ind = v;
		if (v & UF_AES_REQUEST) {
			assert(e->sw & UF_AES_REQUEST);
			e->slot[!!(e->sw & 0x4000)][v & 7] = e->data;
		}
		break;
	default: assert(0);
	}
	return 0;
}

static void test_engine(void)
{
	static const unsigned char key[16] = { 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 255 };
	struct engine e = { .frame = 1000, .time = 1234 };
	unsigned int i, writes, reads;

	assert(!uf_key_engine_load(&e, engine_read, engine_write, key));
	/* A time given for the previous key can no longer match. */
	assert(e.time == 999 && e.n == 2 + 3*8);
	assert(e.log[0] == (0x3010u << 16) && e.log[1] == (0x3010u << 16 | 0x8000));
	for (i = 0; i < 8; i++) {
		assert(e.log[2+3*i] == (0x3024u << 16 | (unsigned int)(key[2*i] << 8 | key[2*i+1])));
		assert(e.log[3+3*i] == (0x3020u << 16 | i));
		assert(e.log[4+3*i] == (0x3020u << 16 | 0x8000 | i));
		assert(e.slot[0][i] == (unsigned int)(key[2*i] << 8 | key[2*i+1]) && !e.slot[1][i]);
	}
	writes = e.n;
	reads = e.reads;
	e = (struct engine){ .frame = 0 };
	assert(!uf_key_engine_load(&e, engine_read, engine_write, key) && e.time == UF_FRAME_MASK);
	for (i = 1; i <= reads; i++) {
		e = (struct engine){ .fail_read = i };
		assert(uf_key_engine_load(&e, engine_read, engine_write, key) == -EIO);
	}
	for (i = 1; i <= writes; i++) {
		e = (struct engine){ .fail_write = i };
		assert(uf_key_engine_load(&e, engine_read, engine_write, key) == -EIO);
	}
	e = (struct engine){ .stuck = 1 };
	assert(uf_key_engine_load(&e, engine_read, engine_write, key) == -ETIMEDOUT);
	assert(e.n == 5 && e.reads == UF_AES_POLLS + 2);

	e = (struct engine){ .frame = UF_FRAME_MASK };
	assert(!uf_key_engine_arm(&e, engine_read, engine_write, 5) && e.time == 5);
	assert(uf_key_engine_arm(&e, engine_read, engine_write, UF_FRAME_MASK) == -ETIMEDOUT);
	assert(uf_key_engine_arm(&e, engine_read, engine_write, UF_FRAME_MASK - 1) == -ETIMEDOUT);
	assert(uf_key_engine_arm(&e, engine_read, engine_write, UF_FRAME_MASK + 1) == -EINVAL);
	e.sticky_time = 6;
	assert(uf_key_engine_arm(&e, engine_read, engine_write, 7) == -EIO);
	puts("AES key engine, slot selection, discarded switch time, wrap and bus faults passed");
}

struct bench {
	struct uf_channel ch;
	struct uf_activation a;
	const unsigned int *message;
	unsigned int frame, rx, low, configured, prepared, next, fault;
	unsigned int generated, loads, arms, armed_frame, sent, copies, count, crowded;
	struct uf_ploam_words msg[UF_KEY_FRAGMENTS];
	unsigned char key[UF_KEY_SIZE];
	unsigned long long clock;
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
	case UF_SUPERFRAME: *v = b->frame; break;
	default:
		*v = reg >= UF_RX_DATA(0) && reg <= UF_RX_DATA(5) ? b->message[(reg - UF_RX_DATA(0)) / 4] : 0;
	}
	return 0;
}

static unsigned long long now(void *ctx)
{
	return ((struct bench *)ctx)->clock;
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
	assert(epoch == 11 && sn->payload.data[0] == 0xff01);
	((struct bench *)ctx)->prepared++;
	return 0;
}

static int configure(void *ctx, unsigned long long epoch, const struct uf_change *c)
{
	assert(epoch == 11 && c->ack.data[0] == 0x2a09);
	((struct bench *)ctx)->configured++;
	return 0;
}

static int generate(void *ctx, unsigned char key[UF_KEY_SIZE])
{
	struct bench *b = ctx;
	unsigned int i;

	if (b->fault == 1)
		return -EAGAIN;
	b->generated++;
	for (i = 0; i < UF_KEY_SIZE; i++)
		b->key[i] = key[i] = 16 * b->generated + i;
	return 0;
}

static int load(void *ctx, unsigned long long epoch, const unsigned char key[UF_KEY_SIZE])
{
	struct bench *b = ctx;

	/* The old key is no longer announced and the new one not yet. */
	assert(epoch == 11 && !b->ch.key.staged && !b->ch.key.armed);
	assert(!memcmp(key, b->key, UF_KEY_SIZE) && b->loads == b->sent);
	b->loads++;
	return b->fault == 2 ? -ETIMEDOUT : 0;
}

static int arm(void *ctx, unsigned long long epoch, unsigned int frame)
{
	struct bench *b = ctx;

	assert(epoch == 11 && b->ch.key.staged);
	b->arms++;
	b->armed_frame = frame;
	return b->fault == 3 ? -EIO : 0;
}

static int send(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
		unsigned int count, unsigned int copies)
{
	struct bench *b = ctx;

	assert(epoch == 11 && count <= UF_KEY_FRAGMENTS);
	memcpy(b->msg, msg, count * sizeof(*msg));
	b->count = count;
	b->copies = copies;
	b->sent += count == UF_KEY_FRAGMENTS;
	return b->fault == 4 || (b->fault == 5 && count == 1) ? -ENOSPC : 0;
}

static int room(void *ctx, unsigned long long epoch)
{
	assert(epoch == 11);
	return ((struct bench *)ctx)->crowded ? -ENOSPC : 0;
}

static void begin(struct bench *b)
{
	static const struct uf_onu_serial sn = { { 'L','a','b','S',1,0xab,0,255 }, 1 };

	*b = (struct bench){ .clock = 1000, .frame = 100 };
	b->ch = (struct uf_channel){ .ctx = b, .automatic = 1, .read = read_word, .now = now,
		.dequeue = dequeue, .prepare = prepare, .configure = configure,
		.keys = { generate, load, arm, send } };
	b->a = (struct uf_activation){ .phase = UF_STANDBY, .id = UF_UNASSIGNED };
	assert(!uf_channel_begin(&b->ch, &b->a, &sn, 11));
}

static void operate(struct bench *b)
{
	begin(b);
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
	assert(b->ch.fault || b->rx == rx + 1);
	return err;
}

static void test_exchange(void)
{
	static const unsigned int request[6] = { 0x2a0d }, others[2][6] = { { 0x2b0d }, { 0xff0d } };
	unsigned int at[6] = { 0xff13, 0xc000, 0x00c8 }, fault, i;
	struct bench b;

	operate(&b);
	for (i = 0; i < 2; i++)
		assert(take(&b, others[i]) == -ENOENT && !b.generated);
	/* A switch time without a key, at any frame. */
	assert(take(&b, at) == -EAGAIN && !b.arms && !b.ch.fault);
	assert(!take(&b, request) && b.count == 2 && b.copies == 3 && b.loads == 1);
	assert(b.msg[0].data[0] == 0x2a05 && b.msg[0].data[1] == 0x0100 && b.msg[0].data[2] == 0x1011 &&
	       b.msg[0].data[5] == 0x1617);
	assert(b.msg[1].data[0] == 0x2a05 && b.msg[1].data[1] == 0x0101 && b.msg[1].data[2] == 0x1819 &&
	       b.msg[1].data[5] == 0x1e1f);
	assert(b.ch.key.staged && !b.ch.key.armed && b.ch.operational && !b.ch.revision);
	/* Three copies: one switch, three acknowledgments. Reserved bits ignored. */
	for (i = 0; i < 3; i++) {
		assert(!take(&b, at) && b.arms == 1 && b.armed_frame == 200 && b.count == 1 && b.copies == 1);
		assert(b.msg[0].data[0] == 0x2a09 && b.msg[0].data[1] == 0x13ff && b.msg[0].data[2] == 0x13c0 &&
		       b.msg[0].data[3] == 0 && b.msg[0].data[4] == 0xc800 && !b.msg[0].data[5]);
	}
	at[0] = 0x2b13;
	assert(take(&b, at) == -ENOENT && b.arms == 1);
	/* The OLT can move a switch that has not happened. */
	at[0] = 0x2a13;
	at[2] = 0x00c9;
	assert(!take(&b, at) && b.arms == 2 && b.armed_frame == 201);
	/* A late copy is still acknowledged. A new time needs a new key. */
	b.frame = 201;
	assert(!take(&b, at) && b.arms == 2);
	at[2] = 0x0200;
	assert(take(&b, at) == -EAGAIN && b.arms == 2 && !b.ch.fault);
	assert(!take(&b, request) && b.msg[0].data[1] == 0x0200 && b.msg[0].data[2] == 0x2021);
	at[2] = 0x00c9; /* The previous time, now in the past. */
	assert(take(&b, at) == -EAGAIN && b.arms == 2 && !b.ch.fault);
	at[2] = 0x0200;
	assert(!take(&b, at) && b.arms == 3 && b.armed_frame == 512);
	/* Leaving O5 forgets the exchange. */
	{
		static const unsigned int deactivate[6] = { 0x2a05 };

		assert(!take(&b, deactivate) && b.a.phase == UF_STANDBY);
		assert(!b.ch.key.staged && !b.ch.key.armed);
	}
	for (fault = 1; fault <= 4; fault++) {
		operate(&b);
		if (fault == 3)
			assert(!take(&b, request));
		b.fault = fault;
		at[2] = 0x00c8;
		i = b.sent;
		/* Without room for the second half the OLT asks again. */
		assert(take(&b, fault == 3 ? at : request) < 0 && b.ch.fault == (fault == 2 || fault == 3));
		assert(fault == 4 || b.sent == i);
		assert(fault == 3 || !b.ch.key.staged);
	}
	operate(&b);
	b.fault = 4;
	assert(take(&b, request) == -EAGAIN && take(&b, at) == -EAGAIN && !b.arms);
	b.fault = 0;
	assert(!take(&b, request) && b.loads == 2 && b.ch.key.staged && !b.ch.fault);
	/* Without room for both fragments no key is drawn. The OLT asks again.
	 * A switch stands even if its acknowledgment does not fit. */
	operate(&b);
	b.ch.room = room;
	b.crowded = 1;
	assert(take(&b, request) == -EAGAIN && !b.generated && !b.loads && !b.sent && !b.ch.fault);
	b.crowded = 0;
	assert(!take(&b, request) && b.loads == 1 && b.ch.key.staged);
	b.fault = 5;
	at[2] = 0x00c8;
	assert(!take(&b, at) && b.arms == 1 && b.ch.key.armed && !b.ch.fault);
	b.fault = 0;
	b.count = 0;
	assert(!take(&b, at) && b.arms == 1 && b.count == 1);
	operate(&b);
	b.ch.operational = 0;
	assert(take(&b, request) == -ENOLINK && b.ch.fault && !b.generated);
	operate(&b);
	b.ch.keys = (struct uf_key_ops){ 0 };
	assert(take(&b, request) == -EOPNOTSUPP && take(&b, at) == -EOPNOTSUPP && !b.ch.fault);
	puts("Key requests, fragments, switch time, repeats, refusals and faults passed");
}

/* An activation as an OLT sends it: every message three times, among
 * broadcasts and messages for others that this state has no use for. */
static void test_repeats(void)
{
	static const unsigned int noise[][6] = {
		{ 0xff0b }, { 0xff15, 0x2041, 0x4243 }, { 0xff0f }, { 0xff12, 0, 0x1f40 }, { 0xff13, 0, 200 },
		{ 0xff06, 0x0f00 }, { 0xff06, 0x004c, 0x6162, 0x5301, 0xab00, 0xff00 }, { 0xff0c },
		{ 0xff03, 0x074c, 0x6162, 0x5301, 0xab00, 0xfe00 }, { 0x0704, 0, 0, 0x100 }, { 0xff81, 0x0f00 },
	};
	static const unsigned int steps[][6] = {
		{ 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 },
		{ 0xff14, 0x1010 },
		{ 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 },
		{ 0x2a04, 0, 0x0123, 0x4500 },
		{ 0x2a0e, 0x011a, 0xb000 },
		{ 0x2a0a, 0x1000, 0x0100 },
	};
	static const enum uf_onu_phase after[] = {
		UF_SERIAL, UF_SERIAL, UF_RANGING, UF_OPERATION, UF_OPERATION, UF_OPERATION
	};
	struct bench b;
	unsigned int s, i, copy;

	begin(&b);
	for (s = 0; s < sizeof(steps) / sizeof(*steps); s++) {
		for (i = 0; i < sizeof(noise) / sizeof(*noise); i++) {
			struct uf_activation was = b.a;
			int err = take(&b, noise[i]);

			assert(err && uf_channel_ignored(err) && !b.ch.fault);
			assert(!memcmp(&was, &b.a, sizeof(was)));
		}
		/* The request history that receive_events() derives. */
		b.ch.granted = b.a.phase;
		for (copy = 0; copy < 3; copy++) {
			int err = take(&b, steps[s]);

			assert(copy || !err);
			assert(!err || uf_channel_ignored(err));
			assert(!b.ch.fault && b.a.phase == after[s]);
			if (b.a.phase == UF_OPERATION && !b.ch.operational) {
				b.ch.operational = 1; /* commit_phase() */
				b.ch.expires = 0;
			}
			b.ch.operational |= b.a.phase == UF_OPERATION;
		}
	}
	assert(b.prepared == 1 && b.configured == 6 && b.a.id == 42 && b.a.eqd_bits == 0x12345 && b.a.extended);
	assert(!uf_channel_ignored(-EPROTO) && !uf_channel_ignored(-EIO) &&
	       !uf_channel_ignored(-ENOLINK) && !uf_channel_ignored(-ETIMEDOUT) && !uf_channel_ignored(0));
	puts("Activation with three copies of each message and unrelated broadcasts passed");
}

int main(void)
{
	test_engine();
	test_exchange();
	test_repeats();
	return 0;
}
