// SPDX-License-Identifier: GPL-2.0-only
/* One level IRQ carries all switch sources. This port has no other
 * switch IRQ owner. Never take over an existing mask or clear another
 * source's history. The GIC number comes from the switch DT node.
 */
#include <linux/completion.h>
#include <linux/interrupt.h>
#include <linux/irq.h>
#include <linux/netdevice.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/rtnetlink.h>
#include "rtl9607c_controller.h"

#define SW_CTRL       0x1d000
#define SW_MASK       0x1d00c
#define SW_STATUS     0x1d010
#define SW_GPON       BIT(10)
#define SW_LINK       BIT(0)

static int sample(struct uf_controller *c, unsigned int reg, unsigned int *val)
{
	return uf_word(c, c->gtc.read, reg, val);
}

static int mask_is(struct uf_controller *c, unsigned int expected)
{
	unsigned int val;
	int err = sample(c, SW_MASK, &val);

	return err ? err : val == expected ? 0 : -EBUSY;
}

int uf_irq_idle(struct uf_controller *c)
{
	unsigned int control;
	int err;

	ASSERT_RTNL();
	if (!c->switch_irq)
		return -ENODEV;
	err = sample(c, SW_CTRL, &control);
	if (err)
		return err;
	return control & BIT(0) ? -EINVAL : mask_is(c, 0);
}

static int update_gate(struct uf_controller *c, unsigned int source, bool enable)
{
	int err = 0;

	ASSERT_RTNL();
	if (enable)
		err = uf_irq_idle(c);
	if (!err)
		err = regmap_update_bits(c->map, SW_MASK, source, enable ? source : 0);
	return err ? err : mask_is(c, enable ? source : 0);
}

int uf_irq_route(struct uf_controller *c, bool enable)
{
	if (enable && (!c->io.running || !c->io.requested || !c->io.owns_masks ||
		       c->io.line.irq != c->switch_irq))
		return -ENOLINK;
	return update_gate(c, SW_GPON, enable);
}

int uf_irq_pending(struct uf_controller *c)
{
	unsigned int pending;
	int err = mask_is(c, SW_GPON);

	if (!err)
		err = sample(c, SW_STATUS, &pending);
	if (err)
		return err;
	return !!(pending & SW_GPON);
}

int uf_irq_ack(struct uf_controller *c)
{
	/* W1C. Never use a read-modify-write on pending status. */
	return regmap_write(c->map, SW_STATUS, SW_GPON);
}

struct uf_link_trial {
	struct completion done;
	struct uf_controller *c;
	int result;
};

static irqreturn_t uf_irq_copper(int irq, void *data)
{
	struct uf_link_trial *t = data;
	unsigned int status;
	int err;

	/* One shot even if the source stays latched. The thread must
	 * never acquire RTNL. The caller holds it through free_irq().
	 */
	disable_irq_nosync(irq);
	err = mask_is(t->c, SW_LINK);
	if (!err)
		err = sample(t->c, SW_STATUS, &status);
	t->result = err ? err : (status & SW_LINK) ? 0 : -ENOMSG;
	complete(&t->done);
	return IRQ_HANDLED;
}

/* Verify the physical switch -> GIC -> Linux path from a latched LAN
 * link event. No synthetic IRQ, optical mask, PON writes or LAN reset.
 * Leave the link history available to its owner. Test only on demand.
 */
static int link_trial(struct uf_controller *c)
{
	struct uf_link_trial trial = { .c = c };
	struct uf_startup s;
	struct uf_switch ports;
	int err, restore;

	if (c->net.conduit || !c->net.pon || netif_running(c->net.pon) ||
	    c->io.requested || c->io.running)
		return -EBUSY;
	err = uf_startup_read(c, c->gtc.read, &s);
	if (!err)
		err = uf_read_switch(c, c->gtc.read, &ports);
	if (err)
		return err;
	if (s.mode != UF_MODE_OFF || s.rst_done || s.soft_rst || !(ports.link & 15) ||
	    (ports.link & ~15U))
		return -ENOLINK;
	err = uf_irq_idle(c);
	if (err)
		return err;
	init_completion(&trial.done);
	err = request_threaded_irq(c->switch_irq, NULL, uf_irq_copper,
		IRQF_ONESHOT | IRQF_NO_AUTOEN, "uf-wifi-link-test", &trial);
	if (err)
		return err;
	err = update_gate(c, SW_LINK, true);
	if (!err) {
		enable_irq(c->switch_irq);
		if (wait_for_completion_timeout(&trial.done, msecs_to_jiffies(500)))
			err = trial.result;
		else
			err = -ETIMEDOUT;
	}
	restore = update_gate(c, SW_LINK, false);
	free_irq(c->switch_irq, &trial);
	if (restore)
		return restore;
	if (!err)
		c->link_tests++;
	return err;
}

static ssize_t route_show(struct device *dev, struct device_attribute *a, char *buf)
{
	struct uf_controller *c = container_of(a, struct uf_controller, irq_attr);
	unsigned int mask, pending, ctrl;
	int err;

	if (!rtnl_trylock())
		return -EBUSY;
	err = sample(c, SW_CTRL, &ctrl);
	if (!err)
		err = sample(c, SW_MASK, &mask);
	if (!err)
		err = sample(c, SW_STATUS, &pending);
	if (!err)
		err = sysfs_emit(buf, "irq=%u level_high=%u mask=0x%x link_pending=%u link_tests=%u gpon_routed=%u\n",
				c->switch_irq, !(ctrl & BIT(0)), mask, !!(pending & SW_LINK),
				c->link_tests, c->io.routed);
	rtnl_unlock();
	return err;
}

static ssize_t route_store(struct device *dev, struct device_attribute *a,
			   const char *buf, size_t count)
{
	struct uf_controller *c = container_of(a, struct uf_controller, irq_attr);
	int err;

	if (!capable(CAP_NET_ADMIN))
		return -EPERM;
	if (count != 5 || memcmp(buf, "link\n", 5))
		return -EINVAL;
	if (!rtnl_trylock())
		return -EBUSY;
	err = link_trial(c);
	rtnl_unlock();
	return err ? err : count;
}

int uf_irq_bind(struct device *dev, struct uf_controller *c)
{
	int irq = platform_get_irq_byname(to_platform_device(dev), "switch");
	int err;

	if (irq <= 0)
		return irq ? irq : -ENODEV;
	if (irq_get_trigger_type(irq) != IRQ_TYPE_LEVEL_HIGH)
		return -EINVAL;
	c->switch_irq = irq;
	sysfs_attr_init(&c->irq_attr.attr);
	c->irq_attr.attr.name = "uf_switch_irq";
	c->irq_attr.attr.mode = 0600;
	c->irq_attr.show = route_show;
	c->irq_attr.store = route_store;
	c->irq_attrs[0] = &c->irq_attr.attr;
	c->irq_group.attrs = c->irq_attrs;
	err = devm_device_add_group(dev, &c->irq_group);
	if (err)
		c->switch_irq = 0;
	else
		dev_info(dev, "UF-WIFI switch IRQ %d mapped, sources untouched\n", irq);
	return err;
}
