/* SPDX-License-Identifier: GPL-2.0-only */
/* Drive the same GMAC producer with manual OWN returns. These frames
 * stay in the synthetic DMA device and never reach the IP peer. */
static int data_post(u32 generation, u32 sid, u16 vid)
{
	struct sk_buff *skb = alloc_skb(68, GFP_KERNEL);
	u8 *f;

	if (!skb)
		return -ENOMEM;
	skb->dev = gmac;
	f = skb_put_zero(skb, 68);
	uf_tag_tx(f + 12, sid);
	f[20] = 0x81;
	f[22] = vid >> 8;
	f[23] = vid;
	f[24] = 8;
	return uf_gmac_data_send(&guest_port, ctl->net.pon, generation, skb);
}

static int data_return(u32 generation, bool expected, bool corrupt)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_tx_desc *d;
	struct sk_buff *skb;
	u64 cookie;
	bool valid, data;
	int err = 0;

	spin_lock_bh(&guest_tx_lock);
	d = &r->desc[r->tail];
	if (!(d->opts1 & BIT(31)) || r->slot[r->tail].generation != generation) {
		spin_unlock_bh(&guest_tx_lock);
		return -EPROTO;
	}
	if (corrupt)
		d->addr ^= 4;
	d->opts1 &= ~BIT(31);
	skb = uf_gmac_tx_reap(r, &cookie, &valid, &data);
	if (netif_queue_stopped(gmac) && !uf_gmac_tx_lan_full(r))
		netif_wake_queue(gmac);
	spin_unlock_bh(&guest_tx_lock);
	if (!skb || !data || cookie || valid != expected || skb->len != 68 ||
	    skb->data[19] != 87 || skb->data[22] != 2 || skb->data[23] != 88)
		err = -EPROTO;
	kfree_skb(skb);
	return err;
}

static int guest_data_cutover(struct uf_stream offer)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_omci_frame out;
	u32 old = offer.generation;
	unsigned int kicks = guest_data_kicks, i, installs;
	int err;

	if (!guest_empty() || !r->omcc.owner || r->data.generation != old ||
	    !guest_data_done || guest_data_done + 1 != kicks ||
	    data_post(old - 1, 87, 600) != -ESTALE ||
	    data_post(old, 88, 600) != -EACCES || data_post(old, 87, 303) != -EACCES ||
	    guest_data_kicks != kicks || !guest_empty())
		return -EPROTO;
	/* Seven data slots fill the usable Ethernet capacity. A cached
	 * management reply still fits behind them and completes in order. */
	for (i = 0; i < 7; i++)
		if (data_post(old, 87, 600))
			return -EPROTO;
	if (!netif_queue_stopped(gmac) || r->data_pending != 7 ||
	    data_post(old, 87, 600) != -EBUSY || guest_data_kicks != kicks + 7)
		return -EPROTO;
	management.defer = true;
	err = exchange_omci(offer.epoch, offer.revision, 0x1ab, create, sizeof(create), &out);
	management.defer = false;
	if (err || r->pending != 1 || !netif_queue_stopped(gmac))
		return -EPROTO;
	for (i = 0; i < 7; i++)
		if (data_return(old, true, false) || netif_queue_stopped(gmac))
			return -EPROTO;
	if (guest_complete(management.cookie, &out) || !guest_empty())
		return -EPROTO;

	/* The replacement uses exactly the same SID and VID. Its CAM and
	 * VLAN entries must remain unprogrammed until the late return. */
	installs = hw.installs;
	if (in_hold())
		return -EPROTO;
	offer.generation++;
	if (data_post(old, 87, 600) || ctl->offer(ctl, &offer) != -EINPROGRESS ||
	    !ctl->retry_generation || hw.reserved || hw.published || !guest_vlan_clear() ||
	    !r->data_pending || r->data.pon || uf_gmac_data_idle(&guest_port) != -EAGAIN ||
	    ctl->offer(ctl, &offer) != -EINPROGRESS || hw.installs != installs)
		return -EPROTO;
	/* Exhaust the budget while OWN stays set. A new request cannot
	 * reclaim this slot either. Only a real return permits progress. */
	for (i = 0; ctl->retry_generation && i < 20; i++) {
		rtnl_unlock();
		flush_delayed_work(&ctl->restore);
		rtnl_lock();
	}
	if (!binding_retired() || ctl->retry_count || hw.installs != installs ||
	    ctl->offer(ctl, &offer) != -ESTALE || r->data_pending != 1 ||
	    !(r->desc[r->tail].opts1 & BIT(31)) || r->slot[r->tail].generation != old)
		return -EPROTO;
	offer.generation++;
	if (ctl->offer(ctl, &offer) != -EINPROGRESS || hw.installs != installs ||
	    data_post(old, 87, 600) != -ESTALE || guest_post(NULL, guest_lan) ||
	    data_return(old, false, false) || guest_complete(0, guest_lan) || !guest_empty())
		return -EPROTO;
	for (i = 0; ctl->retry_generation && i < 20; i++) {
		rtnl_unlock();
		flush_delayed_work(&ctl->restore);
		rtnl_lock();
	}
	if (hw.installs != installs + 1 || hw.published != offer.generation ||
	    r->data.generation != offer.generation || ctl->retry_generation ||
	    in_resume() ||
	    data_post(old, 87, 600) != -ESTALE ||
	    uf_gmac_data_unbind(&guest_port, ctl->net.pon, old) != -ESTALE)
		return -EPROTO;

	/* A failed kick leaves OWN set. An address mismatch instead fails
	 * at reclaim. Neither fault may allow a second submission. */
	for (i = 0; i < 2; i++) {
		u32 gen = offer.generation;

		guest_data_fail = !i;
		err = data_post(gen, 87, 600);
		guest_data_fail = false;
		if (err != (i ? 0 : -EIO) || r->data_pending != 1 ||
		    (i && data_return(gen, false, true)) || !r->data.failed ||
		    data_post(gen, 87, 600) != -ENOLINK || ctl->offer(ctl, &offer) != -EIO ||
		    !binding_retired() || r->data.pon || ctl->offer(ctl, &offer) != -ESTALE ||
		    (!i && data_return(gen, false, false)) || !guest_empty())
			return -EPROTO;
		offer.generation++;
		if (ctl->offer(ctl, &offer))
			return -EPROTO;
	}
	/* Simulate the owner-supplied deadline without a real wait. First
	 * leave a copper descriptor ahead of the expired PON slot and let
	 * the service monitor find it. Next, return OWN before the monitor
	 * runs. A late completion must also fail on the reclaim path. */
	for (i = 0; i < 2; i++) {
		u32 gen = offer.generation, n;

		if (!i && (data_post(gen, 87, 600) || guest_post(NULL, guest_lan)))
			return -EPROTO;
		n = r->head;
		if (data_post(gen, 87, 600) || (!i && data_return(gen, true, false)) ||
		    r->data_pending != 1 || r->oldest_data != n ||
		    r->slot[n].deadline_ns <= ktime_get_ns() || uf_onu_check_service(ctl->net.pon))
			return -EPROTO;
		spin_lock_bh(&guest_tx_lock);
		r->slot[n].deadline_ns = ktime_get_ns();
		spin_unlock_bh(&guest_tx_lock);
		if (i ? data_return(gen, false, false) : uf_onu_check_service(ctl->net.pon) != -EIO)
			return -EPROTO;
		if (!r->data.failed || data_post(gen, 87, 600) != -ENOLINK ||
		    ctl->offer(ctl, &offer) != -EIO || !binding_retired() ||
		    (!i && (guest_complete(0, guest_lan) || data_return(gen, false, false))) ||
		    !guest_empty())
			return -EPROTO;
		offer.generation++;
		if (ctl->offer(ctl, &offer))
			return -EPROTO;
	}
	return guest_data_kicks == kicks + 13 ? 0 : -EPROTO;
}
