/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_BOARD_H
#define UF_RTL9607C_BOARD_H

#include "rtl9607c_rx2.h"
#include "rtl8290_status.h"
#include "rtl8290_transceiver.h"

/* Optional join of one transceiver, one RX2 reservation and one controller.
 * No registers, pins, streams or timings are supplied here. The owner binds
 * each part first and keeps all of them alive until uf_board_unbind().
 * Serialize bind, attach, controller detach and unbind under RTNL. */
struct uf_board_config {
	struct uf_trx *trx;
	struct uf_status_claim *status;
	struct uf_rx2 *rx2;
	/* Measured timings, bit order and the lane hooks. Leave calibration,
	 * irq, power, powered and halt empty: the join supplies them. */
	struct uf_optics line;
};

struct uf_board {
	const struct uf_board *self;
	struct uf_controller *owner;
	struct uf_board_config parts;
	/* First DMA stop failure not yet followed by a confirmed stop. */
	int dma_error;
};

int uf_board_bind(struct uf_board *b, struct uf_controller *c, const struct uf_board_config *cfg);
int uf_board_attach(struct uf_board *b, const struct uf_rx2_service *service,
		    const struct uf_scheduler *scheduler, const struct uf_rx2_profile *profile);
/* After controller detach. Only drops the join. The owner then releases
 * RX2 (or lets the GMAC stop do it), the status client and the pins. */
int uf_board_unbind(struct uf_board *b);

#endif
