/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. A key engine and an urgent reply queue behind the
 * controller's own register map. They store what the driver writes and
 * check nothing about timing, fiber or a real OLT. */
static struct {
	unsigned int select, time, index, data, slot[8], loads, status, words, sent, room, errors;
	struct uf_ploam_words word, msg[UF_KEY_FRAGMENTS * UF_KEY_COPIES];
	bool active, stuck, unread;
} key_bus;

static bool guest_key_owns(unsigned int reg)
{
	return key_bus.active && (reg == 0x7050c0 || reg == UF_BIP_BLOCKS || reg == 0x701500 || (reg >= 0x7050e0 && reg < 0x7050f8) ||
				  (reg >= 0x703010 && reg <= 0x703024));
}

static int guest_key_read(unsigned int reg, unsigned int *value)
{
	switch (reg) {
	case 0x703014: *value = key_bus.time; return 0;
	case UF_BIP_BLOCKS: /* Clears on read. */
		*value = key_bus.errors;
		key_bus.errors = 0;
		return key_bus.unread ? -EIO : 0;
	case 0x703020:
		*value = key_bus.index | ((key_bus.index & 0x8000) && !key_bus.stuck ? 0x4000 : 0);
		return 0;
	case 0x7050c0:
		*value = key_bus.status | (key_bus.sent == key_bus.room ? 0x10 : 0);
		return 0;
	default: return -EIO;
	}
}

static int guest_key_write(unsigned int reg, unsigned int value)
{
	if (reg >= 0x7050e0) {
		if (key_bus.status != 0x100 || reg != 0x7050e0 + 4 * key_bus.words)
			return -EPROTO;
		key_bus.word.data[key_bus.words++] = swab16(value);
		return 0;
	}
	switch (reg) {
	case 0x7050c0:
		if (value == 0x101) {
			if (key_bus.status != 0x100 || key_bus.words != 6 ||
			    key_bus.sent == key_bus.room || key_bus.sent >= ARRAY_SIZE(key_bus.msg))
				return -EPROTO;
			key_bus.msg[key_bus.sent++] = key_bus.word;
		} else if (value != 0x100) {
			return -EPROTO;
		}
		key_bus.status = value;
		key_bus.words = 0;
		return 0;
	case 0x703010:
		key_bus.select = value;
		return value & ~0x8000U ? -EPROTO : 0;
	case 0x703014: key_bus.time = value; return 0;
	case 0x701500: /* Only the AES bit of the live management stream. */
		if (!ctl->omcc.active || (value ^ hw.rx[64]) != 0x10)
			return -EPROTO;
		hw.rx[64] = value;
		return 0;
	case 0x703024: key_bus.data = value; return 0;
	case 0x703020:
		key_bus.index = value;
		if (!(value & 0x8000))
			return 0;
		if (key_bus.select != 0x8000 || (value & 0x7ff8))
			return -EPROTO;
		key_bus.slot[value & 7] = key_bus.data;
		key_bus.loads++;
		return 0;
	default: return -EPROTO;
	}
}

/* One message, and optionally the serial or ranging request seen with it. */
static int key_deliver(const u16 *message, unsigned int event)
{
	head = message;
	return deliver(event, 0) || head ? -EPROTO : 0;
}

/* The messages of an OLT for a session that waits in O2. */
static int key_answered(void)
{
	static const u16 steps[][6] = {
		{ 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 },
		{ 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 },
		{ 0x2a04, 0, 0x0123, 0x4500, 0, 0 },
	};
	static const u16 pon_id[] = { 0xff15, 0x2041, 0x4243, 0, 0, 0 };
	unsigned int i, copy;

	/* Three copies of each step, with a broadcast this ONU cannot use. */
	for (i = 0; i < ARRAY_SIZE(steps); i++) {
		if (key_deliver(pon_id, 0x400))
			return -EPROTO;
		for (copy = 0; copy < 3; copy++)
			/* The request of the other phase is old history. */
			if (key_deliver(steps[i], copy || !i ? 0x400 : 0x700) ||
			    !ctl->io.running || ctl->gtc.fault || ctl->state.phase != UF_SERIAL + i)
				return -EPROTO;
	}
	memset(&key_bus, 0, sizeof(key_bus));
	key_bus.room = UINT_MAX;
	key_bus.active = true;
	return ctl->gtc.operational ? 0 : -EPROTO;
}

static int key_registered(void)
{
	/* Registration uses the ordinary guest queue for its serial template. */
	key_bus.active = false;
	return auto_begin(ctl->gtc.epoch + 1) ? -EIO : key_answered();
}

/* The announced fragments must hold the key now in the engine. */
static bool key_announced(unsigned int count, unsigned int index)
{
	unsigned int i, w, used = 0;

	if (key_bus.sent != count || key_bus.loads != 8)
		return false;
	for (i = 0; i < count; i++) {
		const unsigned int *m = key_bus.msg[i].data;

		if (m[0] != 0x2a05 || m[1] != (index << 8 | (i & 1)))
			return false;
		for (w = 0; w < 4; w++) {
			if (m[2 + w] != key_bus.slot[4 * (i & 1) + w])
				return false;
			used |= m[2 + w];
		}
	}
	return used;
}

static int key_exchange(void)
{
	static const u16 request[] = { 0x2a0d, 0, 0, 0, 0, 0 }, foreign[] = { 0x2b0d, 0, 0, 0, 0, 0 };
	const u32 activations = ctl->io.activations;
	u16 at[6] = { 0xff13 };
	unsigned int i, time;
	int err = -EPROTO;

	if (key_registered() || key_deliver(foreign, 0x400) || key_bus.sent || key_bus.loads ||
	    key_deliver(request, 0x400) || !key_announced(6, 1))
		goto out;
	time = (div_u64(ktime_get_ns(), UF_FRAME_NS) + 800000) & UF_FRAME_MASK;
	at[1] = time >> 16;
	at[2] = time;
	for (i = 0; i < 3; i++) {
		key_bus.sent = 0;
		if (key_deliver(at, 0x400) || key_bus.sent != 1 || key_bus.time != time ||
		    key_bus.msg[0].data[0] != 0x2a09 || key_bus.msg[0].data[1] != 0x13ff ||
		    !ctl->gtc.key.armed || !ctl->io.running)
			goto out;
	}
	/* The queue takes one copy of the key and stays full. That is enough. */
	key_bus.sent = key_bus.loads = 0;
	key_bus.room = 2;
	if (key_deliver(request, 0x400) || !key_announced(2, 2) || key_bus.time == time ||
	    ctl->gtc.key.armed || !ctl->io.running || ctl->gtc.fault)
		goto out;
	/* The OLT asks again after half a key. An engine that does not
	 * answer ends the session. */
	for (i = 0; i < 2; i++) {
		key_bus.sent = key_bus.loads = 0;
		key_bus.room = 1;
		key_bus.stuck = i;
		if (key_deliver(request, 0x400) || ctl->io.running == i || !!ctl->gtc.fault != i ||
		    line.held != i || lane.supply == i || key_bus.sent != !i ||
		    key_bus.loads != (i ? 1 : 8) || ctl->gtc.key.staged)
			goto out;
	}
	if (ctl->io.activations != activations + 1)
		goto out;
	/* Recorded captures count the O5 entries of the older tests only. */
	ctl->io.activations = activations;
	err = 0;
out:
	key_bus.active = false;
	return err;
}
