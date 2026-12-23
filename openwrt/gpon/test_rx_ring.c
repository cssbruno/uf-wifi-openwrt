// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
/* Standalone Kbuild object in drivers/net/dsa/rtl960x. */
#include "../../ethernet/realtek/rtl960x_gmac.h"
#include "rtl9607c_rx_ring.h"
#include "rtl9607c_rx_gate.h"
#include "rtl9607c_rx2.h"

#define CHECK_RX2(fn) static typeof(uf_rx2_##fn) * const __used keep_uf_rx2_##fn = uf_rx2_##fn
CHECK_RX2(bind);
CHECK_RX2(acquire);
CHECK_RX2(management);
CHECK_RX2(attach);
CHECK_RX2(attach_queues);
CHECK_RX2(pending);
CHECK_RX2(mask);
CHECK_RX2(ack);
CHECK_RX2(state);
CHECK_RX2(publish);
CHECK_RX2(readback);
CHECK_RX2(gate);
CHECK_RX2(halt);
CHECK_RX2(fenced);
CHECK_RX2(retire_irq);
CHECK_RX2(unbind);
CHECK_RX2(before_stop);
#undef CHECK_RX2

static_assert(UF_GATE_ROUTE == GMAC_RX_RING_ROUTE);
static_assert(UF_GATE_IO1 == GMAC_IO_CMD1 && UF_GATE_MULTI == IO_CMD1_EN_RX_MRING);
static_assert(UF_GATE_RX2 == IO_CMD1_RX_RING2);
static_assert(UF_GATE_PRI_FIELDS == (RX_RING_ROUTE_PRI_7 | RX_RING_ROUTE_PRI_6 |
				    RX_RING_ROUTE_PRI_5 | RX_RING_ROUTE_PRI_4 |
				    RX_RING_ROUTE_PRI_3 | RX_RING_ROUTE_PRI_2 |
				    RX_RING_ROUTE_PRI_1 | RX_RING_ROUTE_PRI_0));
static typeof(uf_gate_open) * const __used keep_uf_gate_open = uf_gate_open;
static typeof(uf_gate_close) * const __used keep_uf_gate_close = uf_gate_close;
static typeof(uf_gate_state_locked) * const __used keep_uf_gate_state_locked = uf_gate_state_locked;
static_assert(UF_RING2_BASE == GMAC_RXFDP2);
static_assert(UF_RING2_SIZE == GMAC_RX_DESC_OFFSET_AND_SIZE2);
static_assert(UF_RING2_CPU == GMAC_RX_CPU_DESC_NUM2);
static_assert(UF_RING2_THRESHOLD == GMAC_RX_DESC_THRESHOLD2);
static_assert(UF_RING2_ENABLE == IMR0_ROK2);
static_assert(GMAC_MSR == 0x58 && GMAC_RX_PSE_DES_THRES_H == 0x142c);
static_assert(GMAC_TXFDP1 == 0x1300 && GMAC_TXCDO1 == 0x1304);
static_assert(GMAC_RXFDP == 0x13f0 && GMAC_RXCDO_AND_SIZE == 0x13f4);
static typeof(uf_ring2_publish) * const __used keep_uf_ring2_publish = uf_ring2_publish;
static typeof(uf_ring2_readback) * const __used keep_uf_ring2_readback = uf_ring2_readback;
#else
/* Model bus operations only. The kernel guest additionally exercises
 * the real DMA allocation, poller, source, controller and regmap code. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "rtl9607c_data.h"

#define BIT(n) (1U << (n))
#define ASSERT_RTNL() ((void)0)
#define lockdep_assert_held(ptr) assert(*(ptr))
#define spin_lock_irqsave(ptr, f) do { assert(!*(ptr)); *(ptr) = true; (f) = 1; } while (0)
#define spin_unlock_irqrestore(ptr, f) do { assert(*(ptr) && (f)); *(ptr) = false; } while (0)
#define dma_wmb() do { assert(port.poller.lock); sim.barriers++; } while (0)
#define UF_GMAC_IO1_MASK (0x70000000U | BIT(16))
#define UF_GMAC_IO1_REQUIRED (3U << 28 | BIT(16))
#define UF_RX_IMR0 0xd0U
#define UF_RX_ISR1 0xd8U
#define lockdep_assert_irqs_disabled() assert(port.poller.lock)
typedef uint64_t u64;
typedef uint32_t u32;
#include "queue_observation.h"
struct uf_controller { unsigned int id; };
static struct uf_controller ctl, other;
struct uf_rx_state { unsigned int gate_open, idle, irq_masked; };
struct uf_omcc_poller {
	bool lock, enabled, armed, interrupt, waiting, failed;
	struct uf_controller *owner;
};
struct uf_gmac_omcc_rx {
	unsigned int base, count, stride, shift, epoch;
	struct uf_controller *owner;
	bool pristine, valid;
};
struct regmap { unsigned int words[4]; int *dev; };
struct uf_rx_source { struct regmap *map; bool *lock; unsigned int enable; };
struct uf_rx_layout { unsigned int base, count, stride, shift; };
struct uf_gmac_tx_ring { int *dev; };
struct uf_gmac_tx_port {
	struct uf_gmac_tx_ring *ring;
	struct uf_gmac_omcc_rx *rx;
	struct uf_omcc_poller poller;
};
typedef int (*uf_rx_engine_read)(void *, unsigned int *, unsigned int *);

static int device, foreign;
static struct regmap bus;
static struct uf_gmac_omcc_rx rx;
static struct uf_gmac_tx_ring tx = { &device };
static struct uf_rx_source source;
static struct uf_rx_layout input;
static struct uf_gmac_tx_port port;
static struct ring_sim {
	unsigned int calls, fail_at, writes, barriers, bases, samples, drop, stage, drift;
	int error, pending, masked, engine_error, shape_error;
	unsigned int open, idle, stride, shift;
	unsigned int io, route, commands, gate_calls, gate_fail;
	unsigned int scans, scan_fault;
	bool lost_feedback, lose_close;
	bool omit_idle, omit_stride, omit_shift;
	unsigned int replace_ring;
	unsigned int status_word, format_word, fault_reg, reads;
	bool follow_gate, omit_word;
	unsigned int tx_word, tx_reads;
	unsigned int data_word, data_reads, stages, inject, tweak;
	u64 now;
} sim;

static int *regmap_get_device(struct regmap *map) { return map->dev; }
static bool uf_gmac_omcc_rx_valid(const struct uf_gmac_omcc_rx *r) { return r && r->valid; }
static int uf_gmac_omcc_rx_pristine(const struct uf_gmac_omcc_rx *r)
{
	assert(!port.poller.lock && !port.poller.armed && !sim.open && sim.idle);
	assert(sim.masked == 1 && !sim.pending);
	sim.scans++;
	switch (sim.scan_fault) {
	case 1: sim.route ^= BIT(0); break;
	case 2: port.poller.armed = true; break;
	case 3: sim.pending = 1; break;
	case 4: sim.idle = 0; break;
	case 5: sim.masked = 0; break;
	case 6: rx.epoch++; break;
	case 7: bus.words[0] ^= 4; break;
	case 8: bus.words[1] ^= 1; break;
	case 9: bus.words[1] ^= BIT(5); break;
	case 10: bus.words[2] ^= BIT(13); break;
	case 11: sim.stride += 4; break;
	case 12: sim.shift++; break;
	case 13: bus.words[3] ^= 1; break;
	}
	return r->pristine ? 0 : -ESTALE;
}
static int uf_rx_source_masked(struct uf_rx_source *s)
{
	assert(s == &source && *s->lock);
	return sim.masked;
}
static int uf_rx_source_pending(struct uf_rx_source *s)
{
	assert(s == &source && *s->lock);
	return sim.pending;
}
static int regmap_read(struct regmap *, unsigned int, unsigned int *);
static int regmap_update_bits(struct regmap *, unsigned int, unsigned int, unsigned int);
static int regmap_write(struct regmap *, unsigned int, unsigned int);
#include "rtl9607c_rx_ring.h"
#include "rtl9607c_rx_gate.h"
static u64 ktime_get_boottime_ns(void) { return sim.now; }
#include "rtl9607c_data_feedback.h"

static struct uf_ring2 ring;

static int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	if (reg == 0x100c) {
		assert(map == &bus && !port.poller.lock && sim.stages == 1);
		sim.data_reads++;
		if (!sim.omit_word)
			*value = sim.data_word;
		return sim.error;
	}
	if (reg == 0x1008) {
		assert(map == &bus && !port.poller.lock);
		sim.tx_reads++;
		if (!sim.omit_word)
			*value = sim.tx_word;
		return sim.error;
	}
	assert(map == &bus && port.poller.lock);
	if (reg == 0x1000 || reg == 0x1004) {
		sim.reads++;
		if (reg == sim.fault_reg && (sim.error || sim.omit_word))
			return sim.error;
		if (reg == 0x1004)
			*value = sim.format_word;
		else if (sim.follow_gate)
			*value = BIT(31) | (sim.open << 6) | (!sim.idle << 14);
		else
			*value = sim.status_word;
		return 0;
	}
	if (reg == 0x1370 || reg == 0x1438) {
		if (++sim.gate_calls == sim.gate_fail && sim.error)
			return sim.error;
		*value = reg == 0x1370 ? sim.route : sim.io;
		return 0;
	}
	assert(reg >= 0x1390 && reg <= 0x139c && !(reg & 3));
	if (++sim.calls == sim.fail_at && sim.error)
		return sim.error;
	*value = bus.words[(reg - 0x1390) / 4];
	return 0;
}

static int regmap_write(struct regmap *map, unsigned int reg, unsigned int value)
{
	unsigned int i = (reg - 0x1390) / 4;

	if (reg == 0x1438) {
		assert(map == &bus && port.poller.lock);
		assert((sim.io ^ value) == BIT(17));
		sim.commands++;
		if (sim.lose_close && !(value & BIT(17)))
			return -ENXIO;
		sim.io = value;
		if (!sim.lost_feedback)
			sim.open = !!(value & BIT(17));
		return ++sim.gate_calls == sim.gate_fail ? sim.error : 0;
	}
	assert(map == &bus && port.poller.lock && i < 3);
	if (!i) {
		assert(reg == 0x1390 && value == rx.base && sim.barriers == 1);
		sim.bases++;
	} else {
		unsigned int mask = i == 1 ? ring.size_mask : ring.cpu_mask;

		assert(!(~mask & (bus.words[i] ^ value)) && !sim.barriers);
	}
	if (++sim.writes != sim.drop)
		bus.words[i] = value;
	return ++sim.calls == sim.fail_at ? sim.error : 0;
}

static int regmap_update_bits(struct regmap *map, unsigned int reg, unsigned int mask,
			      unsigned int value)
{
	unsigned int old = ~value;
	int rc = regmap_read(map, reg, &old);

	assert((reg == 0x1438 && mask == BIT(17)) ||
	       (reg == 0x1394 && mask == ring.size_mask) ||
	       (reg == 0x1398 && mask == ring.cpu_mask));
	assert(!(value & ~mask));
	if (rc || (old & mask) == value)
		return rc;
	return regmap_write(map, reg, (old & ~mask) | value);
}

static int read_engine(void *ctx, unsigned int *open, unsigned int *idle)
{
	assert(ctx == &bus && port.poller.lock);
	if (++sim.samples == sim.stage) {
		switch (sim.drift) {
		case 1: sim.open = 1; break;
		case 2: sim.idle = 0; break;
		case 3: sim.pending = 1; break;
		case 4: bus.words[1] ^= ring.offset_mask; break;
		case 5: bus.words[3] ^= ring.threshold_mask; break;
		case 6: sim.stride += 4; break;
		case 7: bus.words[1] ^= ring.size_mask; break;
		case 8: bus.words[2] ^= ring.cpu_mask; break;
		}
	}
	if (sim.replace_ring >= 3) {
		static struct uf_gmac_omcc_rx replacement;

		replacement = rx;
		port.rx = sim.replace_ring == 3 ? NULL : &replacement;
	}
	*open = sim.open;
	if (!sim.omit_idle)
		*idle = sim.idle;
	return sim.engine_error;
}

static int read_shape(void *ctx, unsigned int *stride, unsigned int *shift)
{
	static struct uf_gmac_omcc_rx replacement;

	assert(ctx == &bus && port.poller.lock);
	if (sim.replace_ring == 1 || sim.replace_ring == 2) {
		replacement = rx;
		port.rx = sim.replace_ring == 1 ? NULL : &replacement;
	}
	if (!sim.omit_stride)
		*stride = sim.stride;
	if (!sim.omit_shift)
		*shift = sim.shift;
	return sim.shape_error;
}

static void setup(unsigned int n, unsigned int a, unsigned int b)
{
	assert(!port.poller.lock);
	port = (struct uf_gmac_tx_port){ .ring = &tx, .rx = &rx };
	source = (struct uf_rx_source){ .map = &bus, .lock = &port.poller.lock, .enable = BIT(1) };
	ring = (struct uf_ring2){
		.port = &port, .source = &source, .encoding = UF_RING2_COUNT_MINUS_ONE,
		.size_mask = 0x7ffU << a, .cpu_mask = 0x7ffU << b,
		.offset_mask = a ? 1U : BIT(31), .threshold_mask = 0xff, .threshold = 13,
		.engine = read_engine, .shape = read_shape, .ctx = &bus,
	};
	bus = (struct regmap){
		.words = { 0, ~(ring.size_mask | ring.offset_mask), ~ring.cpu_mask, 0x550d },
		.dev = &device,
	};
	rx = (struct uf_gmac_omcc_rx){ 0x102000, n, 2048, 2, 37, &ctl, true, true };
	input = (struct uf_rx_layout){ rx.base, n, rx.stride, rx.shift };
	sim = (struct ring_sim){ .masked = 1, .idle = 1, .stride = 2048, .shift = 2 };
}

static int observe(void)
{
	struct uf_rx_layout out = { 0xa1, 0xa2, 0xa3, 0xa4 };
	unsigned int writes = sim.writes;
	int rc = uf_ring2_readback(&ring, &out);

	assert(writes == sim.writes && !port.poller.lock);
	if (!rc)
		assert(out.base == rx.base && out.count == rx.count &&
		       out.stride == rx.stride && out.shift == rx.shift);
	else
		assert(out.base == 0xa1 && out.count == 0xa2 && out.stride == 0xa3 && out.shift == 0xa4);
	return rc;
}

static void check_fields(void)
{
	unsigned int n, a, b, i, j, layouts = 0, refused = 0;
	const unsigned int masks[] = { ~0U, 0x7ffU << 5, 0x7ffU << 13, 0xff };

	for (n = 8; n <= 2048; n *= 2)
		for (a = 0; a <= 21; a++)
			for (b = 0; b <= 21; b++) {
				setup(n, a, b);
				assert(!uf_ring2_publish(&ring, &input));
				assert(sim.writes == 3 && sim.bases == 1 && sim.samples == 5);
				assert(sim.scans == 1);
				assert((bus.words[1] & ring.size_mask) == (n - 1) << a);
				assert((bus.words[2] & ring.cpu_mask) == (n - 1) << b);
				port.poller.enabled = true;
				sim.open = 1;
				bus.words[1] |= ring.offset_mask;
				assert(!observe());
				layouts++;
			}
	setup(8, 5, 13);
	assert(!uf_ring2_publish(&ring, &input));
	bus.words[1] |= ring.offset_mask;
	assert(observe() == -ESTALE);
	bus.words[1] &= ~ring.offset_mask;
	sim.idle = 0;
	assert(observe() == -EBUSY);
	sim.open = 1;
	assert(!observe());
	sim.omit_idle = true;
	assert(observe() == -EIO);
	sim.omit_idle = false;
	sim.open = 2;
	assert(observe() == -EIO);
	sim.open = 1;
	for (i = 0; i < 4; i++)
		for (j = 0; j < 32; j++) {
			bus.words[i] ^= BIT(j);
			assert(observe() == ((masks[i] & BIT(j)) ? -ESTALE : 0));
			refused += !!(masks[i] & BIT(j));
			bus.words[i] ^= BIT(j);
		}
	assert(layouts == 4356 && refused == 62);
	puts("Ring 2: 4356 layouts, 62 changed bits refused, 66 outside immutable masks");
	puts("Ring 2: closed cursor, busy engine and two incomplete or invalid states refused");
}

static void check_ring_replacement(void)
{
	unsigned int i;

	for (i = 1; i <= 4; i++) {
		setup(8, 5, 13);
		sim.replace_ring = i;
		assert(uf_ring2_publish(&ring, &input) == -ESTALE);
		assert(!sim.writes && sim.scans == (i <= 2) && !port.poller.lock);

		setup(8, 5, 13);
		assert(!uf_ring2_publish(&ring, &input));
		sim.replace_ring = i;
		assert(observe() == -ESTALE);
	}
	puts("Ring 2: missing and substituted storage rejected during publication and readback");
}

static void check_failures(void)
{
	unsigned int i, j, cases = 0;
	int rc;

	for (i = 0; i < 2; i++)
		for (j = 1; j <= 26; j++) {
			setup(8, 5, 13);
			sim.fail_at = j;
			sim.error = i ? 1 : -ENXIO;
			rc = uf_ring2_publish(&ring, &input);
			if (!rc)
				rc = observe();
			if (!rc)
				rc = observe();
			assert(rc == (i ? -EIO : -ENXIO) && sim.calls == j);
			assert(!port.poller.lock && sim.bases == (j >= 14));
		}
	for (i = 1; i <= 3; i++) {
		setup(8, 5, 13);
		sim.drop = i;
		assert(uf_ring2_publish(&ring, &input) == -EIO && sim.writes == i);
	}
	for (i = 1; i <= 4; i++)
		for (j = 1; j <= 8; j++) {
			if ((j == 7 && i == 1) || (j == 8 && i < 3))
				continue;
			setup(8, 5, 13);
			sim.stage = i + 1;
			sim.drift = j;
			assert(uf_ring2_publish(&ring, &input) < 0);
			assert(sim.writes == i - 1 && sim.bases == (i == 4));
			cases++;
		}
	assert(cases == 29);
	for (i = 1; i <= 3; i++) {
		setup(8, 5, 13);
		sim.stage = 1;
		sim.drift = i;
		assert(uf_ring2_publish(&ring, &input) == -EBUSY);
		assert(!sim.scans && !sim.writes && !port.poller.lock);
	}
	puts("Ring 2: 52 I/O faults, 3 lost writes and 29 mid-publication changes");
	puts("Ring 2: open, busy and pending states refused before scanning");
}

static void check_refusals(void)
{
	unsigned int i;

	for (i = 0; i < 38; i++) {
		setup(8, 5, 13);
		switch (i) {
		case 0: ring.port = NULL; break;
		case 1: port.ring = NULL; break;
		case 2: ring.source = NULL; break;
		case 3: source.map = NULL; break;
		case 4: source.lock = NULL; break;
		case 5: bus.dev = &foreign; break;
		case 6: source.enable = BIT(0); break;
		case 7: source.enable = BIT(2); break;
		case 8: ring.encoding = UF_RING2_UNKNOWN; break;
		case 9: ring.size_mask = 0; break;
		case 10: ring.cpu_mask = 3; break;
		case 11: ring.size_mask = 0x101; break;
		case 12: ring.offset_mask = 0; break;
		case 13: ring.offset_mask = ring.size_mask; break;
		case 14: ring.threshold_mask = 0; break;
		case 15: ring.threshold = 0x100; break;
		case 16: ring.shape = NULL; break;
		case 17: ring.engine = NULL; break;
		case 18: rx.valid = false; break;
		case 19: rx.owner = NULL; break;
		case 20: rx.epoch = 0; break;
		case 21: rx.pristine = false; break;
		case 22: input.base ^= 4; break;
		case 23: input.count *= 2; break;
		case 24: input.stride -= 4; break;
		case 25: input.shift++; break;
		case 26: port.poller.enabled = true; break;
		case 27: port.poller.owner = &ctl; break;
		case 28: port.poller.armed = true; break;
		case 29: port.poller.interrupt = true; break;
		case 30: sim.masked = 0; break;
		case 31: sim.masked = -EIO; break;
		case 32: sim.omit_idle = true; break;
		case 33: sim.omit_stride = true; break;
		case 34: sim.omit_shift = true; break;
		case 35: sim.engine_error = 1; break;
		case 36: sim.shape_error = -ENXIO; break;
		case 37: sim.pending = -ENXIO; break;
		}
		assert(uf_ring2_publish(&ring, &input) < 0);
		assert(!sim.writes && !sim.barriers && !port.poller.lock);
	}
	puts("Ring 2: 38 refusals before any register write");
}

static struct uf_rx_gate gate;

static void gate_setup(unsigned int selector, unsigned int priorities)
{
	unsigned int i;

	setup(8, 5, 13);
	assert(!uf_ring2_publish(&ring, &input));
	sim.scans = 0;
	port.poller.owner = &ctl;
	port.poller.enabled = port.poller.interrupt = true;
	gate = (struct uf_rx_gate){ .ring = &ring, .policy = UF_GATE_ISOLATED_RX2,
				    .priorities = priorities, .selector = selector };
	for (i = 0; i < 8; i++) {
		unsigned int field = priorities & BIT(i) ? selector : selector ^ 1;

		gate.route |= field << (4 * i);
	}
	sim.route = gate.route | 0x88888888U;
	sim.io = UF_GMAC_IO1_REQUIRED | UF_GATE_MULTI | BIT(19) | BIT(8) | BIT(2);
}

static void disarm(void)
{
	port.poller.enabled = port.poller.interrupt = false;
}

static void check_gate_routes(void)
{
	unsigned int i, j, before, total = 0;
	struct uf_rx_state state;

	for (i = 0; i < 8; i++)
		for (j = 1; j < 255; j++) {
			gate_setup(i, j);
			before = sim.io;
			assert(!uf_gate_open(&gate, &ctl, rx.epoch));
			assert(sim.io == (before | BIT(17)) && sim.gate_calls == 8 && sim.scans == 1);
			assert(sim.open && !gate.uncertain && sim.commands == 1);
			assert(uf_gate_close(&gate, &ctl) == -EBUSY);
			disarm();
			assert(uf_gate_close(&gate, &other) == -ESTALE && sim.open);
			/* Loss of the original route cannot block a safe close. */
			sim.route ^= BIT(0);
			assert(!uf_gate_close(&gate, &ctl) && !sim.open && sim.io == before);
			assert(!gate.uncertain && sim.commands == 2);
			total++;
		}
	assert(total == 2032);
	for (i = 0; i < 32; i++) {
		gate_setup(3, 5);
		sim.route ^= BIT(i);
		if (i % 4 == 3) {
			assert(!uf_gate_open(&gate, &ctl, rx.epoch));
			sim.route ^= BIT(4);
			port.poller.lock = true;
			assert(uf_gate_state_locked(&gate, &state) == -ESTALE);
			port.poller.lock = false;
		} else {
			assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ESTALE);
			assert(!sim.commands && !sim.open);
		}
	}
	puts("RX gate: 2032 priority maps, 24 changed route bits and 8 reserved bits checked");
}

static void check_gate_faults(void)
{
	unsigned int i, j;
	struct uf_rx_state state;

	for (i = 0; i < 2; i++)
		for (j = 1; j <= 8; j++) {
			gate_setup(2, 1);
			sim.gate_fail = j;
			sim.error = i ? 1 : -ENXIO;
			assert(uf_gate_open(&gate, &ctl, rx.epoch) == (i ? -EIO : -ENXIO));
			assert(!sim.open && !gate.uncertain && !port.poller.lock);
			assert(sim.commands == (j < 6 ? 0 : 2));
			assert(sim.scans == (j > 2));
		}
	for (i = 0; i < 2; i++)
		for (j = 1; j <= 8; j++) {
			gate_setup(2, 1);
			sim.fail_at = sim.calls + j;
			sim.error = i ? 1 : -ENXIO;
			assert(uf_gate_open(&gate, &ctl, rx.epoch) == (i ? -EIO : -ENXIO));
			assert(!sim.commands && !sim.open && !gate.uncertain && !port.poller.lock);
			assert(sim.scans == (j > 4));
		}
	for (i = 1; i <= 3; i++) {
		gate_setup(2, 1);
		assert(!uf_gate_open(&gate, &ctl, rx.epoch));
		disarm();
		sim.error = -ENXIO;
		sim.gate_fail = sim.gate_calls + i;
		assert(uf_gate_close(&gate, &ctl) == -ENXIO && gate.uncertain);
		assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO);
		assert(!uf_gate_close(&gate, &ctl) && !gate.uncertain && !sim.open);
	}
	gate_setup(2, 1);
	sim.lost_feedback = true;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO && !gate.uncertain);
	assert(sim.commands == 2 && !sim.open);
	gate_setup(2, 1);
	sim.lose_close = true;
	sim.error = -ETIMEDOUT;
	sim.gate_fail = 6;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ETIMEDOUT && gate.uncertain);
	assert(sim.open && sim.commands == 2);
	port.poller.lock = true;
	assert(uf_gate_state_locked(&gate, &state) == -EIO);
	port.poller.lock = false;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO && sim.commands == 2);
	sim.lose_close = false;
	disarm();
	assert(!uf_gate_close(&gate, &ctl) && !gate.uncertain && !sim.open);
	puts("RX gate: 16 opening errors, 3 close errors, feedback loss and failed fallback close");
	puts("RX gate: 16 read errors across both closed-ring snapshots");
}

static void check_gate_refusals(void)
{
	unsigned int i;

	for (i = 0; i < 25; i++) {
		gate_setup(2, 1);
		switch (i) {
		case 0: gate.policy = UF_GATE_UNKNOWN; break;
		case 1: gate.selector = 8; break;
		case 2: gate.priorities = 0; break;
		case 3: gate.priorities = 255; break;
		case 4: gate.route |= BIT(3); break;
		case 5: gate.priorities |= BIT(2); break;
		case 6: sim.io ^= UF_GATE_MULTI; break;
		case 7: sim.io ^= BIT(16); break;
		case 8: sim.io ^= BIT(28); break;
		case 9: sim.io |= BIT(17); break;
		case 10: sim.masked = 0; break;
		case 11: sim.pending = 1; break;
		case 12: sim.pending = -ENXIO; break;
		case 13: port.poller.owner = &other; break;
		case 14: port.poller.armed = true; break;
		case 15: port.poller.failed = true; break;
		case 16: port.poller.waiting = true; break;
		case 17: port.poller.interrupt = false; break;
		case 18: port.poller.enabled = false; break;
		case 19: rx.owner = &other; break;
		case 20: rx.epoch++; break;
		case 21: rx.pristine = false; break;
		case 22: bus.words[0] ^= 4; break;
		case 23: sim.idle = 0; break;
		case 24: sim.io |= BIT(17); sim.open = 1; break;
		}
		assert(uf_gate_open(&gate, &ctl, 37) < 0);
		assert(!sim.commands && !port.poller.lock);
		assert(sim.scans == (i == 21));
	}
	for (i = 1; i <= 13; i++) {
		gate_setup(2, 1);
		sim.scan_fault = i;
		assert(uf_gate_open(&gate, &ctl, 37) < 0);
		assert(sim.scans == 1 && !sim.commands && !port.poller.lock);
	}
	puts("RX gate: 25 refusals before any admission write and 13 changes during the scan");
}

static struct uf_rx_feedback feedback;

static void monitor(void)
{
	feedback = (struct uf_rx_feedback){
		.policy = UF_RX_FEEDBACK_PACKED_BYTES,
		.status_reg = 0x1000, .status_valid = BIT(31), .admitted = BIT(6),
		.idle = BIT(14), .inverted = BIT(14),
		.format_reg = 0x1004, .format_valid = BIT(0),
		.stride_mask = 0xfffU << 19, .shift_mask = 0xfffU << 4,
	};
	ring.engine = NULL;
	ring.shape = NULL;
	ring.ctx = NULL;
	ring.feedback = &feedback;
	sim.status_word = BIT(31) | BIT(19);
	sim.format_word = BIT(0) | BIT(17) | (2048U << 19) | (2U << 4);
}

static void check_feedback_fields(void)
{
	unsigned int a, b, polarity, bits, statuses = 0, formats = 0;

	setup(8, 5, 13);
	monitor();
	assert(!uf_ring2_publish(&ring, &input) && !observe());
	port.poller.lock = true;
	for (a = 0; a < 32; a++) {
		for (b = 0; b < 32; b++) {
			if (a == b)
				continue;
			feedback.admitted = BIT(a);
			feedback.idle = BIT(b);
			feedback.status_valid = BIT(!a || !b ? (a == 1 || b == 1 ? 2 : 1) : 0);
			for (polarity = 0; polarity < 4; polarity++) {
				feedback.inverted = ((polarity & 1) << a) | ((polarity >> 1) << b);
				for (bits = 0; bits < 4; bits++) {
					unsigned int open = 2, idle = 2;

					sim.status_word = feedback.status_valid | ((bits & 1) << a) |
							  ((bits >> 1) << b);
					assert(!uf_ring2_sense(&ring, &open, &idle));
					assert(open == ((bits ^ polarity) & 1) && idle == ((bits ^ polarity) >> 1));
					statuses++;
				}
			}
		}
	}
	port.poller.lock = false;
	monitor();
	for (a = 0; a <= 20; a++) {
		for (b = 0; b <= 20; b++) {
			unsigned int occupied = (0xfffU << a) | (0xfffU << b);

			if ((0xfffU << a) & (0xfffU << b))
				continue;
			feedback.stride_mask = 0xfffU << a;
			feedback.shift_mask = 0xfffU << b;
			feedback.format_valid = ~occupied & (occupied + 1);
			sim.format_word = ~occupied | (2048U << a) | (2U << b);
			assert(!observe());
			sim.format_word ^= BIT(a);
			assert(observe() == -ESTALE);
			sim.format_word ^= BIT(a) | BIT(b);
			assert(observe() == -ESTALE);
			formats++;
		}
	}
	assert(statuses == 15872 && formats == 90);
	puts("RX2 feedback: 15872 state and polarity combinations, 90 formats and 180 mismatches");
}

static void check_feedback_faults(void)
{
	unsigned int i, which;
	static const unsigned int denied[] = { 0, 0x38, 0x58, 0xd0, 0xd8, 0x1001, 0x1300, 0x1304,
		0x1370, 0x1390, 0x1394, 0x1398, 0x139c, 0x13f0, 0x13f4, 0x142c, 0x1430, 0x1434, 0x1438, ~3U };

	for (i = 0; i < 18; i++) {
		setup(8, 5, 13);
		monitor();
		switch (i) {
		case 0: ring.engine = read_engine; break;
		case 1: ring.shape = read_shape; break;
		case 2: ring.ctx = &bus; break;
		case 3: feedback.policy = UF_RX_FEEDBACK_UNKNOWN; break;
		case 4: feedback.format_reg = feedback.status_reg; break;
		case 5: feedback.status_valid = 0; break;
		case 6: feedback.status_valid |= 1; break;
		case 7: feedback.admitted = 0; break;
		case 8: feedback.idle |= BIT(9); break;
		case 9: feedback.admitted = feedback.idle; break;
		case 10: feedback.status_valid = feedback.admitted; break;
		case 11: feedback.inverted |= BIT(0); break;
		case 12: feedback.format_valid = 0; break;
		case 13: feedback.stride_mask ^= BIT(24); break;
		case 14: feedback.shift_mask = 0; break;
		case 15: feedback.stride_mask = feedback.shift_mask; break;
		case 16: feedback.format_valid = BIT(4); break;
		case 17: feedback.format_valid = BIT(19); break;
		}
		assert(uf_ring2_publish(&ring, &input) == -EINVAL && !sim.reads && !sim.writes);
	}
	for (which = 0; which < 2; which++) {
		for (i = 0; i < sizeof(denied) / sizeof(denied[0]); i++) {
			setup(8, 5, 13);
			monitor();
			*(which ? &feedback.status_reg : &feedback.format_reg) = denied[i];
			assert(uf_ring2_publish(&ring, &input) == -EINVAL && !sim.reads && !sim.writes);
		}
		for (i = 0; i < 5; i++) {
			setup(8, 5, 13);
			monitor();
			assert(!uf_ring2_publish(&ring, &input));
			sim.fault_reg = which ? 0x1000 : 0x1004;
			if (i < 2)
				sim.error = i ? 1 : -ENXIO;
			else if (i == 2)
				sim.omit_word = true;
			else
				*(which ? &sim.status_word : &sim.format_word) = i == 3 ? ~0U : 0;
			assert(observe() == (i ? -EIO : -ENXIO));
		}
	}
	gate_setup(2, 1);
	monitor();
	sim.follow_gate = true;
	assert(!uf_gate_open(&gate, &ctl, 37) && sim.open);
	disarm();
	sim.fault_reg = 0x1000;
	sim.omit_word = true;
	assert(uf_gate_close(&gate, &ctl) == -EIO && !sim.open && gate.uncertain);
	sim.omit_word = false;
	assert(!uf_gate_close(&gate, &ctl) && !gate.uncertain);
	puts("RX2 feedback: 18 invalid profiles, 40 forbidden offsets, 10 faulty reads and uncertain close");
}

static void check_tx_snapshot(void)
{
	unsigned int pos, sid, bit, polarity, raw, samples = 0, stale = 0;
	struct uf_tx_feedback f = { .policy = UF_TX_FEEDBACK_TAGGED, .status_reg = 0x1008 };

	setup(8, 5, 13);
	monitor();
	for (pos = 0; pos <= 25; pos++) {
		unsigned int start = pos < 3 ? 29 : 0;

		f.sid_mask = 0x7fU << pos;
		f.admitted = BIT(start);
		f.idle = BIT(start + 1);
		f.status_valid = BIT(start + 2);
		for (sid = 0; sid <= 127; sid++) {
			unsigned int open, idle;

			for (polarity = 0; polarity < 4; polarity++) {
				f.inverted = polarity << start;
				for (raw = 0; raw < 4; raw++) {
					open = idle = 2;
					sim.tx_word = (sid << pos) | ((raw | 4U) << start);
					assert(!uf_tx_feedback_read(&ring, &f, sid, &open, &idle));
					assert(open == ((polarity ^ raw) & 1) && idle == ((polarity ^ raw) >> 1));
					samples++;
				}
			}
			for (bit = 0; bit < 7; bit++) {
				open = idle = 2;
				sim.tx_word = ((sid ^ BIT(bit)) << pos) | (6U << start);
				assert(uf_tx_feedback_read(&ring, &f, sid, &open, &idle) == -ESTALE);
				assert(open == 2 && idle == 2);
				stale++;
			}
		}
	}
	assert(samples == 53248 && stale == 23296 && sim.tx_reads == samples + stale &&
	       !sim.writes && !sim.commands && !sim.reads);
	puts("OMCC TX feedback: 53248 tagged observations and 23296 wrong stream IDs rejected");
}

static void check_tx_input(void)
{
	const struct uf_tx_feedback good = {
		.policy = UF_TX_FEEDBACK_TAGGED, .status_reg = 0x1008, .status_valid = BIT(22),
		.sid_mask = 0x7fU << 8, .admitted = BIT(1), .idle = BIT(3), .inverted = BIT(3),
	};
	unsigned int i;

	for (i = 0; i < 26; i++) {
		struct uf_tx_feedback f = good;
		int rc, expected = -EINVAL;
		unsigned int sid = 89, open = 21, idle = 22;

		setup(8, 5, 13);
		monitor();
		sim.tx_word = BIT(22) | (sid << 8) | BIT(1);
		switch (i) {
		case 0: f.policy = UF_TX_FEEDBACK_UNKNOWN; break;
		case 1: f.status_reg = feedback.status_reg; break;
		case 2: f.status_reg = feedback.format_reg; break;
		case 3: f.status_reg = UF_GATE_IO1; break;
		case 4: f.status_reg = UF_RX_ISR1; break;
		case 5: f.status_reg++; break;
		case 6: f.status_valid = 0; break;
		case 7: f.status_valid = f.idle; break;
		case 8: f.admitted = f.idle; break;
		case 9: f.inverted |= BIT(31); break;
		case 10: f.sid_mask = 0; break;
		case 11: f.sid_mask = 0x3fU << 8; break;
		case 12: f.sid_mask = 0xffU << 8; break;
		case 13: f.sid_mask = 0x6fU << 8; break;
		case 14: f.status_valid = BIT(11); break;
		case 15: f.admitted = BIT(14); break;
		case 16: sid = 128; break;
		case 17: bus.dev = &foreign; expected = -ENODEV; break;
		case 18: source.map = NULL; expected = -ENODEV; break;
		case 19: break; /* aliased outputs */
		case 20: sim.error = -ENXIO; expected = -ENXIO; break;
		case 21: sim.error = 1; expected = -EIO; break;
		case 22: sim.omit_word = true; expected = -EIO; break;
		case 23: sim.tx_word &= ~BIT(22); expected = -EIO; break;
		case 24: sim.tx_word = ~0U; expected = -EIO; break;
		case 25: sim.tx_word = 0; expected = -EIO; break;
		}
		assert(uf_tx_feedback_same(&f, &good) == (i >= 16));
		rc = uf_tx_feedback_read(&ring, &f, sid, &open, i == 19 ? &open : &idle);
		assert(rc == expected && open == 21 && idle == 22 && sim.tx_reads == (i >= 20));
		assert(!sim.writes && !sim.commands && !sim.reads);
	}
	puts("OMCC TX feedback: 20 invalid inputs and six failed samples with untouched outputs");
}

static struct uf_queue_stage staged;
static int data_stage(void *ctx, struct uf_queue_stage *out)
{
	assert(ctx == &ctl && !port.poller.lock);
	if (++sim.stages != sim.inject) {
		*out = staged;
		return 0;
	}
	if (!sim.tweak)
		return 0;
	*out = staged;
	switch (sim.tweak) {
	case 1: out->epoch++; break;
	case 2: out->revision++; break;
	case 3: out->generation++; break;
	case 4: out->layout.tcont++; break;
	case 5: out->layout.ctp++; break;
	case 6: out->layout.upstream++; break;
	case 7: out->layout.downstream++; break;
	case 8: out->layout.us_descriptor++; break;
	case 9: out->layout.ds_descriptor++; break;
	case 10: out->layout.tcont_slot++; break;
	case 11: out->layout.traffic ^= 1; break;
	case 12: out->layout.rx_sid++; break;
	case 13: out->layout.tx_sid++; break;
	case 14: return -ENXIO;
	case 15: return 1;
	case 16: sim.now += 100; break;
	case 17: sim.now--; break;
	case 18: bus.dev = &foreign; break;
	default: assert(false);
	}
	return 0;
}

static const struct uf_data_feedback duplex = {
	.policy = UF_DATA_FEEDBACK_DUPLEX, .status_reg = 0x100c, .status_valid = BIT(7),
	.rx_sid_mask = 127U << 25, .tx_sid_mask = 127U << 12, .rx_enabled = 1,
	.tx_enabled = 2, .rx_idle = 4, .tx_idle = 8, .stage = data_stage, .interval_ns = 100,
};

static void data_setup(void)
{
	setup(8, 5, 13);
	monitor();
	staged = (struct uf_queue_stage){
		.epoch = (1ULL << 46) | 17, .revision = 37, .generation = 18,
		.layout = { 0x8001, 0x145, 0x8002, 35, 0, 0, 0, 0, 17, 2 },
	};
	sim.now = 500;
	sim.data_word = BIT(7);
}

static void check_data_snapshot(void)
{
	struct uf_data_feedback f = duplex;
	struct uf_queue_sample out;
	unsigned int a, b, raw, bit, word, state, good = 0, stale = 0;

	data_setup();
	for (a = 0; a < 128; a++) {
		staged.layout.rx_sid = a;
		for (b = 0; b < 128; b++) {
			staged.layout.tx_sid = b;
			word = BIT(7) | (a << 25) | (b << 12);
			for (raw = 0; raw < 16; raw++) {
				sim.data_word = word | raw;
				for (f.inverted = 0; f.inverted < 16; f.inverted++) {
					sim.stages = 0;
					assert(!uf_data_feedback_read(&ring, &f, NULL, &ctl, &out));
					state = raw ^ f.inverted;
					assert(sim.stages == 2 && out.rx_enabled == (state & 1) &&
					       out.tx_enabled == !!(state & 2) && out.rx_idle == !!(state & 4) &&
					       out.tx_idle == !!(state & 8) && out.epoch == staged.epoch &&
					       out.generation == staged.generation && out.revision == staged.revision &&
					       uf_queue_layout_equal(&out.layout, &staged.layout));
					good++;
				}
			}
			for (bit = 0; bit < 14; bit++) {
				sim.stages = 0;
				sim.data_word = word ^ BIT(bit < 7 ? bit + 25 : bit + 5);
				out.generation = 77;
				assert(uf_data_feedback_read(&ring, &duplex, NULL, &ctl, &out) == -ESTALE);
				assert(sim.stages == 1 && out.generation == 77);
				stale++;
			}
		}
	}
	assert(good == 4194304 && stale == 229376 && sim.data_reads == good + stale &&
	       !sim.tx_reads && !sim.commands && !sim.writes && !sim.reads);
	puts("Data feedback: 4194304 duplex observations and 229376 wrong stream pairs rejected");
}

static void check_data_faults(void)
{
	const struct uf_tx_feedback txf = { .status_reg = 0x1008 };
	struct uf_queue_sample prior, out;
	unsigned int i, pass;
	int expected;

	memset(&prior, 0xa5, sizeof(prior));
	for (i = 0; i < 28; i++) {
		struct uf_data_feedback f = duplex;

		data_setup();
		expected = -EINVAL;
		switch (i) {
		case 0: f.policy = UF_DATA_FEEDBACK_UNKNOWN; break;
		case 1: f.stage = NULL; break;
		case 2: f.interval_ns = 0; break;
		case 3: f.status_reg = feedback.status_reg; break;
		case 4: f.status_reg = feedback.format_reg; break;
		case 5: f.status_reg = txf.status_reg; break;
		case 6: f.status_reg = UF_GATE_ROUTE; break;
		case 7: f.status_reg = UF_RX_ISR1; break;
		case 8: f.status_reg++; break;
		case 9: f.status_valid = 0; break;
		case 10: f.status_valid = BIT(3); break;
		case 11: f.rx_sid_mask = f.tx_sid_mask; break;
		case 12: f.tx_sid_mask >>= 10; break;
		case 13: f.rx_sid_mask ^= BIT(28); break;
		case 14: f.tx_sid_mask |= BIT(19); break;
		case 15: f.status_valid = BIT(31); break;
		case 16: f.rx_enabled = f.tx_idle; break;
		case 17: f.tx_enabled = f.rx_idle; break;
		case 18: f.tx_idle = f.tx_enabled; break;
		case 19: f.rx_idle |= BIT(20); break;
		case 20: f.inverted |= BIT(22); break;
		case 21: bus.dev = &foreign; expected = -ENODEV; break;
		case 22: source.map = NULL; expected = -ENODEV; break;
		case 23: sim.error = -ENXIO; expected = -ENXIO; break;
		case 24: sim.error = 1; expected = -EIO; break;
		case 25: sim.omit_word = true; expected = -EIO; break;
		case 26: sim.data_word = ~0U; expected = -EIO; break;
		case 27: sim.data_word = 2; expected = -EIO; break;
		}
		memcpy(&out, &prior, sizeof(out));
		assert(uf_data_feedback_read(&ring, &f, &txf, &ctl, &out) == expected);
		assert(sim.stages == (i >= 23) && sim.data_reads == sim.stages &&
		       !memcmp(&out, &prior, sizeof(out)));
	}
	for (pass = 1; pass <= 2; pass++) {
		for (i = 0; i < 19; i++) {
			data_setup();
			sim.inject = pass;
			sim.tweak = i;
			memcpy(&out, &prior, sizeof(out));
			expected = i == 14 ? -ENXIO : i == 15 ? -EIO :
				   i == 16 || i == 17 ? -ETIMEDOUT : -ESTALE;
			assert(uf_data_feedback_read(&ring, &duplex, &txf, &ctl, &out) == expected);
			assert(!memcmp(&out, &prior, sizeof(out)) && !sim.writes && !sim.commands &&
			       !sim.tx_reads && !sim.reads);
			if (pass == 1 && (i == 0 || i >= 14))
				assert(!sim.data_reads);
		}
	}
	puts("Data feedback: 23 invalid inputs, 5 faulty words, 38 staging faults with untouched output");
}

int main(void)
{
	check_fields();
	check_ring_replacement();
	check_failures();
	check_refusals();
	check_gate_routes();
	check_gate_faults();
	check_gate_refusals();
	check_feedback_fields();
	check_feedback_faults();
	check_tx_snapshot();
	check_tx_input();
	check_data_snapshot();
	check_data_faults();
	return 0;
}
#endif
