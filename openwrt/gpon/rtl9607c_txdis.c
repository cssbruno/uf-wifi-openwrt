// SPDX-License-Identifier: GPL-2.0-only
/* GPIO 2 to RTL8290 TX_DIS connection test, in its own RAM image.
 * Nothing runs at probe. Root requests one attempt per boot with the exact token.
 */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_controller.h"
#include "rtl9607c_txdis.h"

#define UF_TXDIS_TOKEN "pulse-gpio2-fiber-disconnected\n"
#define UF_TXDIS_BANK   0x18003308	/* Bank 0 direction, then data */

struct uf_txdis {
	struct rtl960x_dsa *sw;
	void __iomem *bank;
	struct uf_txdis_report report;
	bool ran;
};

static int uf_txdis_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_txdis *p = ctx;

	return regmap_read(p->sw->map, reg, value);
}

static int uf_txdis_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_txdis *p = ctx;

	return regmap_update_bits(p->sw->map, reg, mask, value);
}

static int uf_txdis_bank_read(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct uf_txdis *p = ctx;

	/* Same accessor as the GPIO driver for this bank. */
	*dir = ioread32(p->bank);
	*data = ioread32(p->bank + 4);
	return 0;
}

/* No other user of bank 0 exists in this image. */
static int uf_txdis_bank_write(void *ctx, int data, unsigned int value)
{
	struct uf_txdis *p = ctx;

	iowrite32(value, p->bank + (data ? 4 : 0));
	return 0;
}

static void uf_txdis_settle(void *ctx)
{
	usleep_range(500, 700);
}

static void uf_txdis_poll(void *ctx)
{
	usleep_range(100, 150);
}

static void uf_txdis_wait(void *ctx, unsigned int ms)
{
	msleep(ms);
}

static const struct uf_chip_ops uf_txdis_board = {
	.pins = {
		.read = uf_txdis_read, .update = uf_txdis_update,
		.bank = uf_txdis_bank_read, .settle = uf_txdis_settle,
	},
	.bank_write = uf_txdis_bank_write, .poll = uf_txdis_poll, .wait = uf_txdis_wait,
};

static int uf_txdis_show(struct seq_file *seq, void *unused)
{
	struct uf_txdis *p = seq->private;
	const struct uf_chip_report *r = &p->report.chip;
	const struct uf_txdis_view *view = p->report.view;
	static const char * const stage[] = { "held_high", "low", "high_again", "input" };
	static const char * const name[] = { "undriven", "driven_high", "released" };
	const unsigned char *v;
	unsigned int i;

	if (!rtnl_trylock())
		return -EBUSY;
	if (!p->ran) {
		seq_puts(seq, "txdis=not-run\n");
	} else {
		seq_printf(seq, "txdis=%s error=%d touched=%u driven=%u restore_error=%d gpio30_rest=%s\n",
			   r->error || r->restore_error ? "failed" : "done", r->error,
			   r->touched, r->driven, r->restore_error,
			   r->rest_high && r->rest_low ? "changing" :
			   r->rest_high ? "high" : r->rest_low ? "low" : "unknown");
		for (i = 0; i < UF_CHIP_PHASES; i++)
			seq_printf(seq, "%s=%s bus=%d id=%02x%02x version=%02x\n", name[i],
				   uf_chip_name(&r->phase[i]), r->phase[i].bus,
				   r->phase[i].id[0], r->phase[i].id[1], r->phase[i].id[2]);
		v = r->status.value;
		seq_printf(seq, "tx_dis_input=%s status_done=%u status_bus=%d pin=%u tx_sd=%u ready=%u\n",
			   uf_chip_input(&r->status), r->status.done, r->status.bus,
			   (v[UF_CHIP_PINS] >> 3) & 1, (v[UF_CHIP_SIGNAL] >> 4) & 1,
			   (v[UF_CHIP_READY] >> 7) & 1);
		seq_printf(seq, "raw 383=%02x 25e=%02x 254=%02x 255=%02x 39b=%02x 3c2=%02x 301=%02x\n",
			   v[0], v[1], v[2], v[3], v[4], v[5], v[6]);
		seq_printf(seq, "gpio2_link=%s refused=%u pulsed=%u release_error=%d\n",
			   uf_txdis_link(&p->report), p->report.refused,
			   p->report.pulsed, p->report.release_error);
		for (i = 0; i < UF_TXDIS_STAGES; i++)
			seq_printf(seq, "%s: read=%u bus=%d tx_dis=%u 254=%02x 383=%02x 3c2=%02x\n",
				   stage[i], view[i].done, view[i].bus, view[i].pin,
				   view[i].control, view[i].status, view[i].signal);
	}
	rtnl_unlock();
	return 0;
}

static int uf_txdis_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_txdis_show, inode->i_private);
}

static ssize_t uf_txdis_write(struct file *file, const char __user *data,
			     size_t count, loff_t *pos)
{
	struct uf_txdis *p = ((struct seq_file *)file->private_data)->private;
	struct uf_controller *c = p->sw->gpon;
	char token[sizeof(UF_TXDIS_TOKEN)] = { 0 };
	int err = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || count != sizeof(UF_TXDIS_TOKEN) - 1)
		return -EINVAL;
	if (copy_from_user(token, data, count))
		return -EFAULT;
	if (memcmp(token, UF_TXDIS_TOKEN, count))
		return -EINVAL;
	if (!rtnl_trylock())
		return -EBUSY;
	if (p->ran)
		err = -EALREADY;
	else if (!c || c->net.conduit || !c->net.pon || netif_running(c->net.pon) ||
		 c->io.requested || c->io.running)
		err = -EBUSY;
	if (!err) {
		p->ran = true;
		err = uf_txdis_run(p, &uf_txdis_board, &p->report);
	}
	rtnl_unlock();
	return err ? err : count;
}

static const struct file_operations uf_txdis_fops = {
	.owner = THIS_MODULE, .open = uf_txdis_open, .read = seq_read,
	.write = uf_txdis_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_txdis_remove(void *entry)
{
	debugfs_remove(entry);
}

void rtl9607c_txdis_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_txdis *p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);

	if (!p)
		return;
	p->sw = sw;
	/* The GPIO driver owns this range. Map it again for direct access. */
	p->bank = devm_ioremap(dev, UF_TXDIS_BANK, 8);
	if (!p->bank ||
	    devm_add_action_or_reset(dev, uf_txdis_remove,
			debugfs_create_file("uf_txdis", 0600, NULL, p, &uf_txdis_fops)))
		return;
	dev_info(dev, "UF-WIFI GPIO2 TX_DIS test available, one attempt per boot\n");
}
