/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_OMCC_GATE_H
#define UF_RTL9607C_OMCC_GATE_H

struct uf_controller;

/* RTNL only, outside both GMAC spinlocks. These operations belong to the
 * dedicated upstream OMCC stream. They must never gate the entire shared
 * GMAC, the LAN, data GEMs, or the transceiver. sense() reads the actual
 * admission and rest state, not a command echo. The optional flush() runs
 * after a confirmed close. It discards what the stream still holds and
 * waits a bounded time. It may run again, and must not repeat a command. */
struct uf_omcc_tx_control {
	int (*set)(struct uf_controller *, bool);
	int (*sense)(struct uf_controller *, unsigned int *, unsigned int *);
	int (*flush)(struct uf_controller *);
};

struct uf_omcc_tx_gate {
	struct uf_omcc_tx_control control;
	bool open, closing;
};

static inline int uf_omcc_tx_sample(const struct uf_omcc_tx_gate *t, struct uf_controller *c,
				    bool expected)
{
	unsigned int open = 2, idle = 2;
	int rc;

	ASSERT_RTNL();
	rc = t->control.sense(c, &open, &idle);
	if (rc)
		return rc < 0 ? rc : -EIO;
	if (open > 1 || idle > 1)
		return -EIO;
	if (expected)
		return open ? 0 : -ENOLINK;
	return open || !idle ? -EBUSY : 0;
}

/* A failed close may have reached the device. Only observe on subsequent
 * calls until there are two consecutive closed and idle samples. Never
 * transform a failed command into a successful configuration change. */
static inline int uf_omcc_tx_close(struct uf_omcc_tx_gate *t, struct uf_controller *c)
{
	int rc = 0, observed;

	ASSERT_RTNL();
	if (!t->closing) {
		t->closing = true;
		rc = t->control.set(c, false);
		if (rc > 0)
			rc = -EIO;
	}
	if (!rc && t->control.flush) {
		observed = t->control.flush(c);
		if (observed)
			return observed < 0 ? observed : -EIO;
	}
	observed = uf_omcc_tx_sample(t, c, false);
	if (!observed)
		observed = uf_omcc_tx_sample(t, c, false);
	if (!observed && !rc) {
		t->open = false;
		t->closing = false;
	}
	return rc ? rc : observed;
}

/* Called only after RX has opened with delivery still masked. An uncertain
 * enable must be countermanded even if its write reported an error. */
static inline int uf_omcc_tx_open(struct uf_omcc_tx_gate *t, struct uf_controller *c)
{
	int rc;

	ASSERT_RTNL();
	if (t->open || t->closing)
		return -EBUSY;
	rc = uf_omcc_tx_sample(t, c, false);
	if (rc)
		return rc;
	t->open = true;
	rc = t->control.set(c, true);
	if (rc > 0)
		rc = -EIO;
	if (!rc)
		rc = uf_omcc_tx_sample(t, c, true);
	if (rc)
		uf_omcc_tx_close(t, c);
	return rc;
}

#endif
