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
static_assert(UF_RING2_ENABLE == IMR0_ROK2 && UF_RING1_EVENT == IMR0_ROK1);
static_assert(UF_GMAC_CONFIG == GMAC_CFG && UF_GMAC_IO_CMD == GMAC_IO_CMD);
static_assert(UF_RX_IMR0 == GMAC_IMR0 && UF_RX_ISR1 == GMAC_ISR1);
/* Room for the stock geometry and one baseline message. The largest
 * extended message (1980 bytes) does not fit in a stock buffer. */
static_assert(UF_RING2_COUNT <= UF_OMCC_MAX_RX &&
	      UF_RING2_STRIDE - UF_RING2_SHIFT >= UF_9607C_OMCI_BYTES + UF_9607C_OMCI_EXTRA &&
	      UF_RING2_STRIDE - UF_RING2_SHIFT < UF_9607C_OMCI_MAX);
static_assert(UF_RING2_THRESHOLDS == (RX_FC_ASSERT_THRES_VAL << 16 | RX_FC_DEASSERT_THRES_VAL));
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
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define spin_lock_bh(p) do { assert(!*(p) && !port.poller.lock); *(p) = true; } while (0)
#define spin_unlock_bh(p) do { assert(*(p)); *(p) = false; } while (0)
#define ASSERT_RTNL() ((void)0)
#define lockdep_assert_held(ptr) assert(*(ptr))
#define spin_lock_irqsave(ptr, f) do { assert(!*(ptr)); *(ptr) = true; (f) = 1; } while (0)
#define spin_unlock_irqrestore(ptr, f) do { assert(*(ptr) && (f)); *(ptr) = false; } while (0)
#define dma_wmb() do { assert(port.poller.lock); sim.barriers++; } while (0)
#define READ_ONCE(x) (x)
#define lockdep_assert_irqs_disabled() assert(port.poller.lock)
#define STOCK_IO1 0x323f0001U
typedef uint64_t u64;
typedef uint32_t u32;
typedef uint32_t dma_addr_t;
#define dma_rmb() ((void)0)
#include "rx_snapshot.h"
#include "queue_observation.h"
struct uf_controller { struct { const char *dma_step; } io; };
static struct uf_controller ctl, other;
struct uf_rx_state { unsigned int gate_open, irq_masked; };
struct uf_omcc_poller {
	bool lock, enabled, armed, interrupt, waiting, failed;
	struct uf_controller *owner;
};
struct uf_gmac_omcc_rx {
	unsigned int base, count, stride, shift, epoch;
	struct uf_controller *owner;
	bool pristine, valid, running, no_echo;
	unsigned int head, buffers;
	struct uf_gmac_rx_desc *desc;
};
static struct uf_gmac_rx_desc slots[4096];
struct regmap { int *dev; };
struct uf_rx_source { struct regmap *map; bool *lock; unsigned int enable; };
struct uf_rx_layout { unsigned int base, count, stride, shift; };
struct uf_gmac_tx_ring { int *dev; };
struct uf_gmac_rx_counts { u32 accepted, stale, inactive, rejected; };
struct net_device { struct { unsigned long rx_errors; } stats; };
struct uf_gmac_tx_port {
	struct { struct uf_gmac_rx_counts counts; } ingress;
	struct net_device *ndev;
	bool *lock;
	struct uf_gmac_tx_ring *ring;
	struct uf_gmac_omcc_rx *rx;
	struct uf_omcc_poller poller;
	enum uf_rx1_mode rx1;
};

static int device, foreign;
static struct regmap bus, pon, stats;
static struct uf_gmac_omcc_rx rx;
static struct uf_gmac_tx_ring tx = { &device };
static struct uf_rx_source source;
static struct uf_rx_layout input;
static struct uf_gmac_tx_port port;
static struct uf_gmac_omcc_rx replacement;

/* The registers of the chip that the driver uses here, and nothing else. */
static struct ring_sim {
	unsigned int words[4], routes[UF_GATE_ROUTES], io, config;
	int pending, masked;
	/* The fail_at-th access returns error, or no value if omit is set. */
	unsigned int calls, fail_at, writes, drop, barriers, bases, enables, scans, scan_fault;
	int error;
	bool omit, omitted_read, change;
	bool no_echo, expired;
	unsigned int fault, post_reads;
	unsigned int mib[3], samples;
	unsigned int drain, drain_polls, page_polls, pages, page_word, drains, page_reads;
	u64 now;
} sim;

static int *regmap_get_device(struct regmap *map) { return map->dev; }
static bool uf_gmac_omcc_rx_valid(const struct uf_gmac_omcc_rx *r) { return r && r->valid; }

static int scan(const struct uf_gmac_omcc_rx *r)
{
	assert(!port.poller.lock && !port.poller.armed && sim.masked == 1);
	sim.scans++;
	if (r->no_echo) {
		if (sim.fault == 8)
			sim.expired = true;
		if (sim.fault == 9)
			sim.routes[4] ^= 1;
		if (sim.fault == 10)
			rx.epoch++;
		if (sim.fault == 11)
			sim.words[0] ^= 4;
		if (sim.fault == 12)
			sim.io ^= UF_GATE_RX2;
		if (sim.fault == 13)
			port.poller.owner = &other;
	}
	switch (sim.scan_fault) {
	case 1: sim.routes[0] ^= 1; break;
	case 2: sim.routes[UF_GATE_ROUTES - 1] ^= BIT(28); break;
	case 3: port.poller.armed = true; break;
	case 4: sim.pending = 1; break;
	case 5: sim.masked = 0; break;
	case 6: rx.epoch++; break;
	case 7: sim.words[0] ^= 4; break;
	case 8: sim.words[1] ^= 1; break;
	case 9: sim.words[1] ^= BIT(16); break;
	case 10: sim.words[2] ^= BIT(11); break;
	case 11: sim.words[3] ^= BIT(4); break;
	case 12: sim.config ^= UF_GMAC_CONFIG_SPLIT; break;
	case 13: sim.io ^= UF_GATE_MULTI; break;
	case 14: sim.io ^= UF_GATE_RX2; break;
	case 15: port.rx = NULL; break;
	case 16: replacement = rx; port.rx = &replacement; break;
	}
	return r->pristine ? 0 : -ESTALE;
}

static int uf_gmac_omcc_rx_pristine(const struct uf_gmac_omcc_rx *r)
{
	assert(!r->running && !(sim.io & UF_GATE_RX2) && !sim.pending);
	return scan(r);
}

static int uf_gmac_omcc_rx_ready(const struct uf_gmac_omcc_rx *r)
{
	return r->running ? scan(r) : uf_gmac_omcc_rx_pristine(r);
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
static u64 ktime_get_boottime_ns(void) { return sim.now; }
static bool uf_supervision_current(struct uf_controller *c)
{
	assert(c == &ctl);
	return !sim.expired;
}

#include "rtl9607c_rx_ring.h"
#include "rtl9607c_rx_gate.h"
#include "rx_activity.h"
#include "rtl9607c_drain.h"
#include "rtl9607c_data_feedback.h"

static struct uf_ring2 ring;

static unsigned int *word(unsigned int reg)
{
	if (reg >= UF_RING2_BASE && reg <= UF_RING2_THRESHOLD)
		return &sim.words[(reg - UF_RING2_BASE) / 4];
	if (reg >= UF_GATE_ROUTE && reg < UF_GATE_ROUTE + 4 * UF_GATE_ROUTES)
		return &sim.routes[(reg - UF_GATE_ROUTE) / 4];
	assert(reg == UF_GATE_IO1 || reg == UF_GMAC_CONFIG);
	return reg == UF_GATE_IO1 ? &sim.io : &sim.config;
}

static int pon_read(unsigned int reg, unsigned int *value)
{
	if (reg == UF_PON_DRAIN) {
		*value = sim.drain;
		if ((sim.drain & 1) && sim.drain_polls && !--sim.drain_polls)
			sim.drain &= ~1U;
	} else if (reg == UF_PON_PAGES_CMD) {
		*value = sim.page_word | (sim.page_polls ? UF_PON_PAGES_BUSY : 0);
		if (sim.page_polls && sim.page_polls != ~0U)
			sim.page_polls--;
	} else {
		assert(reg == UF_PON_PAGES && !sim.page_polls);
		*value = sim.pages;
		sim.page_reads++;
	}
	return 0;
}

static int regmap_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	assert(!(reg & 3));
	if (++sim.calls == sim.fail_at && (sim.error || sim.omit)) {
		sim.omitted_read = sim.omit;
		if (map == &stats)
			sim.samples++;
		return sim.error;
	}
	if (map == &pon)
		return pon_read(reg, value);
	if (map == &stats) {
		static const unsigned int offsets[] = { 0x32f40, 0x32f38, 0x32f4c };

		assert(!port.poller.lock && !*port.lock && sim.samples < 6);
		assert(reg == offsets[sim.samples % 3]);
		*value = sim.mib[sim.samples++ % 3];
		return 0;
	}
	assert(map == &bus && port.poller.lock);
	*value = *word(reg);
	if (reg == UF_GATE_IO1 && sim.enables && ++sim.post_reads == 2) {
		if (sim.fault == 14)
			*value ^= UF_GATE_RX2;
		if (sim.fault == 15)
			return -ENXIO;
	}
	return 0;
}

static int regmap_write(struct regmap *map, unsigned int reg, unsigned int value)
{
	bool lost = ++sim.writes == sim.drop, fail = ++sim.calls == sim.fail_at && !sim.omit;

	if (map == &pon) {
		if (reg == UF_PON_DRAIN) {
			sim.drains++;
			if (!lost)
				sim.drain = value | UF_PON_DRAIN_BUSY;
		} else {
			assert(reg == UF_PON_PAGES_CMD);
			sim.page_word = value;
		}
		return fail ? sim.error : 0;
	}
	assert(map == &bus && port.poller.lock);
	if (reg == UF_GATE_IO1) {
		if (port.rx1 == UF_RX1_CONFIRMED) {
			/* The command must still request RX1 even though bit 16
			 * reads back as zero. Model that readback here. */
			assert(value & UF_GATE_RX1);
			value &= ~UF_GATE_RX1;
		}
		/* Only ever set. Nothing in these headers may clear it. */
		assert((sim.io ^ value) == UF_GATE_RX2 && (value & UF_GATE_RX2) && rx.running);
		sim.enables++;
		if (sim.no_echo)
			value &= ~UF_GATE_RX2;
	} else if (reg == UF_RING2_BASE) {
		assert(value == rx.base && sim.barriers == 1 && !(sim.io & UF_GATE_RX2));
		sim.bases++;
	} else {
		static const unsigned int masks[] = { 0, UF_RING2_SIZE_MASK, UF_RING2_CPU_MASK,
						      UF_RING2_THRESHOLD_MASK };
		unsigned int i = (reg - UF_RING2_BASE) / 4;

		assert(i > 0 && i < 4 && !sim.barriers && !((*word(reg) ^ value) & ~masks[i]));
	}
	if (!lost)
		*word(reg) = value;
	return fail ? sim.error : 0;
}

static int regmap_update_bits(struct regmap *map, unsigned int reg, unsigned int mask,
			      unsigned int value)
{
	unsigned int old = ~value;
	int rc;

	assert(!(value & ~mask));
	if (sim.omit && sim.calls + 1 == sim.fail_at) {
		/* An update that does nothing and reports success. */
		sim.calls++;
		return 0;
	}
	rc = regmap_read(map, reg, &old);
	if (rc || (old & mask) == value)
		return rc;
	return regmap_write(map, reg, (old & ~mask) | value);
}

static void setup(unsigned int n)
{
	unsigned int i;

	assert(!port.poller.lock);
	port = (struct uf_gmac_tx_port){ .ring = &tx, .rx = &rx };
	source = (struct uf_rx_source){ .map = &bus, .lock = &port.poller.lock, .enable = UF_RING2_ENABLE };
	ring = (struct uf_ring2){ .port = &port, .source = &source };
	bus.dev = pon.dev = &device;
	rx = (struct uf_gmac_omcc_rx){ .base = 0x102000, .count = n, .stride = UF_RING2_STRIDE,
		.shift = UF_RING2_SHIFT, .epoch = 37, .owner = &ctl, .pristine = true,
		.valid = true, .buffers = 0x200000, .desc = slots };
	input = (struct uf_rx_layout){ rx.base, n, rx.stride, rx.shift };
	sim = (struct ring_sim){
		/* Leftovers in every field and in the bits around them. */
		.words = { 0, 0xf5a, 0xffff0123, 0xf00ff00fU },
		.io = (STOCK_IO1 & ~UF_GATE_RX2) | BIT(8), .config = UF_GMAC_CONFIG_SPLIT | BIT(29),
		.masked = 1,
	};
	for (i = 0; i < UF_GATE_ROUTES; i++)
		sim.routes[i] = UF_OMCI_ROUTE;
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
	static const unsigned int masks[] = { ~0U, 0xfff, 0xfff, 0x0fff0fff };
	unsigned int n, i, j, state, refused = 0, cursor = 0, sizes = 0;

	for (n = 8; n <= 4096; n *= 2, sizes++) {
		setup(n);
		assert(!uf_ring2_publish(&ring, &input) && sim.bases == 1 && sim.scans == 1 && !sim.enables);
		assert(sim.words[1] == n - 1 && sim.words[2] == (0xffff0000 | (n - 1)));
		assert(sim.words[3] == (0xf000f000 | 0x00100030));
		assert(!observe());
	}
	setup(256);
	assert(!uf_ring2_publish(&ring, &input));
	assert((sim.words[1] & 0xffff) == 0xff && (sim.words[2] & 0xfff) == 0xff);
	/* Off, then running. A running ring may stand at any descriptor. */
	for (state = 0; state < 2; state++) {
		for (i = 0; i < 4; i++)
			for (j = 0; j < 32; j++) {
				bool offset = i == 1 && j >= 16;

				sim.words[i] ^= BIT(j);
				assert(observe() == (offset ? (state ? 0 : -ESTALE) :
						     (masks[i] & BIT(j)) ? -ESTALE : 0));
				refused += (masks[i] & BIT(j)) && !offset;
				cursor += offset;
				sim.words[i] ^= BIT(j);
			}
		sim.io ^= UF_GATE_RX2;
		assert(observe() == -EIO);
		rx.running = !state;
		assert(!observe());
	}
	assert(sizes == 10 && refused == 160 && cursor == 32);
	puts("Ring 2: 10 sizes with the stock thresholds, 160 changed bits refused, cursor free only while running");
	puts("Ring 2: an enable bit that disagrees with the driver's record is an error");
}

static void check_failures(void)
{
	unsigned int i, j, total = 0;
	int rc;

	/* A clean run first, to learn how many accesses there are. */
	setup(256);
	assert(!uf_ring2_publish(&ring, &input) && !observe());
	total = sim.calls;
	for (i = 0; i < 3; i++)
		for (j = 1; j <= total; j++) {
			setup(256);
			sim.fail_at = j;
			sim.error = i == 2 ? 0 : i ? 1 : -ENXIO;
			sim.omit = i == 2;
			rc = uf_ring2_publish(&ring, &input);
			if (!rc)
				rc = observe();
			/* An omitted value counts only for a read, and reads as wrong. */
			assert(i == 2 ? (sim.omitted_read ? rc < 0 : rc <= 0) : rc == (i ? -EIO : -ENXIO));
			assert(!port.poller.lock && !sim.enables && !rx.running && sim.bases <= 1);
			if (i == 2 && !rc)
				assert(sim.calls == total);
		}
	for (i = 1; i <= 4; i++) {
		setup(256);
		sim.drop = i;
		assert(uf_ring2_publish(&ring, &input) == -EIO && sim.writes == i);
	}
	/* The offset must be zero after the base write, whatever it was before. */
	setup(256);
	sim.words[1] |= 0x00ff0000;
	assert(uf_ring2_publish(&ring, &input) == -ESTALE && sim.bases == 1);
	printf("Ring 2: %u accesses, each failed in two ways and left without a value once, 4 lost writes\n", total);
}

static void check_refusals(void)
{
	unsigned int i;

	for (i = 0; i < 29; i++) {
		setup(256);
		switch (i) {
		case 0: ring.port = NULL; break;
		case 1: port.ring = NULL; break;
		case 2: ring.source = NULL; break;
		case 3: source.map = NULL; break;
		case 4: source.lock = NULL; break;
		case 5: bus.dev = &foreign; break;
		case 6: source.enable = BIT(0); break;
		case 7: source.enable = BIT(2); break;
		case 8: rx.valid = false; break;
		case 9: rx.owner = NULL; break;
		case 10: rx.epoch = 0; break;
		case 11: rx.pristine = false; break;
		case 12: input.base ^= 4; break;
		case 13: input.count *= 2; break;
		case 14: input.stride -= 4; break;
		case 15: input.shift++; break;
		case 16: port.poller.enabled = true; break;
		case 17: port.poller.owner = &ctl; break;
		case 18: port.poller.armed = true; break;
		case 19: port.poller.interrupt = true; break;
		case 20: sim.masked = 0; break;
		case 21: sim.masked = -EIO; break;
		case 22: sim.pending = 1; break;
		case 23: sim.pending = -ENXIO; break;
		case 24: sim.io |= UF_GATE_RX2; break;
		/* A running ring is never published again. */
		case 25: sim.io |= UF_GATE_RX2; rx.running = true; break;
		case 26: rx.running = true; break;
		case 27: rx.count = input.count = 8192; break;
		case 28: port.rx = NULL; break;
		}
		assert(uf_ring2_publish(&ring, &input) < 0);
		assert(!sim.writes && !sim.barriers && !port.poller.lock);
	}
	puts("Ring 2: 29 refusals before any register write, including a second publication");
}

static struct uf_rx_gate gate;

static void gate_setup(unsigned int selector, unsigned int priorities)
{
	unsigned int i;

	setup(256);
	assert(!uf_ring2_publish(&ring, &input));
	sim.scans = sim.calls = sim.writes = 0;
	port.poller.owner = &ctl;
	port.poller.enabled = port.poller.interrupt = true;
	gate = (struct uf_rx_gate){ .ring = &ring, .policy = UF_GATE_ISOLATED_RX2,
				    .priorities = priorities, .selector = selector };
	for (i = 0; i < 8; i++)
		gate.route |= (priorities & BIT(i) ? selector : selector ^ 1) << (4 * i);
	for (i = 0; i < UF_GATE_ROUTES; i++)
		sim.routes[i] = gate.route | 0x88888888U;
}

static void known_gate(void)
{
	gate_setup(UF_OMCI_RING, UF_OMCI_PRIORITIES);
	assert(gate.route != UF_OMCI_ROUTE);
	gate.route = UF_OMCI_ROUTE;
	for (unsigned int i = 0; i < UF_GATE_ROUTES; i++)
		sim.routes[i] = UF_OMCI_ROUTE;
}

static void attach(bool on)
{
	port.poller.enabled = port.poller.interrupt = on;
	port.poller.owner = on ? &ctl : NULL;
}

static int state_of(struct uf_rx_state *s)
{
	int rc;

	port.poller.lock = true;
	rc = uf_gate_state_locked(&gate, s);
	port.poller.lock = false;
	return rc;
}

static void check_gate_rx1(void)
{
	struct uf_rx_state state;

	known_gate();
	sim.io = 0x32000000;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ESTALE);
	port.rx1 = UF_RX1_WAIT_FRAME;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ESTALE);
	port.rx1 = UF_RX1_FAULT;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ESTALE);
	assert(!sim.writes && !rx.running);
	port.rx1 = UF_RX1_CONFIRMED;
	assert(!uf_gate_open(&gate, &ctl, rx.epoch));
	assert(sim.io == 0x32020000 && sim.enables == 1);
	assert(!gate.open_step);
	assert(!state_of(&state) && state.gate_open && state.irq_masked);
	for (unsigned int bit = 0; bit < 32; bit++) {
		if (!(BIT(bit) & 0x723f0000U))
			continue;
		sim.io ^= BIT(bit);
		assert(state_of(&state) < 0);
		sim.io ^= BIT(bit);
	}
	assert(!state_of(&state));
	attach(false);
	assert(!uf_gate_close(&gate, &ctl) && sim.enables == 1);
	puts("RX gate: observed zero readback needs a LAN completion, preserves RX1 and checks RX2");
}

static void setup_no_echo(void)
{
	known_gate();
	port.rx1 = UF_RX1_CONFIRMED;
	sim.io = 0x32000000;
	sim.no_echo = true;
	for (unsigned int i = 0; i < rx.count; i++)
		rx.desc[i] = (struct uf_gmac_rx_desc){
			.addr = rx.buffers + i * rx.stride,
			.opts1 = BIT(31) | rx.stride | (i + 1 == rx.count ? BIT(30) : 0)
		};
}

#include "rtl9607c_omcc_gate.h"
static struct uf_rx2 { struct uf_omcc_tx_gate tx; } pair;
static bool tx_open, tx_lost;
static int tx_set(struct uf_controller *c, bool enable)
{
	assert(c == &ctl && !port.poller.lock && sim.masked);
	if (enable) {
		assert(gate.admitted && rx.running && !gate.uncertain);
		assert(!sim.now && !sim.pending && (rx.desc[0].opts1 & BIT(31)));
	}
	tx_open = enable && !tx_lost;
	return 0;
}
static int tx_sense(struct uf_controller *c, unsigned int *open, unsigned int *idle)
{
	assert(c == &ctl);
	*open = tx_open;
	*idle = !tx_open;
	return 0;
}
static struct uf_rx2 *uf_rx2_claim(struct uf_controller *c) { assert(c == &ctl); return &pair; }
static bool uf_rx2_identity(struct uf_rx2 *b, struct uf_controller *c) { return b == &pair && c == &ctl; }
static bool uf_rx2_attached(struct uf_rx2 *b, struct uf_controller *c)
{
	return uf_rx2_identity(b, c) && (!port.poller.owner || port.poller.owner == c);
}
static int uf_rx2_tx_check(struct uf_rx2 *b, struct uf_controller *c, bool on)
{
	assert(on && uf_rx2_attached(b, c));
	return 0;
}
static int uf_rx2_gate(struct uf_rx2 *b, struct uf_controller *c, bool on)
{
	assert(on && uf_rx2_attached(b, c));
	return uf_gate_open(&gate, c, rx.epoch);
}
static int uf_rx2_halt(struct uf_rx2 *b, struct uf_controller *c)
{
	int rc = uf_omcc_tx_close(&b->tx, c);
	return rc ? rc : uf_gate_close(&gate, c);
}
static void uf_rx2_abort_open(struct uf_rx2 *b, struct uf_controller *c)
{
	assert(uf_rx2_attached(b, c));
	port.poller.lock = true;
	assert(!uf_gate_shut_locked(&gate));
	port.poller.lock = false;
}
#include "rx_duplex.h"

static void check_duplex(void)
{
	for (unsigned int i = 0; i < 3; i++) {
		setup_no_echo();
		pair = (struct uf_rx2){ .tx.control = { .set = tx_set, .sense = tx_sense } };
		tx_lost = i == 1;
		sim.expired = i == 2;
		if (!i) {
			assert(!uf_rx2_duplex(&ctl, true));
			assert(pair.tx.open && tx_open && gate.admitted);
			attach(false);
			assert(!uf_rx2_duplex(&ctl, false));
		} else {
			assert(uf_rx2_duplex(&ctl, true) == (i == 1 ? -ENOLINK : -ETIMEDOUT));
		}
		assert(!tx_open && !pair.tx.open && !gate.admitted);
	}
	puts("OMCC gates: idle TX armed with RX2 masked, lost TX command and expired supervision refused");
}

static void check_gate_no_echo(void)
{
	struct uf_rx_state state;

	setup_no_echo();
	assert(!uf_gate_open(&gate, &ctl, rx.epoch));
	assert(!sim.now && sim.enables == 1 && !gate.open_step && rx.no_echo);
	assert(!state_of(&state) && state.gate_open && state.irq_masked);
	assert(rx.head == 0 && rx.desc[0].opts1 == (BIT(31) | rx.stride));
	for (unsigned int bit = 0; bit < 32; bit++) {
		if (!(BIT(bit) & UF_RX1_START_MASK))
			continue;
		sim.io ^= BIT(bit);
		assert(state_of(&state) < 0);
		sim.io ^= BIT(bit);
	}
	attach(false);
	assert(!uf_gate_close(&gate, &ctl));
	attach(true);
	rx.epoch++;
	/* A previous completion is left untouched for quarantine. */
	rx.desc[0].opts1 = 0x30000030U;
	sim.pending = 1;
	assert(!uf_gate_open(&gate, &ctl, rx.epoch) && sim.enables == 1);
	assert(!sim.now && !rx.head && rx.desc[0].opts1 == 0x30000030U);
	attach(false);
	assert(!uf_gate_close(&gate, &ctl));
	attach(true);
	for (unsigned int i = 1; i < rx.count; i++)
		rx.desc[i].opts1 = 0x30000030U;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EBUSY);
	assert(!strcmp(gate.open_step, "rx2-full") && !gate.admitted && rx.running);
	for (unsigned int fault = 8; fault <= 15; fault++) {
		setup_no_echo();
		sim.fault = fault;
		assert(uf_gate_open(&gate, &ctl, rx.epoch) < 0);
		assert(!gate.admitted && rx.running && !port.poller.lock && sim.enables == 1);
		if (fault >= 14)
			assert(gate.uncertain && !rx.no_echo && !strcmp(gate.open_step, "rx2-read"));
		else
			assert(rx.no_echo && !strcmp(gate.open_step, "rx2-confirm"));
	}
	puts("RX2 zero readback: no wait, stale slots preserved, full ring and eight faults refused");
}

static void check_rx_activity(void)
{
	struct uf_rx2_sample a, b;
	struct net_device dev = { 0 };
	bool lock = false;
	char out[7];

	known_gate();
	port.lock = &lock;
	port.ndev = &dev;
	uf_rx2_sample(&ring, &stats, &a);
	assert(!sim.writes && sim.samples == 3 && !lock && !port.poller.lock);
	uf_rx2_changes(out, &a, &a, false);
	assert(!memcmp(out, "0000000", sizeof(out)));
	sim.mib[0]++;
	sim.mib[2]++;
	port.ingress.counts.inactive++;
	dev.stats.rx_errors++;
	sim.words[1] ^= BIT(16);
	uf_rx2_sample(&ring, &stats, &b);
	assert(!sim.writes && sim.samples == 6 && !lock && !port.poller.lock);
	uf_rx2_changes(out, &a, &b, true);
	assert(!memcmp(out, "1011111", sizeof(out)));
	uf_rx2_changes(out, &b, &a, false);
	assert(!memcmp(out, "x0x1110", sizeof(out)));
	for (unsigned int i = 0; i < 4; i++) {
		char expected[] = "0000000";

		sim.samples = 0;
		sim.fail_at = sim.calls + 1 + i;
		sim.error = -EIO;
		/* A failed read is unknown. A bus with a missing value must
		 * also be distinguished from a successful zero. */
		sim.omit = i == 3;
		if (sim.omit)
			sim.error = 0;
		uf_rx2_sample(&ring, &stats, &a);
		expected[i == 3 ? 5 : i] = 'x';
		uf_rx2_changes(out, &a, &b, false);
		assert(!memcmp(out, expected, sizeof(out)) && !sim.writes);
	}
	puts("RX2 activity: switch counters, LAN, cursor and unknown observations, no writes");
}

static void check_gate_routes(void)
{
	unsigned int i, j, before, total = 0, refused = 0;
	struct uf_rx_state state;

	for (i = 0; i < 8; i++)
		for (j = 1; j < 255; j++, total++) {
			gate_setup(i, j);
			before = sim.io;
			assert(!uf_gate_open(&gate, &ctl, rx.epoch));
			assert(sim.io == (before | UF_GATE_RX2) && sim.scans == 1 && sim.enables == 1);
			assert(rx.running && gate.admitted && !gate.uncertain && !gate.starting);
			assert(uf_gate_close(&gate, &ctl) == -EBUSY && gate.admitted);
			attach(false);
			assert(uf_gate_close(&gate, &other) == -ESTALE && gate.admitted);
			/* Loss of the original route cannot block a safe close. */
			sim.routes[j % UF_GATE_ROUTES] ^= BIT(0);
			assert(!uf_gate_close(&gate, &ctl) && !gate.admitted && !gate.uncertain);
			/* Closing writes nothing. Only the full stop ends the ring. */
			assert(rx.running && sim.io == (before | UF_GATE_RX2) && sim.writes == 1);
		}
	assert(total == 2032);
	for (i = 0; i < UF_GATE_ROUTES; i++)
		for (j = 0; j < 32; j++) {
			known_gate();
			sim.routes[i] ^= BIT(j);
			if (j % 4 == 3) {
				assert(!uf_gate_open(&gate, &ctl, rx.epoch));
				sim.routes[i] ^= BIT(4);
				assert(state_of(&state) == -ESTALE);
			} else {
				assert(uf_gate_open(&gate, &ctl, rx.epoch) == -ESTALE);
				assert(!sim.enables && !rx.running && !gate.admitted);
				refused++;
			}
		}
	assert(refused == 168);
	known_gate();
	assert(uf_gate_route_valid(&gate));
	sim.io = STOCK_IO1 & ~UF_GATE_RX2;
	assert(!uf_gate_open(&gate, &ctl, rx.epoch) && sim.io == STOCK_IO1);
	assert(!state_of(&state) && state.gate_open == 1 && state.irq_masked == 1);
	puts("RX gate: 2032 priority maps, 168 changed bits in seven map words and the stock IO word");
}

/* The next session on a ring that never stopped. */
static void check_gate_sessions(void)
{
	struct uf_rx_state state;
	unsigned int i;

	known_gate();
	assert(!state_of(&state) && !state.gate_open);
	assert(!uf_gate_open(&gate, &ctl, rx.epoch) && sim.enables == 1);
	for (i = 0; i < 100; i++) {
		attach(false);
		assert(!uf_gate_close(&gate, &ctl));
		assert(!uf_gate_close(&gate, &ctl));
		assert(!state_of(&state) && !state.gate_open);
		/* Frames kept arriving in between: event latched, cursor moved. */
		sim.pending = 1;
		sim.words[1] ^= (i + 1) << 16;
		rx.epoch++;
		attach(true);
		assert(!uf_gate_open(&gate, &ctl, rx.epoch));
		assert(!state_of(&state) && state.gate_open);
	}
	assert(sim.enables == 1 && sim.writes == 1 && sim.scans == 101);
	/* Somebody else reset the GMAC. No session can go on, or start. */
	sim.io &= ~UF_GATE_RX2;
	assert(state_of(&state) == -EIO);
	attach(false);
	assert(uf_gate_close(&gate, &ctl) == -EIO && !gate.admitted && gate.uncertain && rx.running);
	attach(true);
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO && sim.enables == 1);
	puts("RX gate: 101 sessions with one enable write, and a foreign reset refused");
}

static void check_gate_faults(void)
{
	unsigned int i, j, total, before = 0, after = 0;
	int rc;

	known_gate();
	assert(!uf_gate_open(&gate, &ctl, rx.epoch));
	total = sim.calls;
	for (i = 0; i < 2; i++)
		for (j = 1; j <= total; j++) {
			bool enabled;

			known_gate();
			sim.fail_at = j;
			sim.error = i ? 1 : -ENXIO;
			assert(uf_gate_open(&gate, &ctl, rx.epoch) == (i ? -EIO : -ENXIO));
			assert(gate.open_step && strcmp(gate.open_step, "rx2-clear"));
			enabled = sim.io & UF_GATE_RX2;
			/* The record follows the chip, so the memory stays pinned
			 * exactly when the ring really runs. */
			assert(!gate.admitted && !gate.uncertain && rx.running == enabled);
			assert(sim.enables == enabled && !port.poller.lock);
			before += !enabled;
			after += enabled;
			attach(false);
			assert(!uf_gate_close(&gate, &ctl));
		}
	assert(before && after);
	/* A write that reports success but never arrives. */
	known_gate();
	sim.drop = 1;
	assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO && !rx.running && !gate.uncertain);
	assert(!strcmp(gate.open_step, "rx2-clear"));
	assert(!uf_gate_open(&gate, &ctl, rx.epoch) && sim.enables == 2);
	assert(!gate.open_step);
	/* The chip changed something else between the write and the check. */
	for (i = 0; i < 2; i++) {
		known_gate();
		assert(!uf_gate_open(&gate, &ctl, rx.epoch));
		attach(false);
		sim.fail_at = sim.calls + 1;
		sim.error = i ? 1 : -ENXIO;
		assert(uf_gate_close(&gate, &ctl) == (i ? -EIO : -ENXIO));
		/* Revoked at once, although nobody can confirm the bit. */
		assert(!gate.admitted && gate.uncertain && rx.running);
		attach(true);
		assert(uf_gate_open(&gate, &ctl, rx.epoch) == -EIO);
		attach(false);
		assert(!uf_gate_close(&gate, &ctl) && !gate.uncertain && rx.running);
	}
	/* The bus dies right after the enable write. The ring counts as running. */
	known_gate();
	port.poller.lock = true;
	gate.admitted = gate.uncertain = gate.starting = rx.running = true;
	sim.io |= UF_GATE_RX2;
	sim.fail_at = sim.calls + 1;
	sim.error = -ENXIO;
	rc = uf_gate_shut_locked(&gate);
	assert(rc == -ENXIO && gate.starting && gate.uncertain && rx.running && !gate.admitted);
	assert(!uf_gate_shut_locked(&gate) && !gate.starting && !gate.uncertain && rx.running);
	port.poller.lock = false;
	printf("RX gate: %u opening faults, %u of them with the ring already running, 2 close faults\n",
	       before + after, after);
}

static void check_gate_refusals(void)
{
	unsigned int i;

	for (i = 0; i < 28; i++) {
		known_gate();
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
		case 9: sim.io |= UF_GATE_RX2; break;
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
		case 22: sim.words[0] ^= 4; break;
		case 23: sim.config ^= UF_GMAC_CONFIG_SPLIT; break;
		case 24: rx.running = true; break;
		case 25: gate.uncertain = true; break;
		case 26: gate.admitted = true; sim.io |= UF_GATE_RX2; rx.running = true; break;
		case 27: gate.ring = NULL; break;
		}
		assert(uf_gate_open(&gate, &ctl, 37) < 0);
		assert(!sim.enables && !port.poller.lock);
		assert(sim.scans == (i == 21));
	}
	for (i = 1; i <= 16; i++) {
		known_gate();
		sim.scan_fault = i;
		assert(uf_gate_open(&gate, &ctl, 37) < 0);
		assert(sim.scans == 1 && !sim.enables && !port.poller.lock && !rx.running);
	}
	puts("RX gate: 28 refusals before any admission write and 16 changes during the scan");
}

static void pon_setup(void)
{
	setup(256);
	sim.drain_polls = 1;
}

static void check_drain(void)
{
	unsigned int i, pages;
	bool issued;

	assert(uf_pon_drain_command(120) == 0x3c6);
	for (i = 0; i < 128; i++) {
		pon_setup();
		sim.drain_polls = i + 1;
		assert(!uf_pon_drain_queue(&pon, i, &issued) && issued && sim.drains == 1);
		assert(sim.drain == (i << 3 | 6) && sim.calls == i + 4);
	}
	pon_setup();
	assert(uf_pon_drain_queue(&pon, 128, &issued) == -EINVAL && !issued && !sim.calls);
	/* It ends on the last allowed read, and not one read later. */
	for (i = 0; i < 2; i++) {
		pon_setup();
		sim.drain_polls = UF_PON_DRAIN_POLLS - 1 + i;
		assert(uf_pon_drain_queue(&pon, 120, &issued) == (i ? -ETIMEDOUT : 0) && issued);
		assert(sim.calls == UF_PON_DRAIN_POLLS + 2 && sim.drains == 1);
	}
	/* A command of somebody else is still running. Do not touch it. */
	pon_setup();
	sim.drain = 1;
	sim.drain_polls = 0;
	assert(uf_pon_drain_queue(&pon, 120, &issued) == -EBUSY && !issued && !sim.drains);
	assert(!uf_pon_idle(&pon, 127, 0) && !sim.page_word);
	for (i = 1; i <= 3; i++) {
		unsigned int j;

		for (j = 0; j < 3; j++) {
			pon_setup();
			sim.fail_at = i;
			sim.error = j == 2 ? 0 : j ? 1 : -ENXIO;
			sim.omit = j == 2;
			if (j == 2 && i == 2)
				continue;
			assert(uf_pon_drain_queue(&pon, 120, &issued) == (j ? -EIO : -ENXIO));
			assert(issued == (i > 1) && sim.drains == issued);
		}
	}
	pon_setup();
	for (i = 0; i < 128; i++) {
		sim.pages = 0xffffe000 | i;
		pages = 77;
		assert(!uf_pon_pages(&pon, i, &pages) && pages == i && sim.page_word == (i | 0x80));
	}
	sim.pages = 128;
	assert(!uf_pon_pages(&pon, 127, &pages) && pages == 128);
	assert(!uf_pon_idle(&pon, 127, 0));
	sim.pages = 0x1fff;
	assert(!uf_pon_pages(&pon, 0, &pages) && pages == 0x1fff);
	assert(uf_pon_pages(&pon, 128, &pages) == -EINVAL);
	/* The page count never becomes ready, then takes all but one read. */
	sim.page_polls = ~0U;
	pages = 77;
	assert(uf_pon_pages(&pon, 127, &pages) == -ETIMEDOUT && pages == 77);
	sim.page_polls = UF_PON_PAGES_POLLS - 1;
	sim.pages = 3;
	assert(!uf_pon_pages(&pon, 127, &pages) && pages == 3);
	/* All three facts, one at a time. */
	pon_setup();
	assert(uf_pon_idle(&pon, 127, 0) == 1);
	assert(uf_pon_idle(&pon, 127, 1) == 0);
	sim.pages = 1;
	assert(uf_pon_idle(&pon, 127, 0) == 0);
	sim.pages = 0;
	sim.drain = 1;
	sim.drain_polls = 0;
	assert(uf_pon_idle(&pon, 127, 0) == 0);
	for (i = 1; i <= 4; i++) {
		pon_setup();
		sim.fail_at = i;
		sim.error = -ENXIO;
		assert(uf_pon_idle(&pon, 127, 0) == -ENXIO);
		if (i == 2)
			continue;
		pon_setup();
		sim.fail_at = i;
		sim.omit = true;
		assert(uf_pon_idle(&pon, 127, 0) == -EIO);
	}
	puts("PON drain: 128 queues, the exact poll limit, a foreign command and 8 faults");
	puts("PON pages: 128 streams, a count that never settles and 7 faults");
}

static struct uf_queue_stage staged;
static struct uf_queue_sample engine_now;
static unsigned int stages, engines, inject, tweak;
static int engine_error;

static int data_stage(void *ctx, struct uf_queue_stage *out)
{
	assert(ctx == &ctl && !port.poller.lock);
	if (++stages != inject) {
		*out = staged;
		return 0;
	}
	if (!tweak)
		return 0;
	*out = staged;
	switch (tweak) {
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
	default: assert(false);
	}
	return 0;
}

static int data_engine(void *ctx, unsigned int sid, struct uf_queue_sample *v)
{
	assert(ctx == &ctl && stages == 1);
	assert(sid == staged.layout.tx_sid || tweak == 13);
	engines++;
	if (engine_error)
		return engine_error;
	v->rx_enabled = engine_now.rx_enabled;
	v->rx_idle = engine_now.rx_idle;
	v->tx_enabled = engine_now.tx_enabled;
	v->tx_idle = engine_now.tx_idle;
	return 0;
}

static const struct uf_data_feedback duplex = { .stage = data_stage, .interval_ns = 100 };

static void data_setup(void)
{
	setup(256);
	staged = (struct uf_queue_stage){
		.epoch = (1ULL << 46) | 17, .revision = 37, .generation = 18,
		.layout = { 0x8001, 0x145, 0x8002, 35, 0, 0, 0, 0, 17, 2 },
	};
	engine_now = (struct uf_queue_sample){ 0 };
	stages = engines = inject = tweak = 0;
	engine_error = 0;
	sim.now = 500;
}

static void check_data(void)
{
	struct uf_queue_sample prior, out;
	unsigned int a, b, raw, i, pass, good = 0;
	int expected;

	data_setup();
	for (a = 0; a < 128; a++)
		for (b = 0; b < 128; b++)
			for (raw = 0; raw < 16; raw++, good++) {
				staged.layout.rx_sid = a;
				staged.layout.tx_sid = b;
				engine_now.rx_enabled = raw & 1;
				engine_now.rx_idle = raw >> 1 & 1;
				engine_now.tx_enabled = raw >> 2 & 1;
				engine_now.tx_idle = raw >> 3;
				stages = 0;
				assert(!uf_data_feedback_read(&duplex, &ctl, data_engine, &out));
				assert(stages == 2 && out.rx_enabled == (raw & 1) && out.rx_idle == (raw >> 1 & 1) &&
				       out.tx_enabled == (raw >> 2 & 1) && out.tx_idle == raw >> 3 &&
				       out.epoch == staged.epoch && out.revision == staged.revision &&
				       out.generation == staged.generation &&
				       uf_queue_layout_equal(&out.layout, &staged.layout));
			}
	assert(good == 262144);
	memset(&prior, 0xa5, sizeof(prior));
	for (i = 0; i < 9; i++) {
		struct uf_data_feedback f = duplex;

		data_setup();
		expected = i < 5 ? -EINVAL : -EIO;
		switch (i) {
		case 0: f.stage = NULL; break;
		case 1: f.interval_ns = 0; break;
		case 5: engine_error = 1; break;
		case 6: engine_error = -ENXIO; expected = -ENXIO; break;
		case 7: engine_now.tx_idle = 2; break;
		case 8: engine_now.rx_enabled = 2; break;
		}
		memcpy(&out, &prior, sizeof(out));
		assert(uf_data_feedback_read(i == 2 ? NULL : &f, i == 3 ? NULL : &ctl,
					     i == 4 ? NULL : data_engine, &out) == expected);
		assert(engines == (i >= 5) && !memcmp(&out, &prior, sizeof(out)));
	}
	for (pass = 1; pass <= 2; pass++)
		for (i = 0; i < 18; i++) {
			data_setup();
			inject = pass;
			tweak = i;
			memcpy(&out, &prior, sizeof(out));
			expected = i == 14 ? -ENXIO : i == 15 ? -EIO :
				   i == 16 || i == 17 ? -ETIMEDOUT : -ESTALE;
			assert(uf_data_feedback_read(&duplex, &ctl, data_engine, &out) == expected);
			assert(!memcmp(&out, &prior, sizeof(out)) && !sim.writes);
		}
	puts("Data state: 262144 observations, 9 refusals, 36 staging faults with untouched output");
}

int main(void)
{
	check_fields();
	check_failures();
	check_refusals();
	check_gate_rx1();
	check_gate_no_echo();
	check_duplex();
	check_rx_activity();
	check_gate_routes();
	check_gate_sessions();
	check_gate_faults();
	check_gate_refusals();
	check_drain();
	check_data();
	return 0;
}
#endif
