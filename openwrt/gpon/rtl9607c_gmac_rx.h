/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_GMAC_RX_H
#define UF_RTL9607C_GMAC_RX_H

/* Private to the optional GMAC. Capture the immutable parts at allocation,
 * before the first caller can change the ring. RTNL protects this record
 * for the lifetime of the DMA parent, including between RX2 claims. */
struct uf_gmac_rx_owner {
	const struct uf_gmac_rx_owner *self;
	const struct uf_gmac_tx_port *port;
	const struct device *dma;
	const struct uf_gmac_omcc_rx *ring;
	const struct uf_gmac_rx_desc *desc;
	const u8 *data;
	dma_addr_t base, buffers;
	u32 count, stride, shift;
};

static inline bool uf_gmac_rx_owned(const struct uf_gmac_rx_owner *o,
				    const struct uf_gmac_tx_port *p)
{
	const struct uf_gmac_omcc_rx *r;

	ASSERT_RTNL();
	if (!o || o->self != o || !p || o->port != p || !p->ring ||
	    !o->dma || o->dma != p->ring->dev || !o->ring || p->rx != o->ring)
		return false;
	r = o->ring;
	return r->desc == o->desc && r->data == o->data &&
	       r->base == o->base && r->buffers == o->buffers &&
	       r->count == o->count && r->stride == o->stride && r->shift == o->shift;
}

static inline struct uf_gmac_omcc_rx *
uf_gmac_rx_prepare(struct uf_gmac_rx_owner *o, struct uf_gmac_tx_port *p,
		    u32 count, u32 stride, u32 shift, bool extended)
{
	struct uf_gmac_omcc_rx *r;

	ASSERT_RTNL();
	if (!o || !p || !p->ring || !p->ring->dev)
		return ERR_PTR(-ENODEV);
	/* No adoption of pre-existing pointers and no second allocation if
	 * the published pointer disappeared. Never refresh on reattachment. */
	if ((p->rx || o->self || o->ring) && !uf_gmac_rx_owned(o, p))
		return ERR_PTR(-ESTALE);
	r = uf_gmac_port_prepare_rx(p, count, stride, shift, extended);
	if (!IS_ERR(r) && !o->self)
		*o = (struct uf_gmac_rx_owner){
			.self = o, .port = p, .dma = p->ring->dev, .ring = r,
			.desc = r->desc, .data = r->data, .base = r->base,
			.buffers = r->buffers, .count = r->count,
			.stride = r->stride, .shift = r->shift,
		};
	return r;
}

#ifdef __KERNEL__
bool rtl9607c_gmac_rx_owned(struct net_device *dev);
#endif
#endif
