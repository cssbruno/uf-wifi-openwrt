/* SPDX-License-Identifier: GPL-2.0-only */
/* Independent snapshots for the guest's in-band RX ring and TX DMA.
 * The RX address is a guest token, like in_addr(). The guest never
 * performs MMIO or touches a physical device. */
static struct {
	u32 word[UF_GMAC_FIELDS], flip;
	unsigned int reads, fault_at, mode;
} shared;

static int guest_read_ring(struct uf_gmac_tx_port *p, enum uf_gmac_field field, u32 *value)
{
	ASSERT_RTNL();
	if ((unsigned int)field >= UF_GMAC_FIELDS || p->ndev != gmac)
		return -EINVAL;
	if (gated_fault() >= 24 && ++hw.gated_reads == gated_fault() - 23)
		return -EIO;
	if (++shared.reads == shared.fault_at) {
		switch (shared.mode) {
		case 1: return -EIO;
		case 2: return 1;
		case 3: return 0; /* Success without filling the output. */
		default: *value = shared.word[field] ^ (shared.flip ?: U32_MAX); return 0;
		}
	}
	*value = shared.word[field];
	/* Current offset and poll bit can change between samples. */
	if (field == UF_GMAC_RX_SIZE)
		*value |= (shared.reads & 63) << 16;
	if (field == UF_GMAC_IO)
		*value |= (shared.reads >> 3) & 1;
	return 0;
}

static void guest_shared_init(void)
{
	BUILD_BUG_ON(GUEST_IN_SLOTS != 64);
	guest_port.ingress.base = 0x100000;
	guest_port.read_ring = guest_read_ring;
	shared.word[UF_GMAC_IO] = 0x40000030;
	shared.word[UF_GMAC_IO1] = 0x30010000;
	shared.word[UF_GMAC_CMD] = 0xa;
	shared.word[UF_GMAC_TAG] = 0;
	shared.word[UF_GMAC_RX_BASE] = 0x100000;
	shared.word[UF_GMAC_RX_SIZE] = 0x3f00;
	shared.word[UF_GMAC_RX_NUM] = 0x3f103000;
	shared.word[UF_GMAC_TX_BASE] = lower_32_bits(guest_tx.base);
}

static ssize_t uf_gmac_rings_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	return uf_gmac_ring_report(&guest_port, buf);
}
static DEVICE_ATTR_RO(uf_gmac_rings);

static struct attribute *guest_gmac_attrs[] = {
	&dev_attr_uf_gmac_rings.attr, NULL,
};
static const struct attribute_group guest_gmac_group = {
	.attrs = guest_gmac_attrs,
};

static int guest_shared_checks(struct uf_scheduler *ops)
{
	static const u32 required[UF_GMAC_FIELDS] = {
		0x40000030, 0x70010000, BIT(2), BIT(31),
		U32_MAX, 0xff0f, 0xff0000f0, U32_MAX,
	};
	unsigned int i, mode;
	struct uf_gmac_omcc_rx bad;
	int err;

	ASSERT_RTNL();
	shared.reads = 0;
	if (uf_gmac_check_shared(&guest_port) || shared.reads != 16)
		return -EPROTO;
	/* Each required bit must reject drift independently on either pass. */
	for (i = 1; i <= 16; i++) {
		u32 bits = required[(i - 1) % UF_GMAC_FIELDS];

		for (; bits; bits &= bits - 1) {
			shared.reads = shared.mode = 0;
			shared.fault_at = i;
			shared.flip = bits & -bits;
			err = uf_gmac_check_shared(&guest_port);
			shared.fault_at = shared.flip = 0;
			if (err != -ESTALE || shared.reads != i)
				return -EPROTO;
		}
	}
	/* Drift, bus failure, unexpected positive result and missing
	 * output in every field, on either pass, before optical staging. */
	for (mode = 0; mode < 4; mode++) {
		for (i = 1; i <= 16; i++) {
			shared.reads = 0;
			shared.mode = mode;
			shared.fault_at = i;
			err = ctl->attach(ctl, gmac, ops);
			shared.fault_at = 0;
			if (err != (mode == 1 || mode == 2 ? -EIO : -ESTALE) ||
			    shared.reads != i || ctl->net.conduit || guest_rx->owner ||
			    guest_tx.omcc.owner || guest_tx.data.pon || guest_poller.owner)
				return -EPROTO;
		}
	}
	guest_port.read_ring = NULL;
	err = ctl->attach(ctl, gmac, ops);
	guest_port.read_ring = guest_read_ring;
	if (err != -ENODEV)
		return -EPROTO;
	/* RX/TX overlap, bad alignment, range crossing 4 GiB. */
	for (i = 0; i < 3; i++) {
		guest_port.ingress.base = !i ? guest_tx.base : i == 1 ? 5 : U32_MAX - 3;
		err = uf_gmac_check_shared(&guest_port);
		guest_port.ingress.base = 0x100000;
		if (err != -ERANGE)
			return -EPROTO;
	}
	for (i = 0; i < 4; i++) {
		dma_addr_t base = i & 1 ? guest_tx.base : guest_port.ingress.base;

		bad = *guest_rx;
		if (i < 2)
			bad.base = base;
		else
			bad.buffers = base;
		guest_port.rx = &bad;
		err = uf_gmac_check_shared(&guest_port);
		guest_port.rx = guest_rx;
		if (err != -ERANGE)
			return -EPROTO;
	}
	return uf_gmac_check_shared(&guest_port);
}
