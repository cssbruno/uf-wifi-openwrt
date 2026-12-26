/* SPDX-License-Identifier: GPL-2.0-only */
/* Drive the same GMAC producer with manual OWN returns. These frames
 * stay in the synthetic DMA device and never reach the IP peer. */
static int data_post_list(u32 generation, u32 sid, u16 vid, bool more)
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
	return uf_gmac_data_send(&guest_port, ctl->net.pon, generation, skb, more);
}

static int data_post(u32 generation, u32 sid, u16 vid)
{
	return data_post_list(generation, sid, vid, false);
}

static int data_return(u32 generation, bool expected, bool corrupt)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_reap pass = {};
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
	skb = uf_gmac_tx_reap(r, &cookie, &valid, &data, &pass);
	if (netif_queue_stopped(gmac) && !uf_gmac_tx_lan_full(r))
		netif_wake_queue(gmac);
	spin_unlock_bh(&guest_tx_lock);
	if (!skb || !data || cookie || valid != expected || skb->len != 68 ||
	    skb->data[19] != 87 || skb->data[22] != 2 || skb->data[23] != 88)
		err = -EPROTO;
	kfree_skb(skb);
	return err;
}

/* Read by the final data summary, which fails if this never ran. */
static unsigned int guest_offers_refused;

/* The bridge MEs name the VLANs. An offer that adds, omits or replaces one
 * is refused before the running service or its tables are touched. */
static int guest_handoff_policy(struct uf_stream offer)
{
	struct uf_path *path = &ctl->gtc.path;
	unsigned int installs = hw.installs, live = ctl->stream.generation;
	unsigned int i;
	int err = 0;

	if (path->handoff != UF_HANDOFF_NONE || READ_ONCE(ctl->online) != live)
		return -EPROTO;
	offer.generation++;
	for (i = 0; i < 4 && !err; i++) {
		path->grant = offer.vlans;
		path->handoff = i == 3 ? UF_HANDOFF_WAIT : i == 2 ? UF_HANDOFF_OPEN : UF_HANDOFF_EXACT;
		if (!i)
			path->grant.native ^= 1;
		else if (i == 1)
			path->grant.vid[0]++;
		if (ctl->offer(ctl, &offer) != (i == 3 ? -ENOLINK : -EACCES) ||
		    ctl->stream.generation != live || hw.installs != installs)
			err = -EPROTO;
	}
	path->grant = (struct uf_service_vlans){};
	path->handoff = UF_HANDOFF_NONE;
	if (err || READ_ONCE(ctl->online) != live || uf_onu_check_service(ctl->net.pon))
		return -EPROTO;
	guest_offers_refused += i;
	return 0;
}

/* Doorbells of the batch tests. Every descriptor from tail to head has to
 * be published before the engine is told to look. */
static struct {
	unsigned int rings, timers, broken;
} data_bell;

static int data_ring(struct uf_gmac_tx_port *p, bool empty)
{
	struct uf_gmac_tx_ring *r = p->ring;
	u32 i;

	lockdep_assert_held(p->lock);
	data_bell.rings++;
	data_bell.timers += empty;
	if (r->unkicked || r->was_empty || r->head == r->tail)
		data_bell.broken++;
	for (i = r->tail; i != r->head; i = (i + 1) & (r->count - 1))
		if (!(r->desc[i].opts1 & BIT(31)))
			data_bell.broken++;
	return 0;
}

static bool data_rang(unsigned int rings, unsigned int timers)
{
	bool ok = data_bell.rings == rings && data_bell.timers == timers &&
		  !data_bell.broken && !guest_tx.unkicked && !guest_tx.was_empty;

	data_bell.rings = data_bell.timers = 0;
	return ok;
}

static int data_returns(u32 generation, unsigned int n)
{
	while (n--)
		if (data_return(generation, true, false))
			return -EPROTO;
	return guest_empty() ? 0 : -EPROTO;
}

/* Copper frames share the ring and its doorbell. */
static int data_copper(void)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	int err = guest_post(NULL, guest_lan);

	if (err)
		return err;
	spin_lock_bh(&guest_tx_lock);
	err = uf_gmac_tx_ring_doorbell(&guest_port, ((r->tail + 1) & (r->count - 1)) == r->head);
	spin_unlock_bh(&guest_tx_lock);
	return err;
}

static u32 data_racer;
static int data_raced;

static void data_revoke(void)
{
	WRITE_ONCE(ctl->online, 0);
}

static void data_replace(void)
{
	WRITE_ONCE(ctl->online, data_racer + 1);
}

static void data_overtake(void)
{
	data_raced = data_post(data_racer, 87, 600);
}

/* The mapping runs without the lock. Whatever happens meanwhile, the only
 * decision comes afterwards and leaves no trace of a refused frame. */
static int guest_batch_races(u32 gen)
{
	static void (*const hooks[])(void) = { data_revoke, data_replace, data_overtake };
	struct uf_gmac_tx_ring *r = &guest_tx;
	unsigned int i;

	data_racer = gen;
	for (i = 0; i < ARRAY_SIZE(hooks); i++) {
		unsigned int maps = guest_maps, unmaps = guest_unmaps, extra = i == 2;
		u32 head = r->head, busy = r->counts.busy;
		int err;

		data_raced = 0;
		guest_map_hook = hooks[i];
		r->data_limit = 1;
		err = data_post(gen, 87, 600);
		r->data_limit = r->count;
		WRITE_ONCE(ctl->online, gen);
		if (err != (extra ? -EBUSY : -ENOLINK) || data_raced || guest_map_hook ||
		    r->head != ((head + extra) & (r->count - 1)) || r->data_pending != extra ||
		    r->counts.busy != busy + extra || r->data.failed ||
		    guest_maps != maps + 1 + extra || guest_unmaps != unmaps + 1 ||
		    !data_rang(extra, extra) || data_returns(gen, extra) ||
		    guest_unmaps - unmaps != guest_maps - maps)
			return -EPROTO;
	}
	return 0;
}

/* One doorbell for a whole list, wherever the list ends. */
static int guest_batches(u32 gen)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	unsigned int i, maps;

	if (!data_rang(0, 0))
		return -EPROTO;
	for (i = 0; i < 3; i++)
		if (data_post_list(gen, 87, 600, i < 2) || r->unkicked != (i < 2) ||
		    data_bell.rings != i / 2)
			return -EPROTO;
	if (!data_rang(1, 1) || data_returns(gen, 3))
		return -EPROTO;
	/* The last frame has a VLAN outside the grant, then a dead stream. */
	for (i = 0; i < 2; i++)
		if (data_post_list(gen, 87, 600, true) || data_post_list(gen, 87, 600, true) ||
		    data_post_list(gen, 87 + i, i ? 600 : 303, false) != -EACCES ||
		    !data_rang(1, 1) || data_returns(gen, 2))
			return -EPROTO;
	/* The last frame never reaches the ring owner. */
	if (data_post_list(gen, 87, 600, true) || !r->unkicked || data_bell.rings)
		return -EPROTO;
	uf_gmac_data_flush(&guest_port);
	uf_gmac_data_flush(&guest_port);
	if (!data_rang(1, 1) || data_returns(gen, 1))
		return -EPROTO;
	/* A ring that fills up in the middle cannot wait for the rest. A
	 * frame that finds it full costs no mapping. */
	for (i = 0; i < 7; i++)
		if (data_post_list(gen, 87, 600, true) || r->unkicked != (i < 6))
			return -EPROTO;
	maps = guest_maps;
	if (!netif_queue_stopped(gmac) || data_post_list(gen, 87, 600, true) != -EBUSY ||
	    data_post_list(gen, 87, 600, false) != -EBUSY || guest_maps != maps ||
	    !data_rang(1, 1) || data_returns(gen, 7) || netif_queue_stopped(gmac))
		return -EPROTO;
	/* Copper rings for a pending PON frame and keeps its timer. */
	if (data_post_list(gen, 87, 600, true) || data_copper() || !data_rang(1, 1) ||
	    data_post_list(gen, 87, 600, false) || !data_rang(1, 0) ||
	    data_return(gen, true, false) || guest_complete(0, guest_lan) || data_returns(gen, 1))
		return -EPROTO;
	/* A list behind a busy descriptor needs no second timer. */
	if (data_copper() || !data_rang(1, 1) || data_post_list(gen, 87, 600, true) ||
	    data_post_list(gen, 87, 600, false) || !data_rang(1, 0) ||
	    guest_complete(0, guest_lan) || data_returns(gen, 2))
		return -EPROTO;
	return 0;
}

/* PON stops at its share and the LAN keeps the rest of the ring. */
static int guest_data_share(u32 gen)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	unsigned int i, busy = r->counts.busy, faults = r->counts.faults;
	int err;

	r->data_limit = 4;
	for (i = 0; i < 4; i++)
		if (data_post(gen, 87, 600))
			return -EPROTO;
	if (data_post(gen, 87, 600) != -EBUSY || r->counts.busy != busy + 1 ||
	    r->data_pending != 4 || netif_queue_stopped(gmac) || data_copper() ||
	    netif_queue_stopped(gmac) || !data_rang(5, 1))
		return -EPROTO;
	/* A frame refused for lack of room still finds an engine that no
	 * longer returns anything. */
	spin_lock_bh(&guest_tx_lock);
	r->slot[r->oldest_data].deadline_ns = ktime_get_boottime_ns();
	spin_unlock_bh(&guest_tx_lock);
	err = data_post(gen, 87, 600);
	if (err != -ENOLINK || !r->data.failed || r->counts.faults != faults + 1)
		return -EPROTO;
	spin_lock_bh(&guest_tx_lock);
	r->data.failed = false;
	r->data_limit = r->count;
	for (i = 0; i < 4; i++)
		r->slot[(r->tail + i) & (r->count - 1)].deadline_ns = U64_MAX;
	spin_unlock_bh(&guest_tx_lock);
	for (i = 0; i < 4; i++)
		if (data_return(gen, true, false))
			return -EPROTO;
	return guest_complete(0, guest_lan) || !guest_empty() || !data_rang(0, 0) ? -EPROTO : 0;
}

/* The service stays open. Its history must not show these frames. */
static int guest_batch_checks(u32 gen)
{
	struct uf_gmac_tx_ring *r = &guest_tx;
	struct uf_gmac_data_counts counts = r->counts;
	int err;

	guest_port.kick = data_ring;
	err = guest_batches(gen) ? 1 : guest_batch_races(gen) ? 2 : guest_data_share(gen) ? 3 : 0;
	guest_port.kick = guest_kick;
	r->counts = counts;
	if (err) {
		pr_err("Guest batch checks failed in part %d: rings %u timers %u broken %u pending %u\n",
		       err, data_bell.rings, data_bell.timers, data_bell.broken, r->data_pending);
		return -EPROTO;
	}
	return 0;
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
	    guest_data_kicks != kicks || !guest_empty() || guest_batch_checks(old))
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
	if (guest_handoff_policy(offer))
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
		u64 posted;

		if (!i && (data_post(gen, 87, 600) || guest_post(NULL, guest_lan)))
			return -EPROTO;
		n = r->head;
		posted = ktime_get_boottime_ns();
		if (data_post(gen, 87, 600) || (!i && data_return(gen, true, false)) ||
		    r->data_pending != 1 || r->oldest_data != n ||
		    r->slot[n].deadline_ns <= posted)
			return -EPROTO;
		/* Keep the control sample live even if this guest is paused. */
		spin_lock_bh(&guest_tx_lock);
		r->slot[n].deadline_ns = U64_MAX;
		spin_unlock_bh(&guest_tx_lock);
		if (uf_onu_check_service(ctl->net.pon))
			return -EPROTO;
		spin_lock_bh(&guest_tx_lock);
		r->slot[n].deadline_ns = ktime_get_boottime_ns();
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
