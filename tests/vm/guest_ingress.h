/* SPDX-License-Identifier: GPL-2.0-only */
/* In-band Ethernet RX on the synthetic GMAC. Descriptor addresses are
 * tokens, never dereferenced. The producer supplies a fresh CPU skb. */
#define GUEST_IN_SLOTS 64U
static struct {
	struct uf_gmac_rx_desc desc[GUEST_IN_SLOTS];
	struct sk_buff *skb[GUEST_IN_SLOTS];
	struct sk_buff *delayed;
	struct napi_struct napi;
	spinlock_t lock;
	unsigned int head, next, copper, corrupt, overflow;
	unsigned int fenced, forwarded;
	bool paused;
} in_ring;

static u32 in_addr(unsigned int i)
{
	return 0x1000 + 2048 * i;
}

/* NAPI skips the lock when the count is zero, so it has to follow the
 * bitmap through every step. */
static bool in_marked(unsigned int expected)
{
	struct uf_gmac_ingress *rx = &guest_port.ingress;
	bool ok;

	spin_lock_bh(guest_port.lock);
	ok = rx->marked == bitmap_weight(rx->stale, GUEST_IN_SLOTS) &&
	     (expected == U32_MAX || rx->marked == expected);
	spin_unlock_bh(guest_port.lock);
	return ok;
}

static int in_poll(struct napi_struct *napi, int budget)
{
	int done = 0;

	while (done < budget) {
		u32 i = in_ring.head;
		struct uf_gmac_rx snapshot;
		struct sk_buff *skb;
		int len;

		spin_lock(&in_ring.lock);
		len = uf_gmac_ingress_done(&snapshot, &guest_port.ingress, i, in_addr(i), 1598);
		if (len == -EAGAIN) {
			spin_unlock(&in_ring.lock);
			break;
		}
		skb = in_ring.skb[i];
		spin_unlock(&in_ring.lock);
		if (!skb || len < ETH_ZLEN + ETH_FCS_LEN || len != skb->len + ETH_FCS_LEN) {
			in_ring.corrupt++;
			kfree_skb(skb);
		} else if (!uf_gmac_ingress_receive(&guest_port, i, skb)) {
			in_ring.copper++;
			skb->protocol = eth_type_trans(skb, gmac);
			napi_gro_receive(napi, skb);
		}
		spin_lock(&in_ring.lock);
		in_ring.skb[i] = NULL;
		uf_gmac_ingress_rearm(&guest_port, i, in_addr(i), 1600);
		if (!in_marked(U32_MAX))
			in_ring.corrupt++;
		in_ring.head = (i + 1) % GUEST_IN_SLOTS;
		spin_unlock(&in_ring.lock);
		done++;
	}
	if (done < budget)
		napi_complete_done(napi, done);
	return done;
}

static void in_stop(void *unused)
{
	unsigned int i;

	if (!in_ring.paused)
		napi_disable(&in_ring.napi);
	netif_napi_del(&in_ring.napi);
	kfree_skb(in_ring.delayed);
	for (i = 0; i < GUEST_IN_SLOTS; i++)
		kfree_skb(in_ring.skb[i]);
}

static int in_init(void)
{
	struct uf_gmac_ingress *rx = &guest_port.ingress;
	unsigned int i;

	spin_lock_init(&in_ring.lock);
	guest_port.dedicated_pon = true;
	rx->desc = in_ring.desc;
	rx->count = GUEST_IN_SLOTS;
	if (!uf_gmac_ingress_valid(&guest_port))
		return -EPROTO;
	for (i = 0; i < GUEST_IN_SLOTS; i++)
		uf_gmac_ingress_rearm(&guest_port, i, in_addr(i), 1600);
	netif_napi_add_weight(gmac, &in_ring.napi, in_poll, 16);
	napi_enable(&in_ring.napi);
	return devm_add_action_or_reset(root, in_stop, NULL);
}

static bool in_enqueue(struct sk_buff *skb)
{
	struct uf_gmac_rx_desc *d;
	u32 n;

	if (skb_put_padto(skb, ETH_ZLEN + UF_TAG_LEN))
		return false;
	spin_lock_bh(&in_ring.lock);
	n = in_ring.next;
	d = &in_ring.desc[n];
	if (in_ring.skb[n] || !(d->opts1 & BIT(31))) {
		in_ring.overflow++;
		spin_unlock_bh(&in_ring.lock);
		kfree_skb(skb);
		return false;
	}
	in_ring.skb[n] = skb;
	d->opts1 = (d->opts1 & BIT(30)) | BIT(29) | BIT(28) | (skb->len + ETH_FCS_LEN);
	in_ring.next = (n + 1) % GUEST_IN_SLOTS;
	if (!in_ring.paused)
		napi_schedule(&in_ring.napi);
	spin_unlock_bh(&in_ring.lock);
	return true;
}

static struct sk_buff *in_frame(bool copper)
{
	static const u8 tag[] = { 0x88, 0x99, 4, 204, 0x0d, 0x45, 0, 1 };
	struct sk_buff *skb = netdev_alloc_skb_ip_align(gmac, 68);
	u8 *p;

	if (!skb)
		return NULL;
	p = skb_put_zero(skb, 68);
	ether_addr_copy(p, ctl->net.pon->dev_addr);
	p[6] = 2;
	memcpy(p + 12, tag, sizeof(tag));
	if (copper)
		p[17] = 0x43;
	put_unaligned_be16(ETH_P_8021Q, p + 20);
	put_unaligned_be16(600, p + 22);
	put_unaligned_be16(0x88b5, p + 24);
	return skb;
}

static int in_probe(bool copper)
{
	struct sk_buff *skb = in_frame(copper);

	if (!skb)
		return -ENOMEM;
	return in_enqueue(skb) ? 0 : -ENOSPC;
}

/* Build a frame under the old grant. The simulated receiver will not
 * complete its descriptor until after withdrawal. The marker is only
 * for the test; the production admission code cannot inspect it. */
static int in_delay(u32 generation)
{
	if (!generation || !guest_tx.data.pon || guest_tx.data.generation != generation ||
	    in_ring.paused || in_ring.delayed)
		return -EPROTO;
	in_ring.delayed = in_frame(false);
	if (!in_ring.delayed)
		return -ENOMEM;
	put_unaligned_be32(generation, in_ring.delayed->data + 26);
	return 0;
}

static int in_outage(void)
{
	struct uf_gmac_rx_counts *c = &guest_port.ingress.counts;
	u32 before = c->inactive, copper = in_ring.copper;
	struct sk_buff *late = in_ring.delayed;

	if (guest_tx.data.pon || !late || in_probe(false) || in_probe(true))
		return -EPROTO;
	napi_synchronize(&in_ring.napi);
	if (c->inactive != before + 1 || in_ring.copper != copper + 1 || in_ring.overflow)
		return -EPROTO;
	in_ring.forwarded++;
	return 0;
}

/* Keep the shared ring running for the LAN during the outage. Complete
 * the outstanding old frame while still unbound, just before activation. */
static int in_before_restart(void)
{
	struct sk_buff *late = in_ring.delayed;

	if (guest_tx.data.pon || !late || in_ring.paused)
		return -EPROTO;
	napi_disable(&in_ring.napi);
	in_ring.paused = true;
	if (in_ring.head != in_ring.next)
		return -EPROTO;
	in_ring.delayed = NULL;
	if (!in_enqueue(late) || in_probe(true))
		return -EPROTO;
	return 0;
}

static int in_recovered(u32 prior, u32 generation)
{
	struct uf_gmac_ingress *rx = &guest_port.ingress;
	struct uf_gmac_rx_counts old = rx->counts;
	unsigned int head = in_ring.head, copper = in_ring.copper;
	unsigned int lan = (head + 1) % GUEST_IN_SLOTS;
	struct sk_buff *late = in_ring.skb[head];

	if (!in_ring.paused || !guest_tx.data.pon || guest_tx.data.generation != generation ||
	    generation <= prior || !late || late->len != 68 ||
	    get_unaligned_be32(late->data + 26) != prior || !in_ring.skb[lan] ||
	    !test_bit(head, rx->stale) || !test_bit(lan, rx->stale) ||
	    bitmap_weight(rx->stale, GUEST_IN_SLOTS) != 2 || !in_marked(2))
		return -EPROTO;
	in_ring.paused = false;
	napi_enable(&in_ring.napi);
	napi_schedule(&in_ring.napi);
	napi_synchronize(&in_ring.napi);
	if (rx->counts.stale != old.stale + 1 || rx->counts.accepted != old.accepted ||
	    rx->counts.inactive != old.inactive || rx->counts.rejected != old.rejected ||
	    in_ring.copper != copper + 1 || in_ring.head != in_ring.next || in_ring.overflow ||
	    in_ring.skb[head] || in_ring.skb[lan] || !bitmap_empty(rx->stale, GUEST_IN_SLOTS) ||
	    !in_marked(0))
		return -EPROTO;
	in_ring.fenced++;
	in_ring.forwarded++;
	return 0;
}

static int in_recovery_status(char *buf, const struct kernel_param *param)
{
	return sysfs_emit(buf, "rxfailover=v1 old=%u copper=%u\n", in_ring.fenced, in_ring.forwarded);
}

static const struct kernel_param_ops in_recovery_ops = { .get = in_recovery_status };
module_param_cb(rx_failover, &in_recovery_ops, NULL, 0400);

/* Leave the poller asleep across the cutover. A gap precedes the
 * last completed slots. One completed frame belongs to copper and a
 * two more slots have a bad address and an inverted end marker. */
static int in_hold(void)
{
	unsigned int i;

	napi_synchronize(&in_ring.napi);
	napi_disable(&in_ring.napi);
	in_ring.paused = true;
	if (in_ring.head != in_ring.next || in_ring.overflow || in_ring.corrupt)
		return -EPROTO;
	for (i = 0; i < GUEST_IN_SLOTS; i++) {
		if (i == 1) {
			in_ring.next = (in_ring.next + 1) % GUEST_IN_SLOTS;
			continue;
		}
		if (in_probe(i == 2))
			return -ENOMEM;
	}
	in_ring.desc[(in_ring.head + 3) % GUEST_IN_SLOTS].addr ^= 4;
	in_ring.desc[(in_ring.head + 4) % GUEST_IN_SLOTS].opts1 ^= BIT(30);
	return 0;
}

/* The unlocked test can miss a mark set while it hands the slot back. The
 * slot is then armed and marked at once. Its next PON frame is lost, a
 * copper frame is not, and both clear the mark. */
static int in_missed_mark(void)
{
	struct uf_gmac_ingress *rx = &guest_port.ingress;
	struct uf_gmac_rx_counts before = rx->counts;
	unsigned int i, copper = in_ring.copper;

	for (i = 0; i < 2; i++) {
		napi_synchronize(&in_ring.napi);
		if (in_ring.head != in_ring.next)
			return -EPROTO;
		spin_lock_bh(guest_port.lock);
		__set_bit(in_ring.head, rx->stale);
		WRITE_ONCE(rx->marked, rx->marked + 1);
		spin_unlock_bh(guest_port.lock);
		if (in_probe(i))
			return -EPROTO;
		napi_synchronize(&in_ring.napi);
		if (rx->counts.stale != before.stale + 1 || rx->counts.accepted != before.accepted ||
		    rx->counts.rejected != before.rejected || rx->counts.inactive != before.inactive ||
		    in_ring.copper != copper + i || !in_marked(0))
			return -EPROTO;
	}
	if (in_probe(false))
		return -EPROTO;
	napi_synchronize(&in_ring.napi);
	if (rx->counts.accepted != before.accepted + 1)
		return -EPROTO;
	rx->counts = before;
	return 0;
}

static int in_resume(void)
{
	struct uf_gmac_ingress *rx = &guest_port.ingress;
	struct uf_gmac_rx_counts before = rx->counts;
	unsigned int i, gap = (in_ring.head + 1) % GUEST_IN_SLOTS;
	unsigned int copper = in_ring.copper;

	if (!in_ring.paused || !guest_tx.data.pon || test_bit(gap, rx->stale) ||
	    bitmap_weight(rx->stale, GUEST_IN_SLOTS) != GUEST_IN_SLOTS - 1 ||
	    !in_marked(GUEST_IN_SLOTS - 1))
		return -EPROTO;
	/* Complete the one previously empty slot under the new grant. */
	in_ring.next = gap;
	if (in_ring.skb[gap] || in_probe(false))
		return -EPROTO;
	in_ring.next = in_ring.head;
	in_ring.paused = false;
	napi_enable(&in_ring.napi);
	napi_schedule(&in_ring.napi);
	napi_synchronize(&in_ring.napi);
	if (rx->counts.stale != before.stale + GUEST_IN_SLOTS - 4 ||
	    rx->counts.accepted != before.accepted + 1 || rx->counts.rejected != before.rejected ||
	    rx->counts.inactive != before.inactive || in_ring.copper != copper + 1 ||
	    in_ring.corrupt != 2 || in_ring.overflow || !bitmap_empty(rx->stale, GUEST_IN_SLOTS) ||
	    !in_marked(0))
		return -EPROTO;
	for (i = 0; i < GUEST_IN_SLOTS; i++) {
		struct uf_gmac_rx_desc *d = &rx->desc[i];
		u32 flags = BIT(31) | (i == GUEST_IN_SLOTS - 1 ? BIT(30) : 0) | 1600;

		if (in_ring.skb[i] || d->addr != in_addr(i) || d->opts1 != flags ||
		    d->opts2 || d->opts3)
			return -EPROTO;
	}
	/* The next lap must accept new traffic even at a formerly stale slot. */
	if (in_probe(false))
		return -EPROTO;
	napi_synchronize(&in_ring.napi);
	return rx->counts.accepted == before.accepted + 2 ? in_missed_mark() : -EPROTO;
}
