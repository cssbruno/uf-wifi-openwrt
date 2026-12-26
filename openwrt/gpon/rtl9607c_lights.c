// SPDX-License-Identifier: GPL-2.0-only
/* Root writes "off", "waiting" or "online" to /sys/kernel/debug/uf_lights.
 * Until then nothing touches the lights, see rtl9607c_lights.h. */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/mutex.h>
#include <linux/regmap.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_lights.h"

void rtl9607c_lights_debugfs(struct device *dev, struct rtl960x_dsa *sw);

struct uf_lights {
	struct regmap *map;
	struct mutex lock;
	struct dentry *entry;
	bool ready;
	int state;			/* -1 before the first order */
};

static int uf_lights_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	return regmap_update_bits(ctx, reg, mask, value);
}

static int uf_lights_show(struct seq_file *seq, void *unused)
{
	struct uf_lights *l = seq->private;
	int state = READ_ONCE(l->state);

	seq_printf(seq, "%s\n", state < 0 ? "untouched" : uf_lights_states[state].name);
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
	int state, err;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || !count || count >= sizeof(line))
		return -EINVAL;
	if (copy_from_user(line, data, count))
		return -EFAULT;
	state = strlen(line) == count ? uf_lights_parse(line) : -EINVAL;
	if (state < 0)
		return state;
	mutex_lock(&l->lock);
	err = uf_lights_set(l->map, uf_lights_update, l->ready, state);
	if (!err) {
		l->ready = true;
		WRITE_ONCE(l->state, state);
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
}

void rtl9607c_lights_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_lights *l = devm_kzalloc(dev, sizeof(*l), GFP_KERNEL);

	if (!l)
		return;
	l->map = sw->map;
	l->state = -1;
	mutex_init(&l->lock);
	l->entry = debugfs_create_file("uf_lights", 0600, NULL, l, &uf_lights_fops);
	if (devm_add_action_or_reset(dev, uf_lights_remove, l))
		dev_warn(dev, "UF-WIFI lights left alone\n");
}
