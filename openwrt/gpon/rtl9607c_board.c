// SPDX-License-Identifier: GPL-2.0-only
/* Optional board owner. No device is registered by this translation unit
 * and none of its operations touches a register or a pin directly. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/xarray.h>
#include "rtl9607c_board.h"

/* The line callbacks receive only the controller. RTNL serializes every
 * lookup with bind and unbind. */
static DEFINE_XARRAY(uf_boards);

static struct uf_board *uf_board_of(const struct uf_controller *c)
{
	ASSERT_RTNL();
	return c ? xa_load(&uf_boards, (unsigned long)c) : NULL;
}

static bool uf_board_joined(const struct uf_board_config *p, struct uf_controller *c)
{
	const struct uf_status_claim *s = p->status;

	return uf_trx_bound(p->trx) && s->self == s && s->owner == c && s->target &&
	       s->target->ctx == &p->trx->cal && uf_rx2_bound(p->rx2, c);
}

static bool uf_board_idle(const struct uf_controller *c)
{
	return !c->net.conduit && !c->io.running && !c->io.watching && !c->io.requested &&
	       !c->io.routed && !c->io.monitor.inhibited;
}

/* Refuse to energize over a changed join. Removal is never conditional
 * on the DMA, the status client or an earlier error. */
static int uf_board_power(struct uf_controller *c, bool on)
{
	struct uf_board *b = uf_board_of(c);

	if (!b)
		return -ENODEV;
	if (!on)
		return uf_trx_stop(b->parts.trx);
	if (!uf_board_joined(&b->parts, c) || b->dma_error)
		return -ESTALE;
	return uf_trx_start(b->parts.trx, c->factory, c->io.start_deadline_ns);
}

static int uf_board_powered(struct uf_controller *c, bool on)
{
	struct uf_board *b = uf_board_of(c);

	return b ? uf_gpio_powered(b->parts.trx->supply, on) : -ENODEV;
}

/* Inhibit light first. Both DMA directions are then closed even if the
 * inhibit was not confirmed. The controller removes power right after
 * this and fences the memory separately, so no buffer is released here. */
static void uf_board_halt(struct uf_controller *c)
{
	struct uf_board *b = uf_board_of(c);
	int rc;

	if (WARN_ON_ONCE(!b))
		return;
	uf_trx_halt(b->parts.trx);
	rc = uf_rx2_halt(b->parts.rx2, c);
	if (rc && !b->dma_error)
		b->dma_error = rc;
}

/* Runs without RTNL, so never through uf_board_of(). */
static void uf_board_cut(void *ctx)
{
	uf_gpio_cut(ctx);
}

/* The transceiver counts its own quiet interval from an earlier sample
 * than the controller. A shorter controller interval could never pass. */
static bool uf_board_timing(const struct uf_optics *line, const struct uf_trx *t)
{
	const struct uf_supply_config *w = &t->supply->wiring;

	return line->settle_us >= t->cfg.settle_us && line->supervision_timeout_ms &&
	       (u64)line->startup_timeout_ms * USEC_PER_MSEC > (u64)w->rise_us + line->settle_us &&
	       line->shutdown_timeout_us > w->fall_us;
}

int uf_board_bind(struct uf_board *b, struct uf_controller *c, const struct uf_board_config *cfg)
{
	const struct uf_optics *line;
	struct uf_board *other;
	unsigned long index;
	int rc;

	ASSERT_RTNL();
	if (!b || !c || !cfg || !cfg->trx || !cfg->status || !cfg->rx2)
		return -EINVAL;
	line = &cfg->line;
	if (line->calibration || line->irq || line->power || line->powered || line->halt ||
	    line->cut || line->cut_ctx ||
	    !line->prepare_lane || !line->qualify || !line->hold || !line->resume ||
	    (line->order != UF_TX_MSB_FIRST && line->order != UF_TX_LSB_FIRST))
		return -EINVAL;
	if (b->self || !uf_board_idle(c))
		return -EBUSY;
	xa_for_each(&uf_boards, index, other)
		if (other->owner == c || other->parts.trx == cfg->trx)
			return -EBUSY;
	if (!uf_board_joined(cfg, c))
		return -ESTALE;
	if (!uf_board_timing(line, cfg->trx))
		return -EINVAL;
	if (cfg->trx->requested || cfg->trx->pending)
		return -EBUSY;
	rc = uf_gpio_idle(&cfg->trx->supply->wiring);
	if (rc)
		return rc;
	rc = xa_insert(&uf_boards, (unsigned long)c, b, GFP_KERNEL);
	if (rc)
		return rc;
	*b = (struct uf_board){ .self = b, .owner = c, .parts = *cfg };
	return 0;
}

int uf_board_attach(struct uf_board *b, const struct uf_rx2_service *service,
		    const struct uf_scheduler *scheduler, const struct uf_rx2_profile *profile)
{
	struct uf_scheduler request;
	struct uf_controller *c;
	struct uf_optics line;
	struct uf_trx *t;
	int rc;

	ASSERT_RTNL();
	if (!b || b->self != b || uf_board_of(b->owner) != b)
		return -ESTALE;
	if (!service || !scheduler || scheduler->optics || !profile)
		return -EINVAL;
	c = b->owner;
	t = b->parts.trx;
	if (!uf_board_idle(c))
		return -EBUSY;
	if (!uf_board_joined(&b->parts, c))
		return -ESTALE;
	if (t->shutdown_error)
		return t->shutdown_error;
	if (c->io.power_fault)
		return -EIO;
	/* A repeated halt only observes a TX stream already told to close.
	 * Without confirmation the failure stays and nothing is powered. */
	if (b->dma_error) {
		rc = uf_rx2_halt(b->parts.rx2, c);
		if (rc)
			return rc;
		b->dma_error = 0;
	}
	line = b->parts.line;
	line.calibration = b->parts.status->target;
	line.irq = c->switch_irq;
	line.power = uf_board_power;
	line.powered = uf_board_powered;
	line.halt = uf_board_halt;
	line.cut = uf_board_cut;
	line.cut_ctx = t->supply;
	request = *scheduler;
	request.optics = &line;
	/* Copies the line, routes and queue profile before returning. */
	return uf_rx2_attach_queues(b->parts.rx2, b->parts.status, c, service, &request, profile);
}

int uf_board_unbind(struct uf_board *b)
{
	struct uf_trx *t;
	int rc;

	ASSERT_RTNL();
	if (!b || b->self != b || uf_board_of(b->owner) != b)
		return -ESTALE;
	t = b->parts.trx;
	if (!uf_board_idle(b->owner) || t->requested || t->pending)
		return -EBUSY;
	/* As in uf_board_attach(), only look again whether the stream closed. */
	if (b->dma_error) {
		rc = uf_rx2_halt(b->parts.rx2, b->owner);
		if (rc)
			return rc;
		b->dma_error = 0;
	}
	/* Current feedback only. A latched shutdown error stays in the
	 * transceiver and still prevents any later start. */
	rc = uf_gpio_idle(&t->supply->wiring);
	if (rc)
		return rc;
	xa_erase(&uf_boards, (unsigned long)b->owner);
	*b = (struct uf_board){};
	return 0;
}
