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
	struct { bool running; } io;
	int (*receive_omcc)(struct uf_controller *, unsigned long long, unsigned int, unsigned int,
			    unsigned int, const unsigned char *, size_t);
};
static struct uf_controller ctl;
static struct uf_gmac_omcc_rx ring;
static struct uf_gmac_rx_desc desc[8];
static u8 data[8 * 1600];
static u64 clock_ns;
static bool expired;
static unsigned int posted;
static const u8 request[48] = { 0,1,0x49,10,0,2,0,0,0x80, [43]=40,0x86,0xd7,0xd0,0xd6 };
static const u8 response[48] = { 0,1,0x29,10,0,2,0,0,0,0x80, [43]=40,0x5b,0x7c,0x49,0x82 };

static u64 ktime_get_ns(void) { return clock_ns; }
static unsigned long long now(void *ctx) { assert(ctx == &ctl); return clock_ns; }
static bool uf_supervision_current(struct uf_controller *c) { return !expired && c->io.running; }
static bool uf_omcc_rx_bound(const struct uf_controller *c) { return c->omcc.rx == &ring; }
static void uf_omcc_rx_ready(struct uf_controller *c) { assert(c->omcc.active); }
static void uf_ctl_retire_stale(struct uf_controller *c) { assert(!c->gtc.fault); }
static void uf_rxtx_stop(struct uf_controller *c) { c->io.running = false; }
static int uf_omcc_check(struct uf_controller *c) { return uf_supervision_current(c) ? 0 : -ENOLINK; }
static int rtl9607c_gmac_submit(void *, const struct uf_gmac_omcc_tx *, const u8 *, size_t);
#include "duplex_code.h"

static int rtl9607c_gmac_submit(void *dev, const struct uf_gmac_omcc_tx *tx, const u8 *wire, size_t len)
{
	assert(dev == &ring && tx->owner == &ctl && tx->epoch == ring.epoch);
	assert(tx->sid == 127 && tx->gem == ring.gem && !uf_omcc_tx_health(&ctl));
	if (tx->extended) {
		assert(ctl.gtc.profile.extended && wire[3] == 11 && !uf_omci_integrity(wire, len));
		assert(!memcmp(response, wire, 3) && !memcmp(response + 4, wire + 4, 4));
		assert(len >= 17 && !memcmp(response + 8, wire + 10, 3));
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
	(void)ctx; (void)epoch; (void)rev; (void)p;
	assert(0);
	return -ENOLINK;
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
	expired = false;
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
	assert(!posted && q->awaiting_rx && !q->rx_count);
	clock_ns = (u64)ms * NSEC_PER_MSEC;
	assert(!uf_omcc_health(&ctl) && !uf_omcc_poll(&ctl, 8, &done) && !done);
	assert(uf_omcc_enqueue(&ctl, 11, 2, NULL, ring.gem, request, 48) == -EAGAIN);
	assert(ctl.receive_omcc(&ctl, 11, 2, 127, ring.gem, request, 48) == -ENOLINK);
	assert(!posted && !q->stats.rx && !q->tx_count && q->awaiting_rx);
	deliver(1);
	assert(!uf_omcc_poll(&ctl, 8, &done) && done == 1);
	assert(!q->awaiting_rx && q->stats.rx == 1 && q->rx_count == 1);
	assert(!posted && uf_omcc_tx_health(&ctl) == -ENOLINK);
	assert(!uf_omcc_drain_one(&ctl) && posted == 1 && q->tx_count == 1 && !q->stats.tx);
	assert(!uf_omcc_complete(&ctl, 1, true) && q->stats.tx == 1 && !q->tx_count);
	assert(uf_omcc_drain_one(&ctl) == -EAGAIN && posted == 1);
	uf_omcc_flush(&ctl);
	assert(!q->accepting && !q->awaiting_rx && uf_omcc_tx_health(&ctl) == -ENOLINK);
}

static void inband_requests(void)
{
	static const u8 tag[8] = { 0x88, 0x99, 4, 229, 0xff, 0xc5, 0, 1 };
	static const u32 sizes[] = { 60, 64, 68 };
	struct uf_omcc_queues *q = &ctl.queues;
	unsigned int i;

	for (i = 0; i < 21; i++) {
		u8 frame[72] = {0};
		u32 len = 60, epoch = 11, rev = 2, sid = 127, gem;
		int err;

		start(false);
		gem = ring.gem;
		memcpy(frame, request, 12);
		memcpy(frame + 12, tag, 8);
		memcpy(frame + 20, request + 12, 36);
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
		}
		err = uf_omcc_inband(&ctl, epoch, rev, sid, gem, frame, len);
		if (i < 3) {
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
	puts("RX1: three tagged Get requests answered, 18 invalid or stale inputs refused");
}

/* Corrupt, clear, then restore the MIC in the same session. Only the
 * third descriptor can release awaiting_rx and produce a response. */
static void rx2_integrity(bool extended, unsigned int len, unsigned int extra)
{
	struct uf_omcc_queues *q = &ctl.queues;
	unsigned int done;

	start(false);
	ctl.gtc.profile.extended = extended;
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
	for (unsigned int extra = 0; extra <= 4; extra += 4) {
		rx2_integrity(false, 48, extra);
		rx2_integrity(true, 16, extra);
		rx2_integrity(true, 48, extra);
	}
	puts("RX2: bad and cleared MICs refused before intact baseline and extended Get replies");
	for (unsigned int i = 0; i < 14; i++) {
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
		}
		assert(uf_omcc_poll(&ctl, 8, &done) < 0 && ctl.queues.awaiting_rx);
		assert(!ctl.queues.rx_count && !ctl.queues.stats.rx);
		assert(!posted && !ctl.queues.tx_count && uf_omcc_tx_health(&ctl) < 0);
		uf_omcc_flush(&ctl);
	}
	puts("OMCC duplex: first valid Get answered once at 0, 249, 250, 251, 1000 and 12500 ms; 14 routing faults, zero TX");
	return 0;
}
