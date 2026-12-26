/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest-only OLT scenario. No frames, identity fields or attribute values
 * leave the guest. Drive the same simulated descriptors as the live tests. */
#include "guest_mib_values.h"

struct guest_mib_request {
	u8 fmt, op;
	u16 entity, id, arg;
};

#define BASIC_ROW(n) { 10, 0x4e, 2, 0, n }
#define EXT_ROW(n) { 11, 0x4e, 2, 0, n }
static const struct guest_mib_request guest_mib_plan[] = {
	{ 10, 0x4d, 2, 0, 0 },
	BASIC_ROW(0), BASIC_ROW(1), BASIC_ROW(2), BASIC_ROW(3), BASIC_ROW(4),
	BASIC_ROW(5), BASIC_ROW(6), BASIC_ROW(7), BASIC_ROW(8), BASIC_ROW(9),
	{ 10, 0x49, 5, 256, 0xc000 }, { 10, 0x49, 7, 0, 0xf000 },
	{ 10, 0x49, 7, 1, 0xf000 }, { 11, 0x49, 256, 0, 0xf600 },
	{ 11, 0x49, 257, 0, 0xdf00 }, { 10, 0x49, 263, 1, 0xfe00 },
	{ 10, 0x48, 262, 0x8001, 0x8000 }, { 10, 0x44, 268, 0x145, 0 },
	{ 10, 0x44, 272, 1, 0 }, { 10, 0x44, 266, 10, 0 },
	{ 11, 0x49, 266, 10, 0xf300 }, { 11, 0x49, 268, 0x145, 0xfa80 },
	{ 11, 0x49, 272, 1, 0x8000 }, { 11, 0x49, 262, 0x8001, 0xe000 },
	{ 11, 0x4d, 2, 0, 0 },
	EXT_ROW(0), EXT_ROW(1), EXT_ROW(2), EXT_ROW(3), EXT_ROW(4), EXT_ROW(5),
	EXT_ROW(6), EXT_ROW(7), EXT_ROW(8), EXT_ROW(9), EXT_ROW(10),
	{ 11, 0x46, 266, 10, 0 }, { 11, 0x46, 272, 1, 0 },
	{ 11, 0x46, 268, 0x145, 0 }, { 10, 0x4f, 2, 0, 0 },
	{ 11, 0x49, 2, 0, 0x8000 },
};
#undef BASIC_ROW
#undef EXT_ROW

struct guest_mib_seen {
	u32 length, entity, id, mask, sync, revision, rx, tx, first_us, repeat_us;
};

static struct {
	bool active, complete;
	u64 epoch;
	unsigned int changes, records, bytes;
	struct guest_mib_seen seen[ARRAY_SIZE(guest_mib_plan)];
} guest_mib;

#include "guest_descriptors.h"

/* Exact states for Set, three Creates, three Deletes and Reset. The
 * scheduler has already relinquished the live customer service. */
static int guest_mib_map(const struct uf_path *p, u64 session, unsigned int revision)
{
	static const unsigned int states[] = { 1, 3, 7, 15, 7, 3, 1, 0 };
	unsigned int step = guest_mib.changes;
	const struct uf_path bare = { .assigned = 1, .alloc = 0x5ab };
	unsigned int state = p->chosen | (p->created << 1) |
			     (p->gal_present << 2) | (p->iw_present << 3);

	if (step >= ARRAY_SIZE(states) || state != states[step] ||
	    session != guest_mib.epoch || revision != 3 + step ||
	    ctl->online || hw.published || hw.reserved ||
	    !p->assigned || p->alloc != 0x5ab ||
	    (p->created && (p->ctp != 0x145 || p->gem != 0x6bc ||
			    p->upstream != 0x8002 || p->downstream != 0x23)) ||
	    (p->gal_present && (p->gal != 1 || p->payload != 48)) ||
	    (p->iw_present && (p->iw != 10 || p->bridge != 3)) ||
	    (!state && memcmp(p, &bare, sizeof(bare))))
		return -EPROTO;
	guest_mib.changes++;
	return 0;
}

static unsigned int guest_mib_encode(const struct guest_mib_request *q, unsigned int index, u8 *m)
{
	static const u8 iw[] = { 1, 0x45, 1, 0, 3, 0, 0, 0, 1 };
	bool ext = q->fmt == 11;
	u8 *body = m + (ext ? 10 : 8);
	unsigned int len = 0, crc;

	uf_put16(m, (q->op == 0x44 ? 0x8100 : 0x100) + index);
	m[2] = q->op;
	m[3] = q->fmt;
	uf_put16(m + 4, q->entity);
	uf_put16(m + 6, q->id);
	if (q->op == 0x49 || q->op == 0x4e || q->op == 0x48) {
		uf_put16(body, q->arg);
		len = 2;
		if (q->op == 0x48) {
			uf_put16(body + 2, 0x5ab);
			len += 2;
		}
	} else if (q->op == 0x44) {
		if (q->entity == 268)
			memcpy(body, create + 8, 13);
		else if (q->entity == 272)
			uf_put16(body, 48);
		else
			memcpy(body, iw, sizeof(iw));
	}
	if (!ext) {
		uf_omci_finish(m);
		return 48;
	}
	uf_put16(m + 8, len);
	crc = uf_omci_crc_n(m, 10 + len);
	uf_put16(body + len, crc >> 16);
	uf_put16(body + len + 2, crc);
	return 14 + len;
}

static int guest_mib_exchange(const u8 *m, unsigned int len)
{
	struct uf_omcc_queues *q = &ctl->queues;
	struct guest_word_pair *sample;
	struct uf_gmac_rx meta = mgmt_rx;
	unsigned int rx = q->stats.rx, tx = q->stats.tx, kicks = guest_kicks;
	u64 cookie = management.cookie;
	const u8 *r = management.reply.bytes;
	unsigned int n;

	if (guest_desc.count >= ARRAY_SIZE(guest_desc.pair))
		return -EOVERFLOW;
	sample = guest_desc.pair + guest_desc.count;
	meta.opts1 = 0x30000000 | len;
	if (guest_wait_poll(GUEST_ARMED) || !guest_empty() || q->tx_count || q->rx_count ||
	    guest_desc_rx(sample, &meta, m, len) || guest_raise(GUEST_MGMT) ||
	    guest_wait_poll(GUEST_ARMED) || q->rx_count != 1 || q->stats.rx != rx + 1 ||
	    ctl->drain_omcc(ctl) || q->rx_count || q->tx_count != 1 ||
	    guest_kicks != kicks + 1 || management.cookie <= cookie)
		return -EPROTO;
	n = management.reply.len;
	if (n < 15 || n > sizeof(management.reply.bytes) ||
	    uf_be16(r) != uf_be16(m) || r[2] != m[2] - 0x20 || memcmp(r + 3, m + 3, 5) ||
	    (m[3] == 10 ? n != 48 || uf_be16(r + 42) != 40 : uf_be16(r + 8) != n - 14) ||
	    uf_omci_crc_n(r, n - 4) != ((u32)uf_be16(r + n - 4) << 16 | uf_be16(r + n - 2)) ||
	    guest_tx.tail != sample->tx ||
	    guest_observe_complete(management.cookie, r, n, &sample->reply) ||
	    q->stats.tx != tx + 1 || q->tx_count || !guest_empty() || guest_desc_finish(sample))
		return -EPROTO;
	return 0;
}

static int guest_mib_pair(unsigned int i, struct uf_omci_frame *saved)
{
	const struct guest_mib_request *q = guest_mib_plan + i;
	struct guest_mib_seen *s = guest_mib.seen + i;
	struct uf_channel *ch = &ctl->gtc;
	static struct uf_mib before;
	u8 m[48] = {};
	bool ext = q->fmt == 11;
	unsigned int len = guest_mib_encode(q, i, m);
	const u8 *r = management.reply.bytes + (ext ? 10 : 8);
	u64 start = ktime_get_boottime_ns(), first, last;
	unsigned int changes;

	if (guest_mib_exchange(m, len))
		return -EPROTO;
	first = ktime_get_boottime_ns();
	*saved = management.reply;
	s->length = saved->len;
	if (q->op == 0x4d) {
		if ((ext && s->length != 16) || uf_be16(r) != (ext ? 11 : 10))
			return -EPROTO;
		s->mask = uf_be16(r);
	} else if (q->op == 0x4e) {
		if (ext && (s->length < 23 || uf_be16(r) != s->length - 22))
			return -EPROTO;
		r += ext ? 2 : 0;
		s->entity = uf_be16(r);
		s->id = uf_be16(r + 2);
		s->mask = uf_be16(r + 4);
		if (!s->mask)
			return -EPROTO;
	} else if (r[0] || (q->op == 0x49 && ((ext && s->length < 22) ||
		   uf_be16(r + 1) != q->arg || (q->entity == 2 && r[7] != 0)))) {
		return -EPROTO;
	}
	if (q->op == 0x49 || q->op == 0x4e) {
		u8 expected[32];
		bool row = q->op == 0x4e;
		unsigned int offset = row ? 6 : ext ? 7 : 3;
		unsigned int n = guest_mib_expected(ctl->state.serial.bytes, ch->revision,
						row ? s->entity : q->entity, row ? s->id : q->id,
						row ? s->mask : q->arg, expected);

		if (!n || (ext ? s->length != (row ? 22 : 21) + n : offset + n > 32) ||
		    memcmp(r + offset, expected, n))
			return -EPROTO;
		guest_mib.records++;
		guest_mib.bytes += n;
	}
	memcpy(&before, &ch->mib, sizeof(before));
	s->sync = before.sync;
	s->revision = ch->revision;
	changes = guest_mib.changes;
	if (guest_mib_exchange(m, len) || management.reply.len != saved->len ||
	    memcmp(management.reply.bytes, saved->bytes, saved->len) ||
	    memcmp(&ch->mib, &before, sizeof(before)) || guest_mib.changes != changes ||
	    ch->revision != s->revision || ch->epoch != guest_mib.epoch)
		return -EPROTO;
	last = ktime_get_boottime_ns();
	if (first < start || last < first || last - start >= 60000000000ULL)
		return -EPROTO;
	s->first_us = div_u64(first - start, NSEC_PER_USEC);
	s->repeat_us = div_u64(last - first, NSEC_PER_USEC);
	s->rx = ctl->queues.stats.rx;
	s->tx = ctl->queues.stats.tx;
	return 0;
}

static int guest_mib_run(void)
{
	struct uf_omci_frame *saved;
	unsigned int i, sent = management.sent, extended = management.extended;
	int rc = 0;

	BUILD_BUG_ON(ARRAY_SIZE(guest_mib_plan) != 42);
	if (guest_mib.complete || guest_mib.changes || ctl->gtc.revision != 2 ||
	    ctl->gtc.mib.sync || ctl->gtc.path.chosen || !guest_open() || !ctl->omcc.active)
		return -EPROTO;
	guest_mib.epoch = ctl->gtc.epoch;
	if (guest_desc_start())
		return -EPROTO;
	saved = kzalloc(sizeof(*saved), GFP_KERNEL);
	if (!saved)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(guest_mib_plan); i++) {
		rc = guest_mib_pair(i, saved);
		if (rc) {
			pr_err("Guest OMCI matrix failed at request %u revision %u changes %u RX %u TX %u\n",
			       i + 1, ctl->gtc.revision, guest_mib.changes,
			       ctl->queues.stats.rx, ctl->queues.stats.tx);
			break;
		}
	}
	kfree_sensitive(saved);
	if (rc || management.sent != sent + 40 || management.extended != extended + 44 ||
	    guest_mib.changes != 8 || guest_mib.records != 32 || guest_mib.bytes != 368 ||
	    ctl->gtc.revision != 10 || ctl->gtc.mib.sync ||
	    ctl->gtc.mib.count || !ctl->gtc.operational || ctl->gtc.fault)
		return -EPROTO;
	guest_mib.complete = true;
	return 0;
}

static int guest_mib_show(char *buf, const struct kernel_param *kp)
{
	unsigned int i;
	int n;

	if (!guest_mib.complete || guest_mib.active)
		return -ENODATA;
	n = sysfs_emit(buf, "mib=v2 epoch=%llu changes=%u records=%u bytes=%u\n",
		       guest_mib.epoch, guest_mib.changes, guest_mib.records, guest_mib.bytes);
	for (i = 0; i < ARRAY_SIZE(guest_mib_plan); i++) {
		const struct guest_mib_request *p = guest_mib_plan + i;
		const struct guest_mib_seen *s = guest_mib.seen + i;

		n += sysfs_emit_at(buf, n, "me %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u %u\n",
				   i + 1, p->fmt, p->op, p->entity, p->id, p->arg, s->length,
				   s->entity, s->id, s->mask, s->sync, s->revision, s->rx, s->tx,
				   s->first_us, s->repeat_us);
	}
	return n;
}

static const struct kernel_param_ops guest_mib_ops = { .get = guest_mib_show };
module_param_cb(omci_matrix, &guest_mib_ops, NULL, 0400);
