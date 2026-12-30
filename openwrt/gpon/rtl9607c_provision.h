/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_PROVISION_H
#define UF_RTL9607C_PROVISION_H

#include "rtl9607c_plan.h"
#include "rtl9607c_offers.h"
#include "rtl9607c_rx2.h"
#include "rtl9607c_data_feedback.h"

/* Optional. Turns what the OLT provisions into offers, within the plan of
 * the board owner. The owner fills the first group, keeps the structure
 * alive through detach and passes its callbacks on, since those receive
 * only the controller. Everything here runs under RTNL. */
struct uf_provision {
	struct uf_controller *c;
	struct uf_rx2 *rx2;
	const struct uf_mib_profile *inventory;
	struct uf_data_plan plan;
	/* Only with a qualified reader can the controller confirm the
	 * effective port policy. Otherwise the state remains unknown. */
	bool reader;
	unsigned int settle_ms;		/* quiet time after a revision */
	unsigned int retry_ms, retries;	/* new generations per round */

	/* Private from here on. */
	struct delayed_work work;
	struct uf_plan_allocs allocs;
	struct uf_queue_stage stage;
	u64 epoch, seen_epoch;
	u32 seen_revision, tries, refused;
	int last;
	struct uf_offers offers;	/* scratch space for a message */
	/* One warning per GEM Port-ID and kind in each session. */
	u32 broadcast[UF_PORT_LIMIT / 32], lost[UF_PORT_LIMIT / 32];
	bool ready, armed, pinned, warned;
};

int uf_provision_init(struct uf_provision *p);
/* The single closed row for uf_rx2_attach_queues(). It names no real
 * connection. The first offer replaces it. */
void uf_provision_row(const struct uf_provision *p, unsigned int tcont,
		      struct uf_queue_route *route, struct uf_qmap_pair *pair);
/* For apply(), revised(), claim(), drop() and the queue stage. */
int uf_provision_apply(struct uf_provision *p, unsigned long long epoch, const struct uf_change *ch);
void uf_provision_revised(struct uf_provision *p);
int uf_provision_claim(struct uf_provision *p, const struct uf_pon_service *s);
int uf_provision_drop(struct uf_provision *p, const struct uf_pon_service *s);
int uf_provision_stage(struct uf_provision *p, struct uf_queue_stage *out);
/* After detach. Leaves no work behind. */
void uf_provision_stop(struct uf_provision *p);

#endif
