// SPDX-License-Identifier: GPL-2.0-only
/* PC and MIPS userspace. The transceiver, calibration and supply code are
 * real. The controller, RX2 and status client are small models in RAM. */
#include "test_gpio_model.h"
#include "calibration_types.h"
#include "rtl8290_transceiver.h"
#include "vm/calibration_map.h"

#define ASSERT_RTNL() ((void)0)
#define WARN_ON_ONCE(x) (x)
#define USEC_PER_MSEC 1000ULL
#define GFP_KERNEL 0

struct uf_controller;
enum uf_tx_order { UF_TX_UNVERIFIED, UF_TX_MSB_FIRST, UF_TX_LSB_FIRST };
struct uf_optics {
	const struct uf_eu_target *calibration;
	unsigned int irq, startup_timeout_ms, settle_us, shutdown_timeout_us, supervision_timeout_ms;
	enum uf_tx_order order;
	int (*power)(struct uf_controller *, bool);
	int (*powered)(struct uf_controller *, bool);
	int (*prepare_lane)(struct uf_controller *);
	int (*qualify)(struct uf_controller *);
	int (*hold)(struct uf_controller *);
	int (*resume)(struct uf_controller *);
	void (*halt)(struct uf_controller *);
	void (*cut)(void *);
	void *cut_ctx;
};
struct uf_controller {
	const struct uf_europa *factory;
	unsigned int switch_irq;
	struct { void *conduit; } net;
	struct {
		bool running, watching, requested, routed, power_fault;
		struct { int (*inhibited)(void *); } monitor;
		struct uf_optics line;
		u64 start_deadline_ns;
	} io;
};
struct uf_status_claim {
	const struct uf_status_claim *self;
	struct uf_controller *owner;
	struct uf_eu_target *target;
};
struct uf_rx2 { struct uf_controller *owner; };
struct uf_rx2_service { int unused; };
struct uf_rx2_profile { int unused; };
struct uf_scheduler { const struct uf_optics *optics; };

/* Two entries are enough to test exclusion between owners. */
struct xarray { unsigned long key[2]; void *value[2]; };
#define DEFINE_XARRAY(name) struct xarray name
static int xa_fail;
static void *xa_load(struct xarray *x, unsigned long key)
{
	return key && x->key[0] == key ? x->value[0] : key && x->key[1] == key ? x->value[1] : NULL;
}
static int xa_insert(struct xarray *x, unsigned long key, void *value, int flags)
{
	int i = !!x->key[0];

	assert(!flags && !x->key[i]);
	if (xa_fail)
		return xa_fail;
	x->key[i] = key;
	x->value[i] = value;
	return 0;
}
static void xa_erase(struct xarray *x, unsigned long key)
{
	int i = x->key[1] == key;

	assert(x->key[i] == key);
	x->key[i] = 0;
	x->value[i] = NULL;
}
#define xa_for_each(x, index, entry) \
	for (index = 0; index < 2; index++) \
		if (((entry) = (x)->value[index]))

static const struct uf_europa reference = { .a0 = { 7 }, .a2 = { 8 }, .p0 = 'x' };
static struct {
	struct uf_controller c, other;
	struct uf_europa profile;
	struct uf_trx trx;
	struct uf_eu_target target;
	struct uf_supply_gpio supply;
	struct uf_status_claim status;
	struct uf_rx2 rx2;
	unsigned int halts, attaches, discards;
	int halt_error, attach_error;
	bool dma_open;
} lab;

static bool uf_rx2_bound(struct uf_rx2 *b, struct uf_controller *c)
{
	return b->owner == c;
}

/* TX must be dark, and power still present, when DMA is closed. */
static int uf_rx2_halt(struct uf_rx2 *b, struct uf_controller *c)
{
	assert(b == &lab.rx2 && c == &lab.c);
	assert(!uf_gpio_sample(&lab.supply.wiring, UF_GPIO_INHIBITED, true));
	assert(!lab.dma_open || sim.desired);
	lab.halts++;
	if (!lab.halt_error)
		lab.dma_open = false;
	return lab.halt_error;
}

static int uf_rx2_attach_queues(struct uf_rx2 *b, struct uf_status_claim *s, struct uf_controller *c,
				const struct uf_rx2_service *service, const struct uf_scheduler *ops,
				const struct uf_rx2_profile *p);
#include "board_code.h"

static int hook(struct uf_controller *c) { return c == &lab.c ? 0 : -EINVAL; }
static int sense(void *ctx, struct uf_cal_sample *s) { (void)ctx; (void)s; return -EPERM; }
static int approve(void *ctx, const struct uf_europa *p) { (void)ctx; (void)p; return -EPERM; }
static int put(void *ctx, unsigned int w, unsigned int o, const unsigned char *s, unsigned int n)
{ (void)ctx; (void)w; (void)o; (void)s; (void)n; return -EPERM; }
static int get(void *ctx, unsigned int w, unsigned int o, unsigned char *d, unsigned int n)
{ (void)ctx; (void)w; (void)o; (void)d; (void)n; return -EPERM; }
static int discard(void *ctx) { (void)ctx; lab.discards++; return 0; }

/* The same order as uf_optics_shutdown(). */
static int detach(void)
{
	struct uf_optics *line = &lab.c.io.line;
	int err;

	line->halt(&lab.c);
	err = line->power(&lab.c, false);
	err = err ?: line->powered(&lab.c, false);
	assert(!sim.desired);
	memset(&lab.c.io, 0, sizeof(lab.c.io));
	lab.c.net.conduit = NULL;
	lab.c.io.power_fault = !!err;
	return err;
}

static int uf_rx2_attach_queues(struct uf_rx2 *b, struct uf_status_claim *s, struct uf_controller *c,
				const struct uf_rx2_service *service, const struct uf_scheduler *ops,
				const struct uf_rx2_profile *p)
{
	const struct uf_optics *line = ops->optics;
	int err;

	assert(b == &lab.rx2 && s == &lab.status && c == &lab.c && service && p);
	assert(line->calibration == &lab.target && line->irq == 23 && line->hold == hook);
	assert(line->cut == uf_board_cut && line->cut_ctx == &lab.supply);
	assert(!sim.desired && !lab.dma_open);
	lab.attaches++;
	if (lab.attach_error)
		return lab.attach_error;
	c->io.line = *line;
	c->io.monitor.inhibited = lab.target.inhibited;
	c->io.start_deadline_ns = sim.now + 60000000;
	err = c->io.line.power(c, true);
	if (!err)
		err = c->io.line.powered(c, true);
	if (err) {
		detach();
		return err;
	}
	lab.dma_open = c->io.running = c->io.watching = true;
	c->net.conduit = &lab;
	return 0;
}

static struct uf_board_config setup(unsigned int mask)
{
	struct uf_trx_config cfg = {
		.ctx = &lab, .reference = &reference, .revision = 73, .settle_us = 4,
		.sense = sense, .approve = approve, .write = put, .read = get, .discard = discard,
	};

	memset(&lab, 0, sizeof(lab));
	memset(&uf_boards, 0, sizeof(uf_boards));
	lab.profile = reference;
	lab.c.factory = &lab.profile;
	lab.c.switch_irq = 23;
	lab.supply = bound(mask);
	assert(!uf_trx_bind(&lab.trx, &lab.target, &lab.supply, &lab_cal_map, &cfg));
	lab.status = (struct uf_status_claim){ &lab.status, &lab.c, &lab.target };
	lab.rx2.owner = &lab.c;
	return (struct uf_board_config){
		.trx = &lab.trx, .status = &lab.status, .rx2 = &lab.rx2,
		.line = {
			.startup_timeout_ms = 60, .settle_us = 4, .shutdown_timeout_us = 11,
			.supervision_timeout_ms = 50, .order = UF_TX_LSB_FIRST,
			.prepare_lane = hook, .qualify = hook, .hold = hook, .resume = hook,
		},
	};
}

static unsigned int refusals(void)
{
	unsigned int i;

	for (i = 0; i < 30; i++) {
		struct uf_board_config p = setup(i % 16);
		struct uf_board b = { 0 };
		int expected = i < 17 ? -EINVAL : i < 22 ? -ESTALE : i < 27 ? -EBUSY :
			       i < 28 ? -ENOMEM : -EINVAL;

		switch (i) {
		case 0: p.trx = NULL; break;
		case 1: p.status = NULL; break;
		case 2: p.rx2 = NULL; break;
		case 3: p.line.calibration = &lab.target; break;
		case 4: p.line.irq = 23; break;
		case 5: p.line.power = uf_board_power; break;
		case 6: p.line.powered = uf_board_powered; break;
		case 7: p.line.halt = uf_board_halt; break;
		case 8: p.line.prepare_lane = NULL; break;
		case 9: p.line.qualify = NULL; break;
		case 10: p.line.hold = NULL; break;
		case 11: p.line.resume = NULL; break;
		case 12: p.line.order = UF_TX_UNVERIFIED; break;
		case 13: p.line.settle_us = 3; break;
		case 14: p.line.startup_timeout_ms = 0; break;
		case 15: p.line.shutdown_timeout_us = 10; break;
		case 16: p.line.supervision_timeout_ms = 0; break;
		case 17: lab.supply.owner = NULL; break;
		case 18: lab.status.owner = &lab.other; break;
		case 19: lab.status.self = NULL; break;
		case 20: lab.target.ctx = NULL; break;
		case 21: lab.rx2.owner = &lab.other; break;
		case 22: lab.c.net.conduit = &lab; break;
		case 23: lab.c.io.watching = true; break;
		case 24: b.self = &b; break;
		case 25: lab.trx.requested = true; break;
		case 26: lab.trx.pending = true; break;
		case 27: xa_fail = -ENOMEM; break;
		case 28: p.line.cut = uf_board_cut; break;
		case 29: p.line.cut_ctx = &lab.supply; break;
		}
		assert(uf_board_bind(&b, &lab.c, &p) == expected);
		xa_fail = 0;
		assert(!b.owner && !uf_board_of(&lab.c) && !sim.writes && !lab.halts);
	}
	return i;
}

int main(void)
{
	const struct uf_rx2_service service = { 0 };
	const struct uf_rx2_profile profile = { 0 };
	const struct uf_scheduler ops = { 0 };
	unsigned int i, refused = refusals();
	struct uf_board b, second;

	for (i = 0; i < 16; i++) {
		struct uf_board_config p = setup(i);
		struct uf_optics own = { 0 };
		struct uf_scheduler bad = { .optics = &own };

		b = second = (struct uf_board){ 0 };
		assert(!uf_board_bind(&b, &lab.c, &p) && !sim.writes);
		assert(uf_board_bind(&second, &lab.other, &p) == -EBUSY);
		assert(uf_board_bind(&second, &lab.c, &p) == -EBUSY);
		second = b;
		assert(uf_board_attach(&second, &service, &ops, &profile) == -ESTALE);
		assert(uf_board_unbind(&second) == -ESTALE);
		assert(uf_board_attach(&b, &service, &bad, &profile) == -EINVAL);
		assert(uf_board_attach(&b, NULL, &ops, &profile) == -EINVAL);
		assert(uf_board_attach(&b, &service, &ops, NULL) == -EINVAL);
		assert(!lab.attaches && !sim.writes);
		assert(!uf_board_attach(&b, &service, &ops, &profile) && sim.desired);
		assert(uf_board_attach(&b, &service, &ops, &profile) == -EBUSY);
		assert(uf_board_unbind(&b) == -EBUSY && sim.desired);
		{
			struct uf_supply_gpio before = lab.supply;
			unsigned int writes = sim.writes;

			/* A cutoff without RTNL only touches the inhibit pin. */
			lab.c.io.line.cut(lab.c.io.line.cut_ctx);
			assert(sim.writes == writes + 1 && sim.desired && lab.dma_open && !lab.halts);
			assert(!memcmp(&before, &lab.supply, sizeof(before)));
			assert(!uf_gpio_sample(&lab.supply.wiring, UF_GPIO_INHIBITED, true));
		}
		assert(!detach() && lab.halts == 1 && !lab.dma_open);
		assert(!uf_board_attach(&b, &service, &ops, &profile) && !detach());
		assert(!uf_board_unbind(&b) && !b.self && !uf_board_of(&lab.c));
		assert(uf_board_power(&lab.c, true) == -ENODEV && uf_board_powered(&lab.c, false) == -ENODEV);
	}

	/* Parts replaced between sessions. No command on either interface. */
	for (i = 0; i < 4; i++) {
		struct uf_board_config p = setup(i);

		b = (struct uf_board){ 0 };
		assert(!uf_board_bind(&b, &lab.c, &p));
		switch (i) {
		case 0: lab.rx2.owner = NULL; break;
		case 1: lab.status.target = NULL; break;
		case 2: lab.supply.owner = NULL; break;
		case 3: lab.c.io.power_fault = true; break;
		}
		assert(uf_board_attach(&b, &service, &ops, &profile) == (i == 3 ? -EIO : -ESTALE));
		assert(!lab.attaches && !sim.writes && !lab.halts);
	}

	/* An unconfirmed DMA stop still removes power. It then blocks reuse
	 * until the engine confirms, without another power command. */
	{
		struct uf_board_config p = setup(6);
		unsigned int writes;

		b = (struct uf_board){ 0 };
		assert(!uf_board_bind(&b, &lab.c, &p));
		assert(!uf_board_attach(&b, &service, &ops, &profile));
		lab.halt_error = -EBUSY;
		assert(!detach() && b.dma_error == -EBUSY && lab.dma_open);
		lab.dma_open = false; /* the model checks power only while open */
		writes = sim.writes;
		assert(uf_board_unbind(&b) == -EBUSY);
		lab.halt_error = -ENXIO;
		assert(uf_board_attach(&b, &service, &ops, &profile) == -ENXIO);
		assert(b.dma_error == -EBUSY && lab.attaches == 1 && sim.writes == writes);
		assert(uf_board_power(&lab.c, true) == -ESTALE && sim.writes == writes);
		lab.halt_error = 0;
		assert(!uf_board_attach(&b, &service, &ops, &profile) && !b.dma_error && !detach());
		/* A new look at the stream is enough for the close as well. */
		b.dma_error = -EBUSY;
		assert(!uf_board_unbind(&b) && !b.self);
	}

	/* A lost inhibit or supply acknowledgement never skips the DMA stop
	 * or the cutoff, and the transceiver refuses every later session. */
	for (i = 1; i <= 2; i++) {
		struct uf_board_config p = setup(9);

		b = (struct uf_board){ 0 };
		assert(!uf_board_bind(&b, &lab.c, &p));
		assert(!uf_board_attach(&b, &service, &ops, &profile));
		sim.fail_write = sim.writes + i;
		sim.error = -ENXIO;
		assert(detach() == -ENXIO && lab.halts == 1 && !lab.dma_open && !sim.desired);
		lab.c.io.power_fault = false;
		assert(uf_board_attach(&b, &service, &ops, &profile) == -ENXIO && lab.attaches == 1);
		pins[UF_GPIO_POWERED].physical ^= 1;
		assert(uf_board_unbind(&b) == -ENOLINK && b.self == &b);
		pins[UF_GPIO_POWERED].physical ^= 1;
		assert(!uf_board_unbind(&b));
	}

	/* A failed attachment before or during power-up leaves no session. */
	{
		struct uf_board_config p = setup(3);

		b = (struct uf_board){ 0 };
		assert(!uf_board_bind(&b, &lab.c, &p));
		lab.attach_error = -EACCES;
		assert(uf_board_attach(&b, &service, &ops, &profile) == -EACCES && !sim.writes);
		lab.attach_error = 0;
		lab.profile.p0 ^= 1;
		assert(uf_board_attach(&b, &service, &ops, &profile) == -EUCLEAN);
		assert(lab.halts == 1 && !sim.desired && !lab.trx.requested);
		lab.profile.p0 ^= 1;
		assert(!uf_board_attach(&b, &service, &ops, &profile) && !detach());
		assert(!uf_board_unbind(&b));
	}
	printf("Board: %u refused joins, 16 polarities, four stale parts, DMA and supply stop faults checked.\n",
	       refused);
	return 0;
}
