/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_GMAC_IRQ_H
#define UF_RTL9607C_GMAC_IRQ_H

/* Private to the GMAC, zeroed when the conduit is allocated. The binding
 * holds the conduit for its whole lifetime. RTNL serializes open, stop and
 * bind. IRQ/NAPI only read this state under the GMAC poller lock.
 *
 * An odd sequence is one successful request_irq. The next even value
 * revokes that registration before teardown. Never recycle a sequence,
 * even on 32-bit MIPS. Exhaustion disables RX2 without disabling LAN.
 */
struct uf_gmac_irq_owner {
	const struct uf_gmac_irq_owner *self;
	const struct uf_gmac_tx_port *port;
	unsigned int irq;
	u32 sequence;
};

struct uf_gmac_irq_ref {
	const struct uf_gmac_irq_owner *owner;
	u32 sequence;
};

static inline void uf_gmac_irq_opened(struct uf_gmac_irq_owner *o,
				      const struct uf_gmac_tx_port *port, unsigned int irq)
{
	u32 seq = READ_ONCE(o->sequence);

	ASSERT_RTNL();
	if (!port || !irq || (seq & 1) || seq >= U32_MAX - 1 ||
	    (seq && (o->self != o || o->port != port || o->irq != irq))) {
		smp_store_release(&o->sequence, U32_MAX);
		return;
	}
	if (!seq) {
		o->self = o;
		o->port = port;
		o->irq = irq;
	}
	smp_store_release(&o->sequence, seq + 1);
}

/* Loss of the current handler must not prevent closing its gate. Never
 * direct even a shutdown request at a later registration of the same IRQ. */
static inline bool uf_gmac_irq_original(const struct uf_gmac_irq_ref *ref,
					const struct uf_gmac_tx_port *port)
{
	const struct uf_gmac_irq_owner *o = ref->owner;
	u32 seq;

	if (!o || !port || !(ref->sequence & 1) || ref->sequence == U32_MAX)
		return false;
	seq = smp_load_acquire(&o->sequence);
	return (seq == ref->sequence || seq == ref->sequence + 1) &&
	       o->self == o && o->port == port;
}

static inline bool uf_gmac_irq_live(const struct uf_gmac_irq_ref *ref,
				    const struct uf_gmac_tx_port *port, unsigned int irq)
{
	return uf_gmac_irq_original(ref, port) && irq && ref->owner->irq == irq &&
	       smp_load_acquire(&ref->owner->sequence) == ref->sequence;
}

static inline int uf_gmac_irq_capture(struct uf_gmac_irq_ref *ref,
				      const struct uf_gmac_irq_owner *o,
				      const struct uf_gmac_tx_port *port, unsigned int irq)
{
	struct uf_gmac_irq_ref next;

	ASSERT_RTNL();
	if (!o)
		return -ENODEV;
	next = (struct uf_gmac_irq_ref){ .owner = o, .sequence = smp_load_acquire(&o->sequence) };
	if (!uf_gmac_irq_live(&next, port, irq))
		return -ENODEV;
	*ref = next;
	return 0;
}

int uf_rx2_before_stop(struct uf_gmac_tx_port *port, const struct uf_gmac_irq_ref *registration);

/* ndo_stop runs after NETDEV_GOING_DOWN has detached the controller.
 * The last fence can sleep and must run while the original handler is
 * still registered. Always revoke the IRQ, even if RX2 stays pinned. */
static inline int uf_gmac_irq_stopping(struct uf_gmac_irq_owner *o,
				       struct uf_gmac_tx_port *port, unsigned int irq)
{
	struct uf_gmac_irq_ref ref = { 0 };
	unsigned long flags;
	int rc;

	ASSERT_RTNL();
	if (!o || !port)
		return -EINVAL;
	rc = uf_gmac_irq_capture(&ref, o, port, irq);
	if (!rc)
		rc = uf_rx2_before_stop(port, &ref);
	spin_lock_irqsave(&port->poller.lock, flags);
	if (!uf_gmac_irq_live(&ref, port, irq)) {
		smp_store_release(&o->sequence, U32_MAX);
		rc = rc ?: -ESTALE;
	} else {
		smp_store_release(&o->sequence, ref.sequence + 1);
	}
	spin_unlock_irqrestore(&port->poller.lock, flags);
	return rc;
}

#ifdef __KERNEL__
const struct uf_gmac_irq_owner *rtl9607c_gmac_irq_owner(struct net_device *dev);
#endif
#endif
