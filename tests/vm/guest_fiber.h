/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. The RTL8290 as registers behind the virtual I2C bus,
 * for the board description of the UF-WIFI. Its block input is the TXDIS pad
 * of the model. Every ninety-seventh transfer fails once. */
#include "rtl9607c_fiber.h"

static struct uf_fiber guest_fiber;
static struct {
	u8 reg[4][256];		/* 0x50, 0x51, 0x54, 0x55 */
	unsigned int transfers, failed, resets, enables, tracked;
	bool on, glow;
} chip_lab;

static u8 *chip_cell(u16 addr, u8 reg)
{
	return &chip_lab.reg[addr - (addr < 0x54 ? 0x50 : 0x52)][reg];
}

static void chip_defaults(void)
{
	memset(chip_lab.reg, 0, sizeof(chip_lab.reg));
	*chip_cell(0x54, 0x54) = 0x81;
	*chip_cell(0x55, 0x01) = 0xea;
	*chip_cell(0x55, 0x02) = 149;	/* 298 K */
	*chip_cell(0x55, 0x1d) = 0x35;
	*chip_cell(0x55, 0x1e) = 0x80;
	*chip_cell(0x55, 0x20) = *chip_cell(0x55, 0x21) = 0x30;
	*chip_cell(0x55, 0x82) = 4;
	*chip_cell(0x55, 0x90) = 0x82;
	*chip_cell(0x55, 0x91) = 0x90;
	*chip_cell(0x55, 0xc2) = 0x80;
}

static int guest_chip(u16 addr, char rw, u8 reg, int size, union i2c_smbus_data *value)
{
	u8 *cell;
	bool laser = *chip_cell(0x54, 0x54) & 0x0c;

	UP_CHECK(size == I2C_SMBUS_BYTE_DATA && (addr == 0x50 || addr == 0x51 || addr == 0x54 || addr == 0x55));
	UP_CHECK(mutex_is_locked(&guest_segment) && up_lab.latch & BIT(UFW_CHIP));
	if (up_lab.bad)
		return -EIO;
	/* The reset and the controller's own four status reads are the only
	 * transfers that nobody repeats. */
	if (!eu.batch && !(addr == 0x55 && reg == 0x99) && ++chip_lab.transfers % 97 == 0) {
		chip_lab.failed++;
		return -ENXIO;
	}
	cell = chip_cell(addr, reg);
	if (rw == I2C_SMBUS_READ) {
		value->byte = *cell;
		if (addr == 0x55 && reg == 0x83)
			value->byte = 0xd0 | (line.held ? 8 : 0);
		if (addr == 0x55 && reg == 0xc2 && (chip_lab.glow || (laser && !line.held)))
			value->byte |= 0x10;
		if (addr == 0x55 && reg == 0x03 && ctl->io.running && !line.held)
			chip_lab.tracked++;
		return 0;
	}
	if (addr == 0x55 && reg == 0x99) {
		UP_CHECK(line.held);
		chip_defaults();
		chip_lab.resets++;
		return -ENXIO;
	}
	/* The laser is enabled only behind the block and with supply. */
	if (addr == 0x54 && reg == 0x54) {
		UP_CHECK((value->byte & 3) == 1);
		if (value->byte & 0x0c && !laser) {
			UP_CHECK(line.held && lane.supply && !ctl->io.running && *up_cell(UF_FORCE_BEN) == UF_BEN_MODE);
			chip_lab.enables++;
		}
	}
	*cell = value->byte;
	return 0;
}

/* What the pad model asks when the block is lifted. */
static bool chip_ready(void)
{
	return !chip_lab.on || (*chip_cell(0x54, 0x54) == 0x4d && *chip_cell(0x54, 0x45) == 0x13);
}

/* The description must pass every check of its neighbours unchanged. The
 * session then runs with the ring, the plan and the time limits of the
 * guest, because these belong to other models. */
static int guest_fiber_config(struct uf_uplink_config *cfg)
{
	struct uf_fiber_board board = {
		.dev = root, .lower = gmac, .lane = up_lab.lane, .channel = cfg->status.channel,
		.reference = &guest_reference, .packet = &pbo_lab.owner,
	};
	struct uf_fiber_service service = { .vid = 600, .password = "LAB-ONLY-1" };
	struct uf_provision *provision;
	struct uf_uplink_config *own;
	struct uf_queue_route route;
	struct uf_qmap_pair pair;
	struct uf_europa none;
	int err = -EPROTO;

	/* The provisioning scratch tables alone can exhaust the guest's
	 * kernel stack frame budget. Allocate them alongside the config. */
	own = kzalloc(sizeof(*own), GFP_KERNEL);
	provision = kzalloc(sizeof(*provision), GFP_KERNEL);
	if (!own || !provision) {
		kfree(provision);
		kfree(own);
		return -ENOMEM;
	}
	rtnl_unlock();
	service.vid = UF_DSA_FIRST_VID;
	if (uf_ctl_profile(&none) != -ENODEV ||
	    uf_fiber_describe(&guest_fiber, ctl, &board, &service, own) != -EINVAL)
		goto out;
	service.vid = 600;
	/* Exercise the board description only. The uplink model below
	 * has no independent GEM source of its own. */
	board.gem = guest_data_gem;
	if (uf_fiber_describe(&guest_fiber, ctl, &board, &service, own) != -EINVAL)
		goto out;
	board.gem_interval_ns = 5ULL * NSEC_PER_SEC;
	board.counters = &(const struct uf_pm_source){ .supported = UF_PM_FEC, .max_age_ns = NSEC_PER_SEC };
	if (uf_fiber_describe(&guest_fiber, ctl, &board, &service, own) != -EINVAL)
		goto out;
	board.counters = NULL;
	board.optics = &(const struct uf_ani_source){ .supported = UF_ANI_RX };
	if (uf_fiber_describe(&guest_fiber, ctl, &board, &service, own) != -EINVAL)
		goto out;
	board.optics = NULL;
	err = uf_fiber_describe(&guest_fiber, ctl, &board, &service, own);
	if (err)
		goto out;
	provision->c = ctl;
	provision->inventory = own->scheduler.inventory;
	provision->plan = own->plan;
	uf_provision_row(provision, own->scheduler.tcont, &route, &pair);
	err = -EPROTO;
	if (uf_uplink_missing(own) || !uf_inventory_valid(own->scheduler.inventory) ||
	    own->scheduler.inventory->counters || own->scheduler.inventory->ani != &guest_fiber.ani ||
	    guest_fiber.ani.supported != UF_ANI_TEMPERATURE || guest_fiber.ani.valid || guest_fiber.ani.power ||
	    guest_fiber.ani.max_age_ns != 2ULL * NSEC_PER_SEC ||
	    own->queues.gem != board.gem || own->queues.interval_ns != board.gem_interval_ns ||
	    !uf_subscriber_tcont(own->scheduler.inventory, own->scheduler.tcont) ||
	    !uf_qmap_profile_valid(&route, &pair, 1, own->scheduler.tcont,
				   uf_tcont_count(own->scheduler.inventory), own->management.sid) ||
	    !uf_gate_route_valid(own->gate) || !uf_omcc_sid_valid(own->management.upstream, ctl) ||
	    !uf_gmac_rx_dimensions(own->format.count, own->format.stride, own->format.shift) ||
	    !uf_gmac_mgmt_reason(own->management.rx_reason) ||
	    !uf_supervision_fits(own->line.supervision_timeout_ms, own->queues.drain.timeout_us) ||
	    own->receiver.los_online != 3 || own->receiver.los_ignored != 0x500)
		goto out;
	cfg->measured = own->measured;
	cfg->measured.rise_us = cfg->measured.fall_us = 500000;
	cfg->status = own->status;
	cfg->calibration = own->calibration;
	cfg->trx = own->trx;
	cfg->optics = own->optics;
	cfg->line.settle_us = own->line.settle_us;
	cfg->line.order = own->line.order;
	cfg->receiver = own->receiver;
	cfg->receiver.interval_ns = 5ULL * NSEC_PER_SEC;
	cfg->scheduler.registration = own->scheduler.registration;
	err = 0;
out:
	kfree(provision);
	kfree(own);
	rtnl_lock();
	return err;
}
