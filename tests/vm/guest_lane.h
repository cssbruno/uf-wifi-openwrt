/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. Never attach a physical bus to this fixture. */
#include <linux/delay.h>
#include "rtl9607c_lane.h"
#define UF_MAC_STARTUP
#include "rtl9607c_mac.h"

static struct regmap *lane_map;
static struct {
	bool supply, locked, prepared;
	unsigned int fault, reset, clock, mode, polls, writes, enables;
	unsigned int timing_fault, on_checks, off_checks;
	u32 mac_reg[48], mac_word[48], mac_used;
	bool key, standby;
	u64 first_on_ns;
	enum uf_phase expire;
	bool expired;
	unsigned int stage, inject, feedback;
	bool fired, sampled;
	enum uf_reset_effect effect;
	enum uf_clock_effect clock_effect;
} lane;

#include "guest_gpio.h"
#include "rtl8290_transceiver.h"

static struct uf_trx guest_trx;

/* Production callbacks of the joined board, only while it is attached. */
static struct {
	unsigned int refused, attached, retained, halts, released;
	int (*power)(struct uf_controller *, bool);
	int (*powered)(struct uf_controller *, bool);
	void (*halt)(struct uf_controller *);
} board_lab;

/* Guest-only boot clock allowances, unrelated to physical timing. */
static const u64 guest_phase_end[] = { 4000, 8000, 15000, 22000, 40000 };

static int guest_power(struct uf_controller *c, bool on)
{
	int err;

	if (c != ctl || (on && !line.held) || ctl->io.running)
		return -EPERM;
	err = board_lab.power ? board_lab.power(c, on) : on ? uf_trx_start(&guest_trx, c->factory, c->io.start_deadline_ns) :
		   uf_trx_stop(&guest_trx);
	if (err)
		return err;
	if (on) {
		lane.on_checks = lane.off_checks = 0;
		lane.first_on_ns = 0;
		lane.enables++;
	}
	if (!on) {
		if (guest_signal.next == SIG_OFF)
			guest_signal_step(SIG_OFF, lane.supply);
		/* Witness the cut while the poller is still attached. Neither
		 * the IRQ nor the queue may accept work during the drain. */
		if (guest_poller.owner == c && guest_poller.napi.dev == gmac &&
		    !guest_poller.enabled && !guest_poller.interrupt && rx_hw.masked &&
		    !c->queues.accepting && !guest_open() && guest_rx->owner == c)
			line.early_stops++;
		lane.prepared = false;
		lane.locked = false;
		if (line.fail_poweroff) {
			line.fail_poweroff = false;
			return -ETIMEDOUT;
		}
	}
	/* The supply changed state but its acknowledgement was lost. */
	return on && lane.fault == 1 ? -EIO : 0;
}

static int guest_powered(struct uf_controller *c, bool on)
{
	if (on && lane.feedback == 4) {
		lane.feedback = 0;
		return -ENOLINK;
	}
	if (!on && c->io.monitor.inhibited)
		lane.off_checks++;
	if (!on && lane.timing_fault == 1) {
		lane.timing_fault = 0;
		line.held = false;
	}
	if (on && ++lane.on_checks == 1)
		lane.first_on_ns = ktime_get_boottime_ns();
	if (on && lane.on_checks == 2 && lane.timing_fault == 2) {
		lane.timing_fault = 0;
		return -ENOLINK;
	}
	if (c != ctl || (on && lane.fault == 2))
		return -EIO;
	return board_lab.powered ? board_lab.powered(c, on) : uf_gpio_powered(&guest_gpio_supply, on);
}

/* The words of the MAC after its reset. */
static u32 *lane_mac(unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < lane.mac_used; i++)
		if (lane.mac_reg[i] == reg)
			return lane.mac_word + i;
	if (WARN_ON(i == ARRAY_SIZE(lane.mac_reg)))
		return lane.mac_word;
	lane.mac_reg[lane.mac_used++] = reg;
	lane.mac_word[i] = reg == UF_STATE ? (UF_UNASSIGNED << 8) | UF_INITIAL :
			   reg == UF_DIG18 || reg == UF_FORCE_BEN || reg == UF_LOS ? 0 : 0xa5a5a5a5;
	return lane.mac_word + i;
}

static int lane_mac_write(unsigned int reg, unsigned int value)
{
	bool locked = reg == UF_MIN_DELAY || reg == 0x705014 || reg == 0x705200;

	if (lane.reset != UF_RST_DONE || lane.standby || (locked && !lane.key))
		return -EPROTO;
	switch (reg) {
	case 0x705018:
		if (value != (lane.key ? 0 : 0xcc19))
			return -EPROTO;
		lane.key = value;
		return 0;
	case UF_DIG00:
		if (value != 0xd20)
			return -EPROTO;
		return 0;
	case UF_STATE:
		if (value != ((UF_UNASSIGNED << 8) | UF_STANDBY) || !(*lane_mac(UF_DIG18) & BIT(12)))
			return -EPROTO;
		lane.standby = true;
	}
	*lane_mac(reg) = value;
	return 0;
}

static int lane_read(void *ctx, unsigned int reg, unsigned int *value)
{
	if (!line.held || !lane.supply || !eu.ready)
		return -EPERM;
	switch (reg) {
	case UF_MODEL: *value = UF_9607C_A; break;
	case UF_VERSION: *value = UF_GTC_V1; break;
	case UF_SDS0: *value = lane.mode; break;
	case UF_DIG00: *value = lane.clock; break;
	case UF_RESET: *value = lane.reset; break;
	case UF_DIG02: case UF_DIG03: *value = 0; break;
	case UF_FORCE_BEN: case UF_DIG18: *value = *lane_mac(reg); break;
	case 0x040e54: *value = lane.polls >= 2 ? BIT(13) : 0; break;
	case UF_STATE: case UF_LOS: case UF_SUPERFRAME:
		if (lane.reset != UF_RST_DONE)
			return -EPROTO;
		if (reg == UF_SUPERFRAME)
			lane.sampled = true;
		*value = reg == UF_SUPERFRAME ? 1234 : *lane_mac(reg);
		if (reg == UF_STATE && lane.inject == 8)
			*value = UF_SERIAL;
		break;
	case UF_DS_STATUS: case UF_DS_DELTA: *value = 0; break;
	default:
		if (lane.reset != UF_RST_DONE)
			return -ERANGE;
		*value = *lane_mac(reg);
	}
	return 0;
}

static int lane_write(void *ctx, unsigned int reg, unsigned int value)
{
	if (!line.held || !lane.supply || !lane.locked || !eu.ready || line.gate)
		return -EPERM;
	if (reg == UF_DIG00 && !lane.writes && value == 0xd20)
		lane.clock = value;
	else if (reg == UF_RESET && lane.writes == 1 && value == UF_SOFT_RST)
		lane.reset = value;
	else if (reg == UF_RESET && lane.writes == 2 && !value)
		lane.reset = lane.expire == UF_WAIT_DONE ? 0 : UF_RST_DONE;
	else if (lane.writes == 3)
		return lane_mac_write(reg, value);
	else
		return -EPROTO;
	lane.writes++;
	return lane.fault == 3 + lane.writes ? -EIO : 0;
}

static int guest_lane_init(void)
{
	static const struct regmap_config config = {
		.name = "guest-lane", .reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.max_register = 0xf0293c, .reg_read = lane_read, .reg_write = lane_write,
	};

	lane_map = devm_regmap_init(root, NULL, NULL, &config);
	return PTR_ERR_OR_ZERO(lane_map);
}

static int lane_observe(void *ctx, struct uf_conditions *out, u64 *now)
{
	const struct uf_reset_tx *tx = ctx;

	*out = (struct uf_conditions){
		.model = UF_9607C_A, .version = UF_GTC_V1,
		.isolated = !line.gate && !ctl->fabric.owned,
		.tx_inhibited = line.held, .reference_verified = lane.supply && lane.fault != 3,
		.lane_locked = lane.locked && lane.fault != 7,
	};
	if (lane.expire && tx->flow.phase == lane.expire &&
	    (lane.expire != UF_WAIT_ASSERT || tx->clock_effect == UF_CLOCK_RELEASED)) {
		lane.expired = true;
		msleep(300);
	}
	*now = ktime_get_boottime_ns();
	/* Disturb one fresh observation after each write or the final GTC
	 * sample. For feedback faults the owner's own sample still passes. */
	if (lane.stage && !lane.fired && lane.writes + lane.sampled == lane.stage) {
		lane.fired = true;
		switch (lane.inject) {
		case 1: out->reference_verified = 0; break;
		case 2: out->lane_locked = 0; break;
		case 3: out->isolated = 0; break;
		case 4: case 5: lane.feedback = lane.inject; break;
		case 6: ctl->io.start_deadline_ns = 1; break;
		case 7: *now = 1; break;
		default: return -EPROTO;
		}
	}
	return 0;
}

static int lane_prepare(void *ctx, u64 deadline)
{
	lane.mode = UF_MODE_GPON;
	return 0;
}

static int lane_wait(void *ctx, u64 deadline)
{
	if (++lane.polls == 2)
		lane.locked = true;
	return ktime_get_boottime_ns() < deadline ? 0 : -ETIMEDOUT;
}

static int lane_finish(void *ctx, u64 deadline)
{
	return lane.clock == 0xd20 && lane.writes == 1 ? 0 : -EPROTO;
}

static int guest_prepare_lane(struct uf_controller *c)
{
	struct uf_reset_tx tx = {};
	struct uf_reset_guard guard = {
		.ctx = &tx, .observe = lane_observe, .wait = lane_wait,
	};
	static const struct uf_lane_ops ops = { lane_prepare, lane_wait, lane_finish };
	u64 start = ktime_get_boottime_ns();
	unsigned int i;
	int err;

	BUILD_BUG_ON(sizeof(guard.phase_end) != sizeof(guest_phase_end));
	guard.deadline = start + 50000ULL * NSEC_PER_MSEC;
	for (i = 0; i < ARRAY_SIZE(guest_phase_end); i++) {
		u64 ms = guest_phase_end[i];

		if (lane.expire && UF_WAIT_MODE + i <= lane.expire)
			ms = 250;
		guard.phase_end[i] = start + ms * NSEC_PER_MSEC;
	}
	if (c != ctl || !lane.supply || lane.prepared || !line.held || !eu.ready ||
	    eu.reads != 4 * UF_EU_PARTS || eu.samples != 16 || c->io.running)
		return -EPROTO;
	lane.writes = lane.polls = lane.reset = lane.mac_used = 0;
	lane.key = lane.standby = false;
	lane.expired = lane.fired = lane.sampled = false;
	lane.clock = 0xd30;
	lane.mode = UF_MODE_OFF;
	err = uf_lane_prepare(c, lane_map, &tx, &guard, &ops);
	lane.effect = tx.effect;
	lane.clock_effect = tx.clock_effect;
	if (err)
		return err;
	if (tx.effect != UF_COMPLETION_SEEN || lane.writes != 3 || !lane.sampled || !lane.locked ||
	    !lane.standby || lane.key)
		return -EPROTO;
	/* Model the virtual board clearing its dedicated management CAM
	 * and pending source on a successful, inhibited MAC reset only. */
	if (hw.reserved || hw.published || guest_poller.enabled || !rx_hw.masked)
		return -EPROTO;
	hw.port.present[64] = false;
	hw.alloc.present[0] = false;
	hw.rx[64] = hw.tx[64] = 0;
	rx_hw.status = 0;
	lane.prepared = true;
	if (lane.fault >= 8 && lane.fault < 8 + UF_EU_PARTS)
		eu.bank[lane.fault - 8][0] ^= 1;
	if (lane.fault == 12)
		isolation[2] |= BIT(5);
	if (lane.fault >= 15 && lane.fault <= 19)
		vsw.port_fault = lane.fault - 14;
	if (lane.fault == 20)
		vsw.rows[4095] |= BIT(5);
	if (lane.fault == 21)
		vsw.fail = vsw.calls + 2049;
	if (lane.fault == 23)
		line.polarity = 1;
	return 0;
}
