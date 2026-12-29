// SPDX-License-Identifier: GPL-2.0-only
/* Virtual time and a clear-on-read counter. The OAM handler, report
 * encoding, queue submission, timer and work functions are the driver's. */
#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "rtl9607c_channel.h"

typedef uint64_t u64;
typedef uint32_t u32;
#define U32_MAX UINT32_MAX
#define min_t(t, a, b) ((t)(a) < (t)(b) ? (t)(a) : (t)(b))
#define container_of(p, t, field) ((t *)((char *)(p) - offsetof(t, field)))
#define to_delayed_work(w) container_of(w, struct delayed_work, work)
#define WRITE_ONCE(p, v) ((p) = (v))
#define READ_ONCE(p) (p)
#define ns_to_ktime(n) (n)
#define ASSERT_RTNL() assert(locked)
#define HRTIMER_MODE_ABS 0
#define HRTIMER_MODE_REL 1
#define mod_delayed_work(q, w, d) schedule_delayed_work(w, d)
#define schedule_delayed_work(w, d) ((w)->pending = true)
#define cancel_delayed_work(w) ((w)->pending = false)
#define hrtimer_cancel(t) ((t)->expires = 0)
enum hrtimer_restart { HRTIMER_NORESTART };
struct hrtimer { u64 expires; };
struct work_struct { int dummy; };
struct delayed_work { struct work_struct work; bool pending; };
#include "report.inc"

struct uf_controller {
	void *map;
	struct uf_channel gtc;
	struct uf_activation state;
	struct uf_error_report errors;
};
static struct uf_controller c;
static u64 now, latency;
static bool locked, busy, stopped;
static unsigned int blocks, reads, sends, acks, count, seq;
static int send_error, ack_error;
static bool stuck, unread;
static struct uf_ploam_words last_ack, staged;
static unsigned int periods[128];
static unsigned int words;

static u64 ktime_get_ns(void) { return now; }
static bool rtnl_trylock(void) { assert(!locked); return locked = !busy; }
static bool uf_rtnl_poll(struct uf_controller *p, const bool *wanted)
{
	assert(p == &c && wanted == &c.errors.armed);
	return rtnl_trylock();
}
static void rtnl_unlock(void) { ASSERT_RTNL(); locked = false; }
static void hrtimer_start(struct hrtimer *t, u64 at, int mode)
{
	if (mode == HRTIMER_MODE_REL)
		at += now;
	assert(at > now);
	t->expires = at;
}
static u64 div64_u64_rem(u64 n, u64 d, u64 *rem)
{
	assert(d);
	*rem = n % d;
	return n / d;
}
static int uf_ctl_line_ready(struct uf_controller *p, u64 epoch)
{
	ASSERT_RTNL();
	return p == &c && c.gtc.epoch == epoch ? 0 : -ESTALE;
}
static int uf_ctl_read(void *ctx, unsigned int reg, unsigned int *v)
{
	ASSERT_RTNL();
	assert(ctx == &c);
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = UF_MODE_GPON; break;
	case UF_RESET: *v = UF_RST_DONE; break;
	case UF_STATE: *v = (42 << 8) | UF_OPERATION; break;
	case UF_DS_CONFIG: *v = 0x600; break;
	case UF_DS_PLOAM: *v = 0x700; break;
	case UF_US_PLOAM: *v = 3; break;
	case UF_BIP_BLOCKS:
		*v = stuck ? U32_MAX : blocks;
		blocks = 0;
		reads++;
		return unread ? -EIO : 0;
	default: *v = 0;
	}
	return 0;
}
/* Neither BER message may sleep for queue space. Model a full queue at
 * the final room check after staging all six words, before enqueue. */
#define UF_ACK_QUEUE 0x7050c0U
#define UF_ACK_URGENT 0x100U
#define UF_ACK_ENQUEUE 1U
#define uf_guard_trip(p, reason, err) (assert(0), (err))
static bool uf_supervision_current(struct uf_controller *p) { return p == &c && locked; }
static int uf_ack_pick(struct uf_controller *p, u64 epoch, unsigned int id, bool wait)
{
	assert(!wait && !uf_ctl_line_ready(p, epoch) && id == 42);
	words = 0;
	return 0;
}
static int uf_rxtx_word(struct uf_controller *p, unsigned int i, unsigned int value)
{
	assert(p == &c && words == i && i < UF_PLOAM_WORDS && value <= 0xffff);
	staged.data[words++] = value;
	return 0;
}
static int uf_ack_ready(struct uf_controller *p, u64 epoch, unsigned int id)
{
	assert(!uf_ctl_line_ready(p, epoch) && id == 42 && words == UF_PLOAM_WORDS);
	if (staged.data[0] == 0x2a09) {
		assert(uf_ber_ack(&staged));
		return ack_error;
	}
	assert(!c.errors.ack_pending);
	assert(staged.data[0] == 0x2a08 && !staged.data[4] && !staged.data[5]);
	count = ((u32)staged.data[1] << 16) | staged.data[2];
	seq = staged.data[3] >> 8;
	sends++;
	now += latency;
	return send_error;
}
static int regmap_write(void *map, unsigned int reg, unsigned int val)
{
	assert(map == &c && reg == UF_ACK_QUEUE && val == 0x101 && words == UF_PLOAM_WORDS);
	if (uf_ber_ack(&staged)) {
		assert(!ack_error);
		last_ack = staged;
		assert(acks < sizeof(periods) / sizeof(periods[0]));
		periods[acks] = ((staged.data[2] & 255U) << 24) |
				(staged.data[3] << 8) | (staged.data[4] >> 8);
		acks++;
	} else {
		assert(!send_error);
	}
	words = 0;
	return 0;
}
static void uf_rxtx_stop(struct uf_controller *p);
#include "ber.inc"

static void uf_rxtx_stop(struct uf_controller *p)
{
	assert(p == &c && p->gtc.fault);
	stopped = true;
	uf_ctl_errors_stop(p);
}
static void request(unsigned int frames)
{
	struct uf_ploam_words m = { .data = { 0x2a12, frames >> 16, frames & 0xffff } };
	struct uf_oam_request req;

	assert(rtnl_trylock());
	assert(!uf_oam_decode(&c.state, &m, &req) && req.interval == frames);
	assert(!uf_oam_answer(&c.gtc, &c.state, &req));
	rtnl_unlock();
}
static void due(void)
{
	struct uf_error_report *r = &c.errors;

	assert(r->timer.expires && !r->work.pending);
	now = r->timer.expires;
	r->timer.expires = 0;
	assert(uf_ctl_errors_due(&r->timer) == HRTIMER_NORESTART && r->work.pending);
}
static void run(void)
{
	assert(c.errors.work.pending);
	c.errors.work.pending = false;
	uf_ctl_errors(&c.errors.work.work);
	assert(!locked);
}
static void begin(void)
{
	c = (struct uf_controller){ .map = &c, .gtc = { .epoch = 11, .operational = 1, .automatic = 1,
		.ctx = &c, .read = uf_ctl_read, .oam_ops = { .watch = uf_ctl_watch, .send = uf_ctl_oam_send } },
		.state = { .id = 42, .phase = UF_OPERATION, .serial.present = 1 } };
	now = 9000000001ULL;
	reads = sends = acks = 0;
	latency = send_error = ack_error = 0;
	stopped = stuck = unread = false;
	blocks = 99;
}

static void interval(unsigned int frames)
{
	struct uf_error_report *r = &c.errors;
	u64 period = (u64)frames * 125000, start;
	unsigned int i;

	begin();
	start = now;
	request(frames);
	assert(reads == 1 && !blocks && r->period_ns == period);
	for (i = 0; i < 17; i++) {
		assert(r->timer.expires == start + (i + 1) * period);
		blocks = i;
		now += period / 2;
		request(frames);
		assert(acks == i + 2 && reads == i + 1 && blocks == i);
		due();
		run();
		assert(sends == i + 1 && count == i && seq == (i & 15));
	}
	due();
	now += 3 * period + 1;
	latency = period + 1;
	run();
	assert(sends == 18 && r->timer.expires == start + 23 * period);
	latency = 0;
	send_error = -ENOSPC;
	blocks = 0x10002;
	due();
	run();
	assert(r->carried == 0x10002 && seq == 2 && !c.gtc.fault);
	send_error = 0;
	blocks = 5;
	due();
	run();
	assert(count == 0x10007 && seq == 2 && !r->carried);
	send_error = -ENOSPC;
	blocks = U32_MAX - 2;
	due();
	run();
	send_error = 0;
	blocks = 4;
	due();
	run();
	assert(count == U32_MAX && seq == 3);
	due();
	request(0);
	assert(!r->armed && !r->timer.expires && !r->work.pending && !r->period_ns);
	uf_ctl_errors(&r->work.work);
	assert(sends == 22 && !r->timer.expires);
	request(frames);
	due();
	busy = true;
	run();
	busy = false;
	assert(sends == 22 && !stopped && (r->work.pending || r->timer.expires));
	if (r->timer.expires)
		due();
	c.gtc.epoch++;
	run();
	assert(!r->timer.expires && !r->period_ns && sends == 22);
	request(0);
	request(frames);
	due();
	send_error = -EIO;
	run();
	assert(stopped && c.gtc.fault && !r->timer.expires);
}
static void retime(void)
{
	begin();
	request(40);
	blocks = 3;
	send_error = -ENOSPC;
	due();
	run();
	assert(c.errors.carried == 3);
	send_error = 0;
	request(80);
	assert(c.errors.carried == 3 && c.errors.timer.expires == now + 10000000);
	blocks = 4;
	due();
	run();
	assert(count == 7 && !seq && !c.errors.carried);
	/* Retain even the partial interval when a queued worker is cancelled. */
	blocks = 9;
	due();
	request(1);
	assert(!c.errors.work.pending && c.errors.carried == 9);
	blocks = 2;
	due();
	run();
	assert(count == 11 && seq == 1);
	blocks = 5;
	request(40);
	assert(c.errors.carried == 5);
	request(0);
	request(40);
	due();
	run();
	assert(!count && seq == 2);
}

static void blocked_ack(void)
{
	struct uf_error_report *r = &c.errors;
	u64 start;

	begin();
	start = now;
	ack_error = -ENOSPC;
	request(1);
	request(1);
	request(1);
	assert(!acks && r->ack_pending && reads == 1 && r->timer.expires == start + 125000);
	blocks = 3;
	due();
	run();
	assert(!acks && !sends && r->carried == 3);
	ack_error = 0;
	blocks = 4;
	due();
	run();
	assert(acks == 3 && c.gtc.report.acks == 3 && sends == 1 && !r->ack_pending && count == 7 && !seq);
	assert(periods[0] == 1 && periods[1] == 1 && periods[2] == 1);
	/* A new measurement interval must not erase an older reply. */
	ack_error = -ENOSPC;
	request(40);
	request(8000);
	start = now;
	assert(r->timer.expires == start + 1000000);
	ack_error = 0;
	due();
	run();
	assert(acks == 5 && periods[3] == 40 && periods[4] == 8000);
	assert(last_ack.data[3] == 0x1f && last_ack.data[4] == 0x4000);
	assert(sends == 1 && !r->ack_pending && r->timer.expires == start + 1000000000);
	/* A copy arriving during a retry also needs its own reply. */
	ack_error = -ENOSPC;
	request(8000);
	ack_error = 0;
	request(8000);
	if (r->ack_pending) {
		due();
		run();
	}
	assert(acks == 7 && !r->ack_pending && r->timer.expires == start + 1000000000);
	assert(periods[5] == 8000 && periods[6] == 8000);
	ack_error = -ENOSPC;
	request(32767);
	request(0);
	assert(!r->period_ns && r->ack_pending);
	ack_error = 0;
	due();
	run();
	assert(acks == 9 && periods[7] == 32767 && !periods[8] && !r->armed && !r->timer.expires);
	assert(sends == 1);
	ack_error = -ENOSPC;
	request(0);
	c.gtc.epoch++;
	ack_error = 0;
	due();
	run();
	assert(acks == 9 && !r->armed && !r->ack_pending);

	/* One slot after a period change: ACK gets the slot, all three
	 * groups of errors must survive until REI can use the next one. */
	begin();
	request(40);
	blocks = 3;
	send_error = -ENOSPC;
	due();
	run();
	blocks = 2;
	ack_error = -ENOSPC;
	request(1);
	assert(r->carried == 5 && r->ack_pending);
	blocks = 4;
	ack_error = 0;
	due();
	run();
	assert(acks == 2 && !r->ack_pending && r->carried == 9 && !c.gtc.oam.sequence);
	send_error = 0;
	due();
	run();
	assert(count == 9 && !seq && !r->carried && c.gtc.oam.sequence == 1);
	ack_error = -ENOSPC;
	request(1);
	ack_error = -EIO;
	due();
	run();
	assert(stopped && c.gtc.fault && !r->armed && !r->ack_pending);
}

/* Fill one receiver batch, then keep arriving as old ACKs leave the
 * ring. Each echoed command has distinct bits in all four octets. */
static void backlog(void)
{
	const unsigned int first = 0x8090a0b0U;
	unsigned int i, round;

	begin();
	ack_error = -ENOSPC;
	for (i = 0; i < UF_BER_BACKLOG; i++)
		request(first + i);
	assert(!acks && c.errors.ack_pending == UF_BER_BACKLOG);
	ack_error = 0;
	for (round = 0; round < 8; round++) {
		unsigned int before = acks;

		due();
		run();
		assert(acks == before + 3);
		request(first + i++);
		request(first + i++);
	}
	while (c.errors.ack_pending) {
		due();
		run();
	}
	assert(acks == i && !sends && !c.gtc.fault);
	for (i = 0; i < acks; i++)
		assert(periods[i] == first + i);
	/* A queued command must never survive the epoch it came from. */
	ack_error = -ENOSPC;
	request(80);
	request(81);
	c.gtc.epoch++;
	ack_error = 0;
	due();
	run();
	assert(!c.errors.armed && !c.errors.ack_pending && acks == i);
}

static void retry_deadline(void)
{
	u64 start;

	begin();
	start = now;
	ack_error = -ENOSPC;
	request(8000);
	now += 900000;
	request(16000);
	assert(c.errors.timer.expires == start + 1000000);
	request(0);
	assert(c.errors.timer.expires == start + 1000000);
	due();
	/* The deadline already passed while the worker waited for RTNL. */
	now += 500000;
	request(4000);
	assert(c.errors.work.pending);
	ack_error = 0;
	run();
	assert(acks == 3 && c.errors.ack_pending == 1);
	assert(c.errors.timer.expires == now + 1000000);
	due();
	run();
	assert(acks == 4 && periods[0] == 8000 && periods[1] == 16000 &&
	       periods[2] == 0 && periods[3] == 4000 && !c.errors.ack_pending);
	assert(c.errors.timer.expires == start + 1500000 + 4000 * 125000ULL);
}

static void counter(void)
{
	begin();
	blocks = U32_MAX;
	request(40);
	assert(!blocks && reads == 2 && !c.errors.carried);
	blocks = U32_MAX;
	due();
	run();
	assert(reads == 4 && sends == 1 && count == U32_MAX && !stopped);
	blocks = 5;
	due();
	run();
	assert(count == 5 && seq == 1);
	stuck = true;
	due();
	run();
	assert(stopped && c.gtc.fault && sends == 2 && !c.errors.armed);
	begin();
	request(1);
	unread = true;
	due();
	run();
	assert(stopped && c.gtc.fault && reads == 2 && !sends);
}

static void contention(void)
{
	u64 start;

	begin();
	start = now;
	request(1);
	blocks = 2;
	due();
	busy = true;
	run();
	assert(!sends && c.errors.work.pending && reads == 1);
	busy = false;
	now += 10000001;
	blocks += 5;
	run();
	assert(sends == 1 && count == 7 && !seq && c.errors.timer.expires == start + 82 * 125000);
}

int main(void)
{
	retime();
	blocked_ack();
	backlog();
	retry_deadline();
	counter();
	contention();
	interval(1);
	interval(40);
	interval(80);
	interval(81);
	interval(U32_MAX);
	return 0;
}
