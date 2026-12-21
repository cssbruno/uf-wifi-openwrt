/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_CONTROLLER_H
#define UF_RTL9607C_CONTROLLER_H

#include "rtl9607c_channel.h"
#include "rtl9607c_data.h"
#include <linux/device.h>
#include <linux/workqueue.h>

struct uf_controller;

/* Supplied by the exclusive board/PHY owner, never from userspace. The
 * MAC handles bandwidth maps, random delay, FEC and burst timing. Only
 * the board owner knows the calibrated optical timing and the IRQ route.
 * qualify() must verify the interlocks, including independent clock lock.
 * hold() inhibits output and prepares calibrated overhead, equalization
 * and the default allocation. Keep the hold until resume() confirms
 * the MAC owns timing again. halt() must work even on bus errors.
 */
enum uf_tx_order { UF_TX_UNVERIFIED, UF_TX_MSB_FIRST, UF_TX_LSB_FIRST };
struct uf_optics {
	unsigned int irq;
	enum uf_tx_order order;
	int (*qualify)(struct uf_controller *);
	int (*hold)(struct uf_controller *, const struct uf_activation *,
		    const struct uf_activation *);
	int (*resume)(struct uf_controller *);
	void (*halt)(struct uf_controller *);
};

struct uf_rxtx {
	struct uf_optics line;
	struct delayed_work timer;
	unsigned long long epoch;
	unsigned int consumed;
	bool requested, running, owns_masks, staged, routed;
};

/* The board reserves a dedicated bidirectional management SID and
 * the implicit T-CONT for the entire session. gate(false) drains the
 * management rings. halt() must also fence DMA and quarantine slots
 * on an uncertain transaction. submit() must copy the complete reply
 * before returning and recheck the epoch while posting its descriptor.
 */
struct uf_omcc_ops {
	unsigned int sid, tcont_slot;
	int (*gate)(struct uf_controller *, bool);
	int (*submit)(struct uf_controller *, unsigned long long, unsigned int,
		      unsigned int, const struct uf_omci_frame *);
};

struct uf_omcc {
	struct uf_omcc_ops ops;
	struct uf_pon_service service;
	bool active;
};

/* The scheduler owns physical sync and burst timing. It must have
 * exclusive control of the queues before attaching and must disable
 * its interrupt source and drain callbacks before leaving. Its opaque
 * callback context is the controller, with the switch map in c->map.
 */
struct uf_scheduler {
	unsigned int tcont;
	/* Mutually exclusive with the software prepare/submit path. */
	const struct uf_optics *optics;
	const struct uf_omcc_ops *management;
	struct uf_registration_ops registration;
	unsigned long long (*now)(void *);
	int (*prepare)(void *, unsigned long long, const struct uf_auto_sn *);
	int (*submit)(void *, const struct uf_grant_window *, const struct uf_ploam_words *,
		      unsigned int, unsigned int);
	/* Apply the assignment only. The controller owns the ACK queue. */
	int (*apply)(void *, unsigned long long, const struct uf_change *);
	int (*map_path)(void *, unsigned long long, unsigned int, const struct uf_path *);
	int (*reserve)(void *, const struct uf_pon_service *, struct uf_table_lease *);
	int (*publish)(void *, const struct uf_pon_service *);
	int (*quiesce)(void *, const struct uf_pon_service *);
	void (*release)(void *, const struct uf_pon_service *, bool);
};

/* A stream allocation is a result of scheduling, not a second source
 * of ONU-ID, GEM port, allocation, serial or lower network device.
 */
struct uf_stream {
	unsigned long long epoch;
	unsigned int revision, generation, rx_sid, tx_sid;
};

struct uf_controller {
	struct regmap *map;
	struct uf_pon_provider net;
	struct uf_activation state;
	struct uf_channel gtc;
	struct uf_stream stream;
	struct uf_rxtx io;
	struct uf_omcc omcc;
	unsigned int switch_irq, link_tests;
	struct device_attribute irq_attr;
	struct attribute *irq_attrs[2];
	struct attribute_group irq_group;
	int (*apply)(void *, unsigned long long, const struct uf_change *);
	unsigned int online;
	bool dequeue_low;
	/* Operations for an exclusive in-kernel scheduler. Only expire()
	 * can be called from hard IRQ. All others run under RTNL.
	 */
	int (*attach)(struct uf_controller *, struct net_device *, const struct uf_scheduler *);
	int (*start)(struct uf_controller *, unsigned long long);
	void (*detach)(struct uf_controller *);
	int (*offer)(struct uf_controller *, const struct uf_stream *);
	void (*expire)(struct uf_controller *, unsigned int);
	int (*drain)(struct uf_controller *, unsigned int);
	/* A reassembled baseline SDU, after the DMA owner has validated
	 * its hardware descriptor. Reject a stale epoch, revision or SID.
	 * Automatic mode returns the reply only through its queue owner.
	 */
	int (*receive_omcc)(struct uf_controller *, unsigned long long, unsigned int,
			    unsigned int, unsigned int, const unsigned char *, size_t);
	/* Explicit scheduler only. */
	int (*omci)(struct uf_controller *, unsigned long long, unsigned int,
		    unsigned int, const unsigned char *, size_t, struct uf_omci_frame *);
};

int rtl9607c_controller_register(struct device *, struct regmap *, struct uf_controller **);
int uf_irq_bind(struct device *, struct uf_controller *);
int uf_irq_idle(struct uf_controller *);
int uf_irq_route(struct uf_controller *, bool);
int uf_irq_pending(struct uf_controller *);
int uf_irq_ack(struct uf_controller *);
int uf_rxtx_start(struct uf_controller *, unsigned long long);
void uf_rxtx_stop(struct uf_controller *);
int uf_rxtx_prepare(void *, unsigned long long, const struct uf_auto_sn *);
int uf_rxtx_check(struct uf_controller *);
int uf_rxtx_word(struct uf_controller *, unsigned int, unsigned int);

#endif
