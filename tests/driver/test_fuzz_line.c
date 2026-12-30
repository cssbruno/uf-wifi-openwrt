// SPDX-License-Identifier: GPL-2.0-only
/* PLOAM up to the last step before the laser, then the tables behind the
 * provider's Alloc-ID, GEM port and VLANs. The driver code is real. The
 * registers, the block of the laser and the switch are small models. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_mac.h"
#include "test_fuzz_model.h"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t s64;
typedef struct { s64 v; } atomic64_t;
#define BIT(n) (1U << (n))
#define GENMASK(h, l) ((~0U >> (31 - (h))) & (~0U << (l)))
#define ARRAY_SIZE ROWS
#define U32_MAX UINT32_MAX
#define NSEC_PER_SEC 1000000000L
#define NSEC_PER_MSEC 1000000L
#define NSEC_PER_USEC 1000L
#define min(a, b) ((a) < (b) ? (a) : (b))
#define IS_ERR_OR_NULL(p) (!(p))
#define ASSERT_RTNL() ((void)0)
#define READ_ONCE(v) (v)
#define lockdep_assert_held(p) assert(*(p))
#define spin_lock_irqsave(p, f) do { assert(!*(p)); *(p) = true; (f) = 1; } while (0)
#define spin_unlock_irqrestore(p, f) do { assert(*(p) && (f)); *(p) = false; } while (0)

struct net_device { int id; };
struct delayed_work { int id; };
struct uf_eu_target { int (*inhibited)(void *); void *ctx; };
struct uf_activation;
struct uf_controller;
#include "line_types.h"

/* One word per register, and the two associative tables of the MAC. */
#define SPACE 0x800000U
struct regmap {
	u32 word[SPACE / 4], extra;
	struct { u16 id; bool used; } cam[2][128];
	unsigned int calls, fail, late;
};
static struct regmap chip;

struct uf_omcc_queues {
	bool lock, accepting, awaiting_rx;
	int failure;
	u64 epoch;
	unsigned int gem, sid, rx_revision;
};

struct uf_controller {
	struct regmap *map;
	struct {
		struct net_device *conduit, *pon;
		int (*begin)(struct net_device *, struct uf_onu_serial *);
		struct { bool blocked; } bank;
	} net;
	struct uf_activation state;
	struct uf_channel gtc;
	struct uf_rxtx io;
	struct {
		bool active;
		struct { unsigned int tcont_slot, sid; } ops;
		struct uf_pon_service service;
	} omcc;
	struct uf_omcc_queues queues;
	struct { bool owned; } fabric;
	struct uf_stream stream;
	struct uf_queue_route routes[1];
	struct uf_queue_layout queues_bound;
	struct uf_pon_service installed;
	unsigned int route_count, online;
	void (*revised)(struct uf_controller *);
	int (*drain)(struct uf_controller *, unsigned int);
	bool dequeue_low;
};

static struct {
	struct onu onu;
	unsigned int queue[64][6], head, tail, events, granted, frame;
	unsigned int took, message, impossible, pops;	/* the last message */
	unsigned int held, holds, resumes, delays, replies;
	unsigned int stale_popup, loss_latched;
	u64 clock;
} air;

static u32 *cell(struct regmap *map, unsigned int reg)
{
	if (reg == UF_OMCI_SELECTOR)
		return &map->extra;
	assert(reg < SPACE && !(reg % 4));
	return &map->word[reg / 4];
}

static int bus(struct regmap *map)
{
	map->calls++;
	return map->fail && !--map->fail ? -EIO : 0;
}

/* G.984.3 decides here what the message at the head may do. */
static void air_pop(void)
{
	struct effects want = { 0 };
	unsigned char m[12];
	unsigned int i, phase = air.onu.phase, delay;

	assert(air.head != air.tail);
	for (i = 0; i < 12; i++)
		m[i] = air.queue[air.head % 64][i / 2] >> (i % 2 ? 0 : 8);
	air.head++;
	air.pops++;
	air.message = m[1];
	if (air.stale_popup && m[1] == 12) {
		air.took = 0;
		air.stale_popup--;
		return;
	}
	air.took = onu_takes(&air.onu, m, air.granted, air.frame, 0, &want);
	if (air.onu.phase != phase)
		air.granted = 0;
	delay = air.onu.phase == UF_OPERATION ? air.onu.eqd : air.onu.delay * 256U;
	air.impossible = air.took && (m[1] == 1 || m[1] == 4) && delay + 37120ULL >= 8 * 155520ULL;
	if (air.took && (m[1] == 1 || m[1] == 20)) {
		const struct onu *o = &air.onu;
		unsigned int prefix = o->head[0] + o->head[1] + o->head[2];

		/* The first overhead must fit nine bytes before the delimiter. */
		air.impossible |= o->head[0] > 32 || prefix > 72;
		if (o->extended) {
			unsigned int longest = o->before > o->after ? o->before : o->after;

			air.impossible |= prefix % 8 || prefix / 8 + longest > 125 ||
				(prefix == o->head[0] && (!o->before || !o->after));
			/* Only a full nine-byte prefix leaves no literal slot
			 * for type 3. Byte nine must then repeat as that pattern. */
			if (prefix == 72 && longest) {
				unsigned int ninth = 0;

				for (i = 64; i < 72; i++)
					ninth = 2 * ninth + (i < prefix - o->head[2]);
				air.impossible |= ninth != o->head[3];
			}
		}
	}
}

static void cam_request(struct regmap *map, unsigned int port, u32 cmd)
{
	unsigned int slot = cmd & 127, op = cmd >> 8 & 3;
	u32 *w = cell(map, port ? 0x701100 : 0x7010c0);

	assert(op && (port || slot < 32));
	w[0] = cmd | 0x4000;
	if (op == 2) {
		w[0] |= map->cam[port][slot].used ? 0x2000 : 0;
		w[3] = map->cam[port][slot].used ? map->cam[port][slot].id : rnd(4096);
	} else {
		map->cam[port][slot].used = op == 1;
		map->cam[port][slot].id = op == 1 ? w[1] & 0xfff : 0;
	}
	map->late = rnd(3);
}

static int regmap_write(struct regmap *map, unsigned int reg, u32 value)
{
	u32 *w = cell(map, reg), before = *w;
	int lost = bus(map);

	/* A write can take effect although its completion was lost. */
	if (lost && rnd(2))
		return lost;
	*w = value;
	if (reg == UF_RX_HEAD && value)
		air_pop();
	if ((reg == 0x7010c0 || reg == 0x701100) && (value & 0x8000) && !(before & 0x8000))
		cam_request(map, reg == 0x701100, value);
	/* The burst, the delay, the ONU-ID and the state decide when there is light. */
	if (map == &chip && value != before && (reg == UF_STATE || reg == UF_UPSTREAM_ID || reg == UF_EQ_DELAY ||
	    reg == UF_BURST_SETUP || (reg >= UF_BURST_BYTE(0) && reg <= UF_BURST_BYTE(11)))) {
		assert((air.took && (air.held || (reg == UF_EQ_DELAY && air.message == 4))) ||
		       (air.held && reg == UF_STATE && (value & 15) == UF_POPUP));
		air.delays += !air.held;
	}
	return lost;
}

static int regmap_read(struct regmap *map, unsigned int reg, u32 *value)
{
	int lost = bus(map);

	if (lost)
		return lost;
	*value = *cell(map, reg);
	if ((reg == 0x7010c0 || reg == 0x701100) && map->late) {
		map->late--;
		*value &= ~0x4000U;
	}
	if (reg == UF_RX_HEAD)
		*value = air.head == air.tail ? 0x20 : 0;
	if (reg >= UF_RX_DATA(0) && reg < UF_RX_DATA(6) && air.head != air.tail)
		*value = air.queue[air.head % 64][(reg - UF_RX_DATA(0)) / 4];
	if (reg == 0x701000) {
		unsigned int mine = air.onu.phase == UF_SERIAL ? BIT(8) : air.onu.phase == UF_RANGING ? BIT(9) : 0;

		/* Read to clear. The request history of the parser starts here. */
		*value = air.events;
		if ((air.events & BIT(10)) || air.head == air.tail)
			air.onu.fresh = 0;
		if (air.events & mine) {
			air.onu.fresh = !air.onu.asked && air.onu.phase == UF_SERIAL;
			air.onu.asked = air.granted = 1;
		}
		air.events = 0;
	}
	return 0;
}

static int regmap_update_bits(struct regmap *map, unsigned int reg, u32 mask, u32 value)
{
	return regmap_write(map, reg, (*cell(map, reg) & ~mask) | (value & mask));
}
#define regmap_set_bits(m, r, b) regmap_update_bits(m, r, b, b)
#define regmap_clear_bits(m, r, b) regmap_update_bits(m, r, b, 0)
#define regmap_read_poll_timeout(m, r, v, cond, sleep, limit) \
	__extension__({ int polls = 9, rc = 0; \
		do { rc = regmap_read(m, r, &(v)); } while (!rc && !(cond) && --polls); \
		rc ? rc : polls ? 0 : -ETIMEDOUT; })

static s64 atomic64_read(const atomic64_t *a) { return a->v; }
static s64 atomic64_cmpxchg(atomic64_t *a, s64 old, s64 next)
{
	s64 seen = a->v;

	if (seen == old)
		a->v = next;
	return seen;
}
static u64 ktime_get_boottime_ns(void) { return air.clock += 1000; }
static u16 swab16(u16 v) { return v << 8 | v >> 8; }
static int uf_omcc_health(struct uf_controller *c) { return c->omcc.active && !c->fabric.owned ? -EIO : 0; }
static void uf_ctl_retire_stale(struct uf_controller *c) { assert(!c->omcc.active); }
bool uf_supervision_at(struct uf_controller *c, u64 now);
bool uf_supervision_current(struct uf_controller *c);
int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err);
int uf_optics_supply(void *ctx);
int uf_rxtx_check(struct uf_controller *c);
int uf_rxtx_word(struct uf_controller *c, unsigned int offset, unsigned int word);
int uf_rxtx_prepare(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn);
/* What a periodic pass does besides comparing the frame counter. */
static int receive_events(struct uf_controller *c);
static int dispatch_gtc(struct uf_controller *c, bool periodic)
{
	assert(c && periodic);
	return c->state.phase == UF_POPUP ? receive_events(c) : 0;
}
static bool netif_running(struct net_device *dev) { return dev->id != 0; }
static int uf_ctl_resolve(void *ctx, const unsigned char serial[8], struct uf_pon_service *s);
static bool data_ready(struct uf_controller *c)
{
	struct uf_pon_service service;

	return !uf_ctl_resolve(c, c->state.serial.bytes, &service);
}

/* Exercise both CAMs on the configured path, including the extra
 * Alloc-ID held by the plan even while the data service is down. */
static void popup_port(struct uf_controller *c, bool data, bool install)
{
	struct uf_pon_service *s = data ? &c->installed : &c->omcc.service;
	struct uf_table_lease l = { .map = c->map, .planned = data,
		.tcont_slot = data ? c->queues_bound.tcont_slot : c->omcc.ops.tcont_slot,
		.traffic = data ? c->queues_bound.traffic : UF_TRAFFIC_OMCI };

	if (install) {
		if (data)
			assert(!uf_ctl_resolve(c, c->state.serial.bytes, s));
		else
			*s = (struct uf_pon_service){ .epoch = c->gtc.epoch, .revision = c->gtc.revision,
				.generation = c->gtc.revision, .onu_id = c->state.id, .alloc = c->state.id,
				.gem = c->gtc.assignments.omcc, .rx_sid = c->omcc.ops.sid, .tx_sid = c->omcc.ops.sid };
		assert(!uf_tables_install(&l, s));
		if (data) {
			assert(!uf_tables_gated(&l, s));
			assert(!uf_tables_data(&l, s));
		} else
			assert(!uf_tables_management(c->map, s->rx_sid, s->gem, l.traffic));
	} else {
		assert(s->revision < c->gtc.revision && !uf_tables_remove(&l, s));
	}
	assert(chip.cam[0][l.tcont_slot].used && chip.cam[0][l.tcont_slot].id == s->alloc);
	assert(chip.cam[1][s->rx_sid].used == install);
}
static void uf_ctl_expire(struct uf_controller *c, unsigned int generation)
{
	assert(air.held && !c->gtc.operational && c->io.recovering && c->state.phase == UF_POPUP);
	assert(generation == c->stream.generation);
	c->online = 0;
}
static void uf_ctl_cancel_restore(struct uf_controller *c) { assert(!c->online); }
static void uf_ctl_errors_stop(struct uf_controller *c) { assert(!c->gtc.operational); }
static int uf_omcc_disconnect(struct uf_controller *c)
{
	assert(air.held && !c->gtc.operational && c->omcc.active && c->fabric.owned);
	if (netif_running(c->net.pon))
		popup_port(c, true, false);
	popup_port(c, false, false);
	c->queues = (struct uf_omcc_queues){};
	c->omcc.active = c->fabric.owned = false;
	c->net.pon->id = 0;
	return 0;
}
static int uf_omcc_connect(struct uf_controller *c, unsigned int gem)
{
	assert(!c->omcc.active && !c->fabric.owned && c->gtc.assignments.configured);
	assert(gem == c->gtc.assignments.omcc && !c->online);
	popup_port(c, false, true);
	c->fabric.owned = true;
	return 0;
}
static int uf_omcc_activate(struct uf_controller *c, unsigned int gem, const char *stage)
{
	assert(c->fabric.owned && !strcmp(stage, "popup") && c->omcc.service.gem == gem);
	assert(!air.held && !c->gtc.operational && c->io.recovering && c->state.phase == UF_OPERATION);
	c->queues = (struct uf_omcc_queues){ .accepting = true, .awaiting_rx = true,
		.epoch = c->gtc.epoch, .gem = gem, .sid = c->omcc.ops.sid, .rx_revision = c->gtc.revision };
	c->omcc.active = true;
	return 0;
}
static int uf_ctl_watch(struct uf_controller *c, unsigned long long epoch, unsigned int interval)
{
	assert(c->gtc.operational && c->gtc.epoch == epoch && interval == 40 && c->omcc.active);
	return 0;
}
static void popup_revised(struct uf_controller *c)
{
	assert(c->gtc.operational && c->omcc.active && !c->online && c->stream.generation == 1);
	assert(c->gtc.mib.sync == 7 && c->gtc.revision == 5);
	assert(!chip.cam[1][1].used && chip.cam[1][127].used && c->queues.awaiting_rx);
}
static int uf_check_paths(struct uf_controller *c, bool periodic) { return c && periodic ? 0 : -EIO; }
static s64 supervision_end(struct uf_controller *c, u64 now) { return now + (c ? 2000 * NSEC_PER_MSEC : 0); }
#include "tables_code.h"
/* The kernel compares its clock this way too. */
#pragma GCC diagnostic ignored "-Wsign-compare"
#include "line_code.h"

static int seen_blocked(void *ctx) { (void)ctx; return air.held ? 0 : -EIO; }
static int powered(struct uf_controller *c, bool on) { return c && on ? 0 : -EIO; }
static int ready(struct uf_controller *c) { return c ? 0 : -EIO; }

/* The only way to stop and allow light. Neither without an order of the OLT
 * that this ONU, in this state, has to follow. */
static int block(struct uf_controller *c, const struct uf_activation *old, const struct uf_activation *next)
{
	if (old->phase == UF_OPERATION && next->phase == UF_POPUP) {
		assert(!c->gtc.operational && ((chip.word[UF_DS_STATUS / 4] & 3) || air.loss_latched));
		air.onu.phase = UF_POPUP;
		air.granted = air.onu.asked = 0;
	} else {
		assert(c->io.running && air.took && (air.message == 1 || air.message == 3 ||
						air.message == 4 || air.message == 12 || air.message == 20));
	}
	assert(old && next->phase == air.onu.phase && next->id == air.onu.id);
	air.held = 1;
	air.holds++;
	return 0;
}

static int allow(struct uf_controller *c)
{
	assert(air.held && air.took && !air.impossible && !c->gtc.fault);
	assert(air.onu.phase >= UF_SERIAL && air.onu.phase <= UF_OPERATION);
	assert((chip.word[UF_STATE / 4] & 0xff0f) == (air.onu.id << 8 | air.onu.phase));
	assert(chip.word[UF_UPSTREAM_ID / 4] >> 8 == air.onu.id);
	air.held = 0;
	air.resumes++;
	return 0;
}

static int gtc_read(void *ctx, unsigned int reg, unsigned int *v)
{
	return regmap_read(((struct uf_controller *)ctx)->map, reg, v);
}
static unsigned long long gtc_now(void *ctx) { (void)ctx; return air.clock += 100; }
static int gtc_assign(void *ctx, unsigned long long epoch, const struct uf_change *change)
{
	assert(epoch == ((struct uf_controller *)ctx)->gtc.epoch && change->type == air.message && air.took);
	return 0;
}
static int gtc_key(void *ctx, unsigned char key[UF_KEY_SIZE]) { (void)ctx; memset(key, 1, UF_KEY_SIZE); return 0; }
static int gtc_load(void *ctx, unsigned long long epoch, const unsigned char key[UF_KEY_SIZE])
{
	(void)ctx;
	return epoch && key[0] == 1 && air.took ? 0 : -EIO;
}
static int gtc_arm(void *ctx, unsigned long long epoch, unsigned int frame)
{
	(void)ctx;
	assert(epoch && frame == air.onu.frame && air.took);
	return 0;
}
static int gtc_reply(void *ctx, unsigned long long epoch, const struct uf_ploam_words *m, unsigned int count,
		     unsigned int copies)
{
	(void)ctx;
	assert(epoch && air.took && m->data[0] >> 8 == air.onu.id && count && copies);
	air.replies++;
	return 0;
}
static int gtc_decrypt(void *ctx, unsigned long long epoch, unsigned int port, unsigned int on)
{
	(void)ctx;
	assert(epoch && port == air.onu.omcc && air.onu.configured && on == air.onu.secret[port] && air.took);
	return 0;
}
static int gtc_watch(void *ctx, unsigned long long epoch, unsigned int interval)
{
	(void)ctx;
	assert(epoch && interval == air.onu.interval);
	return 0;
}

static struct uf_onu_serial owned;
static int own_serial(struct net_device *pon, struct uf_onu_serial *serial)
{
	(void)pon;
	*serial = owned.present ? owned : identity;
	return 0;
}

/* A start as uf_rxtx_start() leaves it: blocked, in O2 and with empty tables. */
static void session(struct uf_controller *c, bool silenced)
{
	unsigned char disabled[8];
	unsigned int i;

	c->io.running = false;
	air.held = air.took = 1;
	assert(!uf_tables_clear(c->map, seen_blocked, c));
	for (i = 0; i < 128; i++)
		assert(!chip.cam[1][i].used && !chip.cam[0][i].used);
	chip.word[UF_STATE / 4] = UF_UNASSIGNED << 8 | UF_STANDBY;
	chip.word[UF_UPSTREAM_ID / 4] = UF_UNASSIGNED << 8;
	air.head = air.tail = air.granted = air.events = 0;
	memset(&air.onu, 0, sizeof(air.onu));
	air.onu.phase = UF_STANDBY;
	air.onu.id = 255;
	memcpy(disabled, c->io.disabled_serial, sizeof(disabled));
	c->io = (struct uf_rxtx){ .hold_required = true, .olt_disabled = silenced,
		.monitor = { seen_blocked, NULL }, .supervision_end_ns = { INT64_MAX },
		.line = { .powered = powered, .qualify = ready, .hold = block, .resume = allow,
			  .order = rnd(2) ? UF_TX_MSB_FIRST : UF_TX_LSB_FIRST } };
	memcpy(c->io.disabled_serial, disabled, sizeof(disabled));
	c->net.begin = own_serial;
	assert(!uf_ctl_begin(c, c->gtc.epoch + 1));
	silenced = c->io.olt_disabled;
	c->io.epoch = c->gtc.epoch;
	c->io.running = true;
	if (silenced) {
		c->state.phase = air.onu.phase = UF_STOP;
		assert(!commit_silence(c, UF_STANDBY, UF_STOP));
	}
	air.took = 0;
}

/* One pass of the watchdog, 50 ms after the last. */
static int pass(struct uf_controller *c, unsigned int frame, unsigned int alarms)
{
	air.clock += 50 * NSEC_PER_MSEC;
	c->io.supervision_end_ns.v = air.clock + 2000 * NSEC_PER_MSEC;
	chip.word[UF_SUPERFRAME / 4] = frame & UF_FRAME_MASK;
	chip.word[UF_DS_STATUS / 4] = alarms;
	return check_progress(c);
}

/* Disable_Serial_Number holds until the OLT lifts it, for that number only. */
static void new_serial(struct uf_controller *c)
{
	static const unsigned int disable[] = { 0xff06, 0xff4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	unsigned int i;

	session(c, false);
	memcpy(air.queue[0], disable, sizeof(disable));
	air.tail = 1;
	air.events = BIT(10);
	assert(receive_events(c) && c->io.last_trip == UF_TRIP_DISABLED && c->io.olt_disabled);
	for (i = 0; i < 3; i++) {
		session(c, c->io.olt_disabled);
		assert(c->io.olt_disabled && c->state.phase == UF_STOP && air.held);
	}
	owned = identity;
	owned.bytes[7] ^= 1;
	session(c, c->io.olt_disabled);
	assert(!c->io.olt_disabled && c->state.phase == UF_STANDBY && air.held);
	owned.present = 0;
	session(c, false);
}

static void frame_between_checks(struct uf_controller *c)
{
	unsigned int i, round, at;

	/* LOM at the initial read, or seen only between watchdog passes.
	 * Other reads with sync must not consume the watchdog's reference. */
	for (round = 0; round < 2; round++) {
		session(c, false);
		if (round)
			assert(!pass(c, 1000, 0));
		chip.word[UF_DS_STATUS / 4] = UF_DS_LOM;
		chip.word[UF_SUPERFRAME / 4] = 7;
		assert(!uf_rxtx_check(c));
		if (!round)
			c->io.last_frame = c->io.sample_frame;
		at = c->io.last_frame;
		chip.word[UF_DS_STATUS / 4] = 0;
		assert(!uf_rxtx_check(c));
		assert(!pass(c, at, 0) && !pass(c, at + 400, 0));
		assert(pass(c, at + 400, 0) == -ENOLINK && c->io.last_trip == UF_TRIP_FRAME);
	}
	/* A stuck counter cannot buy another ten seconds with each IRQ. */
	session(c, false);
	for (i = 0; i < 205; i++) {
		chip.word[UF_DS_STATUS / 4] = UF_DS_LOM;
		assert(!uf_rxtx_check(c));
		if (pass(c, 0, 0))
			break;
	}
	assert(i > 195 && i < 205 && c->io.last_trip == UF_TRIP_FRAME);
}

/* G.984.3 keeps an ONU without multiframe sync in service. Its counter says
 * nothing until the MAC has found the sync again. */
static void frame_loss(struct uf_controller *c)
{
	static const unsigned int garbage[] = { 7, 7, 900000000, 5, 800000000, 3, 3, 0, 2 };
	unsigned int i, round, at;

	for (round = 0; round < 3; round++) {
		session(c, false);
		c->io.last_frame = 1000;
		for (i = 1; i < 5; i++)
			assert(!pass(c, 1000 + 400 * i, 0));
		/* Stuck, back and forth, and a loss of the level in between. */
		for (i = 0; i < ROWS(garbage); i++)
			assert(!pass(c, garbage[i], round == 2 && i % 3 == 2 ? 0 : UF_DS_LOM) && c->io.running);
		/* The first good counter may be anything. From there on it runs. */
		at = round ? 1 : UF_FRAME_MASK - 100;
		for (i = 0; i < 5; i++)
			assert(!pass(c, at + 400 * i, 0));
		assert(c->io.last_trip == UF_TRIP_NONE);
		/* The guard itself is as strict as before. */
		if (round) {
			assert(pass(c, at + 1600, 0) == -ENOLINK);
		} else {
			assert(!pass(c, at + 1200, 0));
			assert(pass(c, at + 800, 0) == -ENOLINK);
		}
		assert(c->io.last_trip == UF_TRIP_FRAME);
	}
	/* A receiver that hangs also shows LOM. After 10 s the counter has to
	 * prove itself again, also when the alarm comes and goes. */
	for (round = 0; round < 3; round++) {
		int err = 0;

		session(c, false);
		c->io.last_frame = 1000;
		for (i = 0; !err && i < 400; i++)
			err = pass(c, round == 2 ? 2000 + 400 * i : 5, round == 1 && i % 2 ? 0 : UF_DS_LOM);
		if (round == 2) {
			assert(!err && c->io.last_trip == UF_TRIP_NONE);
			continue;
		}
		assert(err == -ENOLINK && c->io.last_trip == UF_TRIP_FRAME && i > 195 && i < 205);
	}
	/* A lost signal ends the session at once, with or without LOM. */
	session(c, false);
	c->io.last_frame = 1000;
	assert(pass(c, 1400, UF_DS_LOM | 1) == -ENOLINK && c->io.last_trip == UF_TRIP_SIGNAL);
	chip.word[UF_DS_STATUS / 4] = 0;
	puts("Frame counter: garbage during LOM passes, a counter that hangs does not");
}

/* The grant and the extension were already in the same event batch.
 * Crossing a software budget must preserve both lengths through O5. */
static void burst_batch(struct uf_controller *c)
{
	static const unsigned int overhead[] = { 0xff01, 0x2008, 0x0896, 0xb6ab, 0x3120, 7 };
	static const unsigned int earlier[] = { 0xff14, 0x1010, 0, 0, 0, 0 };
	static const unsigned int extended[] = { 0xff14, 0x0e10, 0, 0, 0, 0 };
	static const unsigned int assign[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const unsigned int range[] = { 0x2a04, 0, 0x0123, 0x4500, 0, 0 };
	static const unsigned char header[] = { 0xaa, 0xaa, 0xaa, 0xaa, 0xff, 0, 0x96, 0x96, 0x96,
						0xb6, 0xab, 0x31 };
	unsigned int i, round;

	for (round = 0; round < 6; round++) {
		bool late = round == 2 || round == 3;

		session(c, false);
		memcpy(air.queue[air.tail++], overhead, sizeof(overhead));
		air.events = DS_REQUEST;
		assert(!receive_events(c) && c->state.phase == UF_SERIAL);
		assert(chip.word[UF_BURST_SETUP / 4] == 0x80c);
		if (round >= 4) {
			/* An extension received before the grant belongs to a different batch. */
			memcpy(air.queue[air.tail++], earlier, sizeof(earlier));
			air.events = DS_REQUEST;
			assert(!receive_events(c) && c->state.extended && !c->state.requested);
			assert(chip.word[UF_BURST_SETUP / 4] == 0x819);
		}
		for (i = 0; i < (late || (round & 1) ? 32U : 31U); i++)
			air.queue[air.tail++][0] = 0xff40;
		if (!late) {
			memcpy(air.queue[air.tail++], extended, sizeof(extended));
			/* A second extension in this batch must not override the first. */
			memcpy(air.queue[air.tail++], earlier, sizeof(earlier));
		}
		air.events = DS_REQUEST | DS_SERIAL;
		assert(!receive_events(c) && c->io.backlog);
		if (late) {
			/* New arrival, or a second grant, closes the old batch. */
			memcpy(air.queue[air.tail++], extended, sizeof(extended));
			air.events = round == 2 ? DS_REQUEST : DS_SERIAL;
			assert(!receive_events(c) && !c->state.extended && !c->state.fresh);
			assert(chip.word[UF_BURST_SETUP / 4] == 0x80c);
			continue;
		}
		assert(!receive_events(c) && c->state.extended && !c->state.fresh);
		if (c->io.backlog)
			assert(!receive_events(c));
		assert(air.head == air.tail && c->state.preamble_before == 14);
		assert(chip.word[UF_BURST_SETUP / 4] == 0x817);
		for (i = 0; i < ROWS(header); i++)
			assert(chip.word[UF_BURST_BYTE(i) / 4] == header[i]);
		memcpy(air.queue[air.tail++], assign, sizeof(assign));
		air.events = DS_REQUEST;
		assert(!receive_events(c) && c->state.phase == UF_RANGING);
		assert(chip.word[UF_BURST_SETUP / 4] == 0x817);
		memcpy(air.queue[air.tail++], range, sizeof(range));
		air.events = DS_REQUEST | DS_RANGE;
		assert(!receive_events(c) && c->state.phase == UF_OPERATION);
		assert(chip.word[UF_BURST_SETUP / 4] == 0x819);
	}
}

/* Expire the active deadline after the parser proposes O5, before the MAC
 * commits it. Keep the independent supervision clock out of this test. */
static int expire_o5(struct uf_controller *c, const struct uf_activation *old, const struct uf_activation *next)
{
	assert(next->phase == UF_OPERATION && c->gtc.expires > air.clock);
	assert(!block(c, old, next));
	air.clock = c->gtc.expires;
	return 0;
}

static int popup_map(void *ctx, unsigned long long epoch, unsigned int revision, const struct uf_path *path)
{
	struct uf_controller *c = ctx;

	assert(epoch == c->gtc.epoch && revision == 6 && !c->gtc.operational);
	assert(path->gem == 1724 && path->alloc == 1025 && uf_vlan_permitted(&path->grant, 600));
	return 0;
}

/* First Encrypted_Port-ID after the recovery, before any new OMCI frame. */
static void popup_mode(struct uf_controller *c, unsigned int active)
{
	unsigned int *m = air.queue[air.tail % 64];

	assert(air.head == air.tail && c->queues.awaiting_rx && !c->online);
	memset(m, 0, sizeof(air.queue[0]));
	m[0] = 0x2a08;
	m[1] = 0x026b | (active << 8);
	m[2] = 0xc000; /* data GEM 0x6bc */
	air.tail++;
	c->gtc.map_path = popup_map;
	assert(!uf_channel_rx(&c->gtc, &c->state));
	c->gtc.map_path = NULL;
	memset(m, 0, sizeof(air.queue[0]));
	assert(c->gtc.revision == 6 && c->gtc.mib.sync == 7 && c->gtc.operational);
	assert(uf_port_stated(&c->gtc.oam.ports, 1724) && !!uf_port_encrypted(&c->gtc.oam.ports, 1724) == active);
	/* The queue owner advances its tag, without claiming to have heard OMCI. */
	c->queues.rx_revision = c->gtc.revision;
	assert(!uf_ctl_queues(c, &c->stream, &c->queues_bound));
}

static void popup_recovery(struct uf_controller *c)
{
	memset(air.queue, 0, sizeof(air.queue));
	/* Repeat all 100 successful provisioned recoveries (cases 10..109)
	 * with the temperature-only inventory used on the UF-WIFI. */
	for (unsigned int trial = 0; trial < 212 + 100; trial++) {
		bool temperature_only = trial >= 212;
		unsigned int i = temperature_only ? 10 + (trial - 212) : trial;
		u64 end;
		unsigned int releases = air.resumes;

		session(c, false);
		c->state.phase = air.onu.phase = UF_OPERATION;
		c->state.id = air.onu.id = 42;
		c->state.eqd_bits = air.onu.eqd = 64;
		c->state.overhead[3] = 0xaa;
		c->state.requested = c->gtc.operational = c->io.staged = 1;
		air.took = air.held = c->io.hold_required = 0;
		chip.word[UF_STATE / 4] = 42 << 8 | UF_OPERATION;
		chip.word[UF_UPSTREAM_ID / 4] = 42 << 8;
		chip.word[UF_DS_STATUS / 4] = i % 2 + 1;
		c->io.light_ns = ktime_get_boottime_ns();
		if (i >= 10 && i < 210) {
			/* A provisioned service with no new OMCI after recovery. */
			unsigned int age = i - 10;
			/* Both POPUP paths with no order, clear and encrypted. */
			unsigned int policy = (age / 2) % 3;
			/* One directed and one broadcast loss before the first confirmed RX. */
			bool confirmed = age >= 2;

			c->gtc.assignments.configured = c->omcc.active = c->fabric.owned = true;
			c->gtc.assignments.omcc = 0x1ab;
			uf_o5_commit(&c->gtc.assignments, &(struct uf_change){
				.type = UF_ASSIGN_ALLOC, .id = 1025, .enable = 1, .changed = 1 });
			c->gtc.path = (struct uf_path){ .assigned = 1, .created = 1, .alloc = 1025,
				.gem = 1724, .handoff = UF_HANDOFF_EXACT, .grant = { .count = 1, .vid = { 600 } } };
			c->gtc.path_format = 10;
			c->gtc.mib.sync = 7;
			c->gtc.revision = 4;
			c->gtc.oam.interval = 40;
			c->queues_bound = (struct uf_queue_layout){ .tcont = uf_channel_tcont(&c->gtc),
				.rx_sid = 1, .tx_sid = 1, .tcont_slot = 3, .traffic = 2 };
			c->routes[0] = (struct uf_queue_route){ .layout = c->queues_bound, .vlans = c->gtc.path.grant };
			assert(!uf_port_stated(&c->gtc.oam.ports, 1724));
			if (policy)
				uf_port_state(&c->gtc.oam.ports, 1724, policy == 2);
			if (policy == 2)
				c->queues_bound.traffic |= UF_TRAFFIC_DECRYPT;
			c->route_count = 1;
			c->stream = (struct uf_stream){ .epoch = c->gtc.epoch, .revision = c->gtc.revision,
				.generation = 1, .rx_sid = 1, .tx_sid = 1, .vlans = c->gtc.path.grant };
			c->net.pon->id = c->online = c->stream.generation;
			assert(!uf_tables_alloc(c->map, c->omcc.ops.tcont_slot, 42));
			assert(!uf_tables_alloc(c->map, 3, 1025));
			chip.extra = c->omcc.ops.sid;
			popup_port(c, false, true);
			c->queues = (struct uf_omcc_queues){ .accepting = true, .awaiting_rx = true,
				.epoch = c->gtc.epoch, .gem = c->gtc.assignments.omcc,
				.sid = c->omcc.ops.sid, .rx_revision = c->gtc.revision };
			assert(!data_ready(c));
			if (confirmed) {
				c->queues.awaiting_rx = false;
				popup_port(c, true, true);
			} else {
				c->net.pon->id = c->online = 0;
			}
			c->revised = popup_revised;
			air.clock += (u64)age * NSEC_PER_MSEC;
			if (age < 100) {
				struct uf_mib_profile original = c->gtc.profile;
				struct uf_pm *pm = &c->gtc.mib.pm;
				struct uf_ani_source power = {
					.max_age_ns = 2ULL * NSEC_PER_SEC, .stamp_ns = air.clock,
					.supported = UF_ANI_RX, .valid = UF_ANI_RX,
					.rx_mdbm = age & 1 ? -31000 : -20000,
				};
				struct uf_ani_source sensor = {
					.max_age_ns = 2ULL * NSEC_PER_SEC, .stamp_ns = air.clock,
					.supported = UF_ANI_TEMPERATURE, .valid = UF_ANI_TEMPERATURE,
					.temperature_mc = 24850, .power = temperature_only ? NULL : &power,
				};
				unsigned char values[15], audit[10] = { [2] = 0x4b }, record[32] = { 0 };

				c->gtc.profile = (struct uf_mib_profile){
					.present = 1, .security = 1, .unit = 255, .ani = &sensor, .extended = 1,
					.image = { { "A", 1, 1, 1 }, { "B", 0, 0, 1 } },
				};
				c->gtc.extended_rx = 1;
				if (sensor.power) {
					uf_pm_watch_ani(pm, &c->gtc.profile, air.clock);
					pm->ani.settings.rx_low = 60;
					pm->ani.settings.arc = pm->ani.settings.interval = 1;
					uf_pm_watch_ani(pm, &c->gtc.profile, air.clock);
					assert(pm->ani.timing == !(age & 1) && !!pm->ani.alarms == (age & 1));
					assert(uf_pm_alarms(pm, air.clock, audit, record, 1) == 2);
					assert(uf_be16(record) == (age & 1));
				}
				assert(uf_ani_test(&sensor, &pm->ani, air.clock, values) == 1U + !!sensor.power);
				assert(!receive_events(c) && air.held && !c->gtc.operational &&
				       !c->online && c->stream.generation == 1 && !c->omcc.active && !c->fabric.owned);
				assert(!chip.cam[1][1].used && !chip.cam[1][127].used && !data_ready(c));
				assert(uf_rxtx_popup_wait(c, 100000));
				assert(!uf_rxtx_popup_wait(c, UF_TO2_US * 1000ULL));
				chip.word[UF_DS_STATUS / 4] = 0;
				air.queue[0][0] = age & 1 ? 0xff0c : 0x2a0c;
				air.tail = 1;
				if (age & 1) {
					assert(!receive_events(c) && c->state.phase == UF_RANGING);
					assert(!c->gtc.operational && !data_ready(c) && !chip.cam[1][127].used);
					air.queue[1][0] = 0x2a04;
					air.tail++;
					air.events = BIT(9) | BIT(10);
				}
				assert(!receive_events(c) && c->gtc.operational && c->omcc.active &&
				       c->gtc.revision == 5 && c->gtc.mib.sync == 7 && air.resumes == releases + 1 + (age & 1));
				assert(!c->gtc.extended_rx && c->gtc.profile.extended);
				/* A short O6 interrupts even the temperature-only profile.
				 * Live observations and frozen alarm reads are independent. */
				assert(!uf_ani_test(&sensor, &pm->ani, air.clock, values));
				sensor.stamp_ns = air.clock;
				assert(uf_ani_test(&sensor, &pm->ani, air.clock, values) == 1 && values[12] == 12);
				if (sensor.power) {
					assert(pm->ani.power_ns > power.stamp_ns && !pm->ani.timing);
					assert(pm->ani.settings.arc && pm->ani.settings.rx_low == 60);
					uf_pm_watch_ani(pm, &c->gtc.profile, air.clock);
					assert(!pm->ani.timing && !!pm->ani.alarms == (age & 1));
					power.rx_mdbm = -20000;
					power.stamp_ns = air.clock;
					uf_pm_watch_ani(pm, &c->gtc.profile, air.clock);
					assert(!pm->ani.alarms && pm->ani.timing && pm->ani.clear_ns == air.clock);
					audit[2] = 0x4c;
					assert(uf_pm_alarms(pm, air.clock, audit, record, 1) == (age & 1 ? 32U : 0U));
					if (age & 1)
						assert(uf_be16(record) == 263 && record[4] == 0x80);
				}
				c->gtc.profile = original;
				assert(c->queues.awaiting_rx && !data_ready(c) && c->gtc.path_format == 10);
				assert(!!uf_port_stated(&c->gtc.oam.ports, 1724) == !!policy);
				assert(!!uf_port_encrypted(&c->gtc.oam.ports, 1724) == (policy == 2));
				assert(uf_path_ready(&c->gtc.assignments, 42, &c->gtc.path) &&
				       uf_vlan_permitted(&c->gtc.path.grant, 600));
				if (!policy && age < 14) {
					policy = age < 12 ? 1 : 2;
					popup_mode(c, policy == 2);
				}
				c->online = ++c->stream.generation;
				assert(!data_ready(c));
				c->stream.revision = c->gtc.revision;
				assert(data_ready(c) == confirmed);
				if (confirmed) {
					popup_port(c, true, true);
					assert(c->installed.generation == 2 && c->installed.revision == c->gtc.revision);
					assert(c->installed.encryption == UF_ENCRYPTION_UNKNOWN);
					assert(!!(chip.word[0x701400 / 4 + 1] & UF_TRAFFIC_DECRYPT) == (policy == 2));
					assert(chip.cam[1][1].id == 1724 && chip.cam[1][127].id == 0x1ab);
				}
				assert(c->queues.awaiting_rx);
				c->queues.epoch--;
				assert(!data_ready(c));
				c->queues.epoch++;
				c->queues.failure = -EIO;
				assert(!data_ready(c));
				c->queues.failure = 0;
				c->stream.revision = c->queues.rx_revision = ++c->gtc.revision;
				assert(!data_ready(c));
				c->queues.awaiting_rx = false;
				assert(data_ready(c));
			} else {
				assert(receive_events(c) < 0 && c->io.last_trip == UF_TRIP_SIGNAL &&
				       air.resumes == releases);
				chip.word[UF_DS_STATUS / 4] = 0;
			}
			c->net.pon->id = c->online = c->stream.generation = 0;
			c->queues = (struct uf_omcc_queues){};
			c->omcc.active = c->fabric.owned = false;
			c->revised = NULL;
			continue;
		}
		if (i == 8 || i == 9) {
			/* Both directed and broadcast POPUP predate the loss. */
			air.queue[0][0] = 0x2a0c;
			air.queue[1][0] = 0xff0c;
			air.stale_popup = air.tail = 2;
			air.clock += 70 * NSEC_PER_MSEC;
			if (i == 9) {
				chip.word[UF_DS_STATUS / 4] = 0;
				air.loss_latched = air.events = 1;
			}
			assert(!receive_events(c) && c->state.phase == UF_POPUP && air.held);
			air.loss_latched = 0;
			assert(c->gtc.expires - air.clock <= 30 * NSEC_PER_MSEC);
			chip.word[UF_DS_STATUS / 4] = 0;
			assert(!receive_events(c) && !air.stale_popup && c->gtc.popup_fresh &&
			       air.held && air.resumes == releases && !c->gtc.operational);
			air.queue[2][0] = 0x2a0c;
			air.tail++;
			assert(!receive_events(c) && !air.held && c->gtc.operational &&
			       c->io.recheck_frame && air.resumes == releases + 1);
			continue;
		}
		if (i == 7) {
			air.clock += 101 * NSEC_PER_MSEC;
			assert(receive_events(c) < 0 && c->io.last_trip == UF_TRIP_SIGNAL &&
			       air.resumes == releases);
			chip.word[UF_DS_STATUS / 4] = 0;
			continue;
		}
		assert(!receive_events(c) && c->state.phase == UF_POPUP && air.held);
		end = c->gtc.expires;
		assert(end && !c->gtc.operational && !c->state.requested);
		assert(!receive_events(c) && c->gtc.expires == end);
		chip.word[UF_DS_STATUS / 4] = UF_DS_LOM;
		assert(!receive_events(c) && c->gtc.expires == end && air.held);
		chip.word[UF_DS_STATUS / 4] = 0;
		/* Neither light alone nor a foreign POPUP restores O5. */
		air.queue[0][0] = 0x2b0c;
		air.tail = 1;
		assert(!receive_events(c) && c->state.phase == UF_POPUP && air.held);
		assert(c->gtc.expires == end && air.resumes == releases);
		if (i == 0) {
			air.clock = end;
			assert(receive_events(c) == -ETIMEDOUT && air.held &&
			       c->io.last_trip == UF_TRIP_SIGNAL && c->io.trip_phase == UF_POPUP &&
			       !c->io.to1_expired);
			continue;
		}
		if (i >= 210) {
			/* Directed POPUP keeps TO2. Broadcast starts TO1 even though
			 * both paths are still recovering when they propose O5. */
			bool broadcast = i == 211;

			air.queue[1][0] = broadcast ? 0xff0c : 0x2a0c;
			air.tail++;
			if (broadcast) {
				assert(!receive_events(c) && c->state.phase == UF_RANGING);
				releases++;
				assert(c->gtc.expires > end && air.resumes == releases);
				air.queue[2][0] = 0x2a04;
				air.tail++;
				air.events = BIT(9) | BIT(10);
			}
			c->io.line.hold = expire_o5;
			assert(receive_events(c) == -ETIMEDOUT && air.held && air.resumes == releases);
			assert(!c->gtc.operational && !c->io.activations && c->io.trips == 1);
			assert(c->io.last_trip == (broadcast ? UF_TRIP_ACTIVATION : UF_TRIP_SIGNAL));
			assert(c->io.trip_phase == (broadcast ? UF_OPERATION : UF_POPUP));
			assert(c->io.to1_expired == broadcast);
			continue;
		}
		air.queue[1][0] = i == 2 ? 0xff0c : i == 3 ? 0x2a05 : 0x2a0c;
		air.tail++;
		if (i == 4)
			chip.word[UF_UPSTREAM_ID / 4] ^= 256;
		if (i == 5)
			chip.word[UF_US_STATUS / 4] = 0x80;
		if (i == 6)
			chip.word[0x705000 / 4] = BIT(8);
		if (i >= 3) {
			assert(receive_events(c) < 0 && air.held && air.resumes == releases &&
			       !c->gtc.operational);
			chip.word[UF_US_STATUS / 4] = 0xa0;
			chip.word[0x705000 / 4] = 0;
			continue;
		}
		assert(!receive_events(c));
		if (i == 2) {
			assert(c->state.phase == UF_RANGING && !c->gtc.operational);
			assert(c->gtc.expires > end && !c->state.eqd_bits && !c->state.requested);
			/* Ranging time without a new ranging grant must be ignored. */
			air.queue[2][0] = air.queue[3][0] = 0x2a04;
			air.tail++;
			assert(!receive_events(c) && c->state.phase == UF_RANGING);
			air.tail++;
			air.events = BIT(9) | BIT(10);
			assert(!receive_events(c));
		}
		assert(!c->gtc.expires && c->gtc.operational && !air.held && !c->io.recovering);
		assert(c->state.phase == UF_OPERATION && air.resumes == releases + i);
	}
	puts("O6: directed, broadcast and fresh ranging, TO2, foreign ID, deactivation, stale ID, queue and alarm");
	puts("O6: 200 loss ages with OMCC configured, 100 restorations and 100 expired windows");
	puts("O6: 100 restored ANI alarm policies required a fresh power sample");
	puts("O6: 100 additional temperature-only restorations required a fresh tracking sample");
}

void fuzz_optics(unsigned int rounds)
{
	static struct uf_controller c;
	static struct net_device dev;
	unsigned int n, i, orders = 0, limits = 0, silent = 0, lit = 0, idle = 0;

	state = 0x51f15eed;
	memset(&c, 0, sizeof(c));
	memset(&chip, 0, sizeof(chip));
	chip.word[UF_MODEL / 4] = UF_9607C_A;
	chip.word[UF_VERSION / 4] = UF_GTC_V1;
	chip.word[UF_SDS0 / 4] = UF_MODE_GPON;
	chip.word[UF_RESET / 4] = UF_RST_DONE;
	chip.word[UF_DS_CONFIG / 4] = 0x600;
	chip.word[UF_DS_PLOAM / 4] = 0x700;
	chip.word[UF_US_PLOAM / 4] = 3;
	chip.word[UF_US_STATUS / 4] = 0xa0;
	c.map = &chip;
	c.net.conduit = c.net.pon = &dev;
	c.omcc.ops.tcont_slot = 8;
	c.omcc.ops.sid = 127;
	c.drain = uf_ctl_drain;
	c.gtc.ctx = &c;
	c.gtc.automatic = 1;
	c.gtc.read = gtc_read;
	c.gtc.now = gtc_now;
	c.gtc.dequeue = uf_ctl_dequeue;
	c.gtc.prepare = uf_rxtx_prepare;
	c.gtc.configure = gtc_assign;
	c.gtc.keys = (struct uf_key_ops){ gtc_key, gtc_load, gtc_arm, gtc_reply };
	c.gtc.oam_ops = (struct uf_oam_ops){ gtc_decrypt, gtc_watch, gtc_reply };
	frame_loss(&c);
	new_serial(&c);
	popup_recovery(&c);
	frame_between_checks(&c);
	burst_batch(&c);
	state = 0x51f15eed;
	session(&c, false);
	for (n = 0; n < rounds; n++) {
		unsigned int before, held, phase, word, bits, pops = air.pops, damaged;
		int err, pass = 0;

		if (!rnd(3000))
			session(&c, false);
		before = air.holds + air.resumes + air.delays;
		held = air.held;
		phase = air.onu.phase;
		damaged = air.head == air.tail && !rnd(3);
		air.frame = (air.frame + 1 + rnd(300)) & UF_FRAME_MASK;
		chip.word[UF_SUPERFRAME / 4] = air.frame;
		for (i = 1 + rnd(6); i; i--) {
			unsigned char m[12];
			unsigned int j;

			forge(&air.onu, air.frame, m);
			/* Only what this ONU must ignore: another ONU-ID or type. */
			if (damaged) {
				m[0] = rnd(2) ? 254 : (air.onu.id + 1 + rnd(200)) % 254;
				if (m[0] == air.onu.id)
					m[1] = 0x40 | rnd(64);
			}
			for (j = 0; j < 6; j++)
				air.queue[air.tail % 64][j] = m[2 * j] << 8 | m[2 * j + 1];
			air.tail++;
		}
		air.events = BIT(10) | (rnd(2) ? BIT(8) : 0) | (rnd(2) ? BIT(9) : 0);
		air.took = 0;
		/* dispatch_gtc() */
		do {
			err = receive_events(&c);
		} while (!err && c.io.backlog && ++pass < EVENT_PASSES);
		if (damaged && air.head == air.tail) {
			/* Not one bit of light, and no end of the session either. */
			assert(!err && !c.gtc.fault && air.pops > pops);
			assert(before == air.holds + air.resumes + air.delays && held == air.held);
			assert(phase == air.onu.phase && c.state.phase == phase);
			idle++;
		}
		if (err) {
			/* Only an order to stop or an unrepresentable delay or burst. */
			assert(!c.gtc.fault && air.took);
			assert(air.impossible ? err == -ERANGE :
			       err == -EPROTO && (air.message == 5 || air.message == 6));
			limits += air.impossible;
			orders += !air.impossible;
			assert(air.impossible || c.io.last_trip == (air.message == 5 ? UF_TRIP_DEACTIVATED :
								    UF_TRIP_DISABLED));
			silent += c.io.olt_disabled;
			assert(c.io.olt_disabled == (air.onu.phase == UF_STOP));
			session(&c, c.io.olt_disabled);
			continue;
		}
		if (air.head != air.tail)
			c.io.backlog = true;
		assert(c.state.phase == air.onu.phase && c.state.id == air.onu.id);
		assert((chip.word[UF_STATE / 4] & 0xff0f) == (air.onu.id << 8 | air.onu.phase));
		if (air.onu.phase < UF_SERIAL || air.onu.phase > UF_OPERATION) {
			assert(air.held && c.io.hold_required && !c.gtc.operational);
			continue;
		}
		assert(!air.held && !c.io.hold_required && c.gtc.operational == (air.onu.phase == UF_OPERATION));
		bits = (air.onu.phase == UF_OPERATION ? air.onu.eqd : air.onu.delay * 256) + 37120;
		word = chip.word[UF_EQ_DELAY / 4];
		assert((word >> 24) * 155520 + (word & 0xffffff) == bits);
		if (air.onu.phase >= UF_RANGING) {
			assert(chip.cam[0][8].used && chip.cam[0][8].id == air.onu.id);
			lit += air.onu.phase == UF_OPERATION;
		}
	}
	assert(orders > 50 && limits > 50 && silent > 10 && lit > rounds / 20 && idle > rounds / 20 &&
	       air.delays > 20 && air.replies > 100);
	printf("Fuzz laser: %u holds and %u releases, all ordered. %u rounds of foreign messages without one, %u orders to stop, %u unrepresentable timings\n",
	       air.holds, air.resumes, idle, orders, limits);
}

static struct { u32 word[4096]; unsigned int fail; } fabric;

static int lost_vlan(void)
{
	return fabric.fail && !--fabric.fail ? -EIO : 0;
}

/* VID 0 always has the CPU. Others follow the LAN members of the test. */
static u32 lan_word(u16 vid)
{
	if (!vid)
		return BIT(9) | 3 | (BIT(9) | 3) << 11;
	return vid % 3 ? 0 : 1 | BIT(9) | 1 << 11 | BIT(25);
}

static int vlan_get(void *ctx, u16 vid, u32 *word, u32 *lan)
{
	int err = lost_vlan();

	(void)ctx;
	if (err)
		return err;
	*word = fabric.word[vid];
	if (lan)
		*lan = lan_word(vid);
	return 0;
}

static int vlan_put(void *ctx, u16 vid, u32 word)
{
	int err = lost_vlan();

	(void)ctx;
	if (!err || rnd(2))
		fabric.word[vid] = word;
	return err;
}

/* No VID outside `v` has the PON port, and all others keep the LAN's word. */
static void check_vlans(const struct uf_service_vlans *v, bool all)
{
	unsigned int vid, i;

	for (vid = 0; vid < 4096; vid++) {
		bool may = v && !vid && v->native == 1;

		for (i = 0; v && vid && i < v->count; i++)
			may |= v->vid[i] == vid;
		if (!may || (all && !(fabric.word[vid] & BIT(5))))
			assert(!may && fabric.word[vid] == lan_word(vid));
	}
}

void fuzz_tables(unsigned int rounds)
{
	static struct regmap map, before;
	static struct uf_vlan_bank bank;
	unsigned int n, i, live = 0, faults = 0, installs = 0, grants = 0, refused = 0, blocked = 0;

	state = 0x7ab1e5;
	memset(&map, 0, sizeof(map));
	for (i = 0; i < 4096; i++)
		fabric.word[i] = lan_word(i);
	map.word[0x13008 / 4] = 1;
	map.word[0x13004 / 4] = BIT(5);
	map.word[0x2a014 / 4] = map.word[0x2a024 / 4] = 1;
	bank = (struct uf_vlan_bank){ .map = &map, .read = vlan_get, .write = vlan_put };
	assert(!uf_vlan_preflight(&bank));
	for (n = 0; n < rounds; n++) {
		unsigned int alloc = rnd(8) ? 256 + rnd(3840) : rnd(5000), gem = rnd(8) ? rnd(4096) : rnd(70000);
		unsigned int slot = rnd(8) ? rnd(32) : rnd(200), sid = rnd(8) ? rnd(128) : rnd(300);
		struct uf_table_lease lease = { .map = &map, .tcont_slot = slot, .traffic = rnd(8) ? 2 : rnd(32),
						.planned = !rnd(3) };
		struct uf_pon_service s = { .epoch = 1, .revision = 1, .generation = n + 1, .onu_id = 42,
					    .alloc = alloc, .gem = gem, .rx_sid = sid, .tx_sid = rnd(130) };
		unsigned int kept = lease.planned || alloc == 42, k, sane;
		int err, again;

		if (rnd(3) && slot < 32) {
			/* An assignment by PLOAM, then the CAM as the OLT left it. */
			map.fail = 0;
			err = uf_tables_alloc(&map, slot, alloc);
			assert((!err) == (alloc < 4095));
			assert(err || (map.cam[0][slot].used && map.cam[0][slot].id == alloc));
			if (!err && !rnd(3))
				assert(!uf_tables_unalloc(&map, slot) && !map.cam[0][slot].used);
		}
		if (!rnd(2) && sid < 128)
			map.cam[1][sid].used = false;
		memcpy(&before.cam, &map.cam, sizeof(before.cam));
		sane = alloc < 4096 && (alloc >= 256 || alloc == 42) && gem < 4096 && sid < 128 && s.tx_sid < 128 &&
		       slot < 32 && ((lease.traffic & ~16U) == 2 || lease.traffic == 3 || lease.traffic == 19 ||
				     ((lease.traffic & ~16U) == 4 && alloc == 42 && sid == s.tx_sid));
		if (sane) {
			sane = !map.cam[1][sid].used;
			sane &= kept ? map.cam[0][slot].used && map.cam[0][slot].id == alloc : !map.cam[0][slot].used;
		}
		map.fail = rnd(3) ? 0 : 1 + rnd(40);
		faults += !!map.fail;
		err = uf_tables_install(&lease, &s);
		assert(sane || err);
		assert(!sane || !err || !map.fail);
		for (i = 0; i < 2; i++)
			for (k = 0; k < (i ? 128U : 32U); k++)
				if (!sane || k != (i ? sid : slot))
					assert(!memcmp(&before.cam[i][k], &map.cam[i][k], sizeof(map.cam[i][k])));
		map.fail = 0;
		if (!err) {
			installs++;
			assert(map.cam[1][sid].used && map.cam[1][sid].id == gem && map.cam[0][slot].used &&
			       map.cam[0][slot].id == alloc);
			assert((map.word[0x701400 / 4 + sid] & 31) == lease.traffic &&
			       (map.word[0x706400 / 4 + s.tx_sid] & 0xfff) == gem);
			assert(uf_tables_install(&lease, &s) < 0);
			/* Another port or allocation is never taken for this one. */
			s.gem ^= 1U << rnd(12);
			assert(uf_tables_remove(&lease, &s) < 0 && map.cam[1][sid].used);
			s.gem = gem;
			assert(!uf_tables_remove(&lease, &s) && !map.cam[1][sid].used && map.cam[0][slot].used == kept);
		}

		/* The VLANs of the same service. */
		for (i = rnd(20), k = 0; i--; ) {
			k += rnd(12) ? 1 + rnd(rnd(8) ? 20 : 4000) : 0;
			if (s.vlans.count < UF_SERVICE_VIDS)
				s.vlans.vid[s.vlans.count] = k;
			s.vlans.count++;
		}
		s.vlans.native = rnd(8) ? rnd(2) : rnd(4);
		sane = s.vlans.native < 2 && s.vlans.count <= 17 && (s.vlans.native || s.vlans.count);
		for (i = 0; sane && i < s.vlans.count; i++)
			sane = s.vlans.vid[i] > (i ? s.vlans.vid[i - 1] : 0) && s.vlans.vid[i] < 4084;
		assert(uf_vlans_valid(&s.vlans) == (int)sane);
		fabric.fail = rnd(3) ? 0 : 1 + rnd(120);
		err = uf_vlan_install(&bank, &s);
		assert(sane || err == -EINVAL);
		assert(!sane || !err || !fabric.fail);
		if (rnd(4))
			fabric.fail = 0;
		refused += !!err;
		if (!err) {
			grants++;
			if (!rnd(8))
				check_vlans(&s.vlans, true);
			live = s.vlans.count ? s.vlans.vid[0] : 0;
			assert(uf_vlan_permitted(&s.vlans, live));
			again = uf_vlan_install(&bank, &s);
			assert(again == -EBUSY);
			s.generation++;
			assert(uf_vlan_verify(&bank, &s) == -ESTALE && uf_vlan_remove(&bank, &s) == -ESTALE);
			s.generation--;
			err = uf_vlan_remove(&bank, &s);
		}
		fabric.fail = 0;
		if (bank.blocked) {
			/* Uncertain rows. Nothing opens again before a restart. */
			assert(err && uf_vlan_install(&bank, &s) == -EBUSY && uf_vlan_preflight(&bank) == -EBUSY);
			check_vlans(&s.vlans, false);
			for (i = 0; i < 4096; i++)
				fabric.word[i] = lan_word(i);
			bank.blocked = false;
			blocked++;
		} else if (!rnd(8)) {
			check_vlans(NULL, false);
		}
		assert(!bank.generation);
	}
	/* The clear before a new session leaves nothing of the old one. */
	air.held = 1;
	assert(!uf_tables_clear(&map, seen_blocked, NULL));
	for (i = 0; i < 128; i++)
		assert(!map.cam[1][i].used && !map.cam[0][i].used);
	assert(installs > rounds / 20 && faults > rounds / 4 && grants > rounds / 4 && refused > rounds / 20 && blocked > 100);
	printf("Fuzz tables: %u services and %u VLAN grants installed and removed, %u bus faults, %u blocked banks\n",
	       installs, grants, faults, blocked);
}
