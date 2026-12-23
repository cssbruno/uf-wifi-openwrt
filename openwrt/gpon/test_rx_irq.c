// SPDX-License-Identifier: GPL-2.0-only
#ifdef __KERNEL__
#include "rtl960x_gmac.h"
#include "rtl9607c_rx_irq.h"

static_assert(UF_RX_IMR0 == GMAC_IMR0 && UF_RX_ISR1 == GMAC_ISR1);
static_assert(UF_RX_ENABLE_QUEUES ==
	      (IMR0_ROK2 | IMR0_ROK3 | IMR0_ROK4 | IMR0_ROK5 | IMR0_ROK6));
static_assert(!(UF_RX_ENABLE_QUEUES & IMR0_ROK1));
#define CHECK_RX_API(fn) static typeof(fn) * const __used keep_##fn = fn
CHECK_RX_API(uf_rx_source_bind);
CHECK_RX_API(uf_rx_source_pending);
CHECK_RX_API(uf_rx_source_masked);
CHECK_RX_API(uf_rx_source_mask);
CHECK_RX_API(uf_rx_source_ack);
CHECK_RX_API(uf_rx_source_fence);
#else
/* Standalone synthetic regmap for native and big-endian MIPS tests. */
#include <assert.h>
#include <stdbool.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef bool spinlock_t;
struct uf_omcc_poller {
	spinlock_t lock;
	bool owner, enabled, armed, interrupt;
};
static struct uf_omcc_poller poller;
static bool atomic_context;
#define ASSERT_RTNL() ((void)0)
#define lockdep_assert_not_held(l) assert(!*(l))
#define irqs_disabled() (poller.lock)
#define in_interrupt() atomic_context
#define irq_get_irq_data(n) ((n) == 11)
static void synchronize_irq(unsigned int irq);
#define spin_lock_irqsave(l, f) do { (f) = *(l); assert(!(f)); *(l) = true; } while (0)
#define spin_unlock_irqrestore(l, f) do { assert(*(l)); *(l) = (f); } while (0)
#define lockdep_assert_held(l) assert((l) == &poller.lock && poller.lock)
#define lockdep_assert_irqs_disabled() assert(poller.lock)
#define IS_ERR_OR_NULL(p) (!(p) || (uintptr_t)(p) >= (uintptr_t)-4095)
#define BIT(n) (1U << (n))

struct device { struct regmap *named; };
struct regmap {
	struct device *dev;
	int width, stride, fault;
	bool slow, drop, reassert, drift;
	unsigned int imr, isr, reads, masks, acks, fail, last;
};
static struct device dev, other;
static struct regmap bus;
static struct regmap *dev_get_regmap(struct device *d, const char *name)
{
	assert(!poller.lock && !strcmp(name, "32-bit"));
	return d->named;
}
static struct device *regmap_get_device(struct regmap *m) { return m->dev; }
static int regmap_get_val_bytes(struct regmap *m) { return m->width; }
static int regmap_get_reg_stride(struct regmap *m) { return m->stride; }
static bool regmap_might_sleep(struct regmap *m) { return m->slow; }
static int regmap_read(struct regmap *, unsigned int, unsigned int *);
static int regmap_write(struct regmap *, unsigned int, unsigned int);
static int regmap_update_bits(struct regmap *, unsigned int, unsigned int, unsigned int);

#include "rtl9607c_rx_irq.h"

static int regmap_read(struct regmap *m, unsigned int reg, unsigned int *v)
{
	assert(poller.lock && m == &bus && (reg == 0xd0 || reg == 0xd8));
	if (++m->reads == m->fail && m->fault)
		return m->fault;
	if (m->drift && m->reads == 3)
		m->imr |= UF_RX_ENABLE_QUEUES;
	*v = reg == 0xd0 ? m->imr : m->isr;
	return 0;
}

static int regmap_write(struct regmap *m, unsigned int reg, unsigned int value)
{
	assert(poller.lock && m == &bus && reg == 0xd8);
	m->acks++;
	m->last = value;
	m->isr &= ~value;
	if (m->reassert)
		m->isr |= value;
	/* Fail after delivery. A retry could erase a new event. */
	return m->fail ? 0 : m->fault;
}

static int regmap_update_bits(struct regmap *m, unsigned int reg, unsigned int mask,
			      unsigned int value)
{
	assert(poller.lock && m == &bus && reg == 0xd0 && !(value & ~mask));
	m->masks++;
	m->last = mask;
	if (!m->drop)
		m->imr = (m->imr & ~mask) | value;
	return m->fail ? 0 : m->fault;
}

static struct uf_rx_irq_route route;
static struct uf_rx_source src;

static void reset(void)
{
	assert(!poller.lock);
	dev.named = &bus;
	bus = (struct regmap){ .dev = &dev, .width = 4, .stride = 4 };
	src = (struct uf_rx_source){ 0 };
	route = (struct uf_rx_irq_route){
		.policy = UF_RX_ACTIVE_HIGH_W1C, .enable = BIT(2),
		.pending = BIT(31), .reserved = BIT(1),
	};
}

static int bind_source(void)
{
	return uf_rx_source_bind(&src, &dev, &bus, &poller.lock, &route);
}

static void check_routes(void)
{
	unsigned int q, bit, i, n = 0;

	for (q = 1; q <= 5; q++)
		for (bit = 0; bit < 32; bit++)
			for (i = 0; i < 32; i++) {
				unsigned int siblings = (BIT(0) | BIT(29) | (i << 1) | (i << 8)) & ~BIT(q);
				unsigned int status = ~BIT(bit);

				reset();
				route.enable = BIT(q);
				route.pending = BIT(bit);
				route.reserved = status;
				bus.imr = siblings;
				bus.isr = status;
				assert(!bind_source() && !poller.lock && !bus.masks && !bus.acks);
				assert(bind_source() == -EBUSY && bus.reads == 3);
				route.enable = route.pending = 0;
				poller.lock = true;
				assert(uf_rx_source_masked(&src) == 1 && !uf_rx_source_pending(&src));
				assert(uf_rx_source_ack(&src) == -EAGAIN && !bus.acks);
				assert(!uf_rx_source_mask(&src, false) && !uf_rx_source_masked(&src));
				assert(bus.imr == (siblings | BIT(q)) && bus.last == BIT(q));
				bus.isr |= BIT(bit);
				assert(uf_rx_source_pending(&src) == 1);
				assert(uf_rx_source_ack(&src) == -EBUSY && !bus.acks);
				assert(!uf_rx_source_mask(&src, true) && bus.imr == siblings);
				assert(bus.masks == 2 && bus.last == BIT(q));
				assert(!uf_rx_source_ack(&src) && bus.last == BIT(bit));
				assert(bus.isr == status && bus.acks == 1);
				assert(uf_rx_source_ack(&src) == -EAGAIN && bus.acks == 1);
				bus.isr |= BIT(bit);
				bus.reassert = true;
				assert(!uf_rx_source_ack(&src) && bus.acks == 2);
				assert(bus.isr == ~0U && uf_rx_source_pending(&src) == 1);
				poller.lock = false;
				n++;
			}
	assert(n == 5120);
	printf("GMAC IRQ: %u mask and selective W1C cases, including reassertion\n", n);
}

static void check_refusals(void)
{
	unsigned int i;

	reset();
	assert(uf_rx_source_pending(NULL) == -ENODEV);
	assert(uf_rx_source_masked(&src) == -ENODEV);
	assert(uf_rx_source_mask(&src, false) == -ENODEV);
	assert(uf_rx_source_ack(&src) == -ENODEV);
	assert(uf_rx_source_bind(NULL, &dev, &bus, &poller.lock, &route) == -EINVAL);
	assert(uf_rx_source_bind(&src, NULL, &bus, &poller.lock, &route) == -EINVAL);
	assert(uf_rx_source_bind(&src, &dev, NULL, &poller.lock, &route) == -EINVAL);
	assert(uf_rx_source_bind(&src, &dev, &bus, NULL, &route) == -EINVAL);
	assert(uf_rx_source_bind(&src, &dev, &bus, &poller.lock, NULL) == -EINVAL);
	assert(uf_rx_source_bind(&src, &dev, (void *)(uintptr_t)-5, &poller.lock, &route) == -EINVAL);
	for (i = 0; i < 16; i++) {
		reset();
		switch (i) {
		case 0: route.policy = UF_RX_UNQUALIFIED; break;
		case 1: route.policy = 2; break;
		case 2: route.enable = 0; break;
		case 3: route.enable = BIT(0); break;
		case 4: route.enable = BIT(6); break;
		case 5: route.enable |= BIT(3); break;
		case 6: route.pending = 0; break;
		case 7: route.pending |= BIT(3); break;
		case 8: route.reserved |= route.pending; break;
		case 9: bus.dev = &other; break;
		case 10: dev.named = NULL; break;
		case 11: bus.width = 2; break;
		case 12: bus.stride = 2; break;
		case 13: bus.slow = true; break;
		case 14: bus.imr = route.enable; break;
		case 15: bus.drift = true; break;
		}
		assert(bind_source() == (i < 9 ? -EINVAL : i < 14 ? -ENODEV : -EBUSY));
		assert(!src.map && !poller.lock && !bus.acks && !bus.masks);
		if (i < 14)
			assert(!bus.reads);
	}
	reset();
	bus.isr = route.pending | route.reserved;
	assert(bind_source() == -EBUSY && !src.map && !bus.acks && !bus.masks);
	assert(bus.isr == (route.pending | route.reserved));
}

static void check_io_errors(int fault, int expected)
{
	unsigned int i;

	for (i = 1; i <= 3; i++) {
		reset();
		bus.fail = i;
		bus.fault = fault;
		assert(bind_source() == expected && !poller.lock && !src.map);
		assert(bus.reads == i && !bus.acks && !bus.masks);
	}
	for (i = 0; i <= 3; i++) {
		reset();
		assert(!bind_source());
		poller.lock = true;
		bus.reads = 0;
		bus.isr = route.pending | route.reserved;
		bus.reassert = true;
		bus.fail = i;
		bus.fault = fault;
		assert(uf_rx_source_ack(&src) == expected);
		assert(bus.acks == (i == 0 || i == 3));
		assert(bus.isr == (route.pending | route.reserved));
		poller.lock = false;
	}
	for (i = 0; i <= 1; i++) {
		reset();
		assert(!bind_source());
		poller.lock = true;
		bus.reads = 0;
		bus.fail = i;
		bus.fault = fault;
		assert(uf_rx_source_mask(&src, false) == expected && bus.masks == 1);
		assert(bus.imr == route.enable && !bus.acks);
		poller.lock = false;
	}
}

static unsigned int waits, samples, before, after;

static void change_state(unsigned int mode)
{
	switch (mode) {
	case 1: poller.enabled = true; break;
	case 2: poller.armed = true; break;
	case 3: poller.owner = true; break;
	case 4: poller.interrupt = true; break;
	case 5: bus.imr |= route.enable; break;
	case 6: bus.fail = bus.reads + 1; bus.fault = -ENXIO; break;
	}
}

static void synchronize_irq(unsigned int irq)
{
	assert(irq == 11 && !poller.lock && !waits && samples == 1);
	waits++;
	change_state(after);
}

static int read_engine(void *ctx, unsigned int *open, unsigned int *idle)
{
	unsigned int mode = waits ? after : before;

	assert(ctx == &bus && poller.lock && samples == waits);
	samples++;
	if (mode == 7)
		return -ENXIO;
	if (mode == 8)
		return 1;
	if (mode != 9)
		*open = mode == 10;
	if (mode != 11)
		*idle = mode == 12 ? 0 : mode == 13 ? 3 : 1;
	return 0;
}

static void check_fence(void)
{
	struct uf_omcc_poller foreign = { 0 };
	unsigned int pass, mode;
	int rc;

	reset();
	assert(!bind_source());
	assert(uf_rx_source_fence(&src, &foreign, 11, read_engine, &bus) == -EINVAL);
	assert(uf_rx_source_fence(&src, &poller, 0, read_engine, &bus) == -EINVAL);
	assert(uf_rx_source_fence(&src, &poller, 11, NULL, &bus) == -EINVAL);
	assert(uf_rx_source_fence(&src, &poller, 12, read_engine, &bus) == -ENODEV);
	atomic_context = true;
	assert(uf_rx_source_fence(&src, &poller, 11, read_engine, &bus) == -EWOULDBLOCK);
	atomic_context = false;
	assert(!waits && !samples);
	for (pass = 0; pass < 2; pass++)
		for (mode = 0; mode <= 13; mode++) {
			poller = (struct uf_omcc_poller){ 0 };
			reset();
			assert(!bind_source());
			before = pass ? 0 : mode;
			after = pass ? mode : 0;
			waits = samples = 0;
			change_state(before);
			bus.isr = route.pending | route.reserved;
			rc = uf_rx_source_fence(&src, &poller, 11, read_engine, &bus);
			if (!mode)
				assert(!rc && samples == 2);
			else if (mode == 6 || mode == 7)
				assert(rc == -ENXIO);
			else if (mode < 6 || mode == 10 || mode == 12)
				assert(rc == -EBUSY);
			else
				assert(rc == -EIO);
			assert(waits == !before && !poller.lock && !bus.acks && !bus.masks);
			assert(bus.isr == (route.pending | route.reserved));
		}
	puts("GMAC fence: 5 invalid calls, 13 faults on each side of IRQ synchronization");
}

#include "test_rx_retire.h"

int main(void)
{
	check_routes();
	check_refusals();
	check_io_errors(-ENXIO, -ENXIO);
	check_io_errors(1, -EIO);
	check_fence();
	check_retirement();
	reset();
	assert(!bind_source());
	poller.lock = true;
	bus.drop = true;
	assert(uf_rx_source_mask(&src, false) == -EIO && !bus.imr);
	bus.imr = route.enable;
	assert(uf_rx_source_mask(&src, true) == -EIO && bus.imr == route.enable);
	puts("GMAC IRQ: 23 bind refusals, 18 I/O errors and 2 lost mask updates");
	return 0;
}
#endif
