// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The session owner is real. The controller below
 * is a small model that counts every power-up and refuses a wrong one. */
#include <assert.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef uint32_t u32;
typedef uint64_t u64;
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define U32_MAX UINT32_MAX
#define BIT(n) (1U << (n))
#define NSEC_PER_MSEC 1000000ULL
#define min(a, b) ((a) < (b) ? (a) : (b))
#define max(a, b) ((a) > (b) ? (a) : (b))
#define min_t(type, a, b) min((type)(a), (type)(b))
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, v) ((x) = (v))
#define container_of(p, type, member) ((type *)((char *)(p) - offsetof(type, member)))
#define ASSERT_RTNL() assert(sim.locked)
#define netdev_err(dev, ...) ((void)(dev), sim.ended++)
#define UF_OPERATION 5
#include "session_trips.h"

struct work_struct { int unused; };
struct delayed_work { struct work_struct work; void (*fn)(struct work_struct *); };
struct uf_controller {
	struct { void *conduit, *pon; struct { bool blocked; } bank; } net;
	struct { unsigned int phase; } state;
	struct { u64 epoch; } gtc;
	struct { bool owned; } fabric;
	struct {
		struct { u32 startup_timeout_ms; } line;
		enum uf_trip last_trip;
		unsigned int trips;
		bool running, power_fault, olt_disabled;
	} io;
	int (*start)(struct uf_controller *, u64);
	void (*detach)(struct uf_controller *);
};

static struct {
	bool locked, busy;
	struct delayed_work *work;
	unsigned int queued, ended, power, starts, detaches, polls;
	u32 wait;
	u64 now;
	enum uf_trip trip_attach, trip_start, trip_detach;
	int attach_error, start_error;
	bool fault_on_detach, block_on_detach, fabric_on_detach;
} sim;

static u64 ktime_get_boottime_ns(void) { return sim.now; }
static u32 msecs_to_jiffies(u32 ms) { return ms; }
static struct delayed_work *to_delayed_work(struct work_struct *w)
{
	return container_of(w, struct delayed_work, work);
}
#define INIT_DELAYED_WORK(w, f) ((w)->fn = (f))
static void schedule_delayed_work(struct delayed_work *w, u32 wait)
{
	assert(!sim.queued);
	sim.work = w;
	sim.wait = wait;
	sim.queued = 1;
}
static void cancel_delayed_work_sync(struct delayed_work *w)
{
	assert(sim.locked && (!sim.queued || sim.work == w));
	sim.queued = 0;
}
static bool uf_rtnl_poll(struct uf_controller *c, const bool *wanted)
{
	assert(c && wanted && !sim.locked);
	sim.polls++;
	if (sim.busy)
		return false;
	return sim.locked = true;
}
static void rtnl_unlock(void) { assert(sim.locked); sim.locked = false; }

#include "session_code.h"

static struct uf_controller c;
static struct uf_session s;

static void trip(enum uf_trip reason)
{
	if (reason == UF_TRIP_NONE)
		return;
	c.io.last_trip = reason;
	c.io.trips++;
}

static int model_attach(struct uf_session *session)
{
	assert(session == &s && sim.locked && !c.net.conduit);
	/* Never over a condition that needs a person. */
	assert(!c.io.power_fault && !c.net.bank.blocked && !c.fabric.owned);
	trip(sim.trip_attach);
	if (sim.attach_error)
		return sim.attach_error;
	sim.power++;
	c.net.conduit = &sim;
	return 0;
}

static int model_start(struct uf_controller *ctl, u64 epoch)
{
	assert(ctl == &c && sim.locked && c.net.conduit && epoch > c.gtc.epoch);
	sim.starts++;
	if (!sim.start_error) {
		c.gtc.epoch = epoch;
		c.state.phase = 2;
		c.io.running = true;
	}
	trip(sim.trip_start);
	return sim.start_error;
}

static void model_detach(struct uf_controller *ctl)
{
	assert(ctl == &c && sim.locked && c.net.conduit);
	sim.detaches++;
	c.net.conduit = NULL;
	c.io.running = false;
	c.state.phase = 0;
	c.io.power_fault |= sim.fault_on_detach;
	c.net.bank.blocked |= sim.block_on_detach;
	c.fabric.owned |= sim.fabric_on_detach;
	trip(sim.trip_detach);
}

static const struct uf_session_policy policy = {
	.retry = BIT(UF_TRIP_SIGNAL) | BIT(UF_TRIP_DEACTIVATED), .lock_ms = 40,
	.first_ms = 100, .max_ms = 1500,
	.rest_first_ms = 2000, .rest_max_ms = 9000, .stable_ms = 5000, .limit = 6,
};

static void fresh(void)
{
	memset(&sim, 0, sizeof(sim));
	c = (struct uf_controller){ .start = model_start, .detach = model_detach,
				    .io.line.startup_timeout_ms = 500 };
	s = (struct uf_session){ .c = &c, .attach = model_attach, .cfg = policy };
	assert(!uf_session_init(&s) && !sim.queued);
}

static int order(bool up)
{
	int err;

	sim.locked = true;
	err = uf_session_order(&s, up);
	sim.locked = false;
	return err;
}

/* The pending work runs at its time. Returns the wait it had. */
static u32 run(void)
{
	u32 wait = sim.wait;

	assert(sim.queued);
	sim.queued = 0;
	sim.now += wait * NSEC_PER_MSEC;
	sim.work->fn(&sim.work->work);
	assert(!sim.locked);
	return wait;
}

static void up(void)
{
	assert(!order(true) && run() == 0 && s.phase == UF_S_ATTACHED && sim.power == 1);
	assert(run() == policy.lock_ms && s.phase == UF_S_RUN && sim.starts == 1);
}

static void lose(enum uf_trip reason)
{
	trip(reason);
	c.io.running = false;
}

static void check_policy(void)
{
	static const struct { size_t at; } required[] = {
		{ offsetof(struct uf_session_policy, retry) },
		{ offsetof(struct uf_session_policy, lock_ms) },
		{ offsetof(struct uf_session_policy, first_ms) },
		{ offsetof(struct uf_session_policy, max_ms) },
		{ offsetof(struct uf_session_policy, rest_first_ms) },
		{ offsetof(struct uf_session_policy, rest_max_ms) },
		{ offsetof(struct uf_session_policy, stable_ms) },
		{ offsetof(struct uf_session_policy, limit) },
	};
	unsigned int i, allowed = 0;

	fresh();
	for (i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
		u32 *field = (u32 *)((char *)&s.cfg + required[i].at), saved = *field;

		*field = 0;
		assert(uf_session_init(&s) == -EINVAL);
		*field = saved;
	}
	for (i = 0; i < 32; i++) {
		s.cfg.retry = BIT(i);
		if (!uf_session_init(&s))
			allowed |= BIT(i);
	}
	assert(allowed == UF_SESSION_CAUSES);
	/* Light outside its burst, or a state no one confirmed, needs the rest. */
	assert(!(allowed & (BIT(UF_TRIP_BURST) | BIT(UF_TRIP_SHUTDOWN) | BIT(UF_TRIP_INHIBIT) |
			    BIT(UF_TRIP_SUPPLY) | BIT(UF_TRIP_ISOLATION) |
			    BIT(UF_TRIP_PROFILE) | BIT(UF_TRIP_LANE) | BIT(UF_TRIP_QUALIFY) |
			    BIT(UF_TRIP_DMA) | BIT(UF_TRIP_IRQ) | BIT(UF_TRIP_NONE))));
	/* Nothing happens before the order. */
	assert(!sim.queued && !sim.power);
}

static void check_recovery(void)
{
	static const u32 waits[] = { 100, 200, 400, 800, 1500, 1500 };
	unsigned int i;
	u64 epoch;

	fresh();
	up();
	assert(order(true) == -EALREADY);
	/* The count only starts again after a stable time in O5. */
	epoch = c.gtc.epoch;
	for (i = 0; i < 6; i++) {
		lose(UF_TRIP_SIGNAL);
		run();
		assert(!c.net.conduit && s.phase == UF_S_WAIT && s.attempts == i + 1);
		assert(run() == waits[i] && run() == policy.lock_ms && s.phase == UF_S_RUN);
		assert(c.gtc.epoch > epoch && sim.power == i + 2);
		epoch = c.gtc.epoch;
		c.state.phase = UF_OPERATION;
	}
	lose(UF_TRIP_SIGNAL);
	run();
	assert(!sim.queued && !s.wanted && s.last == -ENOLINK && sim.ended == 1 && sim.power == 7);
	assert(s.cause == UF_TRIP_SIGNAL);

	fresh();
	up();
	lose(UF_TRIP_DEACTIVATED);
	run(); run(); run();
	assert(s.attempts == 1 && s.phase == UF_S_RUN);
	for (epoch = sim.now; sim.now - epoch < 9000 * NSEC_PER_MSEC;)
		run();
	assert(s.attempts == 1); /* Still outside O5. */
	/* A delayed poll is not evidence that the line stayed in O5. */
	sim.now += policy.stable_ms * NSEC_PER_MSEC;
	c.state.phase = UF_OPERATION;
	run();
	assert(s.attempts == 1);
	for (epoch = sim.now; sim.now - epoch < 4000 * NSEC_PER_MSEC;)
		run();
	assert(s.attempts == 1);
	for (epoch = sim.now; sim.now - epoch < 1000 * NSEC_PER_MSEC;)
		run();
	assert(!s.attempts && sim.power == 2 && !sim.ended);
	/* A line that went dark is noticed soon. */
	lose(UF_TRIP_SIGNAL);
	assert(run() <= 200 && s.phase == UF_S_WAIT);
}

/* The light is missing from the first moment. */
static void check_dark_start(void)
{
	unsigned int i;

	fresh();
	sim.start_error = -ENOLINK;
	sim.trip_start = UF_TRIP_SIGNAL;
	assert(!order(true));
	for (i = 0; sim.queued; i++)
		run();
	assert(sim.power == policy.limit + 1 && i == 2 * sim.power &&
	       sim.starts == sim.power && sim.detaches == sim.power);
	assert(!s.wanted && !c.net.conduit && s.last == -ENOLINK);

	/* An error nobody explained is not a missing light. It takes a rest. */
	fresh();
	sim.start_error = -EIO;
	assert(!order(true));
	run(); run();
	assert(s.phase == UF_S_WAIT && sim.wait == policy.rest_first_ms && !c.net.conduit);
	while (sim.queued)
		run();
	assert(sim.power == policy.limit + 1 && s.last == -EIO);

	/* The light that goes away between two checks leaves no cause behind.
	 * It is a missing light only while the line starts. */
	for (i = 0; i < 2; i++) {
		fresh();
		sim.start_error = i ? -EAGAIN : -ENOLINK;
		assert(!order(true));
		run(); run();
		assert(s.phase == UF_S_WAIT && sim.wait == policy.first_ms && !c.net.conduit && sim.detaches == 1);
		sim.start_error = 0;
		run(); run();
		assert(s.phase == UF_S_RUN && sim.power == 2);
		fresh();
		sim.attach_error = i ? -EAGAIN : -ENOLINK;
		assert(!order(true));
		run();
		assert(sim.wait == policy.rest_first_ms && !sim.power);
	}

	/* A trip of an earlier attempt does not explain a new error. */
	fresh();
	trip(UF_TRIP_SIGNAL);
	sim.start_error = -EIO;
	assert(!order(true));
	run(); run();
	assert(sim.wait == policy.rest_first_ms && sim.power == 1);
}

static void check_attach(void)
{
	static const int waits[] = { -EBUSY, -EINPROGRESS };
	static const int ends[] = { -EINVAL, -EIO, -ENODEV, -ESTALE, -EPERM };
	unsigned int i;

	for (i = 0; i < 2; i++) {
		fresh();
		sim.attach_error = waits[i];
		assert(!order(true));
		run();
		assert(sim.queued && s.phase == UF_S_WAIT && !sim.power);
		sim.attach_error = 0;
		run(); run();
		assert(s.phase == UF_S_RUN && sim.power == 1);
		/* Never without a limit. */
		fresh();
		sim.attach_error = waits[i];
		assert(!order(true));
		while (sim.queued)
			run();
		assert(!s.wanted && !sim.power && s.last == waits[i]);
	}
	for (i = 0; i < 5; i++) {
		fresh();
		sim.attach_error = ends[i];
		assert(!order(true));
		run();
		assert(sim.queued && s.wanted && sim.wait == policy.rest_first_ms && !sim.power);
		sim.attach_error = 0;
		run(); run();
		assert(s.phase == UF_S_RUN && sim.power == 1);
	}
	/* Busy, but for a cause that is not brief. */
	fresh();
	sim.attach_error = -EBUSY;
	sim.trip_attach = UF_TRIP_INHIBIT;
	assert(!order(true));
	run();
	assert(sim.wait == policy.rest_first_ms && s.phase == UF_S_WAIT);
	/* start() would come after the startup limit. */
	fresh();
	c.io.line.startup_timeout_ms = policy.lock_ms;
	assert(!order(true));
	run();
	assert(sim.wait == policy.rest_first_ms && !c.net.conduit && !sim.starts);
}

/* A fault may start again too, but always dark first and after a rest that
 * grows. A stable time in service makes it the first one again. */
static void check_faults(void)
{
	static const u32 rests[] = { 2000, 4000, 8000, 9000, 9000 };
	unsigned int i, reason;

	for (reason = 1; reason < 32; reason++) {
		if (policy.retry & BIT(reason))
			continue;
		fresh();
		up();
		for (i = 0; i < ARRAY_SIZE(rests); i++) {
			lose(reason);
			run();
			assert(!c.net.conduit && s.phase == UF_S_WAIT && sim.detaches == i + 1);
			assert(run() == rests[i] && run() == policy.lock_ms && s.phase == UF_S_RUN);
			assert(sim.power == i + 2);
		}
		c.state.phase = UF_OPERATION;
		for (i = 0; s.attempts && i < 100; i++)
			run();
		assert(!s.attempts);
		lose(reason);
		run();
		assert(sim.wait == rests[0]);
	}
}

/* A dark fiber raises only the wait after a dark start. Real faults still
 * count together with dark starts in between. */
static void check_mixed(void)
{
	static const u32 rests[] = { 2000, 4000, 8000, 9000, 9000 };
	unsigned int dark, i, n;

	for (dark = 0; dark < 5; dark++) {
		fresh();
		s.cfg.limit = 99;
		up();
		for (i = 0; i < ARRAY_SIZE(rests); i++) {
			for (n = 0; n < dark; n++) {
				lose(UF_TRIP_SIGNAL);
				run();
				assert(sim.wait <= policy.max_ms && s.phase == UF_S_WAIT);
				run(); run();
				assert(s.phase == UF_S_RUN);
			}
			lose(UF_TRIP_DMA);
			run();
			assert(s.phase == UF_S_WAIT && sim.wait == rests[i]);
			assert(s.attempts == (i + 1) * (dark + 1));
			run(); run();
			assert(s.phase == UF_S_RUN);
		}
		assert(!order(false) && !order(true));
		run(); run();
		lose(UF_TRIP_DMA);
		run();
		assert(sim.wait == rests[0]);
	}
}

/* Only a line that nobody confirmed dark stays off. */
static void check_bars(void)
{
	unsigned int i, reason;

	for (reason = 1; reason < 32; reason++) {
		fresh();
		up();
		sim.fault_on_detach = true;
		lose(reason);
		run();
		assert(!sim.queued && !s.wanted && sim.power == 1 && !c.net.conduit);
	}
	for (i = 0; i < 6; i++) {
		fresh();
		up();
		switch (i) {
		case 0: sim.fault_on_detach = true; break;
		case 1: sim.block_on_detach = true; break;
		case 2: sim.fabric_on_detach = true; break;
		case 3: c.io.power_fault = true; break;
		case 4: c.net.bank.blocked = true; break;
		case 5: c.fabric.owned = true; break;
		}
		lose(UF_TRIP_SIGNAL);
		run();
		assert(!sim.queued && !s.wanted && sim.power == 1);
		assert(order(true) == -EIO && !sim.queued);
	}
	/* An order to be silent. The line comes back to listen, and stays. */
	fresh();
	s.cfg.retry |= BIT(UF_TRIP_DISABLED);
	up();
	c.io.olt_disabled = true;
	lose(UF_TRIP_DISABLED);
	run();
	assert(!c.net.conduit && sim.queued && s.phase == UF_S_WAIT);
	run(); run();
	assert(s.phase == UF_S_RUN && sim.power == 2 && c.io.running && c.io.olt_disabled);
	for (i = 0; i < 20; i++)
		run();
	assert(sim.power == 2 && s.phase == UF_S_RUN);
	/* During the wait. */
	fresh();
	up();
	lose(UF_TRIP_SIGNAL);
	run();
	c.io.power_fault = true;
	run();
	assert(!sim.queued && !s.wanted && sim.power == 1);
	/* A stop in service without a cause of its own starts again, at most
	 * as often as any other. An earlier trip says nothing about it. */
	fresh();
	up();
	c.io.running = false;
	run();
	assert(!c.net.conduit && s.phase == UF_S_WAIT && s.attempts == 1);
	run(); run();
	assert(s.phase == UF_S_RUN && sim.power == 2);
	for (i = 0; sim.queued && i < 100; i++) {
		if (s.phase == UF_S_RUN)
			c.io.running = false;
		run();
	}
	assert(!sim.queued && sim.power == policy.limit + 1 && s.last == -ENOLINK);
	/* The shutdown adds its own trip. The first cause still decides. */
	fresh();
	up();
	sim.trip_detach = UF_TRIP_SHUTDOWN;
	lose(UF_TRIP_SIGNAL);
	run();
	assert(sim.queued && s.phase == UF_S_WAIT && s.cause == UF_TRIP_SIGNAL);
	run(); run();
	assert(s.phase == UF_S_RUN && sim.power == 2);
	/* The page keeps the cause until the next one, or a new order. */
	assert(s.cause == UF_TRIP_SIGNAL);
	sim.trip_detach = UF_TRIP_NONE;
	lose(UF_TRIP_BURST);
	run();
	assert(s.cause == UF_TRIP_BURST);
	run(); run();
	c.io.running = false;
	run();
	assert(s.cause == UF_TRIP_NONE);
	run(); run();
	lose(UF_TRIP_DEACTIVATED);
	run();
	assert(s.cause == UF_TRIP_DEACTIVATED && !order(false) && !order(true) && s.cause == UF_TRIP_NONE);
}

static void check_withdrawal(void)
{
	unsigned int i, detached;

	for (i = 0; i < 4; i++) {
		fresh();
		if (i == 0)
			assert(!order(true));
		if (i == 1)
			assert(!order(true) && !run());
		if (i >= 2)
			up();
		if (i == 3) {
			lose(UF_TRIP_SIGNAL);
			run();
		}
		detached = sim.detaches;
		assert(!order(false) && !sim.queued && !s.wanted && !c.net.conduit);
		assert(sim.detaches == detached + (i == 1 || i == 2) && !s.last);
		assert(!order(false) && sim.detaches == detached + (i == 1 || i == 2));
	}
	/* Withdrawing is not undone, and a new order starts from zero. */
	assert(!order(true) && !s.attempts);
	/* Someone else detaches, or attaches a line of their own. */
	for (i = 0; i < 2; i++) {
		fresh();
		up();
		c.net.conduit = i ? &c : NULL;
		c.gtc.epoch += i;
		run();
		assert(!sim.queued && !s.wanted && !sim.detaches && s.last == -ENODEV);
	}
	fresh();
	c.net.conduit = &c;
	assert(order(true) == -EBUSY && !sim.queued);
	/* RTNL is held elsewhere: try again, and never step without it. */
	fresh();
	assert(!order(true));
	sim.busy = true;
	for (i = 0; i < 5; i++)
		run();
	assert(sim.queued && sim.wait == 1 && !sim.power && sim.polls == 5);
	s.wanted = false;
	run();
	assert(!sim.queued);
}

int main(void)
{
	check_policy();
	check_recovery();
	check_dark_start();
	check_attach();
	check_faults();
	check_mixed();
	check_bars();
	check_withdrawal();
	puts("Session owner: explicit order, a rest after a fault and no restart from an unconfirmed stop");
	return 0;
}
