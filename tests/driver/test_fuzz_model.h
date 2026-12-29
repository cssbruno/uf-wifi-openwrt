/* SPDX-License-Identifier: GPL-2.0-only */
/* The ONU of the standards, against which the fuzz tests compare the driver. */
#ifndef UF_TEST_FUZZ_H
#define UF_TEST_FUZZ_H

#include <stdint.h>
#include <string.h>
#include "rtl9607c_ploam.h"

#define ROWS(a) (sizeof(a) / sizeof((a)[0]))

/* PLOAM of the other tests, collected by test_fuzz.c. */
extern struct uf_ploam_words ploam[1024];
extern unsigned int ploams;

/* The driver's MAC and its tables, in test_fuzz_line.c. */
void fuzz_optics(unsigned int rounds);
void fuzz_tables(unsigned int rounds);

static uint32_t state;
static unsigned int rnd(unsigned int n)
{
	state ^= state << 13;
	state ^= state >> 17;
	state ^= state << 5;
	return state % n;
}

static const struct uf_onu_serial identity = { { 'L','a','b','S',1,0xab,0,255 }, 1 };

/* What G.984.3 says an ONU knows. Nothing here comes from the driver. */
struct onu {
	unsigned int phase, id, eqd, asked, fresh, extended, before, after, power, delay;
	unsigned char head[7];
	unsigned int configured, omcc, staged, armed, frame, interval, allocs;
	unsigned char alloc[4096], stated[4096], secret[4096];
};

/* Everything a message can cause outside the parser. */
struct effects {
	unsigned int template, acks, passwords, keys, loads, arms, sent, watches, decrypts, maps;
};

/* G.984.3 clause 9.2.3 and the state table of clause 10. Return one if this
 * ONU has to act on the message. `want` gets the effects it may have. */
static int onu_takes(struct onu *o, const unsigned char *m, unsigned int granted, unsigned int now,
		     unsigned int lom, struct effects *want)
{
	int mine = m[0] == o->id && o->id != 255, all = m[0] == 255;
	int serial = !memcmp(m + 3, identity.bytes, 8);
	unsigned int port, frame;

#define AHEAD(f) (((f) - now) & 0x3fffffff && !((((f) - now) & 0x3fffffff) >> 29))
	switch (m[1]) {
	case 1:
		if (o->phase != UF_STANDBY || !all || (m[9] & 3) == 3)
			return 0;
		memcpy(o->head, m + 2, 7);
		o->power = 2 - (m[9] & 3);
		o->delay = m[9] & 32 ? m[10] * 256U + m[11] : 0;
		o->phase = UF_SERIAL;
		o->asked = o->fresh = 0;
		want->template++;
		return 1;
	case 20:
		if (o->phase != UF_SERIAL || !all || (o->asked && !o->fresh))
			return 0;
		o->fresh = 0;
		o->extended = 1;
		o->before = m[2];
		o->after = m[3];
		return 1;
	case 3:
		if (o->phase != UF_SERIAL || !all || !serial || m[2] > 253 || !granted)
			return 0;
		o->id = m[2];
		o->phase = UF_RANGING;
		return 1;
	case 4:
		if ((o->phase != UF_OPERATION && (o->phase != UF_RANGING || !granted)) || !mine || m[2])
			return 0;
		o->eqd = (unsigned int)m[3] << 24 | m[4] << 16 | m[5] << 8 | m[6];
		o->phase = UF_OPERATION;
		return 1;
	case 5:
		if ((o->phase != UF_RANGING && o->phase != UF_OPERATION && o->phase != UF_POPUP) ||
		    (!mine && !all))
			return 0;
		memset(o, 0, sizeof(*o));
		o->id = 255;
		o->phase = UF_STANDBY;
		return 1;
	case 6:
		if (!all || (m[2] == 255 ? !serial || o->phase == UF_STOP || o->phase == UF_INITIAL :
			     (m[2] != 15 && (m[2] || !serial)) || o->phase != UF_STOP))
			return 0;
		memset(o, 0, sizeof(*o));
		o->id = 255;
		o->phase = m[2] == 255 ? UF_STOP : UF_STANDBY;
		return 1;
	case 12:
		if (o->phase != UF_POPUP || (!mine && !all))
			return 0;
		if (all)
			o->eqd = 0;
		o->phase = all ? UF_RANGING : UF_OPERATION;
		return 1;
	}
	if (o->phase != UF_OPERATION || (!mine && !(all && (m[1] == 18 || m[1] == 19))))
		return 0;
	switch (m[1]) {
	case 8:
		port = m[3] * 16 + m[4] / 16;
		if (m[2] % 4 < 2 || m[4] % 16)
			return 0;
		want->decrypts += o->configured && port == o->omcc &&
				  (!o->stated[port] || o->secret[port] != m[2] % 2);
		o->stated[port] = 1;
		o->secret[port] = m[2] % 2;
		want->sent++;
		return 1;
	case 9:
		want->passwords++;
		return 1;
	case 10:
		port = m[2] * 16 + m[3] / 16;
		if (m[3] % 16 || (port < 256 && port != o->id) || (m[4] != 1 && m[4] != 255))
			return 0;
		if (port >= 256)
			o->alloc[port] = m[4] == 1;
		want->acks++;
		return 1;
	case 13:
		o->staged = 1;
		o->armed = 0;
		want->keys++;
		want->loads++;
		want->sent++;
		return 1;
	case 14:
		port = m[3] * 16 + m[4] / 16;
		if (m[4] % 16 || m[2] > 1)
			return 0;
		if (m[2] || (o->configured && o->omcc == port)) {
			o->configured = m[2];
			o->omcc = m[2] ? port : 0;
		}
		want->acks++;
		return 1;
	case 18:
		frame = (unsigned int)m[2] << 24 | m[3] << 16 | m[4] << 8 | m[5];
		want->watches += frame != o->interval;
		o->interval = frame;
		want->sent++;
		return 1;
	case 19:
		frame = (m[2] & 0x3fU) << 24 | m[3] << 16 | m[4] << 8 | m[5];
		if (!o->staged || lom)
			return 0;
		if (!o->armed || frame != o->frame) {
			if ((o->armed && !AHEAD(o->frame)) || !AHEAD(frame))
				return 0;
			o->armed = 1;
			o->frame = frame;
			want->arms++;
		}
		want->sent++;
		return 1;
	}
	return 0;
#undef AHEAD
}

static const unsigned int kinds[] = { 1, 3, 4, 5, 6, 8, 9, 10, 12, 13, 14, 18, 19, 20 };

/* A message that has a chance in this state, a mutated one, or noise. */
static void forge(const struct onu *o, unsigned int now, unsigned char *m)
{
	static const unsigned int progress[] = { 0, 1, 1, 3, 4, 10, 12, 6 };
	unsigned int i, source = rnd(16), value;

	for (i = 0; i < 12; i++)
		m[i] = rnd(4) ? 0 : rnd(256);
	if (source < 5) {
		const struct uf_ploam_words *w = &ploam[rnd(ploams)];

		for (i = 0; i < 12; i++)
			m[i] = w->data[i / 2] >> (i % 2 ? 0 : 8);
		if (m[0] == 42 && rnd(8))
			m[0] = o->id;
	} else if (source < 15) {
		m[1] = rnd(3) ? kinds[rnd(ROWS(kinds))] : progress[o->phase];
		/* Nothing would be left to test after each of these. */
		if ((m[1] == 5 || m[1] == 6) && o->phase != UF_STOP && rnd(12))
			m[1] = 10;
		m[0] = rnd(8) ? m[1] == 1 || m[1] == 3 || m[1] == 6 || m[1] == 20 ? 255 : o->id :
				rnd(2) ? 255 : rnd(256);
		value = rnd(4) ? 0x100 + rnd(8) : rnd(4096);
		switch (m[1]) {
		case 3: case 6:
			memcpy(m + 3, identity.bytes, 8);
			if (!rnd(8))
				m[3 + rnd(8)] ^= 1U << rnd(8);
			m[2] = m[1] == 6 ? (const unsigned char[]){ 0, 15, 255, 1 }[rnd(4)] : rnd(8) ? rnd(254) : rnd(256);
			break;
		case 4:
			m[2] = !rnd(16);
			break;
		case 10:
			m[2] = value >> 4;
			m[3] = value << 4 | !rnd(16);
			m[4] = rnd(3) ? 1 : rnd(4) ? 255 : rnd(256);
			break;
		case 8: case 14:
			m[2] = rnd(8) ? (m[1] == 8 ? 2 + rnd(2) : 1) : rnd(256);
			m[3] = value >> 4;
			m[4] = value << 4 | !rnd(16);
			break;
		case 19:
			value = (now + (rnd(3) ? rnd(3000) : rnd(1U << 30)) - 500) & 0x3fffffff;
			if (o->armed && !rnd(3))
				value = o->frame;
			m[2] = value >> 24 | rnd(4) << 6;
			m[3] = value >> 16;
			m[4] = value >> 8;
			m[5] = value;
			break;
		}
	} else {
		for (i = 0; i < 12; i++)
			m[i] = rnd(256);
	}
	if (!rnd(6))
		m[rnd(12)] ^= 1U << rnd(8);
}
#endif
