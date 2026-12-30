/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_CONTROLLER_H
#define UF_RTL9607C_CONTROLLER_H

#include "rtl9607c_channel.h"
#include "rtl9607c_data.h"
#include "rtl8290_profile.h"
#include <linux/atomic.h>
#include <linux/bitmap.h>
#include <linux/device.h>
#include <linux/hrtimer.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>

struct uf_controller;
struct uf_gmac_omcc_rx;
struct uf_omcc_poller;

/* Supplied by the exclusive board/PHY owner, never from userspace. The
 * MAC handles bandwidth maps, random delay, FEC and burst timing. Only
 * the board owner knows the calibrated optical timing and the IRQ route.
 * qualify() must verify the interlocks, including independent clock lock.
 * hold() inhibits output and prepares calibrated overhead, equalization
 * and the default allocation. Enter O2 inhibited. The first hold()
 * prepares O3 with that same inhibit still asserted. Keep the hold until
 * resume() confirms the MAC owns timing again. halt() must work even on
 * bus errors and discard staged state, including before the first start.
 * It runs after closing admission and stopping IRQ dispatch, before the
 * NAPI drain. Inhibit immediately. Do not reuse or release DMA storage.
 */
enum uf_tx_order { UF_TX_UNVERIFIED, UF_TX_MSB_FIRST, UF_TX_LSB_FIRST };
struct uf_optics {
	/* Copied at attach. Serialize I2C removal against the attachment and
	 * keep callbacks alive until detach. inhibited() and powered() must
	 * work with the SMBus segment locked and without a bus transaction. */
	const struct uf_eu_target *calibration;
	unsigned int irq;
	/* Owner-specified limit from the supply request through IRQ setup.
	 * Includes the time between attach and start. No inferred default. */
	unsigned int startup_timeout_ms;
	/* No board defaults. Measure the minimum quiet interval from the
	 * first confirmed supply feedback. Bound removal through final
	 * feedback, including the initial halt and IRQ admission cutoff. */
	unsigned int settle_us, shutdown_timeout_us;
	/* Maximum interval between successful, complete supervision passes. */
	unsigned int supervision_timeout_ms;
	enum uf_tx_order order;
	/* The owner identifies the revision and verifies the independent
	 * inhibit before attach. The supply is separate from burst enable.
	 * power() waits for the transition. powered() must use separate, fast
	 * feedback without a bus transaction, including on the IRQ path.
	 * prepare_lane() completes a guarded, bounded MAC reset under hold. */
	int (*power)(struct uf_controller *, bool);
	int (*powered)(struct uf_controller *, bool);
	int (*prepare_lane)(struct uf_controller *);
	int (*qualify)(struct uf_controller *);
	int (*hold)(struct uf_controller *, const struct uf_activation *,
		    const struct uf_activation *);
	int (*resume)(struct uf_controller *);
	void (*halt)(struct uf_controller *);
	/* Optional. Only asserts the inhibit, from any sleepable context and
	 * without RTNL, once the supervision limit has expired. It must not
	 * sleep, read back or change driver state. halt() still follows. */
	void (*cut)(void *);
	void *cut_ctx;
};

enum uf_trip {
	UF_TRIP_NONE, UF_TRIP_TIMEOUT, UF_TRIP_SUPPLY, UF_TRIP_INHIBIT,
	UF_TRIP_PROFILE, UF_TRIP_LANE, UF_TRIP_QUALIFY, UF_TRIP_SIGNAL,
	UF_TRIP_FRAME, UF_TRIP_ISOLATION, UF_TRIP_DMA, UF_TRIP_OMCC,
	UF_TRIP_DATA, UF_TRIP_SHUTDOWN, UF_TRIP_ACTIVATION, UF_TRIP_IRQ,
	UF_TRIP_WATCHDOG, UF_TRIP_BURST, UF_TRIP_DEACTIVATED, UF_TRIP_DISABLED,
};

struct uf_rxtx {
	struct uf_optics line;
	struct uf_eu_target monitor;
	struct delayed_work timer;
	unsigned long long epoch;
	u64 start_deadline_ns;
	atomic64_t supervision_end_ns;
	enum uf_trip last_trip;
	unsigned int trip_phase, trips;
	/* First management DMA failure, printed only after optical shutdown. */
	const char *dma_stage, *dma_step;
	int dma_error;
	u32 activations, to1_expired, polled, irq_faults;
	bool recovering; /* O6, or O4 reached through broadcast POPUP */
	bool recheck_frame; /* Require a fresh periodic pass after O6. */
	bool trip_latched, watching;
	unsigned int consumed;
	unsigned int sample_frame, last_frame;
	bool requested, running, owns_masks, staged, routed, hold_required, power_fault;
	bool backlog; /* The receive queue can still hold messages. */
	bool jumped; /* The OLT's frame counter went back at the last sample. */
	u32 glitches; /* alarms that were over before anyone could look */
	u64 light_ns; /* the last pass that found the line in order */
	/* Disable_Serial_Number outlives the session and the attachment. Until
	 * the OLT lifts it, a start only listens and nothing may transmit. */
	bool olt_disabled;
};

/* A pass runs every 50 ms or half the limit, plus up to two ticks. What
 * is left of the window must still cover a complete queue drain. The time
 * of a pass and the wait for RTNL come on top, so this is only a minimum. */
static inline bool uf_supervision_fits(unsigned int limit_ms, unsigned int drain_us)
{
	u64 pass = min(50U, limit_ms / 2) + jiffies_to_msecs(2);

	return limit_ms > pass && (limit_ms - pass) * USEC_PER_MSEC > drain_us;
}

/* The board reserves a dedicated bidirectional management SID and
 * the implicit T-CONT for the entire session. gate(false) drains the
 * management stream. Both gate(false) and halt() must stop RX DMA.
 * The controller drains NAPI and retires only a confirmed idle ring. It
 * arms RX and reserves UF_OMCC_DEPTH replies on the conduit before the
 * ACK. Only gate(true) may open the stream. After inhibition the controller
 * revokes the TX binding without recycling outstanding DMA mappings.
 */
struct uf_omcc_packet {
	u64 epoch, cookie, deadline_ns;
	unsigned int revision, sid, gem;
	struct uf_omci_frame frame;
	struct uf_omci_effect effect;
	u8 *long_wire; /* owned RX copy only when larger than frame.bytes */
};

struct uf_omcc_stats {
	u32 rx, tx, stalled, stale, recovered, expired;
};

/* CPU-side copies only. Hardware must never DMA into these slots.
 * lock protects both rings against IRQ completions. Only RTNL holders
 * may allocate cookies, submit frames or change the route.
 */
struct uf_omcc_queues {
	spinlock_t lock;
	struct uf_omcc_stats stats;
	DECLARE_BITMAP(stale, UF_OMCC_MAX_RX);
	DECLARE_BITMAP(preopen, UF_OMCC_MAX_RX);
	u32 rx_revision, prior_revision;
	u32 prior_tci[3]; /* Baseline low, high and extended at the last revision change. */
	u64 rx_timeout_ns, held_deadline_ns;
	int failure;
	struct delayed_work drain;
	bool accepting;
	/* Only NAPI may confirm the first fresh management frame.
	 * The empty upstream queue can be armed while replies stay blocked. */
	bool awaiting_rx, inband_active;
	/* Highest RX check reached on each ring in this binding. No frame contents. */
	u32 inband_check, inband_reported;
	u32 rx2_check, rx2_reported;
	u64 epoch;
	unsigned int sid, gem, reason;
	unsigned int rx_head, rx_count, tx_head, tx_count;
	u64 last_cookie, notice_done;
	struct uf_omcc_packet rx[UF_OMCC_DEPTH], tx[UF_OMCC_DEPTH];
};

struct uf_rx_layout {
	u32 base, count, stride, shift;
};

/* Immutable attachment to the GMAC's two coherent allocations. The
 * CPU mappings and payload DMA base are never sent to the scheduler. */
struct uf_rx_storage {
	struct uf_gmac_omcc_rx *ring;
	struct uf_gmac_rx_desc *desc;
	u8 *data;
	u32 buffers;
	struct uf_rx_layout layout;
};

/* Dedicated management RX only. The gate requires admission and a
 * matching hardware readback mode. It does not prove packet delivery. */
struct uf_rx_state {
	u32 gate_open, irq_masked;
};

struct uf_omcc_ops {
	unsigned int sid, tcont_slot, completion_timeout_ms, rx_timeout_ms, rx_reason;
	unsigned int rx_count, rx_stride, rx_shift;
	/* Dedicated management source only. All four callbacks run under
	 * the GMAC slot lock with local IRQs off. Never sleep or re-enter.
	 * pending returns 0, 1 or a negative error. mask verifies the new
	 * state. ack clears only the sampled management completion latch. */
	int (*rx_pending)(struct uf_controller *);
	int (*rx_mask)(struct uf_controller *, bool);
	int (*rx_ack)(struct uf_controller *);
	/* Non-destructive. Never infer these bits from the last command. */
	int (*rx_state)(struct uf_controller *, struct uf_rx_state *);
	/* Only supply the verified conduit after qualifying its TX format. */
	struct net_device *tx_dev;
	int (*gate)(struct uf_controller *, bool);
	/* Program the queue before its first use after a GMAC start. Each
	 * non-destructive readback must check the base, size, CPU number and
	 * thresholds, also during live service. Two consecutive samples must
	 * match the attachment under RTNL. */
	int (*rx_publish)(struct uf_controller *, const struct uf_rx_layout *);
	int (*rx_readback)(struct uf_controller *, struct uf_rx_layout *);
	/* Verify interrupt masked and poller synchronized. The ring may keep
	 * receiving into its own memory. Failure retains the binding. */
	int (*rx_fenced)(struct uf_controller *);
};

struct uf_omcc {
	struct uf_omcc_ops ops;
	struct uf_gmac_omcc_rx *rx;
	struct uf_rx_storage storage;
	struct uf_omcc_poller *poller;
	struct uf_pon_service service;
	unsigned int traffic; /* Stream type now in the table, with the AES bit. */
	bool active;
};

/* Reports for the OLT, one per interval it asked for. RTNL. */
struct uf_error_report {
	struct hrtimer timer;
	struct delayed_work work;
	bool armed;
	unsigned int ack_head, ack_pending;
	struct uf_ploam_words ack[UF_BER_BACKLOG];
	unsigned long long epoch;
	u64 period_ns, next_ns, ack_due_ns;
	u32 carried;
};

/* The scheduler owns physical sync and burst timing. It must have
 * exclusive control of the queues before attaching and must disable
 * its interrupt source and drain callbacks before leaving. Its opaque
 * callback context is the controller, with the switch map in c->map.
 */
struct uf_scheduler {
	unsigned int tcont;
	/* Immutable, owned by the scheduler through detach. */
	const struct uf_queue_route *routes;
	unsigned int route_count;
	/* All four state indicators are required, including while live.
	 * Never synthesize idle from a gate bit or a successful command. */
	int (*read_queues)(void *, struct uf_queue_sample *);
	/* Board owner supplies a bound for posting through CPU reclaim. */
	unsigned int data_timeout_ms;
	/* Mutually exclusive with the software prepare/submit path. */
	const struct uf_optics *optics;
	const struct uf_omcc_ops *management;
	const struct uf_mib_profile *inventory;
	struct uf_registration_ops registration;
	/* The owner has qualified the downstream key engine of this revision.
	 * Without it a Request_Key gets no answer. */
	bool key_exchange;
	unsigned long long (*now)(void *);
	int (*prepare)(void *, unsigned long long, const struct uf_auto_sn *);
	int (*submit)(void *, const struct uf_grant_window *, const struct uf_ploam_words *,
		      unsigned int, unsigned int);
	/* Apply the assignment only. The controller owns the ACK queue. */
	int (*apply)(void *, unsigned long long, const struct uf_change *);
	int (*map_path)(void *, unsigned long long, unsigned int, const struct uf_path *);
	/* Optional. An older service has closed, or the MIB changed while
	 * the selected service stayed live. Only a new revision or epoch
	 * needs a new offer. Never offer here, before the OMCI reply. */
	void (*revised)(void *);
	int (*reserve)(void *, const struct uf_pon_service *, struct uf_table_lease *);
	/* Non-destructive, independent, current reading for the reserved data
	 * path, both gated and live. Without it only UNKNOWN is admissible. */
	int (*read_encryption)(void *, struct uf_encryption_sample *);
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
	/* A claim for this generation only. Known states require matching
	 * engine readback before and after publication and while live. */
	enum uf_encryption encryption;
	struct uf_service_vlans vlans;
};

struct uf_controller {
	const struct uf_europa *factory; /* Private, uncalibrated, no TX authority. */
	struct regmap *map;
	struct uf_pon_provider net;
	struct uf_activation state;
	struct uf_channel gtc;
	struct uf_stream stream;
	const struct uf_queue_route *routes;
	unsigned int route_count;
	struct uf_queue_layout queues_bound;
	struct delayed_work restore;
	struct uf_error_report errors;
	unsigned int retry_generation, retry_count;
	struct uf_rxtx io;
	struct uf_omcc omcc;
	struct uf_switch_path fabric;
	struct uf_omcc_queues queues;
	unsigned int switch_irq, link_tests;
	struct device_attribute irq_attr;
	struct attribute *irq_attrs[2];
	struct attribute_group irq_group;
	int (*apply)(void *, unsigned long long, const struct uf_change *);
	void (*revised)(void *);
	unsigned int online;
	bool dequeue_low;
	/* Operations for an exclusive in-kernel scheduler. Only expire(),
	 * poll_omcc(), enqueue_omcc() and complete_omcc() are IRQ safe. The remaining
	 * callbacks run under RTNL.
	 */
	int (*attach)(struct uf_controller *, struct net_device *, const struct uf_scheduler *);
	int (*start)(struct uf_controller *, unsigned long long);
	void (*detach)(struct uf_controller *);
	/* -EINPROGRESS means a bounded retry of this generation is pending. */
	int (*offer)(struct uf_controller *, const struct uf_stream *);
	void (*expire)(struct uf_controller *, unsigned int);
	int (*drain)(struct uf_controller *, unsigned int);
	/* NAPI may enqueue RX and report ordered TX completions. */
	int (*poll_omcc)(struct uf_controller *, unsigned int, unsigned int *);
	int (*enqueue_omcc)(struct uf_controller *, u64, unsigned int, const struct uf_gmac_rx *,
			    unsigned int, const u8 *, size_t);
	int (*drain_omcc)(struct uf_controller *);
	int (*complete_omcc)(struct uf_controller *, u64, bool);
	/* A reassembled management SDU, after the DMA owner has validated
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
/* NAPI enqueues a validated completion and schedules a bounded RTNL
 * worker. TX completions are in posting order and restart a stalled RX.
 */
int uf_omcc_enqueue(struct uf_controller *, u64, unsigned int, const struct uf_gmac_rx *,
		    unsigned int, const u8 *, size_t);
int uf_omcc_drain_one(struct uf_controller *);
int uf_omcc_complete(struct uf_controller *, u64, bool);
void uf_omcc_flush(struct uf_controller *);
int uf_omcc_start_irq(struct uf_controller *);
void uf_omcc_rx_ready(struct uf_controller *);
int uf_omcc_mask_irq(struct uf_controller *);
void uf_omcc_drain_irq(struct uf_controller *);
int uf_omcc_retire_rx(struct uf_controller *);
bool uf_rx_storage_matches(const struct uf_rx_storage *, const struct uf_gmac_omcc_rx *);
bool uf_omcc_rx_bound(const struct uf_controller *);
int uf_omcc_confirm_rx(struct uf_controller *);
int uf_omcc_arm_rx(struct uf_controller *);
int uf_omcc_health(struct uf_controller *);
int uf_omcc_tx_health(struct uf_controller *);
int uf_check_paths(struct uf_controller *, bool);
int uf_ctl_begin(struct uf_controller *, unsigned long long);
void uf_ctl_clear_session(struct uf_controller *);
int uf_ctl_popup_pause(struct uf_controller *);
int uf_ctl_popup_restore(struct uf_controller *);
int uf_irq_bind(struct device *, struct uf_controller *);
int uf_irq_idle(struct uf_controller *);
int uf_irq_route(struct uf_controller *, bool);
int uf_irq_pending(struct uf_controller *);
int uf_irq_ack(struct uf_controller *);
int uf_optics_recheck(struct uf_controller *);
bool uf_supervision_current(struct uf_controller *);
bool uf_supervision_at(struct uf_controller *, u64 now); /* boot-time sample */
bool uf_rtnl_poll(struct uf_controller *, const bool *wanted);
int uf_guard_trip(struct uf_controller *, enum uf_trip, int);
int uf_optics_supply(void *);
void uf_optics_watch(struct uf_controller *);
int uf_optics_settle(struct uf_controller *);
void uf_optics_shutdown(struct uf_controller *, u64 started_ns);
int uf_rxtx_start(struct uf_controller *, unsigned long long);
void uf_rxtx_stop(struct uf_controller *);
int uf_rxtx_prepare(void *, unsigned long long, const struct uf_auto_sn *);
int uf_rxtx_check(struct uf_controller *);
bool uf_rxtx_popup_wait(struct uf_controller *, u64 poll_ns);
int uf_rxtx_word(struct uf_controller *, unsigned int, unsigned int);

/* The optical profile of this unit, read again from both flash copies. */
int uf_ctl_profile(struct uf_europa *out);

#endif
