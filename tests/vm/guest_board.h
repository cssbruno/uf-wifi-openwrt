/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. The three scheduler recoveries use the production
 * join. The wrappers below are installed after a successful attach, only
 * to inject the existing feedback faults and record the shutdown order. */
#include "rtl9607c_board.h"

static struct uf_board guest_board;

/* The controller drops its callbacks at detach. So does the guest. */
static void guest_board_forget(void)
{
	board_lab.power = NULL;
	board_lab.powered = NULL;
	board_lab.halt = NULL;
}

static int guest_board_bind(const struct uf_optics *optics)
{
	struct uf_board_config cfg = {
		.trx = &guest_trx, .status = &guest_status, .rx2 = &guest_rx2, .line = *optics,
	};
	unsigned int i, enables = lane.enables, transfers = status_lab.transfers;
	int rc;

	if (guest_board.self)
		return 0;
	/* The guest's own controls are exactly what the join must replace. */
	for (i = 0; i < 9; i++) {
		struct uf_board_config bad;
		int expected = i < 6 ? -EINVAL : -ESTALE;

		cfg.line.calibration = NULL;
		cfg.line.irq = 0;
		cfg.line.power = NULL;
		cfg.line.powered = NULL;
		cfg.line.halt = NULL;
		bad = cfg;
		switch (i) {
		case 0: bad.line.calibration = optics->calibration; break;
		case 1: bad.line.irq = optics->irq; break;
		case 2: bad.line.power = optics->power; break;
		case 3: bad.line.powered = optics->powered; break;
		case 4: bad.line.halt = optics->halt; break;
		case 5: bad.line.settle_us = guest_trx.cfg.settle_us - 1; break;
		case 6: guest_status.owner = NULL; break;
		case 7: guest_gpio_supply.owner = NULL; break;
		case 8: guest_rx2.owner = NULL; break;
		}
		rc = uf_board_bind(&guest_board, ctl, &bad);
		guest_status.owner = ctl;
		guest_gpio_supply.owner = &guest_trx;
		guest_rx2.owner = ctl;
		if (rc != expected || guest_board.self || lane.enables != enables ||
		    status_lab.transfers != transfers) {
			pr_err("Guest board case %u returned %d, expected %d\n", i, rc, expected);
			return -EPROTO;
		}
		board_lab.refused++;
	}
	return uf_board_bind(&guest_board, ctl, &cfg);
}

static int guest_board_attach(const struct uf_scheduler *ops, const struct uf_rx2_profile *profile)
{
	struct uf_scheduler request = *ops;
	int rc = guest_board_bind(ops->optics);

	if (rc)
		return rc;
	if (uf_board_attach(&guest_board, &guest_management, &request, profile) != -EINVAL)
		return -EPROTO;
	request.optics = NULL;
	rc = uf_board_attach(&guest_board, &guest_management, &request, profile);
	if (rc)
		return rc;
	if (request.optics || ctl->io.line.power == guest_power || ctl->io.line.halt == halt_line ||
	    ctl->io.line.powered == guest_powered || guest_board.dma_error ||
	    uf_board_unbind(&guest_board) != -EBUSY ||
	    uf_board_attach(&guest_board, &guest_management, &request, profile) != -EBUSY)
		return -EPROTO;
	board_lab.power = ctl->io.line.power;
	board_lab.powered = ctl->io.line.powered;
	board_lab.halt = ctl->io.line.halt;
	ctl->io.line.power = guest_power;
	ctl->io.line.powered = guest_powered;
	ctl->io.line.halt = halt_line;
	/* The supply was requested by the join, outside the guest wrapper. */
	lane.enables++;
	board_lab.attached++;
	board_lab.retained += 2;
	return 0;
}

static int guest_board_finish(void)
{
	int rc;

	ASSERT_RTNL();
	lane.supply = true;
	rc = uf_board_unbind(&guest_board);
	lane.supply = false;
	if (rc != -ENOLINK || guest_board.self != &guest_board)
		return -EPROTO;
	board_lab.retained++;
	rc = uf_board_unbind(&guest_board);
	if (rc || guest_board.self || uf_board_unbind(&guest_board) != -ESTALE)
		return rc ?: -EPROTO;
	board_lab.released++;
	return 0;
}

static int guest_board_summary(char *buf, const struct kernel_param *kp)
{
	if (board_lab.refused != 9 || board_lab.attached != 3 || board_lab.halts != 3 ||
	    board_lab.retained != 7 || board_lab.released != 1 || board_lab.power ||
	    board_lab.powered || board_lab.halt ||
	    guest_board.self || guest_board.dma_error)
		return -EPROTO;
	return sysfs_emit(buf, "board=v1 refused=%u attached=%u halts=%u retained=%u released=%u\n",
			  board_lab.refused, board_lab.attached, board_lab.halts,
			  board_lab.retained, board_lab.released);
}

static const struct kernel_param_ops guest_board_ops = { .get = guest_board_summary };
module_param_cb(board, &guest_board_ops, NULL, 0400);
