/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_DRAIN_H
#define UF_RTL9607C_DRAIN_H

#ifdef __KERNEL__
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#endif
#include "rtl9607c_queues.h"

/* How to tell that one upstream stream has stopped. No bit says so. The
 * driver first clears the stream's PON_SIDVALID bit, then combines three
 * facts: the GMAC returned every descriptor of that stream, the drain
 * command of its queue finished, and the stream holds no page.
 *
 * RTNL serializes the callers, because each command register serves all
 * queues. None of these functions sleeps, so a caller can hold the GMAC
 * transmit lock across the reads. The map must not sleep either. */

#define UF_PON_PAGES_POLLS 100U		/* our own limit. Stock waits without one */

static inline int uf_pon_read(struct regmap *map, unsigned int reg, unsigned int *value)
{
	int rc = regmap_read(map, reg, value);

	/* All ones is what a dead bus returns, never a valid state here. */
	return rc ? (rc < 0 ? rc : -EIO) : *value == ~0U ? -EIO : 0;
}

static inline int uf_pon_draining(struct regmap *map)
{
	unsigned int value = ~0U;
	int rc = uf_pon_read(map, UF_PON_DRAIN, &value);

	return rc ?: !!(value & UF_PON_DRAIN_BUSY);
}

/* Discard what one queue still holds. Every stream that feeds it must be
 * invalid already. Issue the command at most once: after a timeout it may
 * still be running, and only uf_pon_draining() may follow. *issued tells
 * the caller which case it is. */
static inline int uf_pon_drain_queue(struct regmap *map, unsigned int queue, bool *issued)
{
	unsigned int i;
	int rc;

	ASSERT_RTNL();
	*issued = false;
	if (queue > 127)
		return -EINVAL;
	rc = uf_pon_draining(map);
	if (rc)
		return rc < 0 ? rc : -EBUSY;
	*issued = true;
	rc = regmap_write(map, UF_PON_DRAIN, uf_pon_drain_command(queue));
	if (rc)
		return rc < 0 ? rc : -EIO;
	for (i = 0; i < UF_PON_DRAIN_POLLS; i++) {
		rc = uf_pon_draining(map);
		if (rc <= 0)
			return rc;
	}
	return -ETIMEDOUT;
}

/* Packet buffer pages that one upstream stream holds. */
static inline int uf_pon_pages(struct regmap *map, unsigned int sid, unsigned int *pages)
{
	unsigned int value, i;
	int rc;

	ASSERT_RTNL();
	if (sid > 127)
		return -EINVAL;
	rc = regmap_write(map, UF_PON_PAGES_CMD, sid | UF_PON_PAGES_READ);
	if (rc)
		return rc < 0 ? rc : -EIO;
	for (i = 0; i < UF_PON_PAGES_POLLS; i++) {
		value = ~0U;
		rc = uf_pon_read(map, UF_PON_PAGES_CMD, &value);
		if (rc)
			return rc;
		if (value & UF_PON_PAGES_BUSY)
			continue;
		value = ~0U;
		rc = uf_pon_read(map, UF_PON_PAGES, &value);
		if (!rc)
			*pages = value & UF_PON_PAGES_MASK;
		return rc;
	}
	return -ETIMEDOUT;
}

/* One closed stream. The caller holds the GMAC transmit lock, so pending
 * cannot change between the reads. Return 1 when it is at rest. */
static inline int uf_pon_idle(struct regmap *map, unsigned int sid, unsigned int pending)
{
	unsigned int pages = ~0U;
	int rc;

	if (pending)
		return 0;
	rc = uf_pon_draining(map);
	if (rc)
		return rc < 0 ? rc : 0;
	rc = uf_pon_pages(map, sid, &pages);
	return rc ?: !pages;
}

#endif
