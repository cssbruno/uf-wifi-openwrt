// SPDX-License-Identifier: GPL-2.0-only
/* A data path whose stop could not be confirmed, and its release while the
 * line is closed. The queue, drain, VLAN, switch and release code is real.
 * The registers, the GMAC ring and the claim of the owner are models. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "rtl9607c_data.h"

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((~0U >> (31 - (h))) & (~0U << (l)))
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define min(a, b) ((a) < (b) ? (a) : (b))
#define IS_ERR_OR_NULL(p) (!(p))
#define NSEC_PER_USEC 1000ULL
#define ASSERT_RTNL() ((void)0)
#define atomic64_read(ptr) (*(ptr))
#define netdev_info(dev, ...) ((void)(dev))
#define regmap_read_poll_timeout(m, r, v, cond, sleep, limit) \
	({ int rc_ = regmap_read(m, r, &(v)); rc_ ? rc_ : (cond) ? 0 : -ETIMEDOUT; })

struct net_device { int id; };
struct uf_activation;
struct uf_channel;
struct uf_grant_window;
struct uf_onu_serial;
#include "release_types.h"
struct uf_switch_path { bool owned; };
enum { UF_STANDBY = 2, UF_OPERATION = 5, UF_POPUP = 6 };

#define SPACE 0xf10000U
struct regmap { u32 word[SPACE / 4]; };
struct uf_controller {
	struct uf_pon_provider net;
	struct regmap *map;
	const struct uf_queue_route *routes;
	unsigned int route_count;
	struct uf_queue_layout queues_bound;
	struct uf_switch_path fabric;
	struct { bool automatic, operational, fault; } gtc;
	struct { int phase; } state;
	struct {
		bool power_fault, running, hold_required, watching;
		struct { bool inhibited; } monitor;
		s64 supervision_end_ns;
	} io;
	struct { bool active; struct { unsigned int sid, tcont_slot; } ops; } omcc;
};

static struct regmap chip, idle_chip;
static u32 vlan[4096];
static struct {
	unsigned int calls, first, last, pages, drains, drops;
	bool lands, deaf, live, up;
	u64 now;
} sim;

static u64 ktime_get_boottime_ns(void) { return sim.now += 1000; }
static void usleep_range(unsigned int lo, unsigned int hi) { assert(lo <= hi); sim.now += lo * NSEC_PER_USEC; }
static bool netif_running(const struct net_device *dev) { return dev && sim.up; }
static bool uf_rxtx_popup_wait(struct uf_controller *c, u64 poll_ns)
{
	(void)c;
	(void)poll_ns;
	assert(0); /* The detached line cannot be recovering. */
	return false;
}

/* Every transfer from the first to the last one fails. A write may land. */
static bool lost(void)
{
	sim.calls++;
	return sim.first && sim.calls >= sim.first && sim.calls <= sim.last;
}

static int regmap_read(struct regmap *m, unsigned int reg, u32 *v)
{
	assert(m == &chip && reg < SPACE && !(reg & 3));
	if (lost())
		return -EIO;
	*v = reg == 0xf02938U ? sim.pages : m->word[reg / 4];
	return 0;
}

static int regmap_write(struct regmap *m, unsigned int reg, u32 v)
{
	bool fails = lost();

	assert(m == &chip && reg < SPACE && !(reg & 3));
	if (fails && !sim.lands)
		return -EIO;
	/* The drain and the page count finish at once. A deaf queue keeps its pages. */
	if (reg == 0xf020f4U) {
		sim.drains++;
		if (!sim.deaf)
			sim.pages = 0;
	} else if (reg != 0xf02930U) {
		m->word[reg / 4] = v;
	}
	return fails ? -EIO : 0;
}

static int regmap_update_bits(struct regmap *m, unsigned int reg, u32 mask, u32 v)
{
	return regmap_write(m, reg, (m->word[reg / 4] & ~mask) | (v & mask));
}
#define regmap_write_bits regmap_update_bits
#define regmap_set_bits(m, r, b) regmap_update_bits(m, r, b, b)
#define regmap_clear_bits(m, r, b) regmap_update_bits(m, r, b, 0)

static u32 lan_word(u16 vid) { return vid ? 0 : BIT(9) | 3 | (BIT(9) | 3) << 11; }
static int vlan_get(void *ctx, u16 vid, u32 *word, u32 *lan)
{
	(void)ctx;
	if (lost())
		return -EIO;
	*word = vlan[vid];
	if (lan)
		*lan = lan_word(vid);
	return 0;
}
static int vlan_put(void *ctx, u16 vid, u32 word)
{
	bool fails = lost();

	(void)ctx;
	if (!fails || sim.lands)
		vlan[vid] = word;
	return fails ? -EIO : 0;
}

#include "rtl9607c_qmap.h"
#include "rtl9607c_drain.h"

typedef int spinlock_t;
static void spin_lock_bh(spinlock_t *l) { assert(!*l); *l = 1; }
static void spin_unlock_bh(spinlock_t *l) { assert(*l); *l = 0; }
struct uf_gmac_tx_ring { struct { struct net_device *pon; } data; u32 data_pending; };
struct uf_gmac_tx_port { bool closed; };
struct uf_rx2_data { struct uf_qmap queues; };
struct uf_rx2 {
	struct uf_gmac_tx_port *port;
	struct uf_gmac_tx_ring *tx_ring;
	spinlock_t *tx_lock;
	struct uf_rx2_data *data;
};
static int uf_gmac_data_admit(struct uf_gmac_tx_port *p, bool open) { p->closed = !open; return 0; }
#include "settle.inc"

static struct net_device lan, pon;
static struct uf_controller c;
static struct uf_gmac_tx_port port;
static struct uf_gmac_tx_ring ring;
static spinlock_t lock;
static struct uf_rx2_data data;
static struct uf_rx2 b = { &port, &ring, &lock, &data };
static struct uf_queue_route route;
static struct uf_qmap_pair pair;
static struct uf_pon_service svc;

static bool live(void *ctx, unsigned int generation) { return ctx == &c && generation == 77 && sim.live; }
static bool valid_offer(struct uf_qmap *q, const struct uf_pon_service *s) { return q && s; }
static int claim(void *ctx, const struct uf_pon_service *s) { return ctx == &c && s ? 0 : -EIO; }
static int drop(void *ctx, const struct uf_pon_service *s)
{
	assert(ctx == &c && s->generation == 77 && s->epoch == 12);
	sim.drops++;
	return 0;
}
static int receive(void *ctx, bool open) { assert(ctx == &c); return uf_gmac_data_admit(&port, open); }
static int flush(void *ctx, unsigned int queue)
{
	bool issued;

	assert(ctx == &c);
	return uf_pon_drain_queue(&chip, queue, &issued);
}
static int observe(void *ctx, struct uf_queue_sample *v)
{
	int on = uf_pon_sid_valid(&chip, svc.tx_sid), rest = 0;

	assert(ctx == &c);
	if (on < 0)
		return on;
	if (!on)
		rest = uf_pon_idle(&chip, svc.tx_sid, ring.data_pending);
	if (rest < 0)
		return rest;
	*v = (struct uf_queue_sample){ .epoch = 12, .revision = 8, .generation = 77, .layout = route.layout,
		.rx_enabled = !port.closed, .rx_idle = port.closed, .tx_enabled = on, .tx_idle = rest };
	return 0;
}

/* A line whose service runs. */
static void service(void)
{
	struct uf_table_lease lease;
	unsigned int i;

	memset(&chip, 0, sizeof(chip));
	memset(&sim, 0, sizeof(sim));
	for (i = 0; i < 4096; i++)
		vlan[i] = lan_word(i);
	for (i = 0; i < 11; i++)
		chip.word[0x27000 / 4 + i] = i < 4 ? BIT(9) : i == 9 ? 0xf : 0;
	chip.word[0x13008 / 4] = 1;
	chip.word[0x13004 / 4] = BIT(5);
	chip.word[0x2a014 / 4] = chip.word[0x2a024 / 4] = 1;
	chip.word[UF_QMAP_US / 4] = 63U << 7;	/* the parked queue of stream 1 */
	chip.word[UF_QMAP_MEMBERS / 4 + 17] = BIT(11);
	chip.word[UF_QMAP_TCONT / 4] = BIT(17);
	idle_chip = chip;
	port.closed = true;
	ring = (struct uf_gmac_tx_ring){ 0 };
	route = (struct uf_queue_route){ .layout = { 0x8001, 0x145, 0x8002, 35, 0, 0, 1, 1, 17, 2 },
					 .vlans = { .native = 1, .count = 2, .vid = { 600, 700 } } };
	pair = (struct uf_qmap_pair){ .local_us = 11, .selector_ds = 1, .parked_us = 63 };
	c = (struct uf_controller){ .map = &chip, .routes = &route, .route_count = 1, .queues_bound = route.layout,
		.net = { .bank = { .map = &chip, .read = vlan_get, .write = vlan_put }, .conduit = &lan,
			 .pon = &pon, .live = live } };
	svc = (struct uf_pon_service){ .epoch = 12, .revision = 8, .generation = 77, .lower = &lan, .alloc = 407,
		.gem = 1724, .onu_id = 42, .rx_sid = 1, .tx_sid = 1, .queues = route.layout, .vlans = route.vlans };
	data.queues = (struct uf_qmap){ .owner = &c, .policy = UF_QMAP_GPON_EXCLUSIVE, .lower = &lan, .map = &chip,
		.routes = &route, .pairs = &pair, .count = 1, .observe = observe, .receive = receive, .claim = claim,
		.drop = drop, .flush = flush, .drain = { .poll_us = 100, .timeout_us = 50000 } };
	sim.live = true;
	assert(!uf_switch_open(&chip, &c.fabric));
	assert(!uf_qmap_acquire(&data.queues, &c, &svc, &lease, valid_offer));
	assert(!uf_vlan_install(&c.net.bank, &svc) && !uf_qmap_publish(&data.queues, &c, &svc));
	assert(vlan[600] & BIT(5) && vlan[700] & BIT(5) && !port.closed);
	sim.calls = 0;
}

/* The end of a session: uf_rxtx_halt(), then uf_onu_release(), then detach. */
static void end(void)
{
	bool quarantine;

	sim.live = false;
	uf_switch_close(&chip, &c.fabric);
	quarantine = uf_qmap_stop(&data.queues, &c, &svc) || c.net.bank.blocked;
	if (!quarantine && uf_vlan_remove(&c.net.bank, &svc))
		quarantine = true;
	if (quarantine)
		c.net.bank.blocked = true;
	if (uf_qmap_return(&data.queues, &c, &svc, quarantine))
		c.net.bank.blocked = true;
	c.net.conduit = NULL;
}

static bool busy(void)
{
	const struct uf_qmap *q = &data.queues;

	assert(c.net.bank.blocked == q->blocked);
	return q->pinned || q->held.generation || q->blocked;
}

/* As before the service. Nothing of it can pass a frame any more. */
static void clean(void)
{
	unsigned int i;

	assert(!busy() && !c.net.bank.generation && !c.net.bank.grant.count && !c.net.bank.grant.native);
	assert(!c.fabric.owned && port.closed && sim.drops == 1 && !sim.pages);
	assert(!memcmp(&chip, &idle_chip, sizeof(chip)));
	for (i = 0; i < 4096; i++)
		assert(vlan[i] == lan_word(i));
	assert(!uf_vlan_preflight(&c.net.bank));
}

static void refused(void)
{
	sim.first = sim.calls = 0;
	assert(uf_rx2_settle(&b, &c) == -EBUSY && !sim.calls && busy() && !sim.drops);
}

int main(void)
{
	unsigned int first, i, total, kept = 0, retries = 0;

	/* A stop without a fault needs none of this. */
	service();
	end();
	total = sim.calls;
	clean();
	/* A queue that keeps its pages longer than the limit. */
	service();
	sim.pages = 3;
	sim.deaf = true;
	end();
	assert(busy() && c.net.bank.generation == 77);
	assert(uf_rx2_settle(&b, &c) == -EBUSY && busy() && vlan[600] & BIT(5) && !sim.drops);
	/* A frame that the GMAC still owns, or an attached service, keeps it. */
	sim.deaf = false;
	ring.data_pending = 1;
	assert(uf_rx2_settle(&b, &c) == -EBUSY && busy());
	ring.data_pending = 0;
	ring.data.pon = &pon;
	assert(uf_rx2_settle(&b, &c) == -EBUSY && busy() && sim.pages == 3);
	ring.data.pon = NULL;
	/* So does a line that is not closed. No register is even read. */
	c.net.conduit = &lan; refused(); c.net.conduit = NULL;
	c.io.running = true; refused(); c.io.running = false;
	c.io.watching = true; refused(); c.io.watching = false;
	c.io.monitor.inhibited = true; refused(); c.io.monitor.inhibited = false;
	sim.up = true; refused(); sim.up = false;
	/* A row that someone else changed is never overwritten. */
	vlan[600] |= BIT(2);
	assert(uf_rx2_settle(&b, &c) == -ESTALE && busy() && vlan[600] & BIT(2));
	vlan[600] &= ~BIT(2);
	/* Nor may any other VLAN have the fiber port. */
	vlan[900] = BIT(5) | BIT(9);
	assert(uf_rx2_settle(&b, &c) == -EACCES && busy() && !sim.drops);
	vlan[900] = 0;
	assert(!uf_rx2_settle(&b, &c));
	clean();
	/* One lost transfer at every step of the stop, then at the first steps
	 * of the release. What is not confirmed stays reserved. */
	for (i = 0; i < 4; i++)
		for (first = 1; first <= total; first++) {
			unsigned int at;

			service();
			sim.pages = 3;
			sim.first = first;
			sim.last = i & 2 ? ~0U : first;
			sim.lands = i & 1;
			end();
			if (!busy()) {
				sim.first = 0;
				/* Isolation is retried separately if the switch lost its close. */
				if (c.fabric.owned)
					assert(!uf_switch_close(&chip, &c.fabric));
				clean();
				continue;
			}
			kept++;
			for (at = 1; busy(); at += at < 60 ? 1 : 97) {
				int err;

				sim.calls = 0;
				sim.first = sim.last = at;
				err = uf_rx2_settle(&b, &c);
				assert(!err == !busy());
				assert(!err || (sim.calls >= at && !sim.drops));
				retries += !!err;
			}
			sim.first = 0;
			clean();
		}
	assert(kept > 50 && retries > 5000);
	printf("Data path: %u unconfirmed stops, %u faults on the way out, all released in the end\n", kept, retries);
	return 0;
}
