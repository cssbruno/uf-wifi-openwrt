// SPDX-License-Identifier: GPL-2.0-only
/* Root writes a digit for each of the six lights to /sys/kernel/debug/uf_lights,
 * 0 for off, 1 for on, 2 for slow and 3 for fast blinking.
 * Until then nothing touches the lights, see rtl9607c_lights.h. */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_lights.h"

void rtl9607c_lights_debugfs(struct device *dev, struct rtl960x_dsa *sw);

struct uf_lights {
	struct regmap *map;
	struct mutex lock;
	struct delayed_work blink;
	unsigned int tick;
	struct dentry *entry;
	bool ready;
	char state[UF_LIGHTS_LINE];	/* The last order, empty before the first one */
};

static int uf_lights_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	return regmap_update_bits(ctx, reg, mask, value);
}

static void uf_lights_next(struct uf_lights *l, unsigned int step)
{
	if (!step)
		return;
	l->tick = (l->tick + step) & 7;
	schedule_delayed_work(&l->blink, msecs_to_jiffies(step * UF_LIGHTS_TICK_MS));
}

/* Writers cancel this work synchronously before changing the order. Never
 * take their mutex here. The read side sees the order, not the current edge. */
static void uf_lights_blink(struct work_struct *work)
{
	struct uf_lights *l = container_of(to_delayed_work(work), struct uf_lights, blink);
	char frame[UF_LIGHTS_LINE];
	unsigned int step = uf_lights_frame(l->state, l->tick, frame);

	if (uf_lights_set(l->map, uf_lights_update, true, frame)) {
		/* Retry the same frame without repeating the pin setup. */
		schedule_delayed_work(&l->blink, msecs_to_jiffies(1000));
		return;
	}
	uf_lights_next(l, step);
}

static int uf_lights_show(struct seq_file *seq, void *unused)
{
	struct uf_lights *l = seq->private;

	mutex_lock(&l->lock);
	seq_puts(seq, l->state[0] ? l->state : "untouched\n");
	mutex_unlock(&l->lock);
	return 0;
}

static int uf_lights_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_lights_show, inode->i_private);
}

static ssize_t uf_lights_write(struct file *file, const char __user *data, size_t count, loff_t *pos)
{
	struct uf_lights *l = ((struct seq_file *)file->private_data)->private;
	char line[UF_LIGHTS_LINE] = {};
	char frame[UF_LIGHTS_LINE];
	unsigned int step;
	int err;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || !count || count >= sizeof(line))
		return -EINVAL;
	if (copy_from_user(line, data, count))
		return -EFAULT;
	err = strlen(line) == count ? uf_lights_parse(line) : -EINVAL;
	if (err)
		return err;
	step = uf_lights_frame(line, 0, frame);
	mutex_lock(&l->lock);
	cancel_delayed_work_sync(&l->blink);
	err = uf_lights_set(l->map, uf_lights_update, l->ready, frame);
	if (!err) {
		l->ready = true;
		memcpy(l->state, line, sizeof(line));
		l->tick = 0;
		uf_lights_next(l, step);
	} else if (l->ready) {
		/* A failed write may have changed only half the row. Restore it. */
		l->tick = 0;
		schedule_delayed_work(&l->blink, 0);
	}
	mutex_unlock(&l->lock);
	if (err)
		return err;
	*pos += count;
	return count;
}

static const struct file_operations uf_lights_fops = {
	.owner = THIS_MODULE, .open = uf_lights_open, .read = seq_read,
	.write = uf_lights_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_lights_remove(void *data)
{
	struct uf_lights *l = data;

	/* Waits for whoever still has the file open in a call. */
	debugfs_remove(l->entry);
	cancel_delayed_work_sync(&l->blink);
}

void rtl9607c_lights_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_lights *l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);

	if (!l)
		return;
	l->map = sw->map;
	mutex_init(&l->lock);
	INIT_DELAYED_WORK(&l->blink, uf_lights_blink);
	l->entry = debugfs_create_file("uf_lights", 0600, NULL, l, &uf_lights_fops);
	if (devm_add_action_or_reset(dev, uf_lights_remove, l))
		dev_warn(dev, "UF-WIFI lights left alone\n");
}
