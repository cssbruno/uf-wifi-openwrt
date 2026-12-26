// SPDX-License-Identifier: GPL-2.0-only
/* Receive-only fiber test with the laser blocked, in its own RAM image.
 * Nothing runs at probe. Root starts it once per boot with the exact token.
 */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/int_log.h>
#include <linux/io.h>
#include <linux/ktime.h>
#include <linux/netdevice.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/unaligned.h>
#include <linux/workqueue.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_controller.h"
#include "rtl9607c_receive.h"

#define UF_RX_BANK	0x18003308	/* Bank 0 direction, then data */
#define UF_RX_RESET_US	50000
#define UF_RX_PERIOD	(2 * HZ)

struct uf_receive {
	struct rtl960x_dsa *sw;
	void __iomem *bank;
	struct delayed_work work;
	struct uf_rx_profile profile;
	struct uf_rx_report report;
	ktime_t deadline;
	int profile_error;
	bool polling, ran, gone;
};

static int uf_receive_read(void *ctx, unsigned int reg, unsigned int *value)
{
	struct uf_receive *p = ctx;

	return regmap_read(p->sw->map, reg, value);
}

static int uf_receive_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct uf_receive *p = ctx;

	return regmap_update_bits(p->sw->map, reg, mask, value);
}

static int uf_receive_bank_read(void *ctx, unsigned int *dir, unsigned int *data)
{
	struct uf_receive *p = ctx;

	/* Same accessor as the GPIO driver for this bank. */
	*dir = ioread32(p->bank);
	*data = ioread32(p->bank + 4);
	return 0;
}

/* No other user of bank 0 exists in this image. */
static int uf_receive_bank_write(void *ctx, int data, unsigned int value)
{
	struct uf_receive *p = ctx;

	iowrite32(value, p->bank + (data ? 4 : 0));
	return 0;
}

static void uf_receive_settle(void *ctx)
{
	usleep_range(500, 700);
}

static void uf_receive_poll(void *ctx)
{
	usleep_range(100, 150);
}

static void uf_receive_wait(void *ctx, unsigned int ms)
{
	msleep(ms);
}

static void uf_receive_lane_settle(void *ctx)
{
	struct uf_receive *p = ctx;

	p->polling = false;
	usleep_range(10000, 11000);
}

static int uf_receive_lane_wait(void *ctx)
{
	struct uf_receive *p = ctx;

	if (!p->polling) {
		p->polling = true;
		p->deadline = ktime_add_us(ktime_get(), UF_RX_RESET_US);
	} else if (ktime_after(ktime_get(), p->deadline)) {
		return -ETIMEDOUT;
	}
	usleep_range(100, 200);
	return 0;
}

static const struct uf_rx_ops uf_receive_board = {
	.chip = {
		.pins = {
			.read = uf_receive_read, .update = uf_receive_update,
			.bank = uf_receive_bank_read, .settle = uf_receive_settle,
		},
		.bank_write = uf_receive_bank_write, .poll = uf_receive_poll,
		.wait = uf_receive_wait,
	},
	.wake = {
		.read = uf_receive_read, .update = uf_receive_update,
		.settle = uf_receive_lane_settle, .wait = uf_receive_lane_wait,
	},
};

/* The two factory partitions only, as in the controller's own reader. */
static int uf_receive_block(void *ctx, unsigned int offset, unsigned char *block)
{
	void __iomem *rom;

	if (offset % UF_EU_BLOCK ||
	    !((offset >= 0x44000 && offset < 0x80000) ||
	      (offset >= 0x1fe0000 && offset < 0x1ff0000)))
		return -ERANGE;
	rom = ioremap(0x14000000U + offset, UF_EU_BLOCK);
	if (!rom)
		return -ENODEV;
	memcpy_fromio(block, rom, UF_EU_BLOCK);
	memcpy_fromio(ctx, rom, UF_EU_BLOCK);
	iounmap(rom);
	return memcmp(block, ctx, UF_EU_BLOCK) ? -EIO : 0;
}

/* Keep only what the receiver needs. The laser values are dropped. */
static int uf_receive_load(struct uf_rx_profile *out)
{
	struct uf_eu_work *work = kvzalloc(sizeof(*work), GFP_KERNEL);
	struct uf_europa *factory = kzalloc(sizeof(*factory), GFP_KERNEL);
	unsigned char *confirm = kmalloc(UF_EU_BLOCK, GFP_KERNEL);
	int err = work && factory && confirm ?
		  uf_europa_load(confirm, uf_receive_block, work, factory) : -ENOMEM;

	if (!err) {
		const unsigned char *file = work->file[0];

		memcpy(out->a4, factory->a4, sizeof(out->a4));
		memcpy(out->bias, file + 768, sizeof(out->bias));
		memcpy(out->user, file + 1385, sizeof(out->user));
		out->zero = get_unaligned_be32(file + 1362);
		out->square = get_unaligned_be32(file + 1350);
		out->slope = get_unaligned_be32(file + 1354);
		out->offset = get_unaligned_be32(file + 1358);
	}
	kvfree_sensitive(work, sizeof(*work));
	kfree_sensitive(factory);
	kfree_sensitive(confirm);
	return err;
}

static void uf_receive_work(struct work_struct *work)
{
	struct uf_receive *p = container_of(to_delayed_work(work), struct uf_receive, work);
	bool ran = rtnl_trylock();

	if (ran) {
		if (p->report.step == UF_RX_RUNNING)
			uf_rx_watch(p, &uf_receive_board, &p->profile, &p->report);
		if (p->report.step != UF_RX_RUNNING)
			p->gone = true;
		rtnl_unlock();
	}
	if (!READ_ONCE(p->gone))
		/* A busy lock must not skip the laser check for a whole period. */
		schedule_delayed_work(&p->work, ran ? UF_RX_PERIOD : 1);
}

static void uf_receive_power(struct seq_file *seq, const char *name, unsigned int nw)
{
	int centi = nw ? (int)(((u64)intlog10(nw) * 1000) >> 24) - 6000 : 0;

	if (nw)
		seq_printf(seq, " %s=%s%d.%02d", name, centi < 0 ? "-" : "",
			   abs(centi) / 100, abs(centi) % 100);
	else
		seq_printf(seq, " %s=none", name);
}

static int uf_receive_show(struct seq_file *seq, void *unused)
{
	static const char * const steps[] = {
		"check", "hold", "chip", "optics", "analog", "mac", "finish", "running", "stopped"
	};
	struct uf_receive *p = seq->private;
	const struct uf_rx_report *r = &p->report;
	const struct uf_rx_sample *s = &r->now;

	if (!rtnl_trylock())
		return -EBUSY;
	if (!p->ran && !r->error && !p->profile_error) {
		seq_puts(seq, "receive=not-run\n");
		goto out;
	}
	seq_printf(seq, "receive=%s signal=%s error=%d failed_at=%s stop_error=%d profile_error=%d\n",
		   steps[r->step], uf_rx_verdict(r), r->error,
		   r->error ? steps[r->failed_at] : "none", r->stop_error, p->profile_error);
	if (!r->touched)
		goto out;
	seq_printf(seq, "chip_ready=%u settings_changed_by_chip=%u relocked=%u mac_step=%u mac_done=%u mac_polls=%u\n",
		   r->ready, r->differs, r->relocked, r->mac.step, r->mac.done, r->mac.polls);
	seq_printf(seq, "lan_link_before=0x%02x lan_link_after=0x%02x\n", r->link_before, r->link_after);
	if (!r->samples)
		goto out;
	seq_printf(seq, "samples=%u locked_samples=%u los=%u lof=%u lom=%u state=%u superframe=%u moving=%u\n",
		   r->samples, r->locked, s->level & 1, (s->level >> 1) & 1, (s->level >> 3) & 1,
		   s->state & 0xf, s->frame, s->moving);
	seq_puts(seq, "power:");
	uf_receive_power(seq, "rx_dbm", s->nanowatt);
	uf_receive_power(seq, "best_dbm", r->best_nw);
	seq_printf(seq, " rx_nw=%u kelvin=%u\n", s->nanowatt, s->kelvin);
	seq_printf(seq, "receiver: readings=%u microvolt=%u adc=%u zero=%u full=%u high=%u low=%u los_input=%s\n",
		   s->readings, s->microvolt, s->adc[0], s->adc[1], s->adc[2], s->adc[3], s->adc[4],
		   r->los_off ? "ignored" : "used");
	seq_printf(seq, "laser: enables=%s tx_dis=%u tx_signal=%u\n",
		   s->control & UF_RX_LASER ? "ON" : "off", (s->pins >> 3) & 1, (s->signal >> 4) & 1);
	seq_printf(seq, "raw 701008=%08x 701010=%08x 701040=%08x 040a74=%08x 040030=%08x 040e54=%08x 254=%02x 383=%02x 3c2=%02x\n",
		   s->level, s->state, s->los, s->lane_raw, s->clock, s->flag,
		   s->control, s->pins, s->signal);
out:
	rtnl_unlock();
	return 0;
}

static int uf_receive_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_receive_show, inode->i_private);
}

static int uf_receive_begin(struct uf_receive *p)
{
	struct uf_controller *c = p->sw->gpon;
	int err;

	if (p->ran)
		return -EALREADY;
	if (!c || c->net.conduit || !c->net.pon || netif_running(c->net.pon) ||
	    c->io.requested || c->io.running)
		return -EBUSY;
	p->profile_error = uf_receive_load(&p->profile);
	if (p->profile_error)
		return p->profile_error;
	err = uf_rx_begin(p, &uf_receive_board, &p->profile, &p->report);
	/* A refusal before the first write leaves the attempt available. */
	p->ran = p->report.touched;
	if (!err)
		schedule_delayed_work(&p->work, 0);
	return err;
}

static ssize_t uf_receive_write(struct file *file, const char __user *data,
				size_t count, loff_t *pos)
{
	struct uf_receive *p = ((struct seq_file *)file->private_data)->private;
	char word[32] = { 0 };
	int err;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || !count || count >= sizeof(word))
		return -EINVAL;
	if (copy_from_user(word, data, count))
		return -EFAULT;
	if (rtnl_lock_killable())
		return -EINTR;
	if (!strcmp(word, "receive-laser-blocked\n"))
		err = uf_receive_begin(p);
	else if (!strcmp(word, "relock\n"))
		err = uf_rx_relock(p, &uf_receive_board, &p->report);
	else if (!strcmp(word, "ignore-los\n") || !strcmp(word, "use-los\n"))
		err = uf_rx_los(p, &uf_receive_board, &p->report, word[0] == 'i');
	else if (!strcmp(word, "stop\n"))
		err = p->report.step == UF_RX_RUNNING ?
		      uf_rx_stop(p, &uf_receive_board, &p->report) : -EALREADY;
	else
		err = -EINVAL;
	rtnl_unlock();
	return err ? err : count;
}

static const struct file_operations uf_receive_fops = {
	.owner = THIS_MODULE, .open = uf_receive_open, .read = seq_read,
	.write = uf_receive_write, .llseek = seq_lseek, .release = single_release,
};

struct uf_receive_node {
	struct uf_receive *p;
	struct dentry *entry;
};

static void uf_receive_remove(void *data)
{
	struct uf_receive_node *node = data;
	struct uf_receive *p = node->p;

	debugfs_remove(node->entry);
	WRITE_ONCE(p->gone, true);
	cancel_delayed_work_sync(&p->work);
	if (p->report.step == UF_RX_RUNNING)
		uf_rx_stop(p, &uf_receive_board, &p->report);
	memzero_explicit(&p->profile, sizeof(p->profile));
}

void rtl9607c_receive_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_receive *p = devm_kzalloc(dev, sizeof(*p), GFP_KERNEL);
	struct uf_receive_node *node = devm_kzalloc(dev, sizeof(*node), GFP_KERNEL);

	if (!p || !node)
		return;
	p->sw = sw;
	INIT_DELAYED_WORK(&p->work, uf_receive_work);
	/* The GPIO driver owns this range. Map it again for direct access. */
	p->bank = devm_ioremap(dev, UF_RX_BANK, 8);
	if (!p->bank)
		return;
	node->p = p;
	node->entry = debugfs_create_file("uf_receive", 0600, NULL, p, &uf_receive_fops);
	if (devm_add_action_or_reset(dev, uf_receive_remove, node))
		return;
	dev_info(dev, "UF-WIFI receive-only test available, laser blocked, one start per boot\n");
}
