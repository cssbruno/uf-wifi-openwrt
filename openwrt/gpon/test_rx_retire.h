/* SPDX-License-Identifier: GPL-2.0-only */
/* Included by the standalone IRQ harness. Exercise the adapter's actual
 * retirement function with the same simulated bus and IRQ synchronizer. */
typedef uint64_t u64;
#define UF_INITIAL 1
struct uf_gmac_omcc_rx {
	unsigned int owner, epoch, head, held_revision, gem, count;
	unsigned int desc[8];
};
struct uf_rx_state { unsigned int gate_open, irq_masked, idle; };
struct uf_rx2 { u64 retired_irq_epoch; };
struct uf_controller {
	struct { u64 epoch; bool running, power_fault, staged; struct { bool inhibited; } monitor; } io;
	struct { u64 epoch; bool automatic, fault, operational; } gtc;
	struct { unsigned int phase; } state;
	struct { bool accepting; } queues;
	struct { struct uf_gmac_omcc_rx *rx; struct uf_omcc_poller *poller; bool active; } omcc;
	bool online;
};
static struct uf_controller controller;
static struct uf_rx2 binding;
static struct uf_gmac_omcc_rx ring;
static unsigned int barriers;
static const u64 epoch = UINT64_C(0x1234567800000001);

static int memchr_inv(const void *raw, int value, size_t size)
{
	const unsigned char *p = raw;

	for (size_t i = 0; i < size; i++)
		if (p[i] != value)
			return 1;
	return 0;
}

static void dma_rmb(void)
{
	assert(!poller.lock && samples == 2 && waits == 1);
	barriers++;
}

static bool uf_omcc_rx_bound(struct uf_controller *c)
{
	return c == &controller && c->omcc.rx == &ring;
}

static bool uf_rx2_bound(struct uf_rx2 *b, struct uf_controller *c)
{
	return b == &binding && c == &controller;
}

static int uf_rx2_check(struct uf_rx2 *b, struct uf_controller *c)
{
	return uf_rx2_bound(b, c) && uf_omcc_rx_bound(c) ? 0 : -ESTALE;
}

static int uf_rx2_fenced(struct uf_rx2 *b, struct uf_controller *c)
{
	assert(!uf_rx2_check(b, c));
	return uf_rx_source_fence(&src, &poller, 11, read_engine, &bus);
}

static int uf_rx2_state(struct uf_rx2 *b, struct uf_controller *c, struct uf_rx_state *out)
{
	int masked = uf_rx_source_masked(&src);

	assert(!uf_rx2_check(b, c) && barriers == 1);
	if (masked < 0)
		return masked;
	*out = (struct uf_rx_state){ .idle = 1, .irq_masked = masked };
	return 0;
}

static int uf_rx2_pending(struct uf_rx2 *b, struct uf_controller *c)
{
	assert(!uf_rx2_check(b, c));
	return uf_rx_source_pending(&src);
}

static int uf_rx2_ack(struct uf_rx2 *b, struct uf_controller *c)
{
	assert(!uf_rx2_check(b, c) && b->retired_irq_epoch == epoch);
	return uf_rx_source_ack(&src);
}

#include "rx2_retire_body.h"

static void prepare_retirement(void)
{
	poller = (struct uf_omcc_poller){ 0 };
	reset();
	assert(!bind_source());
	ring = (struct uf_gmac_omcc_rx){ .count = 8 };
	binding = (struct uf_rx2){ 0 };
	controller = (struct uf_controller){
		.io.epoch = epoch, .gtc.epoch = epoch, .gtc.automatic = true, .gtc.fault = true,
		.omcc.rx = &ring, .omcc.poller = &poller, .state.phase = UF_INITIAL,
	};
	before = after = waits = samples = barriers = bus.reads = 0;
	bus.isr = route.pending | route.reserved;
}

static void check_retirement(void)
{
	unsigned int n, fault;
	int rc;

	prepare_retirement();
	assert(uf_rx2_retire_irq(&binding, &controller, (uint32_t)epoch) == -ESTALE);
	assert(!bus.reads && !bus.acks);
	assert(!uf_rx2_retire_irq(&binding, &controller, epoch));
	assert(bus.acks == 1 && bus.reads == 8 && bus.isr == route.reserved && !bus.masks);
	/* The same owner must not acknowledge another event on a retry. */
	bus.isr |= route.pending;
	assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EALREADY);
	assert(bus.acks == 1 && bus.reads == 8 && bus.isr == (route.pending | route.reserved));
	prepare_retirement();
	bus.isr = route.reserved;
	assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EAGAIN);
	assert(!bus.acks && !binding.retired_irq_epoch && bus.isr == route.reserved);
	for (n = 0; n < 8; n++) {
		prepare_retirement();
		ring.desc[n] = BIT(31);
		assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EBUSY);
		assert(!bus.acks && !binding.retired_irq_epoch && ring.desc[n] == BIT(31));
	}
	for (fault = 0; fault < 2; fault++) {
		/* Zero fails at write completion. Nonzero fails at a read,
		 * including the two reads after W1C has reached the device. */
		for (n = 0; n <= 8; n++) {
			prepare_retirement();
			bus.fault = fault ? 1 : -ENXIO;
			bus.fail = n;
			rc = uf_rx2_retire_irq(&binding, &controller, epoch);
			assert(rc == (fault ? -EIO : -ENXIO));
			assert(!poller.lock && !bus.masks && bus.acks == (!n || n >= 7));
			assert(bus.isr == (route.reserved | (bus.acks ? 0 : route.pending)));
			if (!n || n >= 5) {
				bus.isr |= route.pending;
				assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EALREADY);
				assert(bus.acks == (!n || n >= 7) && bus.isr == (route.pending | route.reserved));
			} else {
				assert(!binding.retired_irq_epoch);
			}
		}
	}
	prepare_retirement();
	bus.reassert = true;
	assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EBUSY);
	assert(uf_rx2_retire_irq(&binding, &controller, epoch) == -EALREADY);
	assert(bus.acks == 1 && bus.isr == (route.pending | route.reserved));
	puts("RX2 late IRQ: 8 occupied descriptors, 18 I/O faults, no retry on reassertion");
}
