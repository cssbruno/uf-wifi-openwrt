// SPDX-License-Identifier: GPL-2.0-only
/* GPIO 30 and RTL8290 identification test, in its own RAM image.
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
#include "rtl9607c_chip.h"

#define UF_CHIP_TOKEN "enable-chip-fiber-disconnected\n"
#define UF_CHIP_DIR   0x18003308	/* Bank 0 direction, then data */

struct uf_chip {
	struct rtl960x_dsa *sw;
	void __iomem *bank;
	struct uf_chip_report report;
	bool ran;
};

static int uf_chip_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_chip *p = ctx;

	return regmap_read(p->sw->map, reg, value);
}

static int uf_chip_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_chip *p = ctx;

	return regmap_update_bits(p->sw->map, reg, mask, value);
}

static int uf_chip_bank_read(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct uf_chip *p = ctx;

	/* Same accessor as the GPIO driver for this bank. */
	*dir = ioread32(p->bank);
	*data = ioread32(p->bank + 4);
	return 0;
}

/* No other user of bank 0 exists in this image. */
static int uf_chip_bank_write(void *ctx, int data, unsigned int value)
{
	struct uf_chip *p = ctx;

	iowrite32(value, p->bank + (data ? 4 : 0));
	return 0;
}

static void uf_chip_settle(void *ctx)
{
	usleep_range(500, 700);
}

static void uf_chip_poll(void *ctx)
{
	usleep_range(100, 150);
}

static void uf_chip_wait(void *ctx, unsigned int ms)
{
	msleep(ms);
}

static const struct uf_chip_ops uf_chip_board = {
	.pins = {
		.read = uf_chip_read, .update = uf_chip_update,
		.bank = uf_chip_bank_read, .settle = uf_chip_settle,
	},
	.bank_write = uf_chip_bank_write, .poll = uf_chip_poll, .wait = uf_chip_wait,
};

static int uf_chip_show(struct seq_file *seq, void *unused)
{
	struct uf_chip *p = seq->private;
	const struct uf_chip_report *r = &p->report;
	static const char * const name[] = { "undriven", "driven_high", "released" };
	const unsigned char *v;
	unsigned int i;

	if (!rtnl_trylock())
		return -EBUSY;
	if (!p->ran) {
		seq_puts(seq, "chip=not-run\n");
	} else {
		seq_printf(seq, "chip=%s error=%d touched=%u driven=%u restore_error=%d gpio30_rest=%s\n",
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
	}
	rtnl_unlock();
	return 0;
}

static int uf_chip_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_chip_show, inode->i_private);
}

static ssize_t uf_chip_write(struct file *file, const char __user *data,
			     size_t count, loff_t *pos)
{
	struct uf_chip *p = ((struct seq_file *)file->private_data)->private;
	struct uf_controller *c = p->sw->gpon;
	char token[sizeof(UF_CHIP_TOKEN)] = { 0 };
	int err = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || count != sizeof(UF_CHIP_TOKEN) - 1)
		return -EINVAL;
	if (copy_from_user(token, data, count))
		return -EFAULT;
	if (memcmp(token, UF_CHIP_TOKEN, count))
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
		err = uf_chip_run(p, &uf_chip_board, &p->report);
	}
	rtnl_unlock();
	return err ? err : count;
}

static const struct file_operations uf_chip_fops = {
	.owner = THIS_MODULE, .open = uf_chip_open, .read = seq_read,
	.write = uf_chip_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_chip_remove(void *entry)
{
	debugfs_remove(entry);
}

void rtl9607c_chip_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_chip *p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);

	if (!p)
		return;
	p->sw = sw;
	/* The GPIO driver owns this range. Map it again for direct access. */
	p->bank = devm_ioremap(dev, UF_CHIP_DIR, 8);
	if (!p->bank ||
	    devm_add_action_or_reset(dev, uf_chip_remove,
			debugfs_create_file("uf_chip", 0600, NULL, p, &uf_chip_fops)))
		return;
	dev_info(dev, "UF-WIFI GPIO30 chip status test available, one attempt per boot\n");
}
