// SPDX-License-Identifier: GPL-2.0-only
/* Switch for the laser of the UF-WIFI, only in the fiber images.
 *
 * Nothing runs at probe or when a file is read. Root writes one order, see
 * rtl9607c_panel.h. The line is opened dark, and only then ordered up. */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/mutex.h>
#include <linux/reboot.h>
#include <linux/reset.h>
#include <linux/rtnetlink.h>
#include <linux/seq_file.h>
#include <linux/slab.h>
#include <linux/string.h>
#include <linux/uaccess.h>
#include <net/dsa.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_controller.h"
#include "rtl9607c_fiber.h"
#include "rtl9607c_panel.h"

void rtl9607c_panel_debugfs(struct device *dev, struct rtl960x_dsa *sw);

static_assert(UF_PANEL_PASSWORD == UF_FIBER_PASSWORD);
static_assert(UF_PANEL_LAST_VID < UF_DSA_FIRST_VID);

struct uf_panel {
	struct rtl960x_dsa *sw;
	struct mutex lock;		/* one order at a time, taken before RTNL */
	struct notifier_block reboot;
	struct uf_fiber fiber;
	struct uf_europa *factory;	/* second reading of the unit's data */
	struct uf_ponip packet;		/* memory and resets of the packet buffer */
	struct dentry *entry;
	int error;			/* of the last order */
	bool open, gone;
};

/* Also the second attempt after a stop that could not be confirmed. */
static int uf_panel_off(struct uf_panel *p)
{
	int err;

	lockdep_assert_held(&p->lock);
	if (!p->open)
		return 0;
	rtnl_lock();
	err = uf_fiber_order(&p->fiber, false);
	rtnl_unlock();
	if (err)
		dev_warn(p->sw->dev, "UF-WIFI fiber stop reported %d\n", err);
	/* The close decides. It repeats the stop of the laser chip if the chip
	 * does not read dark. */
	err = uf_fiber_close(&p->fiber);
	if (!err)
		p->open = false;
	return err;
}

static int uf_panel_on(struct uf_panel *p, const struct uf_panel_order *order)
{
	struct dsa_port *cpu;
	struct uf_fiber_board board = {
		.dev = p->sw->dev, .reference = p->factory, .packet = &p->packet,
	};
	struct uf_fiber_service service = {
		.vid = order->vid, .priority = order->priority, .password = order->secret ? order->password : NULL,
	};
	int err;

	lockdep_assert_held(&p->lock);
	if (p->open)
		return -EBUSY;
	dsa_switch_for_each_cpu_port(cpu, p->sw->ds)
		board.lower = cpu->conduit;
	if (!board.lower)
		return -ENODEV;
	if (!p->factory || !p->packet.up)
		return -ENODATA;
	err = uf_fiber_open(&p->fiber, p->sw->gpon, &board, &service);
	/* An opening that could not be undone still holds the pins, dark. */
	p->open = !err || p->fiber.line.stage;
	if (err)
		return err;
	rtnl_lock();
	err = uf_fiber_order(&p->fiber, true);
	rtnl_unlock();
	if (err)
		uf_panel_off(p);
	return err;
}

/* The session changes these values under RTNL, which a start holds for
 * seconds. The page has to show something then, and one stale value in the
 * line harms nobody. The lock of the orders keeps the line itself here. */
static const char *uf_panel_state(const struct uf_panel *p)
{
	static const char * const phase[] = {
		[UF_S_IDLE] = "ended", [UF_S_WAIT] = "waiting",
		[UF_S_ATTACHED] = "receiving", [UF_S_RUN] = "running",
	};

	if (!p->open)
		return "off";
	if (READ_ONCE(p->fiber.line.stage) != UF_UP_OPEN)
		return "stuck";
	return phase[READ_ONCE(p->fiber.line.session.phase)];
}

/* As in onu_guard. */
static const char *uf_panel_cause(const struct uf_panel *p)
{
	static const char * const cause[] = {
		[UF_TRIP_NONE] = "none", [UF_TRIP_TIMEOUT] = "timeout",
		[UF_TRIP_SUPPLY] = "supply", [UF_TRIP_INHIBIT] = "inhibit",
		[UF_TRIP_PROFILE] = "profile", [UF_TRIP_LANE] = "lane",
		[UF_TRIP_QUALIFY] = "qualify", [UF_TRIP_SIGNAL] = "signal",
		[UF_TRIP_FRAME] = "frame", [UF_TRIP_ISOLATION] = "isolation",
		[UF_TRIP_DMA] = "dma", [UF_TRIP_OMCC] = "omcc",
		[UF_TRIP_DATA] = "data", [UF_TRIP_SHUTDOWN] = "shutdown",
		[UF_TRIP_ACTIVATION] = "activation", [UF_TRIP_IRQ] = "irq",
		[UF_TRIP_WATCHDOG] = "watchdog", [UF_TRIP_BURST] = "burst",
		[UF_TRIP_DEACTIVATED] = "deactivated", [UF_TRIP_DISABLED] = "disabled",
	};

	return p->open ? cause[READ_ONCE(p->fiber.line.session.cause)] : "none";
}

static int uf_panel_show(struct seq_file *seq, void *unused)
{
	struct uf_panel *p = seq->private;
	const struct uf_uplink *u = &p->fiber.line;

	if (!mutex_trylock(&p->lock))
		return -EBUSY;
	seq_printf(seq, "fiber=v1 state=%s error=%d ended=%d restarts=%u releases=%u registration=%u last=%s\n",
		   uf_panel_state(p), p->error, p->open ? READ_ONCE(u->session.last) : 0,
		   p->open ? READ_ONCE(u->session.attempts) : 0, p->open ? READ_ONCE(u->lifted) : 0,
		   (unsigned int)READ_ONCE(p->sw->gpon->state.phase), uf_panel_cause(p));
	mutex_unlock(&p->lock);
	return 0;
}

static int uf_panel_open(struct inode *inode, struct file *file)
{
	return single_open(file, uf_panel_show, inode->i_private);
}

static ssize_t uf_panel_write(struct file *file, const char __user *data, size_t count, loff_t *pos)
{
	struct uf_panel *p = ((struct seq_file *)file->private_data)->private;
	struct uf_panel_order order = {};
	char line[UF_PANEL_LINE] = {};
	int err;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (*pos || !count || count >= sizeof(line))
		return -EINVAL;
	if (copy_from_user(line, data, count)) {
		err = -EFAULT;
		goto out;
	}
	err = strlen(line) == count ? uf_panel_parse(line, &order) : -EINVAL;
	if (err)
		goto out;
	if (mutex_lock_interruptible(&p->lock)) {
		err = -EINTR;
		goto out;
	}
	err = p->gone ? -ENODEV : order.up ? uf_panel_on(p, &order) : uf_panel_off(p);
	p->error = err;
	mutex_unlock(&p->lock);
out:
	memzero_explicit(line, sizeof(line));
	memzero_explicit(&order, sizeof(order));
	if (err)
		return err;
	*pos += count;
	return count;
}

static const struct file_operations uf_panel_fops = {
	.owner = THIS_MODULE, .open = uf_panel_open, .read = seq_read,
	.write = uf_panel_write, .llseek = seq_lseek, .release = single_release,
};

static void uf_panel_resets(struct uf_panel *p)
{
	if (!IS_ERR_OR_NULL(p->packet.block))
		reset_control_put(p->packet.block);
	if (!IS_ERR_OR_NULL(p->packet.clock))
		reset_control_put(p->packet.clock);
	p->packet.block = p->packet.clock = NULL;
}

/* Two buffers of 1 MiB each. Reserved now, while the memory is still in one
 * piece. The engines stay off, and the resets untouched, until an order. */
static int uf_panel_packet(struct uf_panel *p)
{
	int err;

	p->packet.block = reset_control_get_shared(p->sw->dev, "ponpbo");
	p->packet.clock = reset_control_get_shared(p->sw->dev, "ponpbo2");
	err = PTR_ERR_OR_ZERO(p->packet.block) ?: PTR_ERR_OR_ZERO(p->packet.clock);
	if (!err)
		err = uf_ponip_reserve(&p->packet, p->sw->dev, p->sw->map);
	if (err)
		uf_panel_resets(p);
	return err;
}

static void uf_panel_free(struct uf_panel *p)
{
	/* Memory that an engine may still write to is never given back. */
	if (uf_ponip_release(&p->packet))
		return;
	uf_panel_resets(p);
	kfree_sensitive(p->factory);
	kfree(p);
}

/* Called by the blocking reboot chain while I2C and the switch are still
 * available. A netdevice stop alone does not close the lane and packet
 * engines. Exclude a late restart from the userspace retry loop. */
static int uf_panel_reboot(struct notifier_block *nb, unsigned long event, void *data)
{
	struct uf_panel *p = container_of(nb, struct uf_panel, reboot);
	int err;

	if (event != SYS_RESTART && event != SYS_HALT && event != SYS_POWER_OFF)
		return NOTIFY_DONE;
	mutex_lock(&p->lock);
	p->gone = true;
	if (p->open) {
		err = uf_panel_off(p);
		if (err)
			dev_err(p->sw->dev, "UF-WIFI fiber shutdown unconfirmed (%d)\n", err);
		else
			dev_info(p->sw->dev, "UF-WIFI fiber closed before shutdown\n");
	}
	mutex_unlock(&p->lock);
	/* Never free a live DMA buffer or stop other shutdown callbacks. */
	return NOTIFY_DONE;
}

static void uf_panel_remove(void *data)
{
	struct uf_panel *p = data;
	bool held;

	unregister_reboot_notifier(&p->reboot);
	debugfs_remove(p->entry);
	mutex_lock(&p->lock);
	p->gone = true;
	uf_panel_off(p);
	held = p->open;
	mutex_unlock(&p->lock);
	/* The owner still points into this memory, so it is never freed. */
	if (held)
		dev_err(p->sw->dev, "UF-WIFI fiber line not released, kept dark\n");
	else
		uf_panel_free(p);
}

void rtl9607c_panel_debugfs(struct device *dev, struct rtl960x_dsa *sw)
{
	struct uf_panel *p = kzalloc(sizeof(*p), GFP_KERNEL);
	int err;

	if (!p)
		return;
	p->sw = sw;
	mutex_init(&p->lock);
	/* Read now. The image for bank 1 writes settings to the same flash
	 * later, and its bus only starts after every other driver.
	 */
	p->factory = kzalloc(sizeof(*p->factory), GFP_KERNEL);
	err = p->factory ? uf_ctl_profile(p->factory) : -ENOMEM;
	if (err) {
		kfree_sensitive(p->factory);
		p->factory = NULL;
	} else {
		err = uf_panel_packet(p);
	}
	/* Install shutdown before making the first order possible. The devres
	 * action below also unregisters on failure to install the action. */
	p->reboot.notifier_call = uf_panel_reboot;
	if (register_reboot_notifier(&p->reboot)) {
		dev_err(dev, "UF-WIFI shutdown callback unavailable, laser stays off\n");
		uf_panel_free(p);
		return;
	}
	p->entry = debugfs_create_file("uf_fiber", 0600, NULL, p, &uf_panel_fops);
	if (IS_ERR_OR_NULL(p->entry)) {
		unregister_reboot_notifier(&p->reboot);
		dev_err(dev, "UF-WIFI fiber control unavailable (%d)\n", PTR_ERR_OR_ZERO(p->entry) ?: -ENOMEM);
		uf_panel_free(p);
		return;
	}
	if (devm_add_action_or_reset(dev, uf_panel_remove, p))
		return;
	if (err)
		dev_err(dev, "UF-WIFI %s (%d), laser stays off\n", p->factory ?
			"without packet buffer" : "factory data unreadable", err);
	else
		dev_info(dev, "UF-WIFI fiber line available, laser off until ordered\n");
}
