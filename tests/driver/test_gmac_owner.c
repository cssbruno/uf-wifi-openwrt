// SPDX-License-Identifier: GPL-2.0-only
/* Check the GMAC publication protocol without requesting any host IRQ. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

typedef uint32_t u32;
#define U32_MAX UINT32_MAX
#define ASSERT_RTNL() ((void)0)
#define READ_ONCE(x) (x)
#define smp_load_acquire(p) (*(p))
#define smp_store_release(p, value) (*(p) = (value))
#define spin_lock_irqsave(p, flags) do { assert(!*(p)); *(p) = true; (flags) = 1; } while (0)
#define spin_unlock_irqrestore(p, flags) do { assert(*(p) && (flags)); *(p) = false; } while (0)
struct uf_gmac_tx_port {
	struct { bool lock; } poller;
};
#include "rtl9607c_gmac_irq.h"

static struct uf_gmac_tx_port port, other;
static unsigned int callbacks;
static int stop_error;
static bool change;

int uf_rx2_before_stop(struct uf_gmac_tx_port *p, const struct uf_gmac_irq_ref *ref)
{
	assert(p == &port && !p->poller.lock && uf_gmac_irq_live(ref, p, 29));
	callbacks++;
	if (change)
		((struct uf_gmac_irq_owner *)ref->owner)->sequence += 2;
	return stop_error;
}

static void refused(const struct uf_gmac_irq_owner *o, const struct uf_gmac_tx_port *p, unsigned int irq)
{
	struct uf_gmac_irq_owner guard = { 0 };
	struct uf_gmac_irq_ref ref = { .owner = &guard, .sequence = 55 };

	assert(uf_gmac_irq_capture(&ref, o, p, irq) == -ENODEV);
	assert(ref.owner == &guard && ref.sequence == 55);
}

static void cycle(u32 start)
{
	struct uf_gmac_irq_owner state = {
		.port = &port, .irq = 29, .sequence = start, .self = &state
	};
	struct uf_gmac_irq_ref old, fresh;
	struct uf_gmac_irq_owner copy;

	assert(!(start & 1));
	refused(&state, &port, 29);
	uf_gmac_irq_opened(&state, &port, 29);
	assert(!uf_gmac_irq_capture(&old, &state, &port, 29));
	assert(old.sequence == start + 1);
	assert(uf_gmac_irq_live(&old, &port, 29));
	assert(!uf_gmac_irq_live(&old, &other, 29));
	assert(!uf_gmac_irq_live(&old, &port, 30));
	copy = state;
	refused(&copy, &port, 29);
	refused(&state, &port, 0);
	refused(&state, &port, 30);
	refused(&state, &other, 29);
	refused(&state, NULL, 29);

	assert(!uf_gmac_irq_stopping(&state, &port, 29));
	assert(!port.poller.lock);
	assert(uf_gmac_irq_original(&old, &port));
	assert(!uf_gmac_irq_live(&old, &port, 29));
	refused(&state, &port, 29);
	uf_gmac_irq_opened(&state, &port, 29);
	assert(!uf_gmac_irq_original(&old, &port));
	assert(!uf_gmac_irq_live(&old, &port, 29));
	if (start == U32_MAX - 3) {
		assert(state.sequence == U32_MAX);
		refused(&state, &port, 29);
		assert(uf_gmac_irq_stopping(&state, &port, 29) == -ENODEV);
		uf_gmac_irq_opened(&state, &port, 29);
		assert(state.sequence == U32_MAX);
		refused(&state, &port, 29);
	} else {
		assert(!uf_gmac_irq_capture(&fresh, &state, &port, 29));
		assert(fresh.sequence == start + 3 && uf_gmac_irq_live(&fresh, &port, 29));
		assert(!uf_gmac_irq_stopping(&state, &port, 29));
		assert(!uf_gmac_irq_original(&old, &port));
	}
}

static void check_stopping(void)
{
	static const int errors[] = { -EBUSY, -EIO, -ENODEV, -ESTALE, -ETIMEDOUT };
	struct uf_gmac_irq_owner o;
	struct uf_gmac_irq_ref ref;
	unsigned int i, n;

	for (i = 0; i < sizeof(errors) / sizeof(*errors); i++) {
		o = (struct uf_gmac_irq_owner){ 0 };
		uf_gmac_irq_opened(&o, &port, 29);
		assert(!uf_gmac_irq_capture(&ref, &o, &port, 29));
		stop_error = errors[i];
		n = callbacks;
		assert(uf_gmac_irq_stopping(&o, &port, 29) == stop_error);
		assert(!port.poller.lock && !uf_gmac_irq_live(&ref, &port, 29));
		assert(uf_gmac_irq_original(&ref, &port) && callbacks == n + 1);
		assert(uf_gmac_irq_stopping(&o, &port, 29) == -ENODEV && callbacks == n + 1);
	}
	stop_error = 0;
	for (i = 0; i < 5; i++) {
		o = (struct uf_gmac_irq_owner){ 0 };
		uf_gmac_irq_opened(&o, &port, 29);
		n = callbacks;
		change = i == 4;
		if (i == 3)
			o.self = NULL;
		assert(uf_gmac_irq_stopping(&o, i ? &port : &other, i == 1 ? 0 : i == 2 ? 30 : 29)
		       == (change ? -ESTALE : -ENODEV));
		assert(callbacks == n + change && o.sequence == U32_MAX && !port.poller.lock && !other.poller.lock);
	}
	puts("GMAC stop: 5 retained claims, 4 invalid registrations, 1 sequence change");
}

int main(void)
{
	struct uf_gmac_irq_owner o;
	struct uf_gmac_irq_ref ref;
	unsigned int i;

	refused(NULL, &port, 29);
	for (i = 0; i < 4096; i++)
		cycle(2 * i);
	cycle(0x7ffffffeU);
	cycle(U32_MAX - 5);
	cycle(U32_MAX - 3);
	for (i = 0; i < 7; i++) {
		o = (struct uf_gmac_irq_owner){ 0 };
		uf_gmac_irq_opened(&o, &port, 29);
		assert(!uf_gmac_irq_capture(&ref, &o, &port, 29));
		if (i)
			assert(!uf_gmac_irq_stopping(&o, &port, 29));
		switch (i) {
		case 0: uf_gmac_irq_opened(&o, &port, 29); break;
		case 1: uf_gmac_irq_opened(&o, &other, 29); break;
		case 2: uf_gmac_irq_opened(&o, &port, 30); break;
		case 3: uf_gmac_irq_opened(&o, NULL, 29); break;
		case 4: uf_gmac_irq_opened(&o, &port, 0); break;
		case 5: assert(uf_gmac_irq_stopping(&o, &port, 29) == -ENODEV); break;
		case 6: o.self = NULL; uf_gmac_irq_opened(&o, &port, 29); break;
		}
		assert(o.sequence == U32_MAX && !uf_gmac_irq_original(&ref, &port));
		refused(&o, &port, 29);
	}
	assert(callbacks == 4099 * 2 - 1 + 6);
	check_stopping();
	puts("GMAC IRQ owner: 4099 reopen cycles and 7 invalid transitions, no stale registration accepted.");
	return 0;
}
