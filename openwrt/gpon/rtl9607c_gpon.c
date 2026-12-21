// SPDX-License-Identifier: GPL-2.0-only
/* UF-WIFI rev A. Passive GTC diagnostics on the existing rtl960x DSA map. */
#include <linux/debugfs.h>
#include <linux/device.h>
#include <linux/of.h>
#include <linux/seq_file.h>
#include "rtl960x_dsa.h"
#include "rtl9607c_gpon.h"
#include "rtl9607c_controller.h"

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

static int uf_control_query(struct seq_file *seq, enum uf_control_page page,
			    struct uf_control *row)
{
	struct rtl960x_dsa *sw = dev_get_drvdata(seq->private);

	return sw ? uf_control_read(sw->map, uf_read, page, row) : -ENODEV;
}

static int uf_mux_show(struct seq_file *seq, void *unused)
{
	struct uf_control s;
	int err = uf_control_query(seq, UF_MUX, &s);

	if (err)
		return err;
	seq_printf(seq, "mode=0x%02x gpio2=%u gpio4=%u\n",
		   s.mode, (s.bits >> 2) & 1, (s.bits >> 4) & 1);
	return 0;
}

static int uf_clock_show(struct seq_file *seq, void *unused)
{
	struct uf_control s;
	int err = uf_control_query(seq, UF_CLOCK, &s);

	if (err)
		return err;
	seq_printf(seq, "mode=0x%02x stop=%u force155=%u value155=%u force_clk=%u value_clk=%u\n",
		   s.mode, s.bits & 1, (s.bits >> 6) & 1, (s.bits >> 7) & 1,
		   (s.extra >> 13) & 1, (s.extra >> 12) & 1);
	seq_printf(seq, "rstb=%u gpon_rstb=%u ana_rstb=%u inf_rstb=%u rx_rstb=%u tx_rstb=%u txdis_sel=%u\n",
		   (s.bits >> 8) & 1, (s.bits >> 10) & 1, (s.bits >> 11) & 1,
		   (s.extra >> 14) & 1, (s.extra >> 15) & 1, (s.extra >> 16) & 1,
		   (s.bits >> 1) & 1);
	seq_printf(seq, "force125=%u value125=%u force_gmii=%u value_gmii=%u ben_cfg_inv=%u\n",
		   (s.bits >> 4) & 1, (s.bits >> 5) & 1, (s.bits >> 2) & 1,
		   (s.bits >> 3) & 1, (s.extra >> 5) & 1);
	return 0;
}

static int uf_tx_show(struct seq_file *seq, void *unused)
{
	struct uf_control s;
	unsigned int output;
	int err = uf_control_query(seq, UF_TX, &s);

	if (err)
		return err;
	output = s.tx.output;
	seq_printf(seq, "mode=0x%02x txdis_oe=%u txdis_inv=%u txdis_force=%u ben_oe=%u ben_inv=%u\n",
		   s.mode, (output >> 11) & 1, (output >> 8) & 1, (output >> 6) & 3,
		   (output >> 12) & 1, (output >> 2) & 1);
	seq_printf(seq, "txsd_force=%u txsd_inv=%u\n",
		   (output >> 3) & 3, (output >> 5) & 1);
	seq_printf(seq, "ben_force_mode=%u ben_force_value=%u txdis_delay=%u\n",
		   s.tx.force & UF_BEN_MODE, (s.tx.force >> 1) & 1, s.tx.delay >> 4);
	seq_printf(seq, "ben_sync=%u ben_pdown=%u ben_pdown_inv=%u silent_ini=%u\n",
		   (s.tx.burst >> 11) & 1, (s.tx.burst >> 10) & 1,
		   (s.tx.burst >> 9) & 1, (s.tx.burst >> 8) & 1);
	seq_printf(seq, "opt_los_force=%u opt_los_value=%u opt_los_inv=%u cdr_los_inv=%u\n",
		   (output >> 14) & 1, (output >> 13) & 1, (output >> 10) & 1,
		   (output >> 9) & 1);
	return 0;
}

void rtl9607c_gpon_debugfs(struct device *dev)
{
	struct rtl960x_dsa *sw = dev_get_drvdata(dev);
	int err;

	if (!of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_device_is_compatible(dev->of_node, "realtek,rtl9607c-switch") ||
	    !of_property_read_bool(dev->of_node, "ubnt,gpon-read-only"))
		return;

	/* No probe-time reads. devres removes the files before freeing sw. */
	debugfs_create_devm_seqfile(dev, "uf_ports", NULL, uf_ports_show);
	debugfs_create_devm_seqfile(dev, "uf_gtc", NULL, uf_gtc_show);
	debugfs_create_devm_seqfile(dev, "uf_startup", NULL, uf_startup_show);
	debugfs_create_devm_seqfile(dev, "uf_tx_mux", NULL, uf_mux_show);
	debugfs_create_devm_seqfile(dev, "uf_sds_clock", NULL, uf_clock_show);
	debugfs_create_devm_seqfile(dev, "uf_sds_tx", NULL, uf_tx_show);
	dev_info(dev, "UF-WIFI GPON monitor ready (read-only, on demand)\n");

	/* Registration does not attach a scheduler or consume any FIFO. */
	err = rtl9607c_controller_register(dev, sw->map, &sw->gpon);
	if (err)
		dev_err(dev, "UF-WIFI pon0 registration failed: %d\n", err);
	else if ((err = uf_irq_bind(dev, sw->gpon)))
		dev_err(dev, "UF-WIFI switch IRQ unavailable: %d\n", err);
}
