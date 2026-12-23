// SPDX-License-Identifier: GPL-2.0-only
/* One GPON MAC wake attempt per boot, only in the separate wake image.
 * Nothing runs at probe. Root requests it by writing the exact token.
 */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/ktime.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/seq_file.h>
#include <linux/uaccess.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_controller.h"
#include "rtl9607c_wake.h"

#define UF_WAKE_TOKEN "wake-fiber-disconnected\n"
#define UF_WAKE_LIMIT_US 50000

struct uf_wake {
	struct rtl960x_dsa *sw;
	struct uf_wake_report report;
	ktime_t deadline;
	bool started, ran;
};

static int uf_wake_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_wake *w = ctx;

	return regmap_read(w->sw->map, reg, value);
}

static int uf_wake_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_wake *w = ctx;

	return regmap_update_bits(w->sw->map, reg, mask, value);
}

static void uf_wake_settle(void *ctx)
{
	usleep_range(10000, 11000);
}

static int uf_wake_wait(void *ctx)
{
	struct uf_wake *w = ctx;

	/* The budget starts at the first poll, after SOFT_RST is released. */
	if (!w->started) {
		w->started = true;
		w->deadline = ktime_add_us(ktime_get(), UF_WAKE_LIMIT_US);
	} else if (ktime_after(ktime_get(), w->deadline)) {
		return -ETIMEDOUT;
	}
	usleep_range(100, 200);
	return 0;
}

static const struct uf_wake_ops uf_wake_board = {
	.read = uf_wake_read, .update = uf_wake_update,
	.settle = uf_wake_settle, .wait = uf_wake_wait,
};

static int uf_wake_show(struct seq_file *seq, void *unused)
{
	static const char * const steps[] = {
		"check", "lane", "assert", "release", "poll", "read", "complete"
	};
	struct uf_wake *w = seq->private;
	const struct uf_wake_report *r = &w->report;

	if (!rtnl_trylock())
		return -EBUSY;
	if (!w->ran) {
		seq_puts(seq, "wake=not-run\n");
		goto out;
	}
	seq_printf(seq, "wake=%s step=%s error=%d touched=%u restore_error=%d\n",
		   r->error ? "failed" : "awake", steps[r->step], r->error,
		   r->touched, r->restore_error);
	if (!r->touched)
		goto out;
	seq_printf(seq, "assert_seen=%u polls=%u rst_done=%u v2analog_before=%u v2analog_after=%u\n",
		   r->assert_seen, r->polls, r->done, r->flag_before, r->flag_after);
	seq_printf(seq, "reset_lane=0x%08x reset_assert=0x%08x reset_release=0x%08x early_state=0x%08x\n",
		   r->lane_reset, r->assert_reset, r->release_reset, r->early_state);
	seq_printf(seq, "lan_link_before=0x%02x lan_link_after=0x%02x\n",
		   r->link_before, r->link_after);
	if (r->done)
		seq_printf(seq, "bist=0x%08x onu_state=0x%08x\n", r->bist, r->state_word);
	if (r->gtc.valid)
		seq_printf(seq, "state_code=%u superframe=%u opt_raw=%u opt_en=%u opt_pol=%u cdr_raw=%u cdr_en=%u cdr_pol=%u\n",
			   r->gtc.state, r->gtc.superframe,
			   r->gtc.optical & 1, (r->gtc.optical >> 1) & 1, r->gtc.optical >> 2,
			   r->gtc.cdr & 1, (r->gtc.cdr >> 1) & 1, r->gtc.cdr >> 2);
out:
	rtnl_unlock();
	return 0;
}

static int uf_wake_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_wake_show, inode->i_private);
}

static ssize_t uf_wake_write(struct file *file, const char __user *data,
			     size_t count, loff_t *pos)
{
	struct uf_wake *w = ((struct seq_file *)file->private_data)->private;
	struct uf_controller *c = w->sw->gpon;
	char token[sizeof(UF_WAKE_TOKEN)] = { 0 };
	int err = 0;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || count != sizeof(UF_WAKE_TOKEN) - 1)
		return -EINVAL;
	if (copy_from_user(token, data, count))
		return -EFAULT;
	if (memcmp(token, UF_WAKE_TOKEN, count))
		return -EINVAL;
	if (!rtnl_trylock())
		return -EBUSY;
	/* A refusal before the first write leaves the attempt available. */
	if (w->ran && w->report.touched)
		err = -EALREADY;
	else if (!c || c->net.conduit || !c->net.pon || netif_running(c->net.pon) ||
		 c->io.requested || c->io.running)
		err = -EBUSY;
	if (!err) {
		w->started = false;
		err = uf_wake_run(w, &uf_wake_board, &w->report);
		w->ran = true;
		dev_info(w->sw->dev, "UF-WIFI MAC wake test: error %d, restore %d\n",
			 w->report.error, w->report.restore_error);
	}
	rtnl_unlock();
	return err ? err : count;
}

static const struct file_operations uf_wake_fops = {
	.owner = THIS_MODULE, .open = uf_wake_open, .read = seq_read,
	.write = uf_wake_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_wake_remove(void *entry)
{
	debugfs_remove(entry);
}

void rtl9607c_wake_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_wake *w = devm_kzalloc(dev, sizeof(*w), GFP_KERNEL);

	if (!w)
		return;
	w->sw = sw;
	if (devm_add_action_or_reset(dev, uf_wake_remove,
			debugfs_create_file("uf_wake", 0600, NULL, w, &uf_wake_fops)))
		return;
	dev_info(dev, "UF-WIFI MAC wake test available, one attempt per boot\n");
}
