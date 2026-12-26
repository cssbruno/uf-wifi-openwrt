/* SPDX-License-Identifier: GPL-2.0-only */
/* Private platform and software nodes. The numerical test rates and
 * synthetic client say nothing about the installed transceiver. */
#include <linux/platform_device.h>
#include "rtl8290_status.h"

static const u32 guest_i2c_reg[] = { 0xb4, 4 };
static const struct property_entry guest_master_props[] = {
	PROPERTY_ENTRY_U32_ARRAY("reg", guest_i2c_reg),
	PROPERTY_ENTRY_U32("realtek,scl", 0),
	{}
};
static const struct property_entry guest_channel_props[] = {
	PROPERTY_ENTRY_U32("reg", 0),
	PROPERTY_ENTRY_U32("clock-frequency", 100000),
	{}
};
static const struct software_node guest_master = {
	.name = "uf-guest-master", .properties = guest_master_props,
};
static const struct software_node guest_channel = {
	.name = "uf-guest-channel", .parent = &guest_master, .properties = guest_channel_props,
};
static const struct software_node * const guest_nodes[] = {
	&guest_master, &guest_channel, NULL,
};

static struct uf_status_claim guest_status;
static struct {
	unsigned int refused, conflicts, releases, binds, blocked, checked, transfers, lost, refs;
} status_lab;

static struct uf_status_profile guest_status_profile(void)
{
	return (struct uf_status_profile){
		.policy = UF_STATUS_RTL8290_I2C0, .channel = software_node_fwnode(&guest_channel),
		.address = 0x55, .reference_hz = 62500000, .bus_hz = 100000,
	};
}

static void guest_nodes_drop(void *ctx)
{
	software_node_unregister_node_group(guest_nodes);
}

static void guest_master_drop(void *ctx)
{
	platform_device_unregister(ctx);
}

static void guest_client_drop(void *ctx)
{
	if (guest_status.self)
		WARN_ON(uf_status_release(&guest_status));
}

static int guest_bus_register(void)
{
	struct uf_status_profile profile;
	struct platform_device_info info = {
		.name = "uf-virtual-master", .id = PLATFORM_DEVID_NONE, .parent = root,
	};
	struct platform_device *master;
	int rc;

	rc = software_node_register_node_group(guest_nodes);
	if (rc)
		return rc;
	rc = devm_add_action_or_reset(root, guest_nodes_drop, NULL);
	if (rc)
		return rc;
	info.fwnode = software_node_fwnode(&guest_master);
	master = platform_device_register_full(&info);
	if (IS_ERR(master))
		return PTR_ERR(master);
	rc = devm_add_action_or_reset(root, guest_master_drop, master);
	if (rc)
		return rc;
	guest_bus.dev.parent = &master->dev;
	profile = guest_status_profile();
	/* Firmware can exist before the bus. Do not guess an adapter number. */
	if (uf_status_reserve(&guest_status, root, &profile) != -ENODEV || guest_status.self)
		return -EPROTO;
	status_lab.refused++;
	device_set_node(&guest_bus.dev, profile.channel);
	return devm_i2c_add_adapter(root, &guest_bus);
}

static int guest_client_init(void)
{
	const struct uf_status_profile profile = guest_status_profile();
	struct uf_status_claim other = {};
	unsigned int refs = kref_read(&guest_bus.dev.kobj.kref);
	unsigned int i;
	int rc;

	status_lab.refs = refs;
	rc = devm_add_action_or_reset(root, guest_client_drop, NULL);
	if (rc)
		return rc;
	for (i = 0; i < 10; i++) {
		struct uf_status_profile p = profile;
		struct device *sw = root;

		switch (i) {
		case 0: p.channel = NULL; break;
		case 1: p.policy = UF_STATUS_UNKNOWN; break;
		case 2: p.address = 0x54; break;
		case 3: p.reference_hz = 0; break;
		case 4: p.bus_hz = 0; break;
		case 5: p.reference_hz++; break;
		case 6: p.bus_hz = 125000; break;
		case 7: p.channel = software_node_fwnode(&guest_master); break;
		case 8: sw = guest_bus.dev.parent; break;
		case 9: eu.unsupported = 1; break;
		}
		rc = uf_status_reserve(&guest_status, sw, &p);
		eu.unsupported = 0;
		if (rc != (i < 6 ? -EINVAL : -ENODEV) || guest_status.self ||
		    guest_status.bus || guest_status.client ||
		    kref_read(&guest_bus.dev.kobj.kref) != refs)
			return -EPROTO;
		status_lab.refused++;
	}
	for (i = 0; i < 3; i++) {
		rc = uf_status_reserve(&guest_status, root, &profile);
		if (rc)
			return rc;
		if (guest_status.bus != &guest_bus || guest_status.client->addr != 0x55 ||
		    uf_status_reserve(&guest_status, root, &profile) != -EBUSY)
			return -EPROTO;
		if (i == 2)
			break;
		other = guest_status;
		if (uf_status_release(&other) != -ESTALE)
			return -EPROTO;
		other = (struct uf_status_claim){};
		rc = uf_status_reserve(&other, root, &profile);
		if (!rc)
			uf_status_release(&other);
		if (rc != -EBUSY || other.client || !device_is_registered(&guest_status.client->dev))
			return -EPROTO;
		status_lab.conflicts++;
		/* Removal before binding must not lead to a second unregister. */
		if (i)
			i2c_unregister_device(guest_status.client);
		rc = uf_status_release(&guest_status);
		if (rc != (i ? -ENODEV : 0) || guest_status.self || guest_status.client ||
		    guest_status.bus || uf_status_release(&guest_status) != -ESTALE ||
		    kref_read(&guest_bus.dev.kobj.kref) != refs)
			return -EPROTO;
		status_lab.releases++;
	}
	return eu.attempts || eu.samples || lane.enables || status_lab.transfers ? -EPROTO : 0;
}

static int guest_status_bind(void)
{
	struct uf_eu_target copy = guest_target;
	struct uf_status_claim stale;
	int rc;

	ASSERT_RTNL();
	copy.status_bus = &guest_bus;
	if (uf_status_bind(&guest_status, ctl, &copy) != -EBUSY || copy.status_client)
		return -EPROTO;
	copy.status_bus = NULL;
	for (;;) {
		rc = uf_status_bind(&guest_status, ctl, &guest_target);
		if (rc)
			return rc;
		status_lab.binds++;
		if (uf_status_bind(&guest_status, ctl, &copy) != -EBUSY ||
		    uf_status_release(&guest_status) != -EBUSY || copy.status_client ||
		    guest_target.status_client != guest_status.client || status_lab.transfers)
			return -EPROTO;
		stale = guest_status;
		if (uf_status_unbind(&stale, ctl) != -ESTALE)
			return -EPROTO;
		if (status_lab.binds == 2)
			return 0;
		if (uf_status_unbind(&guest_status, ctl) || guest_target.status_client)
			return -EPROTO;
	}
}

static int guest_status_preflight(const struct uf_scheduler *ops)
{
	struct uf_optics optics = *ops->optics;
	struct uf_scheduler copy = *ops;
	struct uf_eu_target target = guest_target;
	unsigned int i, enables = lane.enables;

	copy.optics = &optics;
	for (i = 0; i < 5; i++) {
		switch (i) {
		case 0: optics.calibration = &target; break;
		case 1: guest_target.status_client = NULL; break;
		case 2: guest_target.status_bus = &guest_bus; break;
		case 3: guest_status.profile.bus_hz = 125000; break;
		case 4: eu.unsupported = 1; break;
		}
		if (uf_status_attach(&guest_status, ctl, gmac, &copy) !=
		    (i < 3 ? -ESTALE : -ENODEV))
			return -EPROTO;
		optics.calibration = &guest_target;
		guest_target = target;
		guest_status.profile.bus_hz = 100000;
		eu.unsupported = 0;
		if (lane.enables != enables || status_lab.transfers || ctl->io.monitor.status_bus ||
		    ctl->io.monitor.status_client || ctl->net.conduit)
			return -EPROTO;
		status_lab.checked++;
	}
	return 0;
}

static int guest_status_busy(void)
{
	if (uf_status_unbind(&guest_status, ctl) != -EBUSY ||
	    guest_target.status_client != guest_status.client ||
	    ctl->io.monitor.status_client != guest_status.client ||
	    ctl->io.monitor.status_bus != &guest_bus)
		return -EPROTO;
	status_lab.blocked++;
	return 0;
}

/* The test adapter belongs to THIS_MODULE. Drop its reference before
 * delete_module, not from the exit hook that the reference would block. */
static int guest_status_finish(void)
{
	int rc;

	rtnl_lock();
	rc = ctl->io.power_fault && !ctl->net.conduit ?
		uf_status_unbind(&guest_status, ctl) : -EBUSY;
	rtnl_unlock();
	if (rc)
		return rc;
	rc = uf_status_release(&guest_status);
	if (rc)
		return rc;
	if (guest_status.client || guest_status.bus || guest_target.status_client ||
	    kref_read(&guest_bus.dev.kobj.kref) != status_lab.refs)
		return -EPROTO;
	status_lab.releases++;
	return 0;
}

static int guest_status_summary(char *buf, const struct kernel_param *param)
{
#ifdef UF_EU_TRIES
	if (!status_lab.lost)
		return -EPROTO;
#endif
	if (status_lab.refused != 11 || status_lab.conflicts != 2 || status_lab.releases != 3 ||
	    status_lab.binds != 2 || status_lab.checked != 5 || status_lab.blocked != 2 ||
	    !status_lab.transfers || guest_status.self || guest_target.status_client)
		return -EPROTO;
	return sysfs_emit(buf, "statusbus=v1 refused=%u conflicts=%u released=%u bound=%u preflight=%u retained=%u\n",
			  status_lab.refused, status_lab.conflicts, status_lab.releases,
			  status_lab.binds, status_lab.checked, status_lab.blocked);
}

static const struct kernel_param_ops guest_status_ops = { .get = guest_status_summary };
module_param_cb(status_bus, &guest_status_ops, NULL, 0400);
