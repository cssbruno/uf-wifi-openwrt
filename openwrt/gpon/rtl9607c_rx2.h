/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_RX2_H
#define UF_RTL9607C_RX2_H

#include <linux/platform_device.h>
#include "rtl9607c_rx_gate.h"
#include "rtl9607c_gmac_irq.h"
#include "rtl9607c_gmac_rx.h"
#include "rtl9607c_omcc_gate.h"
#include "rtl9607c_data_feedback.h"
#include "rtl9607c_gem.h"

struct uf_status_claim;
struct uf_rx2_data;

/* Optional exclusive data path. All callbacks run under RTNL with the
 * controller as context. claim stages a masked reservation. Only -EAGAIN
 * promises contention without effects. drop relinquishes that reservation
 * after confirmed restoration or an abort before the first mapping write.
 * The owner keeps the hardware and callbacks valid through detach. */
struct uf_rx2_profile {
	enum uf_qmap_policy policy;
	struct net_device *lower;
	struct regmap *map;
	const struct uf_qmap_pair *pairs;
	unsigned int count;
	int (*claim)(void *, const struct uf_pon_service *);
	int (*drop)(void *, const struct uf_pon_service *);
	/* Exactly one source for queue staging and actual engine state. */
	int (*observe)(void *, struct uf_queue_sample *);
	const struct uf_data_feedback *data_feedback;
	struct uf_qmap_drain drain;
	int (*receive)(void *, bool);
	int (*gem)(void *, struct uf_encryption_sample *, u64 *);
	u64 interval_ns;
};

/* One binding per exclusive RX2 reservation. The GMAC owns the shared
 * IRQ, the poller and the DMA allocations. Pin their lifetime under
 * RTNL from bind until unbind, before the conduit is stopped. The gate
 * and profile must be private to this binding and immutable after bind. */
struct uf_rx2 {
	const struct uf_rx2 *self;
	struct uf_controller *owner;
	struct net_device *lower;
	struct uf_gmac_tx_port *port;
	struct uf_gmac_tx_ring *tx_ring;
	spinlock_t *tx_lock;
	struct uf_omcc_tx_gate tx;
	struct uf_omcc_sid upstream;
	struct uf_tx_feedback tx_feedback;
	unsigned int feedback_sid;
	int (*sense_tx)(struct uf_controller *, unsigned int *, unsigned int *);
	struct uf_rx2_data *data;
	struct uf_rx_storage storage;
	struct device *dma;
	struct regmap *map;
	struct uf_rx_gate *gate;
	const struct uf_ring2 *ring;
	const struct uf_ring2 *original_ring;
	struct uf_ring2 reserved_ring;
	struct uf_rx_feedback feedback;
	struct uf_rx_source *source;
	unsigned int irq, pending;
	struct uf_gmac_irq_ref registration;
	struct irq_data *irq_data;
	/* Successful controller operations, serialized by RTNL. */
	u32 readbacks, fences;
	u64 retired_irq_epoch;
};

/* The first successful preparation pins both board methods until
 * unbind. The optical halt callback must inhibit TX independently
 * before calling uf_rx2_halt(), including on an aborted start. */
struct uf_rx2_service {
	unsigned int sid, tcont_slot, rx_reason;
	unsigned int completion_timeout_ms, rx_timeout_ms;
	struct uf_omcc_tx_control tx;
	/* Choose one command source and one independent observer. */
	const struct uf_omcc_sid *upstream;
	const struct uf_tx_feedback *tx_feedback;
};

/* The GMAC selects the addresses. Only the intended geometry and protocol
 * capability come from the qualified profile. No implicit defaults. */
struct uf_rx2_format {
	u32 count, stride, shift;
	bool extended;
};

int uf_rx2_acquire(struct uf_rx2 *b, struct uf_controller *c, struct net_device *lower,
		   struct uf_rx_gate *gate, const struct uf_rx_irq_route *route,
		   const struct uf_rx2_format *format);
int uf_rx2_bind(struct uf_rx2 *b, struct uf_controller *c, struct net_device *lower,
		struct uf_rx_gate *gate, const struct uf_rx_irq_route *route);
int uf_rx2_management(struct uf_rx2 *b, struct uf_controller *c,
		      const struct uf_rx2_service *service, struct uf_omcc_ops *out);
int uf_rx2_attach(struct uf_rx2 *b, struct uf_status_claim *status, struct uf_controller *c,
		  const struct uf_rx2_service *service, const struct uf_scheduler *scheduler);
int uf_rx2_attach_queues(struct uf_rx2 *b, struct uf_status_claim *status, struct uf_controller *c,
			 const struct uf_rx2_service *service, const struct uf_scheduler *scheduler,
			 const struct uf_rx2_profile *profile);
/* Owner only, under RTNL. Sample a published reservation without
 * returning any cached policy, register contents or key material. */
int uf_rx2_measure_gem(struct uf_rx2 *b, struct uf_controller *c, struct uf_gem_measurement *out);
int uf_rx2_unbind(struct uf_rx2 *b, struct uf_controller *c);
int uf_rx2_pending(struct uf_rx2 *b, struct uf_controller *c);
int uf_rx2_mask(struct uf_rx2 *b, struct uf_controller *c, bool mask);
int uf_rx2_ack(struct uf_rx2 *b, struct uf_controller *c);
int uf_rx2_state(struct uf_rx2 *b, struct uf_controller *c, struct uf_rx_state *out);
int uf_rx2_publish(struct uf_rx2 *b, struct uf_controller *c,
		   const struct uf_rx_layout *layout);
int uf_rx2_readback(struct uf_rx2 *b, struct uf_controller *c, struct uf_rx_layout *out);
int uf_rx2_gate(struct uf_rx2 *b, struct uf_controller *c, bool open);
int uf_rx2_halt(struct uf_rx2 *b, struct uf_controller *c);
int uf_rx2_fenced(struct uf_rx2 *b, struct uf_controller *c);
int uf_rx2_retire_irq(struct uf_rx2 *b, struct uf_controller *c, u64 epoch);
bool uf_rx2_bound(struct uf_rx2 *b, struct uf_controller *c);

#endif
