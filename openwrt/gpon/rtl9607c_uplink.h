/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_UPLINK_H
#define UF_RTL9607C_UPLINK_H

#include "rtl9607c_board.h"
#include "rtl9607c_lane.h"
#include "rtl9607c_ponip.h"
#include "rtl9607c_provision.h"
#include "rtl9607c_receiver.h"
#include "rtl9607c_session.h"
#include "rtl9607c_ufwifi.h"

/* One owner of the whole fiber line of the UF-WIFI: pins, supply, RTL8290,
 * lane, MAC, OMCI stream, data path, provisioning and session.
 *
 * It supplies every callback that the pieces ask for. What remains in the
 * configuration describes the board. rtl9607c_fiber.c fills it with the
 * values of the factory driver. Nothing has a default here:
 * uf_uplink_open() names each missing group and touches no pin.
 *
 * The transmit block (GPIO 2) is lifted in one place, uf_uplink_resume().
 * The controller calls it after the state of the MAC and the independent
 * feedback were both confirmed. Every other path ends with it asserted. */
#define UF_UPLINK_PHASES (UF_MAC_CONFIRMED - UF_WAIT_MODE)

/* The laser driver as a device. All hooks run in process context under RTNL
 * and may use its bus. */
struct uf_uplink_optics {
	void *ctx;
	/* Transmitter and receiver up, in the mode for registration. The
	 * block and a silent burst signal stay in place throughout. */
	int (*start)(void *ctx);
	/* O5 was reached: the mode for normal traffic. */
	int (*settled)(void *ctx);
	/* About once per second: corrections for temperature. */
	int (*track)(void *ctx);
	/* Again off and reset, with both laser pins already off. The witness
	 * decides afterwards. */
	int (*stop)(void *ctx);
};

struct uf_uplink_config {
	struct device *dev;		/* the switch: names the pins, parents the I2C master */
	struct regmap *lane;		/* uncached, for the lane and the MAC reset */
	struct uf_ufwifi_measured measured;
	struct uf_status_profile status;
	const struct uf_cal_map *calibration;
	struct uf_trx_config trx;
	/* All four with a witness in `measured`, otherwise none. */
	struct uf_uplink_optics optics;
	/* The four times and the bit order only. No callback. */
	struct uf_optics line;
	/* tx is filled in here. sense() also answers for reference and lock
	 * during the reset of the lane. */
	struct uf_receiver_profile receiver;
	/* From the start of the lane: one limit per reset phase, then the
	 * limit for the first downstream frames. */
	u32 lane_ms[UF_UPLINK_PHASES], frames_ms;
	/* RX2 reservation in the GMAC. */
	struct net_device *lower;
	struct uf_rx_gate *gate;
	const struct uf_rx_irq_route *route;
	struct uf_rx2_format format;
	struct uf_rx2_service management;
	/* policy, drain and the optional encryption reader only. */
	struct uf_rx2_profile queues;
	u64 stage_interval_ns;
	/* tcont, data_timeout_ms, inventory, registration, key_exchange and
	 * map_path only. */
	struct uf_scheduler scheduler;
	struct uf_data_plan plan;
	u32 settle_ms, retry_ms, retries;
	struct uf_session_policy session;
	/* Reserved by the caller, who also outlives it. */
	struct uf_ponip *packet;
};

/* Above the bits of enum uf_ufwifi_missing. */
enum uf_uplink_missing {
	UF_UP_NO_CALIBRATION = 32, UF_UP_NO_RECEIVER = 64, UF_UP_NO_ORDER = 128,
	UF_UP_NO_TIMES = 256, UF_UP_NO_QUEUES = 512, UF_UP_NO_DATA = 1023
};

enum uf_uplink_stage {
	UF_UP_CLOSED, UF_UP_CLAIMED, UF_UP_PINS, UF_UP_CHIP, UF_UP_STATUS, UF_UP_SUPPLY,
	UF_UP_CLIENT, UF_UP_RING, UF_UP_BOARD, UF_UP_PLAN, UF_UP_OPEN
};

struct uf_uplink {
	struct uf_controller *c;
	struct uf_uplink_config cfg;
	enum uf_uplink_stage stage;
	struct uf_ufwifi pins;
	struct uf_supply_gpio supply;
	struct uf_eu_target target;
	struct uf_trx trx;
	struct uf_status_claim status;
	struct uf_rx2 rx2;
	struct uf_board board;
	struct uf_provision provision;
	struct uf_session session;
	struct uf_data_feedback feedback;
	struct uf_reset_tx reset;	/* last start of the lane, for diagnosis */
	u32 lifted;			/* confirmed releases of the transmit block */
	u64 tracked_ns;			/* last look at the laser driver */
	unsigned int missed;		/* looks in a row that failed */
	unsigned int odd;		/* receiver settings that read back otherwise */
};

/* Zeroed by the caller, and alive until uf_uplink_close() succeeds. */
unsigned int uf_uplink_missing(const struct uf_uplink_config *cfg);
/* Process context without RTNL. Success leaves the line dark and idle. */
int uf_uplink_open(struct uf_uplink *u, struct uf_controller *c,
		   const struct uf_uplink_config *cfg);
/* RTNL. Up powers the optics and registers with the OLT. Down is final
 * until the next order. */
int uf_uplink_order(struct uf_uplink *u, bool up);
/* Process context without RTNL. After an error everything still held stays
 * held and dark, and the call may be repeated. */
int uf_uplink_close(struct uf_uplink *u);

#endif
