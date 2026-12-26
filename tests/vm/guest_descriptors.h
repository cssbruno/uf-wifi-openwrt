/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest only. One sample for every original request and every retry. */
struct guest_word_pair {
	u32 rx, tx;
	u32 before[3], after[3];
	struct guest_tx_controls reply;
};

static struct {
	struct guest_word_pair pair[2 * ARRAY_SIZE(guest_mib_plan)];
	u32 sid, gem, queue, poll, positions, stride, shift, tx_positions, count;
} guest_desc;

static int guest_desc_start(void)
{
	struct uf_gmac_tx_route route;
	struct uf_gmac_tx_plan plan;
	struct uf_rx_layout layout;
	unsigned int i;

	if (guest_desc.count || !guest_rx || guest_rx->owner != ctl ||
	    guest_tx.omcc.owner != ctl || guest_tx.omcc.epoch != guest_mib.epoch ||
	    !guest_tx.omcc.extended || guest_rx->count != 8 || guest_tx.count != 16)
		return -EPROTO;
	/* Only the equality of the two readbacks is exported, never the base. */
	for (i = 0; i < 2; i++) {
		if (guest_readback_rx(ctl, &layout) || layout.base != guest_rx->base ||
		    layout.count != guest_rx->count || layout.stride != guest_rx->stride ||
		    layout.shift != guest_rx->shift)
			return -EPROTO;
	}
	guest_desc.positions = layout.count;
	guest_desc.stride = layout.stride;
	guest_desc.shift = layout.shift;
	guest_desc.tx_positions = guest_tx.count;
	guest_desc.sid = guest_tx.omcc.sid;
	guest_desc.gem = guest_tx.omcc.gem;
	/* API queue and poll are properties of the driver's plan. No MMIO. */
	if (uf_gmac_mgmt_tx(&route, guest_desc.sid) ||
	    uf_gmac_tx_plan_size(&plan, &route, guest_desc.sid, UF_OMCI_SIZE,
				 guest_tx.head, guest_tx.tail, guest_tx.count, 0, 0))
		return -EPROTO;
	guest_desc.queue = route.queue;
	guest_desc.poll = plan.poll;
	return 0;
}

static void guest_rx_words(u32 *out, const struct uf_gmac_rx_desc *d)
{
	out[0] = READ_ONCE(d->opts1);
	out[1] = d->opts2;
	out[2] = d->opts3;
}

static int guest_desc_rx(struct guest_word_pair *p, const struct uf_gmac_rx *meta,
			 const u8 *m, unsigned int len)
{
	struct uf_gmac_rx_desc *d;
	u32 n = guest_desc.count;
	const struct guest_word_pair *first = guest_desc.pair;

	p->rx = guest_rx->head;
	p->tx = guest_tx.head;
	if (p->rx >= guest_desc.positions || p->tx >= guest_desc.tx_positions ||
	    p->rx != (first->rx + n) % guest_desc.positions ||
	    p->tx != (first->tx + n) % guest_desc.tx_positions)
		return -EPROTO;
	d = &guest_rx->desc[p->rx];
	guest_rx_words(p->before, d);
	if (guest_supply_len(p->rx, meta, m, len))
		return -EPROTO;
	guest_rx_words(p->after, d);
	return 0;
}

/* The ten invariant words are printed once. Reject any change before
 * allowing that compact representation or publishing the matrix. */
static int guest_desc_finish(struct guest_word_pair *p)
{
	const struct guest_word_pair *first = guest_desc.pair;

	if (memcmp(first->before + 1, p->before + 1, 2 * sizeof(u32)) ||
	    memcmp(first->after + 1, p->after + 1, 2 * sizeof(u32)) ||
	    memcmp(first->reply.before + 1, p->reply.before + 1, 3 * sizeof(u32)) ||
	    memcmp(first->reply.after + 1, p->reply.after + 1, 3 * sizeof(u32)) ||
	    guest_rx->head != (p->rx + 1) % guest_desc.positions ||
	    guest_tx.head != guest_tx.tail || guest_tx.tail != (p->tx + 1) % guest_desc.tx_positions)
		return -EPROTO;
	guest_desc.count++;
	return 0;
}

static int guest_desc_show(char *buf, const struct kernel_param *kp)
{
	const struct guest_word_pair *p = guest_desc.pair;
	unsigned int i;
	int n;

	if (!guest_mib.complete || guest_mib.active || guest_desc.count != ARRAY_SIZE(guest_desc.pair))
		return -ENODATA;
	BUILD_BUG_ON(256 + ARRAY_SIZE(guest_desc.pair) * 44 >= PAGE_SIZE);
	n = sysfs_emit(buf, "omd=v2 epoch=%llu gem=%u sid=%u rx=%u/%u/%u checks=2 tx=%u/%u/%u pairs=%u\n",
		       guest_mib.epoch, guest_desc.gem, guest_desc.sid, guest_desc.positions,
		       guest_desc.stride, guest_desc.shift, guest_desc.tx_positions,
		       guest_desc.queue, guest_desc.poll, guest_desc.count);
	n += sysfs_emit_at(buf, n, "ow %08x %08x %08x %08x %08x %08x %08x %08x %08x %08x\n",
			   p->before[1], p->before[2], p->after[1], p->after[2],
			   p->reply.before[1], p->reply.before[2], p->reply.before[3],
			   p->reply.after[1], p->reply.after[2], p->reply.after[3]);
	for (i = 0; i < guest_desc.count; i++, p++)
		n += sysfs_emit_at(buf, n, "od %u %u %08x %08x %08x %08x\n", p->rx, p->tx,
				   p->before[0], p->after[0], p->reply.before[0], p->reply.after[0]);
	return n;
}

static const struct kernel_param_ops guest_desc_ops = { .get = guest_desc_show };
module_param_cb(omci_desc, &guest_desc_ops, NULL, 0400);
