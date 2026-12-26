/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_SESSION_H
#define UF_RTL9607C_SESSION_H

#include "rtl9607c_controller.h"

/* Causes that belong to everyday operation: no light, a disturbed message, an
 * order of the OLT. The owner lists those that start again after a short wait.
 * Any other cause, such as a burst alarm or a laser chip that does not answer,
 * waits longer. An unconfirmed shutdown bars every restart. After an order to
 * be silent the line starts again only to listen for the end of that order. */
#define UF_SESSION_CAUSES	(BIT(UF_TRIP_TIMEOUT) | BIT(UF_TRIP_SIGNAL) | \
				 BIT(UF_TRIP_FRAME) | BIT(UF_TRIP_OMCC) | \
				 BIT(UF_TRIP_ACTIVATION) | BIT(UF_TRIP_WATCHDOG) | \
				 BIT(UF_TRIP_DEACTIVATED) | BIT(UF_TRIP_DISABLED) | \
				 BIT(UF_TRIP_DATA))

/* Every member is the owner's. None has a default. */
struct uf_session_policy {
	u32 retry;		/* BIT(enum uf_trip), within UF_SESSION_CAUSES */
	u32 lock_ms;		/* from power-up to start(), for the receiver */
	u32 first_ms, max_ms;	/* the wait doubles from the first to the last */
	u32 rest_first_ms, rest_max_ms;	/* the same, for any other cause */
	u32 stable_ms;		/* in O5, before the count starts again */
	u32 limit;		/* restarts in a row */
};

enum uf_session_phase { UF_S_IDLE, UF_S_WAIT, UF_S_ATTACHED, UF_S_RUN };

/* Optional owner of the order "keep this line up". Nothing starts by
 * itself: not at probe, not when the conduit opens and not after the
 * order has ended. While it holds, no one else attaches the controller. */
struct uf_session {
	struct uf_controller *c;
	/* Normally uf_board_attach() with the arguments the owner stored. */
	int (*attach)(struct uf_session *);
	struct uf_session_policy cfg;
	/* Private from here on, serialized by RTNL. */
	struct delayed_work work;
	enum uf_session_phase phase;
	u64 epoch, since_ns;
	u32 attempts, trips;
	u32 faults;		/* of the attempts, those with any other cause */
	int last;		/* why the order ended, zero if withdrawn */
	enum uf_trip cause;	/* of the last attempt that failed, or none */
	bool wanted;
};

/* The owner fills c, attach and cfg first. */
int uf_session_init(struct uf_session *);
/* RTNL. Withdrawing also detaches, and leaves no work behind. */
int uf_session_order(struct uf_session *, bool up);

#endif
