// SPDX-License-Identifier: GPL-2.0-only
/* Single MAC reset transaction. The kernel build checks this object without
 * linking it into the switch driver. The executable uses a RAM regmap only.
 */
#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/regmap.h>
#else
#include <errno.h>
#include "test_regmap.h"
#endif
#include "reset_writer.h"

static int uf_refresh(struct uf_reset_tx *tx, const struct uf_reset_guard *guard,
		      struct uf_conditions *c)
{
	unsigned long long now = ~0ULL;
	int err;

	*c = (struct uf_conditions){ 0 };
	err = guard->observe(guard->ctx, c, &now);
	if (err)
		return err;
	if (now < tx->last_time)
		return -EIO;
	if (now >= guard->deadline)
		return -ETIMEDOUT;
	tx->last_time = now;
	return uf_conditions_ok(c);
}

static int uf_reset_read(struct uf_reset_tx *tx, const struct uf_reset_guard *guard,
			 struct uf_conditions *c, struct regmap *map,
			 unsigned int *word)
{
	int err = uf_refresh(tx, guard, c);

	if (err)
		return err;
	err = regmap_read(map, UF_RESET, word);
	if (err)
		return err;
	return *word == ~0U ? -EIO : 0;
}

/* Never retry a write or toggle reset as cleanup after a lost interlock.
 * No address, mask, timing or write value is supplied by userspace.
 */
int uf_reset_mac(struct uf_reset_tx *tx, struct regmap *map,
		 const struct uf_reset_guard *guard)
{
	struct uf_conditions c;
	struct uf_flow *f;
	unsigned int word;
	int err;

	if (!tx)
		return -EINVAL;
	f = &tx->flow;
	if (f->phase == UF_STOPPED)
		return f->error ? f->error : -EPROTO;
	if (!map || !guard || !guard->observe || !guard->wait || !guard->deadline)
		return uf_stop(f, -EINVAL);
	if (tx->effect != UF_UNTOUCHED || f->phase != UF_WAIT_ASSERT ||
	    !f->lane_attempts || f->lane_attempts >= UF_LANE_POLLS || f->attempts)
		return uf_stop(f, -EPROTO);

	err = uf_refresh(tx, guard, &c);
	if (err)
		return uf_stop(f, err);
	err = regmap_read(map, UF_MODEL, &word);
	if (err || word != UF_9607C_A)
		return uf_stop(f, err ? err : -ENODEV);
	err = regmap_read(map, UF_VERSION, &word);
	if (err || word != UF_GTC_V1)
		return uf_stop(f, err ? err : -ENODEV);
	err = uf_reset_read(tx, guard, &c, map, &word);
	if (err)
		return uf_stop(f, err);
	if (word & UF_SOFT_RST)
		return uf_stop(f, -EBUSY);
	if (word & UF_RST_DONE)
		return uf_stop(f, -EALREADY);

	err = uf_refresh(tx, guard, &c);
	if (err)
		return uf_stop(f, err);
	tx->effect = UF_ASSERT_UNCERTAIN;
	err = regmap_update_bits(map, UF_RESET, UF_SOFT_RST, UF_SOFT_RST);
	if (err)
		return uf_stop(f, err);
	err = uf_reset_read(tx, guard, &c, map, &word);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_ASSERT_ACK, word);
	if (err)
		return err;
	tx->effect = UF_ASSERT_SEEN;

	err = uf_refresh(tx, guard, &c);
	if (err)
		return uf_stop(f, err);
	tx->effect = UF_RELEASE_UNCERTAIN;
	err = regmap_update_bits(map, UF_RESET, UF_SOFT_RST, 0);
	if (err)
		return uf_stop(f, err);
	err = uf_step(f, &c, UF_RELEASE_ACK, 0);
	if (err)
		return err;

	for (;;) {
		err = uf_reset_read(tx, guard, &c, map, &word);
		if (err)
			return uf_stop(f, err);
		err = uf_refresh(tx, guard, &c);
		if (err)
			return uf_stop(f, err);
		err = uf_step(f, &c, UF_SAMPLE, word);
		if (err)
			return err;
		tx->effect = UF_RELEASE_SEEN;
		if (f->phase == UF_MAC_CONFIRMED) {
			tx->effect = UF_COMPLETION_SEEN;
			return 0;
		}
		err = guard->wait(guard->ctx, guard->deadline);
		if (err)
			return uf_stop(f, err);
	}
}
