// SPDX-License-Identifier: GPL-2.0-only
/* Optional provisioning of the data service. The only registers written here
 * are the entries of the Alloc-ID table. Every offer still passes all
 * checks of the controller and of RX2. */
#include <linux/netdevice.h>
#include <linux/rtnetlink.h>
#include <linux/workqueue.h>
#include "rtl9607c_provision.h"

/* The slot of a withdrawn Alloc-ID goes to the oldest one that has none. */
static int uf_provision_refill(struct uf_provision *p, unsigned int at, unsigned int gone)
{
	const struct uf_assignments *set = &p->c->gtc.assignments;
	unsigned int i;
	int err;

	/* The list is in the order of assignment and still has the old one. */
	for (i = 0; i < set->count; i++)
		if (set->order[i] >= 256 && set->order[i] != gone &&
		    uf_plan_find(&p->plan, &p->allocs, set->order[i]) == p->plan.slots)
			break;
	if (i == set->count)
		return 0;
	err = uf_tables_alloc(p->c->map, p->plan.slot[at].slot, set->order[i]);
	if (!err)
		p->allocs.id[at] = set->order[i];
	return err;
}

/* Before the ACK. From then on the OLT expects an answer to the grants of
 * the Alloc-ID, even if no service ever uses it. Without data the T-CONT
 * sends idle frames and its queue report. The controller has already closed
 * the service of a withdrawn Alloc-ID, which may belong to another ONU right
 * after the ACK. One Alloc-ID too many must not end the session: no service
 * opens on it until another one gives its slot back. */
int uf_provision_apply(struct uf_provision *p, unsigned long long epoch, const struct uf_change *ch)
{
	unsigned int at;
	int err;

	ASSERT_RTNL();
	if (!p->ready || !ch || ch->type != UF_ASSIGN_ALLOC || ch->id < 256 || !epoch ||
	    epoch != p->c->gtc.epoch)
		return -ENOLINK;
	if (p->epoch != epoch) {
		p->allocs = (struct uf_plan_allocs){};
		p->refused = 0;
		p->epoch = epoch;
	}
	at = uf_plan_find(&p->plan, &p->allocs, ch->id);
	if (!ch->enable) {
		if (at == p->plan.slots)
			return 0;
		if (p->pinned || p->c->net.bank.generation)
			return -EBUSY;
		err = uf_tables_unalloc(p->c->map, p->plan.slot[at].slot);
		if (err)
			return err;
		p->allocs.id[at] = 0;
		return uf_provision_refill(p, at, ch->id);
	}
	if (at < p->plan.slots)
		return 0;
	at = uf_plan_find(&p->plan, &p->allocs, 0);
	if (at == p->plan.slots) {
		if (!p->refused++)
			netdev_warn(p->c->net.pon, "The OLT assigned more Alloc-IDs than the plan has slots\n");
		return 0;
	}
	err = uf_tables_alloc(p->c->map, p->plan.slot[at].slot, ch->id);
	if (!err)
		p->allocs.id[at] = ch->id;
	return err;
}

int uf_provision_claim(struct uf_provision *p, const struct uf_pon_service *s)
{
	ASSERT_RTNL();
	if (!p->ready || p->pinned)
		return -EBUSY;
	p->stage = (struct uf_queue_stage){
		.epoch = s->epoch, .revision = s->revision, .generation = s->generation,
		.layout = s->queues,
	};
	p->pinned = true;
	return 0;
}

int uf_provision_drop(struct uf_provision *p, const struct uf_pon_service *s)
{
	ASSERT_RTNL();
	if (!p->pinned || p->stage.generation != s->generation || p->stage.epoch != s->epoch)
		return -ESTALE;
	p->pinned = false;
	p->stage = (struct uf_queue_stage){};
	return 0;
}

int uf_provision_stage(struct uf_provision *p, struct uf_queue_stage *out)
{
	ASSERT_RTNL();
	if (!p->pinned)
		return -ENOLINK;
	*out = p->stage;
	return 0;
}

void uf_provision_row(const struct uf_provision *p, unsigned int tcont,
		      struct uf_queue_route *route, struct uf_qmap_pair *pair)
{
	const struct uf_data_plan *plan = &p->plan;

	/* 0xffff is the null pointer of OMCI and never a CTP instance. */
	*route = (struct uf_queue_route){
		.layout = {
			.tcont = tcont, .ctp = 0xffff, .rx_sid = plan->rx_sid, .tx_sid = plan->tx_sid,
			.tcont_slot = plan->slot[0].slot, .traffic = plan->traffic,
		},
		.vlans.native = 1,
	};
	*pair = (struct uf_qmap_pair){
		.local_us = plan->slot[0].local_us, .selector_ds = plan->queue[0].selector_ds,
		.parked_us = plan->parked_us, .parked_ds = plan->parked_ds,
	};
}

/* A GEM can disappear and return under another CTP in the same session. */
static bool uf_provision_first(u32 *seen, unsigned int gem)
{
	u32 bit = 1U << (gem % 32);

	if (gem >= UF_PORT_LIMIT || (seen[gem / 32] & bit))
		return false;
	seen[gem / 32] |= bit;
	return true;
}

/* An OLT can use one GEM port per priority. The service has one of them, and
 * downstream frames on the others are lost. */
static void uf_provision_lost(struct uf_provision *p)
{
	unsigned int i;

	uf_links_offers(&p->c->gtc.links, &p->c->gtc.path, &p->offers);
	for (i = 0; i < p->offers.lost; i++) {
		if (!uf_provision_first(p->lost, p->offers.gem[i]))
			continue;
		netdev_warn(p->c->net.pon, "The GEM port %u of the OLT for other priorities is not carried\n",
			    p->offers.gem[i]);
	}
}

/* After that many attempts in a row the next round waits this much longer. */
#define UF_PROVISION_REST 30U

/* One generation per attempt, and a bounded number per round. */
static int uf_provision_offer(struct uf_provision *p)
{
	static const struct uf_plan_allocs none;
	struct uf_controller *c = p->c;
	const struct uf_channel *ch = &c->gtc;
	const struct uf_data_plan *plan = &p->plan;
	struct uf_queue_route route = {};
	struct uf_qmap_pair pair = { .parked_us = plan->parked_us, .parked_ds = plan->parked_ds };
	struct uf_stream s = {
		.epoch = ch->epoch, .revision = ch->revision, .rx_sid = plan->rx_sid,
		.tx_sid = plan->tx_sid, .encryption = UF_ENCRYPTION_UNKNOWN,
	};
	int err;

	/* Nothing to offer. The next revision asks again. */
	if (!c->net.conduit || !c->io.running || !c->omcc.active || ch->fault || !ch->operational ||
	    !uf_path_ready(&ch->assignments, c->state.id, &ch->path))
		return 0;
	if (c->io.power_fault || c->net.bank.blocked)
		return -EIO;
	if (c->stream.epoch == s.epoch && c->stream.revision == s.revision &&
	    c->net.live(c, c->stream.generation))
		return c->retry_generation ? -EINPROGRESS : 0;
	if (p->tries > p->retries)
		return -ETIME;
	p->tries++;
	err = uf_plan_vlans(plan, &ch->path, &s.vlans);
	if (err)
		return err;
	err = uf_plan_layout(plan, p->epoch == s.epoch ? &p->allocs : &none, c->state.id,
			     uf_channel_tcont(ch), &ch->path, &route.layout,
			     &pair.local_us, &pair.selector_ds);
	if (err)
		return err;
	if (c->stream.generation == U32_MAX)
		return -EOVERFLOW;
	if (p->reader) {
		/* Match the decoder selected by uf_ctl_queues(), including the
		 * owner's default before the first Encrypted_Port-ID. The ONU
		 * still requires independent observations of this generation. */
		unsigned int traffic = uf_port_traffic(&ch->oam.ports, ch->path.gem, route.layout.traffic);

		s.encryption = traffic & UF_DECRYPT ? UF_ENCRYPTION_ACTIVE : UF_ENCRYPTION_CLEAR;
	}
	uf_provision_lost(p);
	s.generation = c->stream.generation + 1;
	route.vlans = s.vlans;
	err = uf_rx2_route(p->rx2, c, &route, &pair);
	err = err ?: c->offer(c, &s);
	/* A generation that opened nothing must not look like a service, or the
	 * next attempt would find it live and stop there. */
	if (err && err != -EINPROGRESS)
		c->net.retire(c, s.generation);
	return err;
}

static bool uf_provision_again(int err)
{
	return err == -EINPROGRESS || err == -EBUSY || err == -ENOLINK || err == -ENODATA ||
	       err == -ETIMEDOUT || err == -EAGAIN || err == -ESTALE;
}

/* Detach cancels synchronously while holding RTNL, so never block on it. */
static void uf_provision_work(struct work_struct *work)
{
	struct uf_provision *p = container_of(to_delayed_work(work), struct uf_provision, work);

	if (!uf_rtnl_poll(p->c, &p->armed)) {
		if (READ_ONCE(p->armed))
			schedule_delayed_work(&p->work, 1);
		return;
	}
	if (p->armed) {
		p->last = uf_provision_offer(p);
		if (uf_provision_again(p->last)) {
			schedule_delayed_work(&p->work, msecs_to_jiffies(p->retry_ms));
		} else if (p->last == -ETIME) {
			/* The OLT may have nothing more to change. Without another
			 * round the line would stay up and carry nothing. */
			p->tries = 0;
			schedule_delayed_work(&p->work,
					      msecs_to_jiffies(p->retry_ms * UF_PROVISION_REST));
		} else {
			WRITE_ONCE(p->armed, false);
		}
		if (p->last && !uf_provision_again(p->last) && !p->warned) {
			p->warned = true;
			netdev_warn(p->c->net.pon, "No data service for revision %u (%d)\n",
				    p->seen_revision, p->last);
		}
	}
	rtnl_unlock();
}

/* Some OLTs send broadcast frames on a GEM port of their own. The model takes
 * its entities, but no stream carries it, so ARP or DHCP could be missing. */
static void uf_provision_broadcast(struct uf_provision *p)
{
	const struct uf_links *l = &p->c->gtc.links;
	unsigned int i;

	for (i = 0; i < UF_LINKS; i++) {
		if (!l->path[i].passive || !l->path[i].iw_present ||
		    !uf_provision_first(p->broadcast, l->path[i].gem))
			continue;
		netdev_warn(p->c->net.pon, "The broadcast GEM port %u of the OLT is not carried\n",
			    l->path[i].gem);
	}
}

/* Report other GEMs even if the selected path did not change. Only a new
 * revision needs work, after the OMCI reply that the OLT is waiting for. */
void uf_provision_revised(struct uf_provision *p)
{
	const struct uf_channel *ch = &p->c->gtc;

	ASSERT_RTNL();
	if (!p->ready)
		return;
	if (p->seen_epoch != ch->epoch) {
		memset(p->broadcast, 0, sizeof(p->broadcast));
		memset(p->lost, 0, sizeof(p->lost));
	}
	uf_provision_broadcast(p);
	if (p->seen_epoch == ch->epoch && p->seen_revision == ch->revision) {
		/* A pending offer will check for lost priorities itself. */
		if (p->c->stream.epoch == ch->epoch && p->c->stream.revision == ch->revision)
			uf_provision_lost(p);
		return;
	}
	p->seen_epoch = ch->epoch;
	p->seen_revision = ch->revision;
	p->tries = 0;
	p->warned = false;
	WRITE_ONCE(p->armed, true);
	mod_delayed_work(system_wq, &p->work, msecs_to_jiffies(p->settle_ms));
}

void uf_provision_stop(struct uf_provision *p)
{
	ASSERT_RTNL();
	if (!p->ready)
		return;
	WRITE_ONCE(p->armed, false);
	cancel_delayed_work_sync(&p->work);
	p->allocs = (struct uf_plan_allocs){};
	p->epoch = p->seen_epoch = 0;
	p->seen_revision = 0;
}

int uf_provision_init(struct uf_provision *p)
{
	if (!p->c || !p->rx2 || !p->inventory || !uf_plan_valid(&p->plan, p->inventory) ||
	    !p->settle_ms || !p->retry_ms)
		return -EINVAL;
	INIT_DELAYED_WORK(&p->work, uf_provision_work);
	p->allocs = (struct uf_plan_allocs){};
	p->stage = (struct uf_queue_stage){};
	p->epoch = p->seen_epoch = 0;
	p->seen_revision = p->tries = p->refused = 0;
	p->warned = false;
	p->last = 0;
	p->armed = p->pinned = false;
	p->ready = true;
	return 0;
}
