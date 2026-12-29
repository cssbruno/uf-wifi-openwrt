// SPDX-License-Identifier: GPL-2.0-only
/* The pinned GMAC driver with a register model and a count of DMA lifetimes. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>

struct rtl960x_gmac {
	bool stop_pending;
	unsigned int io_cmd, map32, map16, tx;
	struct { int *rx, rx1, dedicated_pon; } management;
};
struct net_device { struct rtl960x_gmac priv; };
enum { GMAC_IO_CMD = 1, GMAC_IO_CMD1, GMAC_IMR, GMAC_IMR0 };
static int bad, status, reads, resets, retired, tx, rx1, inits, start_error;

static int regmap_read(unsigned int map, int reg, unsigned int *word)
{
	assert(map == (reg == GMAC_IMR ? 16U : 32U));
	assert(reg == ++reads);
	*word = bad == reg && status == 1;
	return bad == reg && status < 0 ? status : 0;
}

static int uf_gmac_omcc_rx_stopped(int *claimed)
{
	assert(reads == 4 && !bad);
	retired++;
	return *claimed ? -EBUSY : 0;
}

#define ASSERT_RTNL() ((void)0)
#define usleep_range(...) (reads = 0)
#define netdev_priv(d) (&(d)->priv)
#define netdev_err(...) ((void)0)
#define netdev_info(...) ((void)0)
#define netif_stop_queue(...) ((void)0)
#define netif_start_queue(...) ((void)0)
#define netif_carrier_off(...) ((void)0)
#define netif_carrier_on(...) ((void)0)
#define spin_lock_bh(...) ((void)0)
#define spin_unlock_bh(...) ((void)0)
#define uf_gmac_irq_stopping(...) 0
#define uf_gmac_irq_opened(...) ((void)0)
#define rtl960x_gmac_stop_hw(...) (resets++)
#define rtl960x_gmac_mask_irqs(...) ((void)0)
#define rtl960x_gmac_init_multi_ring(...) 0
#define rtl960x_gmac_init_hw(...) start_error
#define rtl960x_gmac_init_rings(...) (inits++, 0)
#define uf_gmac_tx_discard_fenced(...) (tx++)
#define rtl960x_gmac_free_rx(...) (rx1++)
#define napi_enable(...) ((void)0)
#define napi_disable(...) ((void)0)
#define timer_delete_sync(...) ((void)0)
#define free_irq(...) ((void)0)
#define request_irq(...) 0
#define WRITE_ONCE(a, b) ((a) = (b))
#define UF_RX1_FAULT 9
#include "gmac_stop.inc"

int main(void)
{
	for (int ring = 0; ring <= 2; ring++)
	for (int word = 1; word <= 4; word++)
	for (int fault = 0; fault <= 1; fault++) {
		int claimed = ring == 2;
		struct net_device dev = { .priv = { .map16 = 16, .map32 = 32, .io_cmd = 1 } };
		struct rtl960x_gmac *p = &dev.priv;

		p->management.rx = ring ? &claimed : NULL;
		bad = word;
		status = fault ? -ETIMEDOUT : 1;
		retired = resets = tx = rx1 = inits = 0;
		assert(!rtl960x_gmac_stop(&dev));
		assert(p->stop_pending && !p->io_cmd && p->management.rx1 == UF_RX1_FAULT);
		assert(!tx && !rx1 && !retired && resets == 1);
		assert(rtl960x_gmac_open(&dev) == (fault ? -ETIMEDOUT : -EIO));
		assert(p->stop_pending && !inits && !tx && !rx1 && !retired && resets == 2);
		bad = 0;
		assert(!rtl960x_gmac_open(&dev));
		assert(!p->stop_pending && tx == 1 && rx1 == 1 && inits == 1 && resets == 4);
		assert(retired == !!ring && claimed == (ring == 2));
		assert(!rtl960x_gmac_stop(&dev));
		assert(!p->stop_pending && tx == 2 && rx1 == 2 && retired == 2 * !!ring);
		assert(!rtl960x_gmac_open(&dev) && inits == 2 && tx == 2 && rx1 == 2);
	}
	/* A failed start followed by an unconfirmed stop pins the rings too. */
	struct net_device dev = { .priv = { .map16 = 16, .map32 = 32 } };
	bad = GMAC_IMR0;
	status = 1;
	start_error = -ETIMEDOUT;
	tx = rx1 = inits = 0;
	assert(rtl960x_gmac_open(&dev) == -ETIMEDOUT);
	assert(dev.priv.stop_pending && !tx && !rx1 && inits == 1);
	start_error = 0;
	assert(rtl960x_gmac_open(&dev) == -EIO && inits == 1);
	bad = 0;
	assert(!rtl960x_gmac_open(&dev));
	assert(!dev.priv.stop_pending && tx == 1 && rx1 == 1 && inits == 2);
	puts("GMAC: 24 failed stops and reopens, then exactly one retirement after confirmation");
}
