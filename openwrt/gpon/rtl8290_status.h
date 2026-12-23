/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL8290_STATUS_H
#define UF_RTL8290_STATUS_H

#ifdef __KERNEL__
#include <linux/property.h>
#include "rtl9607c_controller.h"
#endif

/* No implicit board profile. The owner verifies the component revision,
 * wiring, pin ownership and non-destructive byte reads before reserving. */
enum uf_status_policy {
	UF_STATUS_UNKNOWN,
	UF_STATUS_RTL8290_I2C0,
};

struct uf_status_profile {
	enum uf_status_policy policy;
	struct fwnode_handle *channel;
	unsigned int address, reference_hz, bus_hz;
};

/* The pinned rtl9607_i2c_config_clock() uses integer division and writes
 * a ten-bit divider. Reject rounding up the bus rate or wrapping the field.
 * A valid calculation is not a measurement of the physical clock. */
static inline bool uf_status_timing(const struct uf_status_profile *p)
{
	return p && p->policy == UF_STATUS_RTL8290_I2C0 && p->address == 0x55 &&
	       p->bus_hz && p->reference_hz >= p->bus_hz &&
	       !(p->reference_hz % p->bus_hz) && p->reference_hz / p->bus_hz <= 1024;
}

#ifdef __KERNEL__
/* Serialize against adapter removal and competing operations on this
 * object. Reserve and release in process context outside RTNL. Bind,
 * attach, controller detach and unbind in that order under RTNL. */
struct uf_status_claim {
	const struct uf_status_claim *self;
	struct uf_status_profile profile;
	struct device *parent;
	struct i2c_adapter *bus;
	struct i2c_client *client;
	struct uf_controller *owner;
	struct uf_eu_target *target;
};

int uf_status_reserve(struct uf_status_claim *s, struct device *parent,
		      const struct uf_status_profile *profile);
int uf_status_bind(struct uf_status_claim *s, struct uf_controller *c, struct uf_eu_target *t);
int uf_status_attach(struct uf_status_claim *s, struct uf_controller *c,
		     struct net_device *lower, const struct uf_scheduler *ops);
int uf_status_unbind(struct uf_status_claim *s, struct uf_controller *c);
int uf_status_release(struct uf_status_claim *s);
#endif
#endif
