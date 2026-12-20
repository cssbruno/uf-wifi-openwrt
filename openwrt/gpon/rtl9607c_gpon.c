// SPDX-License-Identifier: GPL-2.0-only
/* UF-WIFI rev A. Passive GTC diagnostics on the existing rtl960x DSA map. */
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_gpon.h"

static int uf_read(void *ctx, unsigned int reg, unsigned int *v)
{
	return regmap_read(ctx, reg, v);
}

static int uf_ports_show(struct seq_file *seq, void *unused)
{
	struct rtl960x_dsa *sw = dev_get_drvdata(seq->private);
	struct uf_switch s;
	int err;

	if (!sw)
		return -ENODEV;
	err = uf_read_switch(sw->map, uf_read, &s);
	if (err)
		return err;
	seq_printf(seq, "active=0x%02x link=0x%02x forced=0x%02x\n",
		   s.active, s.link, s.forced);
	return 0;
}

static int uf_gtc_show(struct seq_file *seq, void *unused)
{
	struct rtl960x_dsa *sw = dev_get_drvdata(seq->private);
	struct uf_gtc s;
	int err;

	if (!sw)
		return -ENODEV;
	err = uf_read_gtc(sw->map, uf_read, &s);
	if (err)
		return err;
	seq_printf(seq, "version=0x%08x ready=%u valid=%u\n",
		   s.version, s.ready, s.valid);
	if (s.version == UF_GTC_V1)
		seq_printf(seq, "rst_done=%u soft_rst=%u\n",
			   s.rst_done, s.soft_rst);
	if (!s.valid)
		return 0;
	seq_printf(seq, "state_code=%u superframe=%u filter=%u\n",
		   s.state, s.superframe, s.filter);
	seq_printf(seq, "opt_raw=%u opt_en=%u opt_pol=%u\n",
		   s.optical & 1, (s.optical >> 1) & 1, s.optical >> 2);
	seq_printf(seq, "cdr_raw=%u cdr_en=%u cdr_pol=%u\n",
		   s.cdr & 1, (s.cdr >> 1) & 1, s.cdr >> 2);
	return 0;
}

static int uf_startup_show(struct seq_file *seq, void *unused)
{
	struct rtl960x_dsa *sw = dev_get_drvdata(seq->private);
	struct uf_startup s;
	int err;

	if (!sw)
		return -ENODEV;
	err = uf_startup_read(sw->map, uf_read, &s);
	if (err)
		return err;
	seq_printf(seq, "sds0_mode=0x%02x rst_done=%u soft_rst=%u\n",
		   s.mode, s.rst_done, s.soft_rst);
	return 0;
}

void rtl9607c_gpon_debugfs(struct device *dev)
{
	if (!of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_device_is_compatible(dev->of_node, "realtek,rtl9607c-switch") ||
	    !of_property_read_bool(dev->of_node, "ubnt,gpon-read-only"))
		return;

	/* No probe-time reads. devres removes the files before freeing sw. */
	debugfs_create_devm_seqfile(dev, "uf_ports", NULL, uf_ports_show);
	debugfs_create_devm_seqfile(dev, "uf_gtc", NULL, uf_gtc_show);
	debugfs_create_devm_seqfile(dev, "uf_startup", NULL, uf_startup_show);
	dev_info(dev, "UF-WIFI GPON monitor ready (read-only, on demand)\n");
}
