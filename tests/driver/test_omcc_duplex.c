// SPDX-License-Identifier: GPL-2.0-only
/* An O5 management allocation with the switch, clocks and IRQs in memory.
 * Use the driver's queue operations, actual channel parser and TX checks. */
#undef NDEBUG
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_data.h"
#include "rtl9607c_plan.h"
#include "test_pm_source.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uint32_t dma_addr_t;
typedef bool spinlock_t;
struct delayed_work { bool pending; };
#define BIT(i) (1U << (i))
#define U32_MAX UINT32_MAX
#define U64_MAX UINT64_MAX
#define NSEC_PER_MSEC 1000000ULL
#define lower_32_bits(v) ((u32)(v))
#define READ_ONCE(v) (v)
#define WRITE_ONCE(v, x) ((v) = (x))
#define dma_rmb() ((void)0)
#define dma_wmb() ((void)0)
#define DECLARE_BITMAP(name, size) bool name[size]
#define bitmap_zero(a, size) memset(a, 0, size)
#define __set_bit(i, a) ((a)[i] = true)
#define __test_and_clear_bit(i, a) ((a)[i] && ((a)[i] = false, true))
#define lockdep_assert_held(p) assert(*(p))
#define spin_lock_irqsave(p, f) do { assert(!*(p)); *(p) = true; (f) = 1; } while (0)
#define spin_unlock_irqrestore(p, f) do { assert(*(p) && (f)); *(p) = false; } while (0)
#define ASSERT_RTNL() ((void)0)
#define container_of(p, t, m) ((t *)((char *)(p) - offsetof(t, m)))
#define memzero_explicit(p, size) memset(p, 0, size)
#define schedule_delayed_work(w, d) ((w)->pending = true)
#define cancel_delayed_work(w) ((w)->pending = false)
#define kfree_sensitive free
#define kmalloc(n, g) malloc(n)
#define kmemdup(p, n, g) memcpy(malloc(n), p, n)
#include "duplex_types.h"

struct uf_omcc {
	struct uf_gmac_omcc_rx *rx;
	struct { unsigned int sid, rx_reason, rx_timeout_ms, completion_timeout_ms; void *tx_dev; } ops;
	struct { u64 epoch; u32 gem; } service;
	bool active;
};
struct uf_controller {
	struct uf_channel gtc;
	struct uf_activation state;
	struct uf_omcc omcc;
	struct uf_omcc_queues queues;
	struct {
		bool running, trip_latched;
		enum uf_trip last_trip;
		unsigned int trips, trip_phase, to1_expired, irq_faults;
	} io;
	struct { u64 epoch; unsigned int revision, generation; } stream;
	struct { bool pon; } net;
	void (*revised)(void *);
	int (*receive_omcc)(struct uf_controller *, unsigned long long, unsigned int, unsigned int,
			    unsigned int, const unsigned char *, size_t);
};
static struct uf_controller ctl;
static struct uf_gmac_omcc_rx ring;
static struct uf_gmac_rx_desc desc[8];
static u8 data[8 * 2048];
static u64 clock_ns;
static bool expired;
static bool reject_notice, immediate_notice;
static unsigned int posted, reject_cookie, revisions, expirations;
static const u8 *expected;
static const u8 *reply_to;
static const u8 *provision_request;
static u8 provision_reply[UF_OMCI_SIZE];
static const u8 request[48] = { 0,1,0x49,10,0,2,0,0,0x80, [43]=40,0x86,0xd7,0xd0,0xd6 };
static const u8 response[48] = { 0,1,0x29,10,0,2,0,0,0,0x80, [43]=40,0x5b,0x7c,0x49,0x82 };

static u64 ktime_get_ns(void) { return clock_ns; }
static unsigned long long now(void *ctx) { assert(ctx == &ctl); return clock_ns; }
static bool uf_supervision_current(struct uf_controller *c) { return !expired && c->io.running; }
static bool uf_omcc_rx_bound(const struct uf_controller *c) { return c->omcc.rx == &ring; }
static void uf_omcc_rx_ready(struct uf_controller *c) { assert(c->omcc.active); }
static void uf_ctl_recheck_service(struct uf_controller *c, bool mib_changed);
static void uf_rxtx_stop(struct uf_controller *c) { c->io.running = false; }
static int uf_omcc_check(struct uf_controller *c) { return uf_supervision_current(c) ? 0 : -ENOLINK; }
static int rtl9607c_gmac_submit(void *, const struct uf_gmac_omcc_tx *, const u8 *, size_t);
#include "duplex_code.h"

static int rtl9607c_gmac_submit(void *dev, const struct uf_gmac_omcc_tx *tx, const u8 *wire, size_t len)
{
	assert(dev == &ring && tx->owner == &ctl && tx->epoch == ring.epoch);
	assert(tx->sid == 127 && tx->gem == ring.gem && !uf_omcc_tx_health(&ctl));
	if (reject_cookie && tx->cookie == reject_cookie)
		return -ENOMEM;
	if (wire[2] == 0x10 || wire[2] == 0x11) {
		assert(!uf_omci_integrity(wire, len) && !uf_be16(wire));
		assert(uf_be16(wire + 4) == 263 || (wire[2] == 0x10 && uf_be16(wire + 4) == 312));
		assert(len == (tx->extended ? (wire[2] == 0x11 ? 17U : 43U) : 48U));
		if (reject_notice)
			return -EIO;
		if (immediate_notice)
			assert(!uf_omcc_complete(&ctl, tx->cookie, true));
	} else if (reply_to && reply_to[2] == 0x52) {
		assert(!uf_omci_integrity(wire, len) && !memcmp(wire, reply_to, 2));
		assert(!memcmp(wire + 3, reply_to + 3, 5));
		assert(wire[2] == 0x32 || wire[2] == 0x1b);
	} else if (provision_request) {
		assert(tx->extended == (provision_request[3] == 11));
		assert(len == (tx->extended ? 15 : 48) && !uf_omci_integrity(wire, len));
		assert(!memcmp(wire, provision_request, 2) && wire[2] == provision_request[2] - 0x20);
		assert(!memcmp(wire + 3, provision_request + 3, 5) && !wire[tx->extended ? 10 : 8]);
		if (posted & 1)
			assert(!memcmp(wire, provision_reply, len));
		else
			memcpy(provision_reply, wire, len);
	} else if (tx->extended) {
		assert(ctl.gtc.profile.extended && wire[3] == 11 && !uf_omci_integrity(wire, len));
		assert(!memcmp(response, wire, 3) && !memcmp(response + 4, wire + 4, 4));
		assert(len >= 17 && !memcmp(response + 8, wire + 10, 3));
	} else if (reply_to) {
		assert(len == 48 && !uf_omci_integrity(wire, len));
		assert(!memcmp(wire, reply_to, 2) && wire[2] == reply_to[2] - 0x20);
		assert(!memcmp(wire + 3, reply_to + 3, 5));
	} else if (expected) {
		assert(len == 48 && !memcmp(expected, wire, len));
	} else {
		assert(len == 48 && !memcmp(response, wire, len));
	}
	assert(tx->cookie == ++posted);
	return 0;
}

static int read_word(void *ctx, unsigned int reg, unsigned int *v)
{
	assert(ctx == &ctl);
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = UF_MODE_GPON; break;
	case UF_RESET: *v = UF_RST_DONE; break;
	case UF_STATE: *v = (42 << 8) | 5; break;
	case UF_UPSTREAM_ID: *v = 42 << 8; break;
	case UF_DS_CONFIG: *v = 0x600; break;
	case UF_DS_PLOAM: *v = 0x700; break;
	case UF_US_PLOAM: *v = 3; break;
	case UF_US_STATUS: *v = 0xa0; break;
	case UF_SUPERFRAME: *v = 3; break;
	case UF_DIG02: case UF_DIG03: case UF_LOS: case UF_DS_STATUS:
	case UF_US_PROC: case UF_DIG1D: case UF_US_CONFIG: case UF_DIG00:
	case UF_DIG18: case UF_FORCE_BEN: *v = 0; break;
	default: assert(0);
	}
	return 0;
}

static int map_path(void *ctx, unsigned long long epoch, unsigned int rev, const struct uf_path *p)
{
	assert(ctx == &ctl && epoch == ring.epoch && rev == 3 && p->admin);
	return 0;
}

static void deliver(unsigned int i)
{
	assert(desc[i].opts1 & BIT(31));
	memcpy(data + i * ring.stride + ring.shift, request, 48);
	desc[i].opts2 = BIT(31) | (UF_9607C_OMCI_REASON << 21);
	desc[i].opts3 = (UF_PON_PORT << 16) | (127U << 22);
	desc[i].opts1 = (desc[i].opts1 & BIT(30)) | BIT(29) | BIT(28) | 48;
}

static void start(bool stale)
{
	struct uf_controller *c = &ctl;
	const struct uf_change assignment = { .id = 0x1ab };
	const struct uf_change *change = &assignment;
	unsigned long flags;
	u64 epoch = 11;
	unsigned int gem = change->id;

	memset(c, 0, sizeof(*c));
	posted = clock_ns = 0;
	reject_cookie = revisions = expirations = 0;
	expected = reply_to = NULL;
	expired = false;
	reject_notice = immediate_notice = false;
	ring = (struct uf_gmac_omcc_rx){ .desc = desc, .data = data, .count = 8, .stride = 1600,
		.shift = 2, .buffers = 0x100000, .no_echo = true, .running = true,
		.owner = c, .epoch = epoch, .gem = change->id };
	for (unsigned int i = 0; i < ring.count; i++)
		uf_gmac_rx_arm(&desc[i], ring.buffers + i * ring.stride, ring.stride, i == 7);
	if (stale)
		deliver(0);
	c->state.phase = UF_OPERATION;
	c->state.id = 42;
	c->state.serial.present = 1;
	c->io.running = true;
	c->gtc.ctx = c;
	c->gtc.now = now;
	c->gtc.read = read_word;
	c->gtc.map_path = map_path;
	c->gtc.automatic = c->gtc.operational = c->gtc.assignments.configured = 1;
	c->gtc.assignments.omcc = change->id;
	c->gtc.epoch = c->omcc.service.epoch = epoch;
	c->gtc.revision = 2;
	c->omcc.service.gem = change->id;
	c->omcc.ops.sid = 127;
	c->omcc.ops.rx_reason = UF_9607C_OMCI_REASON;
	c->omcc.ops.rx_timeout_ms = c->omcc.ops.completion_timeout_ms = 100;
	c->omcc.ops.tx_dev = &ring;
	c->omcc.rx = &ring;
	c->receive_omcc = uf_omcc_rx;
#include "duplex_cutover.h"
	assert(c->queues.awaiting_rx && !uf_omcc_health(c) && uf_omcc_tx_health(c) == -ENOLINK);
}

static void timely_reply(unsigned int ms)
{
	struct uf_omcc_queues *q = &ctl.queues;
	unsigned int done;

	start(true);
	assert(uf_omcc_poll(&ctl, 8, &done) == -ESTALE && done == 1 && q->stats.stale == 1);
	assert(!q->rx2_check);
	assert(!posted && q->awaiting_rx && !q->rx_count);
	clock_ns = (u64)ms * NSEC_PER_MSEC;
	assert(!uf_omcc_health(&ctl) && !uf_omcc_poll(&ctl, 8, &done) && !done);
	assert(uf_omcc_enqueue(&ctl, 11, 2, NULL, ring.gem, request, 48) == -EAGAIN);
	assert(ctl.receive_omcc(&ctl, 11, 2, 127, ring.gem, request, 48) == -ENOLINK);
	assert(!posted && !q->stats.rx && !q->tx_count && q->awaiting_rx);
	deliver(1);
	assert(!uf_omcc_poll(&ctl, 8, &done) && done == 1);
	assert(!q->awaiting_rx && q->stats.rx == 1 && q->rx_count == 1);
	assert(q->rx2_check == (7U << 16 | 48));
	assert(!posted && uf_omcc_tx_health(&ctl) == -ENOLINK);
	assert(!uf_omcc_drain_one(&ctl) && posted == 1 && q->tx_count == 1 && !q->stats.tx);
	assert(!uf_omcc_complete(&ctl, 1, true) && q->stats.tx == 1 && !q->tx_count);
	assert(uf_omcc_drain_one(&ctl) == -EAGAIN && posted == 1);
	uf_omcc_flush(&ctl);
	assert(!q->accepting && !q->awaiting_rx && uf_omcc_tx_health(&ctl) == -ENOLINK);
	assert(!q->rx2_check && !q->rx2_reported);
}

static void tag_request(u8 *frame, const u8 *wire)
{
	static const u8 tag[8] = { 0x88, 0x99, 4, 229, 0xff, 0xc5, 0, 1 };

	memcpy(frame, wire, 12);
	memcpy(frame + 12, tag, 8);
	memcpy(frame + 20, wire + 12, 36);
}

static void inband_requests(void)
{
	static const u32 sizes[] = { 60, 64, 68 };
	struct uf_omcc_queues *q = &ctl.queues;
	unsigned int i;

	for (i = 0; i < 22; i++) {
		u8 frame[72] = {0};
		u32 len = 60, epoch = 11, rev = 2, sid = 127, gem;
		int err;

		start(false);
		gem = ring.gem;
		tag_request(frame, request);
		switch (i) {
		case 0: case 1: case 2: len = sizes[i]; break;
		case 3: frame[12] ^= 1; break;
		case 4: frame[14] = 3; break;
		case 5: frame[15] = 202; break;
		case 6: frame[17] = 0xc1; break;
		case 7: frame[16] ^= 1; break;
		case 8: frame[17] ^= 0x40; break;
		case 9: len = 55; break;
		case 10: len = 72; break;
		case 11: frame[55] ^= 1; break;
		case 12: memset(frame + 52, 0, 4); break;
		case 13: epoch++; break;
		case 14: rev++; break;
		case 15: sid--; break;
		case 16: gem++; break;
		case 17: expired = true; break;
		case 18: ctl.gtc.operational = 0; break;
		case 19: q->held_deadline_ns = 1; break;
		case 20: ctl.gtc.revision++; break;
		case 21: len = 56; break; /* complete baseline with only the switch tag */
		}
		err = uf_omcc_inband(&ctl, epoch, rev, sid, gem, frame, len);
		if (i < 3 || i == 21) {
			u8 next[sizeof(frame)];

			assert(!err && !q->awaiting_rx && q->inband_active && q->stats.rx == 1);
			assert(q->inband_check == (7U << 16 | len));
			assert(uf_omcc_enqueue(&ctl, 11, 2, NULL, gem, request, 48) == -EAGAIN);
			/* Unlike RX2, RX1 drops a full-queue request immediately. Count
			 * each refusal, leave accepted requests and the RX2 deadline alone. */
			for (unsigned int n = 1; n < UF_OMCC_DEPTH; n++)
				assert(!uf_omcc_inband(&ctl, epoch, rev, sid, gem, frame, len));
			assert(!q->stats.stalled);
			for (unsigned int n = 1; n <= 2; n++) {
				assert(uf_omcc_inband(&ctl, epoch, rev, sid, gem, frame, len) == -ENOSPC);
				assert(q->stats.stalled == n && q->stats.rx == UF_OMCC_DEPTH);
				assert(q->rx_count == UF_OMCC_DEPTH && !q->held_deadline_ns && !q->failure);
			}
			frame[55] ^= 1;
			assert(uf_omcc_inband(&ctl, epoch, rev, sid, gem, frame, len) == -EBADMSG);
			assert(q->stats.stalled == 2);
			frame[55] ^= 1;
			memcpy(next, frame, sizeof(next));
			memset(frame, 0xff, sizeof(frame));
			assert(!uf_omcc_drain_one(&ctl) && posted == 1);
			assert(!uf_omcc_inband(&ctl, epoch, rev, sid, gem, next, len));
			assert(q->stats.rx == UF_OMCC_DEPTH + 1 && q->stats.stalled == 2);
			assert(!uf_omcc_complete(&ctl, 1, true) && q->stats.tx == 1);
		} else {
			assert(err && q->awaiting_rx && !q->inband_active && !q->rx_count);
			assert(!q->stats.rx && !q->stats.stalled && !posted && uf_omcc_tx_health(&ctl) < 0);
			if (i == 11 || i == 12)
				assert(q->inband_check == (5U << 16 | len));
		}
		uf_omcc_flush(&ctl);
		assert(!q->inband_check && !q->inband_active);
	}
	puts("RX1: four tagged Get sizes answered, 18 invalid or stale inputs refused");
}

static void extended_get(u8 *frame, unsigned int len)
{
	u8 wire[UF_OMCI_MAX] = {0};
	unsigned int mic;

	memcpy(wire, request, 8);
	wire[3] = 11;
	uf_put16(wire + 8, len - 14);
	wire[10] = 0x80;
	mic = uf_omci_crc_n(wire, len - 4);
	uf_put16(wire + len - 4, mic >> 16);
	uf_put16(wire + len - 2, mic);
	tag_request(frame, wire);
	memcpy(frame + 20, wire + 12, len - 12);
}

static void inband_extended(unsigned int len, unsigned int padded)
{
	struct uf_omcc_queues *q = &ctl.queues;
	u8 frame[UF_OMCI_MAX + UF_TAG_LEN] = {0};
	unsigned int size = padded ? padded : len + UF_TAG_LEN;

	start(false);
	extended_get(frame, len);
	assert(uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, size));
	ctl.gtc.profile.extended = true;
	assert(uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, len + UF_TAG_LEN - 1));
	frame[len + UF_TAG_LEN - 1] ^= 1;
	assert(uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, size) == -EBADMSG);
	assert(q->awaiting_rx && !q->rx_count && !q->stats.rx && !posted && !ctl.gtc.extended_rx);
	frame[len + UF_TAG_LEN - 1] ^= 1;
	assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, size));
	assert(q->inband_active && !q->awaiting_rx && q->rx_count == 1 && q->stats.rx == 1);
	memset(frame, 0xff, sizeof(frame));
	assert(!ctl.gtc.extended_rx);
	assert(!uf_omcc_drain_one(&ctl) && posted == 1 && !q->stats.tx);
	assert(ctl.gtc.extended_rx);
	assert(!uf_omcc_complete(&ctl, 1, true) && q->stats.tx == 1);
	uf_omcc_flush(&ctl);
}

static bool uf_omcc_publish_inband(struct uf_controller *c) { assert(c->omcc.active); return true; }
static bool netif_running(bool pon) { return pon; }
static void dev_close(bool pon) { assert(pon); ctl.net.pon = false; }
static void uf_ctl_expire(struct uf_controller *c, unsigned int generation)
{
	assert(c == &ctl && generation == ctl.stream.generation);
	expirations++;
}
#include "duplex_advance.h"

static void revised(void *ctx)
{
	assert(ctx == &ctl && ctl.gtc.operational && !ctl.gtc.fault);
	revisions++;
}

static int service_path(void *ctx, unsigned long long epoch, unsigned int rev, const struct uf_path *p)
{
	assert(ctx == &ctl && epoch == ring.epoch && rev == ctl.gtc.revision && p);
	return 0;
}

/* Alternate the first arrival and retry across RX1 and RX2. A duplicate
 * must get the same reply, even if the original changed the data path. */
static void provision(bool ext)
{
	static const struct uf_queue_profile queues[] = {
		{ 0x8002, 0x8001, 2, 64 }, { 1, 0x101, 0, 32 },
	};
	static const struct uf_change grant = { .type = UF_ASSIGN_ALLOC, .id = 256,
		.enable = 1, .changed = 1 };
	static const struct uf_data_plan plan = { .vlans = { .count = 1, .vid = { 601 } } };
	struct uf_channel *ch = &ctl.gtc;
	struct uf_service_vlans vlans;
	static const struct command {
		unsigned int op, entity, id, size;
		u8 body[26];
	} steps[] = {
#define WORD(x) ((x) >> 8), ((x) & 255)
		{ 0x48, 262, 0x8001, 4, { WORD(0x8000), WORD(256) } },
		{ 0x44, 268, 7, 14, { WORD(0x555), WORD(0x8001), 3, WORD(0x8002), 0, 0, WORD(1), 0, 0, 0 } },
		{ 0x44, 272, 9, 2, { WORD(48) } },
		{ 0x44, 266, 8, 9, { WORD(7), 1, WORD(1), WORD(0xffff), WORD(9) } },
		{ 0x44, 45, 1, 17, { 0, 1, 1, WORD(0x8000), WORD(0x1400), WORD(0x200),
				       WORD(0xf00), 0, 0, 0, 0, 1, 0x2c } },
		{ 0x44, 47, 1, 15, { WORD(1), 1, 1, WORD(0x101), WORD(128), WORD(100), 1 } },
		{ 0x44, 84, 2, 26, { WORD(600), [24] = 0x10, 1 } },
		{ 0x44, 47, 2, 15, { WORD(1), 2, 5, WORD(8), WORD(128), WORD(100), 1 } },
		{ 0x44, 268, 10, 14, { WORD(0x556), WORD(0xffff), 2, WORD(0), 0, 0, WORD(1), 0, 0, 0 } },
		{ 0x44, 266, 11, 9, { WORD(10), 6, WORD(0), WORD(0), WORD(0) } },
		{ 0x4f, 2, 0, 0, { 0 } },
#undef WORD
	};
	start(false);
	ch->profile = (struct uf_mib_profile){
		.present = 1, .extended = ext, .unit = 255, .security = 1, .version = "TEST",
		.image = { { "TEST-A", 1, 1, 1 }, { "TEST-B", 0, 0, 1 } },
		.ethernet = 0x101, .ethernet_type = 47, .queue = queues, .queues = 2,
		.tconts = 1, .service_vid = 600,
	};
	assert(uf_inventory_valid(&ch->profile));
	ch->tcont = 0x8001;
	ch->map_path = service_path;
	uf_o5_commit(&ch->assignments, &grant);
	uf_channel_clear_mib(ch);
	for (unsigned int i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
		const struct command *s = &steps[i];
		unsigned int len = ext ? 14 + s->size : 48, revision = 0;
		u8 wire[48] = { 0, i + 1, s->op, ext ? 11 : 10 };

		uf_put16(wire + 4, s->entity);
		uf_put16(wire + 6, s->id);
		memcpy(wire + (ext ? 10 : 8), s->body, s->size);
		if (ext) {
			u32 mic;

			uf_put16(wire + 8, s->size);
			mic = uf_omci_crc_n(wire, len - 4);
			uf_put16(wire + len - 4, mic >> 16);
			uf_put16(wire + len - 2, mic);
		} else {
			uf_omci_finish(wire);
		}
		provision_request = wire;
		for (unsigned int copy = 0; copy < 2; copy++) {
			if ((i + copy) & 1) {
				u8 frame[60] = { 0 };

				tag_request(frame, wire);
				assert(!uf_omcc_inband(&ctl, 11, ch->revision, 127, ring.gem, frame, sizeof(frame)));
			} else {
				unsigned int slot = ring.head, done;

				deliver(slot);
				memcpy(data + slot * ring.stride + ring.shift, wire, len);
				desc[slot].opts1 = (desc[slot].opts1 & ~0xfffU) | len;
				assert(!uf_omcc_poll(&ctl, 1, &done) && done == 1);
			}
			assert(!uf_omcc_drain_one(&ctl) && posted == 2 * i + copy + 1);
			assert(!uf_omcc_complete(&ctl, posted, true));
			assert(ch->mib.sync == (s->op == 0x4f ? 0 : i + 1));
			assert(!copy || ch->revision == revision);
			revision = ch->revision;
			if (s->entity == 47 && s->id == 2) {
				assert(uf_path_ready(&ch->assignments, ctl.state.id, &ch->path));
				assert(ch->path.alloc == 256 && ch->path.gem == 0x555);
				assert(!uf_plan_vlans(&plan, &ch->path, &vlans));
				assert(uf_vlan_permitted(&vlans, 600) && !uf_vlan_permitted(&vlans, 601));
				/* Bind the selected service before the broadcast arrives. */
				ctl.stream.epoch = ch->epoch;
				ctl.stream.revision = ch->revision;
				ctl.net.pon = true;
				ctl.revised = revised;
				expirations = 0;
			} else if (s->id == 10 || s->id == 11) {
				/* Notify on each change, never on its duplicate. */
				assert(revisions == (s->id == 10 ? 1U : 2U));
				assert(!expirations && ctl.net.pon && ctl.stream.revision == ch->revision);
				assert(ch->links.path[1].passive && ch->links.path[1].gem == 0x556);
				assert(ch->links.path[1].iw_present == (s->id == 11));
			} else if (s->op == 0x4f) {
				assert(expirations && !ctl.net.pon);
				assert(!uf_path_ready(&ch->assignments, ctl.state.id, &ch->path));
				assert(uf_plan_vlans(&plan, &ch->path, &vlans) == -EACCES);
			}
		}
		provision_request = NULL;
	}
	assert(ctl.queues.stats.rx == 22 && ctl.queues.stats.tx == 22);
	uf_omcc_flush(&ctl);
}

/* Baseline TCIs are independent across priorities. Only the administrative
 * lock advances the data revision. Both Gets must see the committed value. */
static void concurrent_get(bool admin, bool inband)
{
	struct uf_omcc_queues *q = &ctl.queues;
	u8 mask = admin ? 2 : 4;
	u8 set[48] = { 0, 1, 0x48, 10, 1, 0, 0, 0, mask, 0, admin };
	u8 get[48] = { 0x80, 1, 0x49, 10, 1, 0, 0, 0, mask };
	u8 set_reply[48] = { 0, 1, 0x28, 10, 1, 0 };
	u8 get_reply[48] = { 0x80, 1, 0x29, 10, 1, 0, 0, 0, 0, mask, 0, admin };
	unsigned int done;
	u64 deadline;

	start(false);
	ctl.gtc.profile.present = 1;
	ctl.gtc.profile.tconts = 8;
	uf_omci_finish(set);
	uf_omci_finish(get);
	uf_omci_finish(set_reply);
	uf_omci_finish(get_reply);
	for (unsigned int i = 0; i < 2; i++) {
		const u8 *wire = i ? get : set;

		if (inband) {
			u8 frame[60] = { 0 };

			tag_request(frame, wire);
			assert(!uf_omcc_inband(&ctl, ring.epoch, 2, 127, ring.gem, frame, sizeof(frame)));
		} else {
			deliver(i);
			memcpy(data + i * ring.stride + ring.shift, wire, 48);
		}
	}
	if (!inband)
		assert(!uf_omcc_poll(&ctl, 8, &done) && done == 2);
	assert(q->stats.rx == 2 && q->rx_count == 2 && !q->awaiting_rx);
	deadline = q->rx[1].deadline_ns;
	clock_ns += NSEC_PER_MSEC;
	expected = set_reply;
	assert(!uf_omcc_drain_one(&ctl) && posted == 1 && q->rx_count == 1);
	assert(ctl.gtc.path.admin == admin && !ctl.gtc.path.battery);
	assert(q->rx_revision == 2U + admin && q->rx[q->rx_head].deadline_ns == deadline);
	expected = get_reply;
	assert(!uf_omcc_drain_one(&ctl) && posted == 2 && !q->rx_count && !q->stats.stale);
	expected = NULL;
	assert(!uf_omcc_complete(&ctl, 1, true) && !uf_omcc_complete(&ctl, 2, true));
	assert(q->stats.tx == 2 && !q->tx_count && ctl.gtc.mib.sync == 1);
	uf_omcc_flush(&ctl);
}

static void packet(const u8 *wire)
{
	unsigned int done;

	deliver(ring.head);
	memcpy(data + ring.head * ring.stride + ring.shift, wire, 48);
	assert(!uf_omcc_poll(&ctl, 1, &done) && done == 1);
}

static void answer(const u8 *wire, u8 *copy)
{
	struct uf_omcc_queues *q = &ctl.queues;

	reply_to = wire;
	assert(!uf_omcc_drain_one(&ctl) && q->tx_count == 1);
	if (copy)
		memcpy(copy, q->tx[q->tx_head].frame.bytes, 48);
	reply_to = NULL;
	assert(!uf_omcc_complete(&ctl, posted, true));
}

static void refused_reply(void)
{
	u8 test[48] = { 0, 2, 0x52, 10, 1, 0, 0, 0, 7 };

	uf_omci_finish(test);
	for (unsigned int i = 1; i <= 2; i++) {
		start(false);
		ctl.gtc.profile.present = 1;
		ctl.stream.epoch = ctl.gtc.epoch;
		ctl.stream.revision = ctl.gtc.revision;
		ctl.revised = revised;
		reject_cookie = i;
		/* Either the Get reply or the second frame of a Test. */
		reply_to = i == 1 ? request : test;
		packet(reply_to);
		assert(uf_omcc_drain_one(&ctl) == -ENOMEM && posted == i - 1);
		assert(!ctl.io.running && ctl.io.trips == 1 && ctl.io.last_trip == UF_TRIP_OMCC);
		assert(ctl.io.trip_phase == UF_OPERATION && !revisions && !expirations);
		uf_omcc_flush(&ctl);
	}
}

static unsigned int reboots;

static int unused_store(void *ctx, unsigned long long epoch, unsigned int id,
			const u8 *data, unsigned int n, u8 version[14])
{
	(void)ctx; (void)epoch; (void)id; (void)data; (void)n; (void)version;
	assert(0);
	return 1;
}

static void silent_section(void)
{
	u8 buf[40] = { 0 }, reply[48];
	const struct uf_omci_owner owner = {
		.ctx = &ctl, .staging = buf, .capacity = sizeof(buf), .window = 2, .store = unused_store,
	};
	u8 begin[48] = { 0, 1, 0x53, 10, 0, 7, 0, 1, 1, 0, 0, 0, 40 };
	u8 middle[48] = { 0, 2, 0x14, 10, 0, 7, 0, 1, 0, 9 };
	u8 last[48] = { 0, 3, 0x54, 10, 0, 7, 0, 1, 1, 11 };

	start(false);
	ctl.gtc.profile.present = 1;
	ctl.gtc.profile.management = &owner;
	uf_omci_finish(begin);
	uf_omci_finish(middle);
	uf_omci_finish(last);
	packet(begin);
	answer(begin, reply);
	assert(!reply[8] && reply[9] == 1);
	packet(middle);
	assert(!uf_omcc_drain_one(&ctl) && posted == 1 && !ctl.queues.tx_count);
	assert(ctl.gtc.download.offset == 31 && buf[0] == 9);
	packet(last);
	answer(last, reply);
	assert(!reply[8] && reply[9] == 1 && ctl.gtc.download.offset == 40 && buf[31] == 11);
	assert(posted == 2 && ctl.queues.stats.rx == 3 && ctl.queues.stats.tx == 2);
	uf_omcc_flush(&ctl);
	assert(!ctl.gtc.download.epoch && !buf[0] && !buf[31]);
}

static int authorize_restart(void *ctx, unsigned long long epoch, unsigned int flags)
{
	assert(ctx == &ctl && epoch == 11);
	return flags ? 6 : 0;
}

static void confirm_restart(void *ctx, unsigned long long epoch, unsigned int op, unsigned int id)
{
	assert(ctx == &ctl && epoch == 11 && op == 0x59 && !id && ctl.queues.lock);
	reboots++;
}

static void line_test(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	struct uf_ani_source power = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX, .valid = UF_ANI_RX,
	};
	struct uf_ani_source sensor = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_TEMPERATURE,
		.valid = UF_ANI_TEMPERATURE, .temperature_mc = 24850,
	};
	unsigned int ext;

	for (ext = 0; ext <= 1; ext++) {
		u8 test[48] = { 0x80, 1, 0x52, 10, 1, 7, 0x80, 1, 7 }, frame[60] = { 0 };
		unsigned int crc, offset = ext ? 10 : 8, i;
		const u8 *result;

		start(false);
		ctl.gtc.profile = (struct uf_mib_profile){
			.present = 1, .unit = 255, .security = 1, .extended = 1,
			.tconts = 8, .ani = &sensor,
			.image = { { "A", 1, 1, 1 }, { "B", 0, 0, 1 } },
		};
		if (ext) {
			test[3] = 11;
			uf_put16(test + 8, 1);
			test[10] = 7;
			crc = uf_omci_crc_n(test, 11);
			uf_put16(test + 11, crc >> 16);
			uf_put16(test + 13, crc);
		} else {
			uf_omci_finish(test);
		}
		tag_request(frame, test);
		reply_to = test;
		if (ext)
			assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, sizeof(frame)));
		else
			packet(test);
		assert(!uf_omcc_drain_one(&ctl) && posted == 2);
		assert(q->tx[0].frame.bytes[2] == 0x32 && !q->tx[0].frame.bytes[offset]);
		result = q->tx[1].frame.bytes;
		assert(result[2] == 0x1b && uf_be16(result + 6) == 0x8001);
		for (i = 0; i < 12; i++)
			assert(!result[offset + i]);
		assert(result[offset + 12] == 12 && uf_be16(result + offset + 13) == 6362);
		assert(!uf_omcc_complete(&ctl, 1, true) && !uf_omcc_complete(&ctl, 2, true));
		assert(q->stats.rx == 1 && q->stats.tx == 1);
		assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, sizeof(frame)));
		assert(!uf_omcc_drain_one(&ctl) && posted == 3 && !uf_omcc_complete(&ctl, 3, true));
		assert(q->stats.rx == 2 && q->stats.tx == 2);
		/* Both profiles allow extended messages. Only one has received
		 * an extended command. This applies to alarms and AVCs alike. */
		assert(ctl.gtc.extended_rx == ext);
		assert(!uf_omcc_alarm(&ctl) && posted == 3 && !ctl.gtc.profile.counters);
		ctl.gtc.profile.ani = &power;
		power.rx_mdbm = -30001;
		power.stamp_ns = clock_ns;
		assert(!uf_omcc_alarm(&ctl) && posted == 3);
		ctl.gtc.mib.pm.ani.settings.rx_low = 60;
		q->awaiting_rx = 1;
		assert(!uf_omcc_alarm(&ctl) && posted == 3);
		q->awaiting_rx = 0;
		assert(!uf_omcc_alarm(&ctl) && posted == 4);
		result = q->tx[q->tx_head].frame.bytes;
		assert(result[3] == 10 + ext && uf_be16(result + 6) == 0x8001);
		assert(result[offset] == 0x80 && result[ext ? 38 : 39] == 1);
		assert(!uf_omcc_complete(&ctl, 4, true));
		ctl.gtc.mib.pm.ani.settings.arc = 1;
		clock_ns += power.max_age_ns;
		power.rx_mdbm = -30000;
		assert(!uf_omcc_alarm(&ctl) && posted == 4);
		power.stamp_ns = clock_ns;
		assert(!uf_omcc_alarm(&ctl) && posted == 5);
		result = q->tx[q->tx_head].frame.bytes;
		assert(result[2] == 0x11 && result[3] == 10 + ext);
		assert(uf_be16(result + offset) == UF_ANI_ARC && !result[offset + 2]);
		assert(!uf_omcc_complete(&ctl, 5, true));
		assert(!uf_omcc_alarm(&ctl) && posted == 6);
		result = q->tx[q->tx_head].frame.bytes;
		assert(result[2] == 0x10 && !result[offset] && result[ext ? 38 : 39] == 2);
		assert(!uf_omcc_complete(&ctl, 6, true));
		assert(!uf_omcc_alarm(&ctl) && posted == 6 && q->stats.tx == 2);
		uf_omcc_flush(&ctl);
	}
}

/* Use the real queue, completion lock and TX cookies. Simulate both
 * sides of a POPUP fence and a change of condition during DMA. */
static void notice_delivery(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	struct uf_pm *pm = &ctl.gtc.mib.pm;
	struct uf_ani_source power = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX, .valid = UF_ANI_RX,
	};
	enum { REJECT, FAIL, EXPIRE, FENCE, CONFIRMED, IMMEDIATE, RECOVER, AVC, ALL };

	for (unsigned int ext = 0; ext <= 1; ext++)
		for (unsigned int kind = 0; kind < ALL; kind++) {
			unsigned int pos = ext ? 10 : 8;

			start(false);
			ctl.gtc.profile = (struct uf_mib_profile){
				.present = 1, .extended = ext, .ani = &power,
			};
			if (ext) {
				u8 frame[60] = { 0 };

				extended_get(frame, 16);
				assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, sizeof(frame)));
			} else {
				packet(request);
			}
			answer(request, NULL);
			assert(ctl.gtc.extended_rx == ext);
			power.rx_mdbm = -31000;
			power.stamp_ns = clock_ns;
			assert(!uf_omcc_alarm(&ctl) && posted == 1);
			pm->sequence = 255;
			pm->ani.settings.rx_low = 60;
			pm->ani.avc = kind == AVC;
			ctl.state.id++;
			assert(uf_omcc_alarm(&ctl) == -ENOLINK && posted == 1);
			ctl.state.id--;
			assert(!pm->pending.cookie && !pm->ani.reported && pm->sequence == 255);
			assert(pm->ani.avc == (kind == AVC));
			reject_notice = kind == REJECT;
			immediate_notice = kind == IMMEDIATE;
			assert(uf_omcc_alarm(&ctl) == (reject_notice ? -EIO : 0));
			/* A.1.4.1-2: a failed attempt must leave a sequence gap.
			 * An AVC does not consume an alarm sequence number. */
			assert(!pm->ani.reported && pm->sequence == (kind == AVC ? 255 : 1));
			if (reject_notice) {
				assert(!pm->pending.cookie && posted == 1);
			} else {
				assert(pm->pending.cookie == 2 && posted == 2);
				assert(uf_omcc_complete(&ctl, 1, true) == -ESTALE);
				if (kind != IMMEDIATE)
					assert(!uf_omcc_alarm(&ctl) && posted == 2 && !pm->ani.reported);
			}
			switch (kind) {
			case FAIL:
				assert(uf_omcc_complete(&ctl, 2, false) == -EIO);
				break;
			case EXPIRE:
				clock_ns = q->tx[q->tx_head].deadline_ns;
				assert(uf_omcc_complete(&ctl, 2, true) == -ETIMEDOUT);
				break;
			case CONFIRMED:
				assert(!uf_omcc_complete(&ctl, 2, true));
				break;
			case RECOVER:
				power.rx_mdbm = -20000;
				power.stamp_ns = ++clock_ns;
				assert(!uf_omcc_alarm(&ctl) && posted == 2 && !pm->ani.alarms);
				assert(!uf_omcc_complete(&ctl, 2, true));
				assert(!uf_omcc_alarm(&ctl) && posted == 3);
				assert(pm->ani.reported == 0x80 && pm->sequence == 2);
				assert(!q->tx[q->tx_head].frame.bytes[pos]);
				assert(q->tx[q->tx_head].frame.bytes[ext ? 38 : 39] == 2);
				assert(!uf_omcc_complete(&ctl, 3, true));
				break;
			}
			uf_omcc_flush(&ctl);
			assert(!pm->pending.cookie && !q->notice_done && q->stats.tx == 1);
			assert(uf_omcc_complete(&ctl, 2, true) == -ESTALE);
			if (kind == CONFIRMED || kind == IMMEDIATE)
				assert(pm->sequence == 1 && pm->ani.reported == 0x80);
			else if (kind == RECOVER)
				assert(pm->sequence == 2 && !pm->ani.reported);
			else {
				struct uf_omci_frame out;
				struct uf_pm_notice event;

				assert(pm->sequence == (kind == AVC ? 255 : 1) && !pm->ani.reported);
				assert(uf_pm_prepare(pm, ext, &out, &event));
				assert(out.bytes[2] == (kind == AVC ? 0x11 : 0x10));
				assert(event.sequence == (kind == AVC ? 0 : 2));
			}
		}
	puts("OMCI notifications: 16 delivery, timeout, fence and recovery cases passed");
}

/* A MIB Reset can arrive before the completion of an optical alarm or
 * after it. It removes the power threshold while the ANI itself remains. */
static void notice_reset(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	struct uf_pm *pm = &ctl.gtc.mib.pm;
	struct uf_ani_source power = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX, .valid = UF_ANI_RX, .rx_mdbm = -31000,
	};
	u8 reset[48] = { 0, 2, 0x4f, 10, 0, 2 };

	uf_omci_finish(reset);
	for (unsigned int ext = 0; ext <= 1; ext++)
		for (unsigned int late = 0; late <= 1; late++) {
			const u8 *wire;

			start(false);
			ctl.gtc.profile = (struct uf_mib_profile){
				.present = 1, .extended = 1, .ani = &power,
			};
			if (ext) {
				u8 frame[60] = { 0 };

				extended_get(frame, 16);
				assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, sizeof(frame)));
			} else {
				packet(request);
			}
			answer(request, NULL);
			power.stamp_ns = clock_ns;
			assert(!uf_omcc_alarm(&ctl) && posted == 1);
			pm->sequence = 253;
			pm->ani.settings.rx_low = 60;
			assert(!uf_omcc_alarm(&ctl) && posted == 2);
			assert(pm->pending.cookie == 2 && pm->pending.sequence == 254);
			if (!late)
				assert(!uf_omcc_complete(&ctl, 2, true));
			packet(reset);
			reply_to = reset;
			assert(!uf_omcc_drain_one(&ctl) && posted == 3);
			reply_to = NULL;
			assert(!ctl.gtc.mib.sync && pm->sequence == 254);
			if (late) {
				assert(pm->pending.cookie == 2 && !pm->ani.reported);
				assert(!uf_omcc_alarm(&ctl) && posted == 3);
				assert(!uf_omcc_complete(&ctl, 2, true));
			}
			assert(!uf_omcc_complete(&ctl, 3, true));
			assert(!uf_omcc_alarm(&ctl) && posted == 4 && pm->sequence == 255);
			wire = q->tx[q->tx_head].frame.bytes;
			assert(wire[2] == 0x10 && wire[3] == 10 + ext && uf_be16(wire + 4) == 263);
			assert(uf_be16(wire + 6) == 1 && !wire[ext ? 10 : 8] && wire[ext ? 38 : 39] == 255);
			assert(!uf_omcc_complete(&ctl, 4, true));
			packet(reset);
			answer(reset, NULL);
			assert(!uf_omcc_alarm(&ctl) && posted == 5 && pm->sequence == 255 && !pm->ani.reported);
			uf_omcc_flush(&ctl);
		}
	puts("OMCI MIB Reset: 4 alarm completion and optical clearing cases passed");
}

/* A.1.4.2. A filtered snapshot cannot reconcile a suppressed alarm.
 * Completing its earlier transmission on either side of the snapshot
 * must give the same result when the OLT disables ARC. */
static void notice_audit(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	struct uf_pm *pm = &ctl.gtc.mib.pm;
	struct uf_ani_source power = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX, .valid = UF_ANI_RX,
	};
	struct pm_fixture meter = { 0 };
	struct uf_pm_source source = test_meter(&meter);
	u8 hold[48] = { 0, 2, 0x48, 10, 1, 7, 0, 1, 1, 0x80, 1, 255 };
	u8 sync[48] = { 0, 3, 0x58, 10, 1, 0 };
	u8 audit[48] = { 0, 4, 0x4b, 10, 0, 2 };
	u8 release[48] = { 0, 5, 0x48, 10, 1, 7, 0, 1, 1, 0, 0 };
	u8 *commands[] = { hold, sync, audit };

	source.supported = UF_PM_FEC;
	uf_omci_finish(release);
	for (unsigned int kind = 0; kind < 16; kind++) {
		unsigned int ext = kind & 1, late = (kind >> 1) & 1;
		unsigned int filtered = (kind >> 2) & 1, fec = (kind >> 3) & 1;
		unsigned int entity = fec ? 312 : 263;
		const u8 *wire;

		start(false);
		ctl.gtc.profile = (struct uf_mib_profile){
			.present = 1, .extended = 1, .ani = &power, .counters = fec ? &source : NULL,
		};
		if (ext) {
			u8 frame[60] = { 0 };

			extended_get(frame, 16);
			assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, sizeof(frame)));
		} else {
			packet(request);
		}
		answer(request, NULL);
		if (fec) {
			pm->control[0] = (struct uf_pm_control){ .entity = 312, .id = 1, .threshold = 7 };
			pm->control[1] = (struct uf_pm_control){ .entity = 273, .id = 7, .values = { 0, 0, 0, 3 } };
			meter.sample = (struct uf_pm_sample){ .epoch = 11, .revision = ctl.gtc.revision,
				.series = 1, .stamp_ns = clock_ns, .entity = 312, .id = 1, .count = 5 };
		}
		power.rx_mdbm = -20000;
		power.stamp_ns = clock_ns;
		assert(!uf_omcc_alarm(&ctl) && posted == 1);
		pm->ani.settings.rx_low = 60;
		power.stamp_ns = meter.sample.stamp_ns = ++clock_ns;
		if (fec)
			meter.sample.total[0] = 3;
		else
			power.rx_mdbm = -31000;
		assert(!uf_omcc_alarm(&ctl) && posted == 2 && pm->pending.cookie == 2);
		wire = q->tx[q->tx_head].frame.bytes;
		assert(uf_be16(wire + 4) == entity && wire[ext ? 10 : 8] == 0x80);
		if (!late)
			assert(!uf_omcc_complete(&ctl, 2, true));
		audit[8] = filtered;
		for (unsigned int i = 0; i < 3; i++) {
			if (i == 1) {
				power.rx_mdbm = -20000;
				power.stamp_ns = meter.sample.stamp_ns = ++clock_ns;
			}
			uf_omci_finish(commands[i]);
			packet(commands[i]);
			reply_to = commands[i];
			assert(!uf_omcc_drain_one(&ctl) && posted == 3 + i);
			reply_to = NULL;
			wire = q->tx[(q->tx_head + q->tx_count - 1) % UF_OMCC_DEPTH].frame.bytes;
			assert(!wire[8] && (i != 2 || !wire[9]));
		}
		assert(pm->ani.settings.arc && !pm->sequence && !pm->ani.alarms && !pm->bin[0].alarms);
		for (unsigned int cookie = late ? 2 : 3; cookie <= 5; cookie++)
			assert(!uf_omcc_complete(&ctl, cookie, true));
		assert(!uf_omcc_alarm(&ctl) && posted == 5 && !pm->sequence);
		packet(release);
		answer(release, NULL);
		assert(!pm->ani.settings.arc && !uf_omcc_alarm(&ctl) && posted == 6 + filtered);
		if (filtered) {
			wire = q->tx[q->tx_head].frame.bytes;
			assert(wire[2] == 0x10 && wire[3] == 10 + ext && uf_be16(wire + 4) == entity);
			assert(!wire[ext ? 10 : 8] && wire[ext ? 38 : 39] == 1);
			assert(!uf_omcc_complete(&ctl, 7, true));
		}
		assert(!uf_omcc_alarm(&ctl) && posted == 6 + filtered && !q->tx_count);
		uf_omcc_flush(&ctl);
	}
	puts("OMCI alarm audit: 16 ARC, delivery and resynchronization cases passed");
}

static void supervised_actions(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_source source = test_meter(&meter);
	const struct uf_omci_owner owner = {
		.ctx = &ctl, .authorize_reboot = authorize_restart, .confirmed = confirm_restart,
	};
	struct uf_omcc_queues *q = &ctl.queues;
	u8 restart[48] = { 0, 1, 0x59, 10, 1, 0 };
	unsigned int i;

	uf_omci_finish(restart);
	for (i = 0; i < 3; i++) {
		start(false);
		reboots = 0;
		ctl.gtc.profile.present = 1;
		ctl.gtc.profile.management = i ? &owner : NULL;
		packet(restart);
		reply_to = restart;
		assert(!uf_omcc_drain_one(&ctl) && !reboots && q->tx_count == 1);
		assert(q->tx[0].frame.bytes[8] == (i ? 0 : 2));
		if (i == 1) {
			assert(uf_omcc_complete(&ctl, 1, false) == -EIO && !reboots);
		} else {
			assert(!uf_omcc_complete(&ctl, 1, true) && reboots == !!i);
			packet(restart);
			answer(restart, NULL);
			assert(reboots == !!i);
		}
		uf_omcc_flush(&ctl);
	}
	for (i = 0; i < 2; i++) {
		u8 test[48] = { 0, 2, 0x52, 10, 1, 0, 0, 0, 7 }, frame[60] = { 0 };
		unsigned int crc;

		start(false);
		ctl.gtc.profile = (struct uf_mib_profile){
			.present = 1, .unit = 255, .security = 1, .extended = i,
			.image = { { "A", 1, 1, 1 }, { "B", 0, 0, 1 } },
		};
		if (i) {
			test[3] = 11;
			uf_put16(test + 8, 1);
			test[10] = 7;
			crc = uf_omci_crc_n(test, 11);
			uf_put16(test + 11, crc >> 16);
			uf_put16(test + 13, crc);
		} else {
			uf_omci_finish(test);
		}
		tag_request(frame, test);
		reply_to = test;
		assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, 60));
		q->tx_count = UF_OMCC_DEPTH - 1;
		q->tx[0].deadline_ns = 1000;
		assert(uf_omcc_drain_one(&ctl) == -ENOSPC && q->rx_count == 1 && !posted);
		q->tx_count = 0;
		assert(!uf_omcc_drain_one(&ctl) && posted == 2);
		assert(q->tx[0].frame.bytes[2] == 0x32 && !q->tx[0].frame.bytes[i ? 10 : 8]);
		assert(q->tx[1].frame.bytes[2] == 0x1b && q->tx[1].frame.bytes[i ? 11 : 9] == 1);
		assert(!uf_omcc_complete(&ctl, 1, true) && !uf_omcc_complete(&ctl, 2, true));
		assert(!uf_omcc_inband(&ctl, 11, 2, 127, ring.gem, frame, 60));
		assert(!uf_omcc_drain_one(&ctl) && posted == 3 && !ctl.gtc.mib.sync);
		assert(!uf_omcc_complete(&ctl, 3, true) && !q->tx_count);
		assert(q->stats.rx == 2 && q->stats.tx == 2);
		source.supported = UF_PM_FEC;
		ctl.gtc.profile.counters = &source;
		ctl.gtc.mib.pm.control[0] = (struct uf_pm_control){ .entity = 312, .id = 1, .threshold = 7 };
		ctl.gtc.mib.pm.control[1] = (struct uf_pm_control){ .entity = 273, .id = 7,
			.values = { 0, 0, 0, 10 } };
		meter.sample = (struct uf_pm_sample){ .epoch = 11, .revision = ctl.gtc.revision, .series = 1,
			.stamp_ns = clock_ns, .entity = 312, .id = 1, .count = 5, .total = { 200 } };
		meter.reads = 0;
		ctl.state.phase = UF_POPUP;
		assert(!uf_omcc_alarm(&ctl) && !meter.reads && posted == 3);
		ctl.state.phase = UF_OPERATION;
		ctl.omcc.service.epoch++;
		assert(!uf_omcc_alarm(&ctl) && !meter.reads && posted == 3);
		ctl.omcc.service.epoch--;
		assert(!uf_omcc_alarm(&ctl) && meter.reads == 1 && posted == 3);
		meter.sample.stamp_ns = ++clock_ns;
		meter.sample.total[0] += 10;
		ctl.gtc.mib.pm.sequence = 255;
		q->awaiting_rx = 1;
		assert(!uf_omcc_alarm(&ctl) && meter.reads == 2 && posted == 3);
		assert(ctl.gtc.mib.pm.bin[0].alarms == 0x80 && !ctl.gtc.mib.pm.bin[0].reported);
		q->awaiting_rx = 0;
		assert(!uf_omcc_alarm(&ctl) && posted == 4 && q->tx_count == 1);
		assert(q->tx[q->tx_head].frame.bytes[i ? 38 : 39] == 1);
		assert(q->tx[q->tx_head].frame.bytes[i ? 10 : 8] == 0x80);
		assert(!uf_omcc_complete(&ctl, 4, true) && q->stats.tx == 2);
		assert(!uf_omcc_alarm(&ctl) && posted == 4);
		clock_ns = ctl.gtc.mib.pm.boundary;
		assert(!uf_omcc_alarm(&ctl) && posted == 5);
		assert(q->tx[q->tx_head].frame.bytes[i ? 38 : 39] == 2);
		assert(!q->tx[q->tx_head].frame.bytes[i ? 10 : 8]);
		assert(!uf_omcc_complete(&ctl, 5, true) && q->stats.tx == 2);
		/* Closing sample crosses the threshold while a request has
		 * priority. Drain assert, clear, new assert in that order. */
		meter.sample.stamp_ns = ++clock_ns;
		assert(!uf_omcc_alarm(&ctl) && posted == 5);
		meter.sample.stamp_ns = clock_ns = ctl.gtc.mib.pm.boundary;
		meter.sample.total[0] += 10;
		q->awaiting_rx = 1;
		assert(!uf_omcc_alarm(&ctl) && posted == 5);
		q->awaiting_rx = 0;
		for (unsigned int k = 0; k < 3; k++) {
			assert(!uf_omcc_alarm(&ctl) && posted == 6 + k && q->tx_count == 1);
			assert(q->tx[q->tx_head].frame.bytes[i ? 38 : 39] == 3 + k);
			assert(q->tx[q->tx_head].frame.bytes[i ? 10 : 8] == (k == 1 ? 0 : 0x80));
			if (!k) {
				meter.sample.stamp_ns = ++clock_ns;
				meter.sample.total[0] += 10;
				assert(!uf_omcc_alarm(&ctl) && posted == 6);
			}
			assert(!uf_omcc_complete(&ctl, 6 + k, true));
		}
		assert(!uf_omcc_alarm(&ctl) && posted == 8 && q->stats.tx == 2);
		uf_omcc_flush(&ctl);
	}
}

static int poll_during_commit(void *ctx, unsigned long long epoch, unsigned int rev,
			      const struct uf_path *p)
{
	unsigned int done;

	assert(!map_path(ctx, epoch, rev, p));
	assert(!ctl.gtc.operational && ctl.gtc.revision == rev && ctl.queues.rx_revision < rev);
	assert(!uf_omcc_poll(&ctl, 1, &done) && done == 1);
	return 0;
}

enum arrival { QUEUED, DMA, DURING_SET, INBAND };

/* Exercise both priority queues, the revision window inside map_path(),
 * and the same delayed requests still held by the RX2 descriptor. */
static void concurrent_request(enum arrival when, u8 op)
{
	struct uf_omcc_queues *q = &ctl.queues;
	u8 lock[48] = { 0, 1, 0x48, 10, 1, 0, 0, 0, 2, 0, 1 };
	u8 high[48] = { 0x80, 2, op, 10, 0, 2 };
	u8 first[48] = { 0x80, 1, 0x4d, 10, 0, 2 };
	u8 before[48], after[48];
	unsigned int done;

	start(false);
	ctl.gtc.profile.present = 1;
	ctl.gtc.profile.tconts = 8;
	ctl.gtc.profile.ethernet = 0x0101;
	ctl.gtc.profile.ethernet_type = 47;
	uf_bridge_reset(&ctl.gtc.bridge, &ctl.gtc.profile);
	/* Repeating the ONU Data Set must not reset sync to 1 after the lock. */
	if (op == 0x49 || op == 0x48)
		high[8] = 0x80;
	if (op == 0x5a) {
		high[5] = 171;
		high[7] = 1;
		uf_put16(high + 8, UF_ME_TABLE);
	}
	uf_omci_finish(lock);
	uf_omci_finish(high);
	uf_omci_finish(first);
	if (op == 0x4e || op == 0x48) {
		const u8 *prior = op == 0x48 ? high : first;

		packet(prior);
		answer(prior, before);
		assert(op == 0x48 ? !before[8] : uf_be16(before + 8) > 1);
	}
	packet(lock);
	if (when == QUEUED) {
		packet(high);
	} else if (when == INBAND) {
		u8 frame[60] = { 0 };

		tag_request(frame, high);
		assert(!uf_omcc_inband(&ctl, ring.epoch, 2, 127, ring.gem, frame, sizeof(frame)));
	} else {
		deliver(ring.head);
		memcpy(data + ring.head * ring.stride + ring.shift, high, 48);
		if (when == DURING_SET)
			ctl.gtc.map_path = poll_during_commit;
	}
	answer(lock, after);
	assert(!after[8] && ctl.gtc.revision == 3 && ctl.gtc.path.admin);
	if (when == DMA)
		assert(!uf_omcc_poll(&ctl, 1, &done) && done == 1);
	assert(q->rx_count == 1);
	answer(high, after);
	if (op == 0x48)
		assert(!memcmp(before, after, 48));
	if (op == 0x49)
		assert(!after[8] && after[11] == 1);
	if (op == 0x4d)
		assert(uf_be16(after + 8) > 1);
	if (op == 0x4e)
		assert(uf_be16(after + 8) == 2);
	if (op == 0x5a)
		assert(after[8] == 5); /* Without the table, Unknown instance. */
	assert(!q->stats.stale && q->stats.rx == posted && q->stats.tx == posted);
	assert(ctl.gtc.mib.sync == (op == 0x48 ? 2U : 1U));
	uf_omcc_flush(&ctl);
}

static void revision_fences(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	u8 lock[48] = { 0, 1, 0x48, 10, 1, 0, 0, 0, 2, 0, 1 };
	u8 sync[48] = { 0x80, 1, 0x48, 10, 0, 2, 0, 0, 0x80 };
	u8 high[48] = { 0x80, 2, 0x49, 10, 0, 2, 0, 0, 0x80 };
	unsigned int done;
	u64 deadline;

	uf_omci_finish(lock);
	uf_omci_finish(sync);
	uf_omci_finish(high);
	/* A later change must not turn a Get from a previous session into
	 * the first accepted frame of the new one. */
	start(true);
	ctl.gtc.revision++;
	uf_omcc_advance_revision(&ctl);
	assert(uf_omcc_poll(&ctl, 1, &done) == -ESTALE && done == 1);
	assert(q->awaiting_rx && !q->rx_count && !q->stats.rx);
	packet(high);
	answer(high, NULL);
	uf_omcc_flush(&ctl);

	for (unsigned int cached = 0; cached < 2; cached++) {
		start(false);
		ctl.gtc.profile.present = 1;
		ctl.gtc.profile.tconts = 8;
		if (cached) {
			packet(sync);
			answer(sync, NULL);
		}
		packet(lock);
		packet(high);
		deliver(ring.head);
		memcpy(data + ring.head * ring.stride + ring.shift, sync, 48);
		answer(lock, NULL);
		assert(uf_omcc_poll(&ctl, 1, &done) == (cached ? 0 : -ESTALE) && done == 1);
		/* Another high-priority reply evicts the old Set between the
		 * DMA copy and dispatch. A stale write cannot run again. */
		answer(high, NULL);
		if (cached)
			assert(uf_omcc_drain_one(&ctl) == -ESTALE);
		assert(ctl.gtc.mib.sync == 1 + cached && q->stats.stale == 1);
		assert(!q->rx_count && posted == 2 + cached);
		uf_omcc_flush(&ctl);
	}

	/* A held read keeps the original timeout across both a revision
	 * change and two failed polls while the software queue is full. */
	start(false);
	ctl.gtc.profile.present = 1;
	ctl.gtc.profile.tconts = 8;
	packet(lock);
	for (unsigned int i = 1; i < UF_OMCC_DEPTH; i++)
		packet(high);
	deliver(ring.head);
	memcpy(data + ring.head * ring.stride + ring.shift, high, 48);
	assert(uf_omcc_poll(&ctl, 1, &done) == -ENOSPC && !done && ring.held_revision == 2);
	deadline = q->held_deadline_ns;
	clock_ns += NSEC_PER_MSEC;
	assert(uf_omcc_poll(&ctl, 1, &done) == -ENOSPC && !done);
	answer(lock, NULL);
	assert(q->rx_revision == 3 && deadline && q->held_deadline_ns == deadline);
	assert(!uf_omcc_poll(&ctl, 1, &done) && done == 1);
	assert(!ring.held_revision && !q->held_deadline_ns && q->rx[0].deadline_ns == deadline);
	for (unsigned int i = 0; i < UF_OMCC_DEPTH; i++)
		answer(high, NULL);
	assert(posted == 1 + UF_OMCC_DEPTH && q->stats.stalled == 1 && !q->stats.stale);
	uf_omcc_flush(&ctl);

	start(false);
	ctl.gtc.profile.present = 1;
	ctl.gtc.profile.tconts = 8;
	packet(lock);
	packet(high);
	deadline = q->rx[1].deadline_ns;
	clock_ns += NSEC_PER_MSEC;
	answer(lock, NULL);
	clock_ns = deadline;
	assert(uf_omcc_drain_one(&ctl) == -ETIMEDOUT);
	assert(q->stats.expired == 1 && posted == 1 && q->rx_count == 1);
	uf_omcc_flush(&ctl);
}

/* New writes retain their original revision. No request crosses an assignment
 * change or shutdown, including a Get on a reused management port. */
static void stale_requests(void)
{
	struct uf_omcc_queues *q = &ctl.queues;
	u8 set[48] = { 0, 1, 0x48, 10, 0, 2, 0, 0, 0x80, 0, 7 };
	unsigned int done;

	uf_omci_finish(set);
	for (unsigned int i = 0; i < 6; i++) {
		start(false);
		deliver(0);
		if (!i)
			memcpy(data + ring.shift, set, sizeof(set));
		assert(!uf_omcc_poll(&ctl, 8, &done) && done == 1);
		switch (i) {
		case 1: ctl.gtc.epoch++; break;
		case 2: ctl.gtc.assignments.omcc++; break;
		case 3: ctl.omcc.ops.sid--; break;
		case 4: ctl.gtc.operational = 0; break;
		case 5: uf_omcc_flush(&ctl); break;
		}
		ctl.gtc.revision++;
		uf_omcc_advance_revision(&ctl);
		assert(uf_omcc_drain_one(&ctl) == (i < 4 ? -ESTALE : -ENOLINK));
		assert(q->stats.stale == (i < 4) && q->stats.rx == 1 && !q->rx_count && !posted);
		assert(!ctl.gtc.mib.sync);
		uf_omcc_flush(&ctl);
	}
}

/* Corrupt, clear, then restore the MIC in the same session. Only the
 * third descriptor can release awaiting_rx and produce a response. */
static void rx2_integrity(bool extended, unsigned int len, unsigned int extra)
{
	struct uf_omcc_queues *q = &ctl.queues;
	struct uf_rx2_format format = uf_rx2_omci_format(extended);
	unsigned int done;

	start(false);
	assert(format.extended == extended && format.count == UF_RING2_COUNT);
	assert(format.shift == ring.shift && format.stride * ring.count <= sizeof(data));
	assert(extended ? format.stride >= format.shift + UF_OMCI_MAX + UF_OMCI_EXTRA :
	       format.stride == UF_RING2_STRIDE);
	ctl.gtc.profile.extended = format.extended;
	ring.stride = format.stride;
	for (unsigned int i = 0; i < ring.count; i++)
		uf_gmac_rx_arm(&desc[i], ring.buffers + i * ring.stride, ring.stride, i == 7);
	for (unsigned int i = 0; i < 3; i++) {
		u8 *wire = data + i * ring.stride + ring.shift;

		deliver(i);
		if (extended) {
			u32 mic;

			wire[3] = 11;
			uf_put16(wire + 8, len - 14);
			memset(wire + 10, 0, len - 14);
			wire[10] = 0x80;
			mic = uf_omci_crc_n(wire, len - 4);
			uf_put16(wire + len - 4, mic >> 16);
			uf_put16(wire + len - 2, mic);
		}
		memset(wire + len, 0xa5, extra);
		desc[i].opts1 = 0x30000000U | (len + extra);
		if (!i)
			wire[len - 1] ^= 1;
		else if (i == 1)
			memset(wire + len - 4, 0, 4);
		assert(uf_omcc_poll(&ctl, 8, &done) == (i < 2 ? -EBADMSG : 0));
		assert(q->rx2_check == ((i < 2 ? 5U : 7U) << 16 | (len + extra)));
		assert(done == 1 && ring.head == i + 1 && (desc[i].opts1 & BIT(31)));
		assert(!posted && !q->tx_count && !q->failure);
		if (i < 2) {
			assert(q->awaiting_rx && !q->rx_count && !q->stats.rx && !q->drain.pending);
			assert(uf_omcc_drain_one(&ctl) == -EAGAIN);
		}
	}
	assert(!q->awaiting_rx && q->rx_count == 1 && q->stats.rx == 1 && q->drain.pending);
	assert(q->rx[q->rx_head].frame.len == len);
	assert(!uf_omcc_drain_one(&ctl) && posted == 1);
	assert(!uf_omcc_complete(&ctl, 1, true) && q->stats.tx == 1);
	uf_omcc_flush(&ctl);
}

int main(void)
{
	static const unsigned int times[] = { 0, 249, 250, 251, 1000, 12500 };
	unsigned int done;

	for (unsigned int i = 0; i < sizeof(times) / sizeof(times[0]); i++)
		timely_reply(times[i]);
	inband_requests();
	inband_extended(16, 60);
	inband_extended(48, 0);
	inband_extended(212, 0);
	inband_extended(213, 0);
	inband_extended(UF_OMCI_MAX, 0);
	provision(false);
	provision(true);
	refused_reply();
	supervised_actions();
	notice_delivery();
	notice_reset();
	notice_audit();
	line_test();
	silent_section();
	concurrent_get(false, false);
	concurrent_get(false, true);
	concurrent_get(true, false);
	concurrent_get(true, true);
	for (unsigned int when = QUEUED; when <= INBAND; when++) {
		static const u8 ops[] = { 0x49, 0x4b, 0x4c, 0x4d, 0x4e, 0x5a, 0x48 };

		for (unsigned int i = 0; i < sizeof(ops); i++)
			concurrent_request(when, ops[i]);
	}
	revision_fences();
	stale_requests();
	puts("RX1/RX2: 28 requests across ONU-G lock, retry eviction, stalled RX and stale routes");
	for (unsigned int extra = 0; extra <= 4; extra += 4) {
		rx2_integrity(false, 48, extra);
		rx2_integrity(true, 16, extra);
		rx2_integrity(true, 48, extra);
		rx2_integrity(true, UF_OMCI_MAX, extra);
	}
	puts("RX2: bad and cleared MICs refused before intact baseline and extended Get replies");
	for (unsigned int i = 0; i < 15; i++) {
		start(false);
		deliver(0);
		switch (i) {
		case 0: desc[0].addr++; break;
		case 1: desc[0].opts1 &= ~BIT(28); break;
		case 2: desc[0].opts1 |= BIT(21); break;
		case 3: desc[0].opts1 ^= BIT(30); break;
		case 4: desc[0].opts1 |= BIT(12); break;
		case 5: desc[0].opts1 -= 40; break;
		case 6: desc[0].opts1 |= 0xfff; break;
		case 7: expired = true; break;
		case 8: desc[0].opts3 ^= BIT(22); break;
		case 9: desc[0].opts3 ^= BIT(16); break;
		case 10: desc[0].opts2 ^= BIT(21); break;
		case 11: ring.epoch++; break;
		case 12: ring.gem++; break;
		case 13: ctl.gtc.revision++; break;
		case 14: memcpy(data + ring.shift, response, 48); break;
		}
		assert(uf_omcc_poll(&ctl, 8, &done) < 0 && ctl.queues.awaiting_rx);
		if (i == 1 || i == 2)
			assert(ctl.queues.rx2_check >> 16 == 1);
		if (i == 5 || i == 6)
			assert(ctl.queues.rx2_check >> 16 == 3);
		if (i >= 8 && i <= 10)
			assert(ctl.queues.rx2_check >> 16 == 2);
		if (i == 14)
			assert(ctl.queues.rx2_check == (4U << 16 | 48));
		assert(!ctl.queues.rx_count && !ctl.queues.stats.rx);
		assert(!posted && !ctl.queues.tx_count && uf_omcc_tx_health(&ctl) < 0);
		uf_omcc_flush(&ctl);
	}
	puts("OMCC duplex: first valid Get answered once at 0, 249, 250, 251, 1000 and 12500 ms; 15 invalid inputs, zero TX");
	return 0;
}
