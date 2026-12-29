// SPDX-License-Identifier: GPL-2.0-only
/* Optional owner of the PON packet buffer. Only the fiber images link it. */
#include <linux/delay.h>
#include <linux/device.h>
#include <linux/dma-mapping.h>
#include <linux/reset.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_data.h"
#include "rtl9607c_drain.h"
#include "rtl9607c_ponip.h"

#define UF_PONIP_QUEUES	128U
#define UF_PONIP_TCONTS	32U
#define UF_PONIP_ABILITY 6U	/* 1000 Mbit/s, full duplex, link down */

static int uf_ponip_seen(struct uf_ponip *p, unsigned int reg, unsigned int mask, unsigned int value)
{
	unsigned int seen = ~value;
	int err = regmap_read(p->map, reg, &seen);

	if (err)
		return err < 0 ? err : -EIO;
	if ((seen & mask) == value)
		return 0;
	dev_warn(p->dev, "PON setting %06x reads %08x, needs %08x in %08x\n", reg, seen, value, mask);
	return -EIO;
}

static int uf_ponip_field(struct uf_ponip *p, unsigned int reg, unsigned int mask, unsigned int value)
{
	int err = regmap_write_bits(p->map, reg, mask, value);

	return err ? (err < 0 ? err : -EIO) : uf_ponip_seen(p, reg, mask, value);
}

/* The factory never reads its settings back, so a bit that reads otherwise
 * is reported and does not stop the line. What traffic and memory depend
 * on goes through uf_ponip_field() instead. */
static int uf_ponip_note(struct uf_ponip *p, unsigned int reg, unsigned int mask, unsigned int value)
{
	unsigned int seen = value;
	int err = regmap_write_bits(p->map, reg, mask, value);

	if (!err)
		err = regmap_read(p->map, reg, &seen);
	if (err)
		return err < 0 ? err : -EIO;
	if ((seen & mask) != value && !p->odd++)
		dev_warn(p->dev, "PON setting %06x reads %08x, expected %08x in %08x\n",
			 reg, seen, value, mask);
	return 0;
}

static int uf_ponip_fields(struct uf_ponip *p, const struct uf_ponip_word *w, unsigned int count)
{
	int err = 0;

	for (; !err && count--; w++)
		err = uf_ponip_note(p, w->reg, w->mask, w->value);
	return err;
}

/* `words` equal words from reg on. The unused top bits of a packed word
 * are left out of the comparison. */
static int uf_ponip_fill(struct uf_ponip *p, unsigned int reg, unsigned int words,
			 unsigned int value, unsigned int used)
{
	int err = 0;

	for (; !err && words--; reg += 4)
		err = uf_ponip_field(p, reg, used, value);
	return err;
}

static int uf_ponip_repeat(struct uf_ponip *p, unsigned int reg, unsigned int words,
			   unsigned int value, unsigned int used)
{
	int err = 0;

	for (; !err && words--; reg += 4)
		err = uf_ponip_note(p, reg, used, value);
	return err;
}

/* No stream may send before anything else changes. */
static int uf_ponip_silence(struct uf_ponip *p)
{
	return uf_ponip_fill(p, UF_PONIP_VALID, UF_PONIP_QUEUES / 32, 0, ~0U);
}

static int uf_ponip_halt(struct uf_ponip *p)
{
	int err = uf_ponip_field(p, UF_PONIP_UP_IO, 0x30, 0);
	int rc = uf_ponip_field(p, UF_PONIP_DOWN_IO, 0x30, 0);

	err = err ?: rc;
	rc = uf_ponip_field(p, UF_PONIP_UP, 1, 0);
	err = err ?: rc;
	rc = uf_ponip_field(p, UF_PONIP_DOWN, 1, 0);
	return err ?: rc;
}

static int uf_ponip_queues(struct uf_ponip *p)
{
	const unsigned int parked = UF_PON_PARKED_QUEUE * 0x204081U;
	int err = uf_ponip_fields(p, uf_ponip_scheduler, ARRAY_SIZE(uf_ponip_scheduler));

	if (!err)
		err = uf_ponip_fill(p, UF_PONIP_TCONT, 1, 0, ~0U);
	if (!err)
		err = uf_ponip_fill(p, UF_PONIP_MEMBER, UF_PONIP_TCONTS, 0, ~0U);
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_TYPE, UF_PONIP_QUEUES / 32, 0, ~0U);
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_CIR, UF_PONIP_QUEUES, 0, UF_PONIP_MAX_RATE);
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_PIR, UF_PONIP_QUEUES, UF_PONIP_MAX_RATE,
				      UF_PONIP_MAX_RATE);
	/* Three to a word, so the last one holds two. */
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_WEIGHT, 42, 0x100401, GENMASK(29, 0));
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_WEIGHT + 4 * 42, 1, 0x401, GENMASK(19, 0));
	if (!err)
		err = uf_ponip_fill(p, UF_PONIP_SELECT, UF_PONIP_QUEUES / 4, parked, GENMASK(27, 0));
	if (!err)
		err = uf_ponip_field(p, UF_PONIP_SELECT + UF_OMCC_SID / 4 * 4, GENMASK(27, 21),
				     (32 * (UF_OMCC_TCONT / 8) + UF_OMCC_LOCAL) << 21);
	if (!err)
		err = uf_ponip_field(p, UF_PONIP_OMCI, UF_MAX_SID, UF_OMCC_SID);
	return err;
}

static int uf_ponip_buffers(struct uf_ponip *p)
{
	int err = uf_ponip_fill(p, UF_PONIP_UP_DMA, 1, p->up_dma, ~0U);

	if (!err)
		err = uf_ponip_fill(p, UF_PONIP_DOWN_DMA, 1, p->down_dma, ~0U);
	if (!err)
		err = uf_ponip_fields(p, uf_ponip_sizes, ARRAY_SIZE(uf_ponip_sizes));
	if (!err)
		err = uf_ponip_repeat(p, UF_PONIP_LEVEL, UF_PONIP_QUEUES, UF_PONIP_LEVELS, 0x1fff1fff);
	if (!err)
		err = uf_ponip_fields(p, uf_ponip_modes, ARRAY_SIZE(uf_ponip_modes));
	if (!err)
		err = uf_ponip_field(p, UF_PONIP_UP, 1, 1);
	if (!err)
		err = uf_ponip_field(p, UF_PONIP_DOWN, 1, 1);
	if (!err)
		err = uf_ponip_fields(p, uf_ponip_transfers, ARRAY_SIZE(uf_ponip_transfers));
	/* The queue towards the CPU for each stream. OMCI has the highest. */
	if (!err)
		err = uf_ponip_fill(p, UF_PONIP_DS, UF_PONIP_QUEUES / 16, 0, ~0U);
	return err ?: uf_ponip_field(p, UF_PONIP_DS + UF_OMCC_SID / 16 * 4, 3U << 30,
				     UF_OMCC_DOWNSTREAM << 30);
}

/* Empty the queue before it gets a T-CONT, as the factory does. */
static int uf_ponip_join(struct uf_ponip *p, const struct uf_ponip_queue *q)
{
	bool issued;
	int err;

	if (q->tcont >= UF_PONIP_TCONTS || q->local > 31 || uf_ponip_physical(q) == 127)
		return -EINVAL;
	err = uf_ponip_field(p, UF_PONIP_TCONT, BIT(q->tcont), BIT(q->tcont));
	if (!err)
		err = uf_pon_drain_queue(p->map, uf_ponip_physical(q), &issued);
	return err ?: uf_ponip_field(p, UF_PONIP_MEMBER + 4 * q->tcont, BIT(q->local), BIT(q->local));
}

int uf_ponip_link(struct uf_ponip *p, bool up)
{
	ASSERT_RTNL();
	return uf_ponip_note(p, UF_PONIP_LINK, UF_PONIP_LINK_UP, up ? UF_PONIP_LINK_UP : 0);
}

int uf_ponip_start(struct uf_ponip *p, const struct uf_ponip_queue *queue, unsigned int count)
{
	int err;

	ASSERT_RTNL();
	if (!p || !p->up || !p->down || !queue || !count)
		return -EINVAL;
	/* These are shared reset lines. Their references belong to the DMA
	 * reservation, which spans all of the session owner's retries. */
	if (p->reset_error)
		return p->reset_error;
	if (!p->block_held) {
		err = reset_control_deassert(p->block);
		if (err)
			goto reset_failed;
		p->block_held = true;
	}
	if (!p->clock_held) {
		err = reset_control_deassert(p->clock);
		if (err)
			goto reset_failed;
		p->clock_held = true;
	}
	usleep_range(50, 100);
	err = uf_switch_check(p->map, false);
	if (!err)
		err = uf_ponip_silence(p);
	if (!err)
		err = uf_ponip_halt(p);
	if (!err)
		err = uf_ponip_queues(p);
	/* Until here a stop would have nothing to undo. */
	if (!err) {
		p->running = true;
		err = uf_ponip_buffers(p);
	}
	for (; !err && count--; queue++)
		err = uf_ponip_join(p, queue);
	if (!err)
		err = uf_ponip_fields(p, uf_ponip_port, ARRAY_SIZE(uf_ponip_port));
	if (!err)
		err = uf_ponip_note(p, UF_PONIP_LINK, 0x1ff, UF_PONIP_ABILITY);
	return err ?: uf_ponip_note(p, UF_PONIP_FORCE, 0xffff, 0xbfff);
reset_failed:
	p->reset_error = err;
	return err;
}

/* The port settings stay. They only refuse more than the reset values. */
int uf_ponip_stop(struct uf_ponip *p)
{
	int err, rc;

	ASSERT_RTNL();
	if (!p || !p->running)
		return 0;
	err = uf_ponip_silence(p);
	rc = uf_ponip_link(p, false);
	err = err ?: rc;
	rc = uf_ponip_halt(p);
	err = err ?: rc;
	if (!err)
		p->running = false;
	return err;
}

int uf_ponip_reserve(struct uf_ponip *p, struct device *dev, struct regmap *map)
{
	if (!p || !dev || !map || p->up)
		return -EINVAL;
	p->dev = dev;
	p->map = map;
	p->up = dma_alloc_coherent(dev, UF_PONIP_BYTES, &p->up_dma, GFP_KERNEL);
	if (!p->up)
		return -ENOMEM;
	p->down = dma_alloc_coherent(dev, UF_PONIP_BYTES, &p->down_dma, GFP_KERNEL);
	if (p->down && !((p->up_dma | p->down_dma) & 0xfff))
		return 0;
	uf_ponip_release(p);
	return -ENOMEM;
}

int uf_ponip_release(struct uf_ponip *p)
{
	if (p->running)
		return -EBUSY;
	/* Final teardown only. Even a partial setup may hold the first line.
	 * The controller may have consumed the reference on an error. */
	if (p->clock_held) {
		if (reset_control_assert(p->clock))
			dev_warn(p->dev, "PON packet clock reset not confirmed\n");
		p->clock_held = false;
	}
	if (p->block_held) {
		if (reset_control_assert(p->block))
			dev_warn(p->dev, "PON packet block reset not confirmed\n");
		p->block_held = false;
	}
	if (p->up)
		dma_free_coherent(p->dev, UF_PONIP_BYTES, p->up, p->up_dma);
	if (p->down)
		dma_free_coherent(p->dev, UF_PONIP_BYTES, p->down, p->down_dma);
	p->up = p->down = NULL;
	return 0;
}
