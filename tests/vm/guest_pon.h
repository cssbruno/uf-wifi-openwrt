/* SPDX-License-Identifier: GPL-2.0-only */
/* The drain and page count registers of the PON transmitter, and what they
 * do to a stream. The words are spelled out here, not taken from the
 * adapter. A stream that was open holds pages until its queue is drained.
 * Nothing reports an idle engine, because no source says that the chip
 * does. */
#define GUEST_OMCC_QUEUE 7U

enum guest_pon_fault {
	PON_OK,
	PON_VALID_READ,		/* one failed read of the valid bits */
	PON_DRAIN_READ,		/* one failed read of the drain status */
	PON_DRAIN_STUCK,	/* a drain that never ends */
	PON_PAGES_ONCE,		/* one count above zero */
	PON_PAGES_HELD,		/* pages that no drain returns */
	PON_PAGES_WRITE,	/* one failed page command */
	PON_PAGES_STUCK,	/* page commands that never end */
	PON_SELECTOR,		/* the stream feeds another queue */
	PON_MEMBER,		/* the queue left its T-CONT */
};

static struct {
	enum guest_pon_fault fault;
	/* The fault and the flipped valid bits wait for this many reads. */
	unsigned int skip, flip;
	bool foreign, extra; /* somebody else's drain, one page too many */
	bool draining, hold; /* hold: the GMAC keeps the OMCI descriptor */
	unsigned int command, sid, polls, page, page_polls, pages[128];
	unsigned int drains, returned, bad;
	unsigned int refused, retained, live, timeouts;
} pon;

static bool guest_data_open(void);
static void guest_tx_returned(unsigned int sid);
static int guest_drain_pages(unsigned int sid, unsigned int *value);

static bool guest_pon_faulty(enum guest_pon_fault fault, bool once)
{
	if (pon.skip || pon.fault != fault)
		return false;
	if (once)
		pon.fault = PON_OK;
	return true;
}

/* SIDs 64, 87 and 88 share this word. */
static int guest_pon_valid_read(unsigned int *value)
{
	*value = qhw.valid | sid_bus.enabled;
	if (guest_pon_faulty(PON_VALID_READ, true))
		return -ENXIO;
	if (pon.skip)
		pon.skip--;
	else
		*value ^= pon.flip;
	return 0;
}

static bool guest_pon_valid(unsigned int sid)
{
	return ((qhw.valid | sid_bus.enabled) ^ (pon.skip ? 0 : pon.flip)) & BIT(sid - 64);
}

static int guest_pon_read(unsigned int reg, unsigned int *value)
{
	switch (reg) {
	case 0xf020f4:
		if (guest_pon_faulty(PON_DRAIN_READ, true))
			return -ENXIO;
		if (pon.draining && !guest_pon_faulty(PON_DRAIN_STUCK, false) && !--pon.polls) {
			pon.draining = false;
			if (!guest_pon_faulty(PON_PAGES_HELD, false))
				pon.pages[pon.sid] = 0;
			guest_tx_returned(pon.sid);
		}
		*value = pon.command | pon.draining | (pon.foreign && !pon.skip);
		return 0;
	case 0xf02930:
		if (pon.page_polls && !guest_pon_faulty(PON_PAGES_STUCK, false))
			pon.page_polls--;
		*value = pon.page | (pon.page_polls ? BIT(9) : 0);
		return 0;
	case 0xf02938:
		if (pon.page_polls || !(pon.page & BIT(7)))
			break;
		/* The count has 13 bits. The others belong to somebody else. */
		*value = 0x5a5a0000 | BIT(13) | pon.pages[pon.page & 127];
		if (guest_pon_faulty(PON_PAGES_ONCE, true) || (pon.extra && !pon.skip))
			*value |= 1;
		return guest_drain_pages(pon.page & 127, value);
	}
	pon.bad++;
	return -EPROTO;
}

static int guest_pon_write(unsigned int reg, unsigned int value)
{
	unsigned int queue = value >> 3, sid = value & 127;

	if (reg == 0xf020f4) {
		sid = queue == GUEST_OMCC_QUEUE ? 64 : queue == 75 ? 87 : queue == 93 ? 88 : 0;
		/* The stream must be closed before, or it refills the queue.
		 * The register holds one command. */
		if (value != (queue << 3 | 6) || !sid || pon.draining ||
		    (pon.foreign && !pon.skip) || guest_pon_valid(sid))
			goto bad;
		if (sid != 64) {
			if (!qhw.direct || !hw.reserved || hw.queues.layout.tx_sid != sid ||
			    guest_data_open())
				goto bad;
			qhw.rx_stops++;
		}
		pon.command = value;
		pon.sid = sid;
		pon.polls = 3;
		pon.draining = true;
		pon.drains++;
		return 0;
	}
	/* An open stream has no use for a page count. */
	if (reg != 0xf02930 || value != (sid | BIT(7)) || (sid != 64 && sid != 87 && sid != 88) ||
	    guest_pon_valid(sid))
		goto bad;
	if (guest_pon_faulty(PON_PAGES_WRITE, true))
		return -ENXIO;
	pon.page = value;
	pon.page_polls = 2;
	return 0;
bad:
	pon.bad++;
	return -EPROTO;
}
