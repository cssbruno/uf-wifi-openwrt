/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RECEIVER_H
#define UF_RTL9607C_RECEIVER_H

#include "rtl9607c_gpon.h"

struct uf_controller;

/* Samples from the PHY owner. Use independent feedback, never the
 * switch registers, a software phase, or the requested GPIO values.
 * Each field is mandatory and exactly 0 or 1. No SMBus on this path. */
struct uf_receiver_feedback {
	unsigned int reference, locked, signal, alarm_clear, inhibited;
};

/* Pin this measured board profile for the attachment. los_online holds
 * the expected optical and CDR raw levels, enable, polarity and filter
 * bits during normal reception. It cannot be learned at startup. */
struct uf_receiver_profile {
	unsigned int qualified, los_online;
	/* Raw inputs that this board does not use. Never an enable, polarity
	 * or filter bit. */
	unsigned int los_ignored;
	struct uf_tx_settings tx;
	unsigned long long interval_ns;
	void *ctx;
	int (*sense)(void *, struct uf_receiver_feedback *);
};

int uf_receiver_qualify(struct uf_controller *c, const struct uf_receiver_profile *profile);

#endif
