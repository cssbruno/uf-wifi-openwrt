// SPDX-License-Identifier: GPL-2.0-only
/* Input-only reading of the two laser control pins, in its own RAM image.
 * Nothing runs at probe. Root requests it by writing the exact token.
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
#include "rtl9607c_pins.h"

#define UF_PINS_TOKEN "read-pins-fiber-disconnected\n"
#define UF_PINS_DIR   0x18003308	/* Bank 0 direction, then data */

struct uf_pins {
	struct rtl960x_dsa *sw;
	void __iomem *bank;
	struct uf_pins_report report;
	bool ran;
};

static int uf_pins_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_pins *p = ctx;

	return regmap_read(p->sw->map, reg, value);
}

static int uf_pins_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_pins *p = ctx;

	return regmap_update_bits(p->sw->map, reg, mask, value);
}

static int uf_pins_bank(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct uf_pins *p = ctx;

	/* Same accessor as the GPIO driver for this bank. */
	*dir = ioread32(p->bank);
	*data = ioread32(p->bank + 4);
	return 0;
}

static void uf_pins_settle(void *ctx)
{
	usleep_range(500, 700);
}

static const struct uf_pins_ops uf_pins_board = {
	.read = uf_pins_read, .update = uf_pins_update,
	.bank = uf_pins_bank, .settle = uf_pins_settle,
};

static int uf_pins_show(struct seq_file *seq, void *unused)
{
	struct uf_pins *p = seq->private;
	const struct uf_pins_report *r = &p->report;

	if (!rtnl_trylock())
		return -EBUSY;
	if (!p->ran)
		seq_puts(seq, "pins=not-run\n");
	else
		seq_printf(seq, "pins=%s error=%d touched=%u restore_error=%d samples=%u\n"
			   "gpio2=%s gpio4=%s unrouted_before=0x%02x unrouted_after=0x%02x\n",
			   r->error || r->restore_error ? "failed" : "read",
			   r->error, r->touched, r->restore_error, r->samples,
			   uf_pins_level(r, 2), uf_pins_level(r, 4), r->before, r->after);
	rtnl_unlock();
	return 0;
}

static int uf_pins_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_pins_show, inode->i_private);
}

static ssize_t uf_pins_write(struct file *file, const char __user *data,
			     size_t count, loff_t *pos)
{
	struct uf_pins *p = ((struct seq_file *)file->private_data)->private;
	struct uf_controller *c = p->sw->gpon;
	char token[sizeof(UF_PINS_TOKEN)] = { 0 };
	int err = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || count != sizeof(UF_PINS_TOKEN) - 1)
		return -EINVAL;
	if (copy_from_user(token, data, count))
		return -EFAULT;
	if (memcmp(token, UF_PINS_TOKEN, count))
		return -EINVAL;
	if (!rtnl_trylock())
		return -EBUSY;
	/* A route that was not confirmed restored needs a restart. */
	if (p->report.restore_error)
		err = -EIO;
	else if (!c || c->net.conduit || !c->net.pon || netif_running(c->net.pon) ||
		 c->io.requested || c->io.running)
		err = -EBUSY;
	if (!err) {
		err = uf_pins_run(p, &uf_pins_board, &p->report);
		p->ran = true;
	}
	rtnl_unlock();
	return err ? err : count;
}

static const struct file_operations uf_pins_fops = {
	.owner = THIS_MODULE, .open = uf_pins_open, .read = seq_read,
	.write = uf_pins_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_pins_remove(void *entry)
{
	debugfs_remove(entry);
}

void rtl9607c_pins_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_pins *p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);

	if (!p)
		return;
	p->sw = sw;
	/* The GPIO driver owns this range. Map it again for two reads only. */
	p->bank = devm_ioremap(dev, UF_PINS_DIR, 8);
	if (!p->bank ||
	    devm_add_action_or_reset(dev, uf_pins_remove,
			debugfs_create_file("uf_pins", 0600, NULL, p, &uf_pins_fops)))
		return;
	dev_info(dev, "UF-WIFI pin level test available, inputs only\n");
}
