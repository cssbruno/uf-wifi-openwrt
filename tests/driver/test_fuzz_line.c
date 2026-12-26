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

struct uf_controller {
	struct regmap *map;
	struct { struct net_device *conduit, *pon; int (*begin)(struct net_device *, struct uf_onu_serial *); } net;
	struct uf_activation state;
	struct uf_channel gtc;
	struct uf_rxtx io;
	struct { bool active; struct { unsigned int tcont_slot; } ops; } omcc;
	int (*drain)(struct uf_controller *, unsigned int);
	bool dequeue_low;
};

static struct {
	struct onu onu;
	unsigned int queue[64][6], head, tail, events, granted, frame;
	unsigned int took, message, impossible, pops;	/* the last message */
	unsigned int held, holds, resumes, delays, replies;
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
	air.took = onu_takes(&air.onu, m, air.granted, air.frame, 0, &want);
	if (air.onu.phase != phase)
		air.granted = 0;
	delay = air.onu.phase == UF_OPERATION ? air.onu.eqd : air.onu.delay * 256U;
	air.impossible = air.took && (m[1] == 1 || m[1] == 4) && delay + 37120ULL >= 8 * 155520ULL;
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
		assert(air.took && (air.held || (reg == UF_EQ_DELAY && air.message == 4)));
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
static int uf_omcc_health(struct uf_controller *c) { return c->omcc.active ? -EIO : 0; }
static void uf_ctl_retire_stale(struct uf_controller *c) { assert(!c->omcc.active); }
bool uf_supervision_at(struct uf_controller *c, u64 now);
bool uf_supervision_current(struct uf_controller *c);
int uf_guard_trip(struct uf_controller *c, enum uf_trip reason, int err);
int uf_optics_supply(void *ctx);
int uf_rxtx_check(struct uf_controller *c);
int uf_rxtx_word(struct uf_controller *c, unsigned int offset, unsigned int word);
int uf_rxtx_prepare(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn);
/* What a periodic pass does besides comparing the frame counter. */
static int dispatch_gtc(struct uf_controller *c, bool periodic) { return c && periodic ? 0 : -EIO; }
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
	assert(c->io.running && air.took && (air.message == 1 || air.message == 3 || air.message == 4 ||
					     air.message == 20));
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
			/* Only an order to stop or a delay no ONU can keep. */
			assert(!c.gtc.fault && air.took);
			assert(air.impossible || air.message == 5 || air.message == 6);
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
	printf("Fuzz laser: %u holds and %u releases, all ordered. %u rounds of foreign messages without one, %u orders to stop, %u impossible delays\n",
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
