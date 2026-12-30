/* SPDX-License-Identifier: GPL-2.0-only */
/* The UF-WIFI rev. A as the factory driver describes it. Fills in
 * everything that rtl9607c_uplink.h asks for, and drives the RTL8290 with
 * rtl8290_start.h.
 *
 *   laser chip       europa.ko: reset, profile, start-up, burst modes
 *   line, MAC, OMCC  rtl9607c-gpon.ko and the SoC layer below it
 *   GPIO 2, 4, 30    see rtl9607c_ufwifi.h
 *
 * The factory has no counterpart for the time limits. They are ours, and
 * wide compared with the waits of the factory. Only the service remains
 * open: which VLAN, and a password if the provider uses one. */
#ifndef UF_RTL9607C_FIBER_H
#define UF_RTL9607C_FIBER_H

#include "rtl9607c_uplink.h"
#include "rtl8290_start.h"

#define UF_FIBER_CHIP		0x8290U	/* status registers 0x90 and 0x91 */
#define UF_FIBER_TCONTS		8U
#define UF_FIBER_QUEUES		(8 * UF_FIBER_TCONTS + 2)
#define UF_FIBER_PASSWORD	10U

struct uf_fiber_board {
	struct device *dev;		/* the switch */
	struct net_device *lower;	/* the GMAC of the fiber */
	/* All three may be NULL: the switch's own registers, the enabled I2C
	 * channel below the switch, and a second reading of the flash. */
	struct regmap *lane;
	struct fwnode_handle *channel;
	const struct uf_europa *reference;
	struct uf_ponip *packet;	/* reserved, see rtl9607c_ponip.h */
	/* Optional, supplied together by the board owner through close.
	 * Sample the independent data engine under RTNL with the controller
	 * as context. Leave both zero until the source and bound are known. */
	int (*gem)(void *, struct uf_encryption_sample *, u64 *);
	u64 gem_interval_ns;
	/* Optional, immutable through close. Kept separate from GEM encryption. */
	const struct uf_pm_source *counters;
	/* Optional calibrated line readings. Update the cache under RTNL. */
	const struct uf_ani_source *optics;
};

struct uf_fiber_service {
	unsigned int vid;		/* zero: the OLT states it, or untagged */
	unsigned int priority;		/* 802.1p, where the OLT states none */
	const unsigned char *password;	/* UF_FIBER_PASSWORD bytes, or NULL */
};

/* Zeroed by the caller, and alive until uf_fiber_close() succeeds. */
struct uf_fiber {
	struct uf_uplink line;
	struct uf_ldd chip;
	struct uf_controller *c;
	struct fwnode_handle *channel;
	struct pinctrl *pins;		/* of the bus of the chip */
	const struct uf_europa *reference;
	struct uf_europa *copy;
	unsigned int input, alarms;	/* last UF_LOS and UF_DS_STATUS, for diagnosis */
	struct uf_rx_source source;
	struct uf_ring2 ring;
	struct uf_rx_gate gate;
	struct uf_omcc_sid omcc;
	struct uf_mib_profile mib;
	struct uf_ani_source ani;
	struct uf_queue_profile queue[UF_FIBER_QUEUES];
	unsigned char password[UF_FIBER_PASSWORD];
	bool registered;		/* The owner set a password. */
};

/* Process context without RTNL. Fills cfg, and keeps what it points to in
 * f. Connects the bus of the laser chip to its pins, and touches no other
 * pin. uf_fiber_forget() undoes it. */
int uf_fiber_describe(struct uf_fiber *f, struct uf_controller *c, const struct uf_fiber_board *board,
		      const struct uf_fiber_service *service, struct uf_uplink_config *cfg);
void uf_fiber_forget(struct uf_fiber *f);
/* As uf_uplink_open(), _order() and _close(). Opening leaves the line dark,
 * and only an order lets it transmit. */
int uf_fiber_open(struct uf_fiber *f, struct uf_controller *c, const struct uf_fiber_board *board,
		  const struct uf_fiber_service *service);
int uf_fiber_order(struct uf_fiber *f, bool up);
int uf_fiber_close(struct uf_fiber *f);

#endif
