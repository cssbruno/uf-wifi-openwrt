/* SPDX-License-Identifier: GPL-2.0-only */
/* MAC settings, burst header and equalization delay of the RTL9607C.
 *
 * check_mac.py compares the settings with the archived factory kernel on
 * chip revision 2. We retain the LAN drop selector and explicitly clear
 * the two fields below that activation requires but the SDK preserves.
 *
 * Nothing here can allow light. Each write first asks the owner to confirm
 * that the transmitter is blocked, and each value is read back.
 */
#ifndef UF_RTL9607C_MAC_H
#define UF_RTL9607C_MAC_H

#include "rtl9607c_gpon.h"
#include "onu_activation.h"

#define UF_US_PROTECT	0x705018	/* Opens three upstream words */
#define UF_US_KEY	0xcc19U
#define UF_MIN_DELAY	0x705040
#define UF_EQ_DELAY	0x705044
#define UF_BURST_SETUP	0x705054
#define UF_BURST_BYTE(i) (0x705080 + 4U * (i))
#define UF_BURST_BYTES	12U
#define UF_BURST_MAX	128U	/* G.984.3 9.2.3.20, note 2, including guard and delimiter */
#define UF_BEN_OUTPUT	(1U << 12)	/* UF_DIG18: burst signal to the laser driver */
#define UF_MAC_LANE	0x040e54
#define UF_MAC_LANE_UP	(1U << 13)

/* Upstream bits in one 125 us frame, and the shortest response in bits. */
#define UF_FRAME_BITS	(8U * UF_US_BYTES)
#define UF_RESPONSE_HI	290U
#define UF_RESPONSE_BITS (UF_RESPONSE_HI << 7)

/* The field widths of UF_EQ_DELAY: whole frames and bits in the frame. */
#define UF_EQ_FRAMES	7U

struct uf_mac_ops {
	int (*read)(void *ctx, unsigned int reg, unsigned int *value);
	int (*update)(void *ctx, unsigned int reg, unsigned int mask, unsigned int value);
	/* The whole word, even if it seems unchanged. Only uf_mac_setup() needs it. */
	int (*write)(void *ctx, unsigned int reg, unsigned int value);
	/* Zero only while independent feedback shows the transmitter blocked. */
	int (*hold)(void *ctx);
};

struct uf_mac_word { unsigned int reg, mask, value; };

struct uf_mac_burst { unsigned int setup, bytes; unsigned char byte[UF_BURST_BYTES]; };

static inline int uf_mac_put(void *ctx, const struct uf_mac_ops *ops, unsigned int reg,
			     unsigned int mask, unsigned int value)
{
	unsigned int seen;
	int err = ops->hold(ctx);

	if (!err)
		err = ops->update(ctx, reg, mask, value);
	if (!err)
		err = uf_word(ctx, ops->read, reg, &seen);
	if (err)
		return err < 0 ? err : -EIO;
	return (seen & mask) == value ? 0 : -EIO;
}

/* The register splits the delay, and adds nothing of its own. */
static inline int uf_mac_delay(const struct uf_activation *a, unsigned int *word)
{
	unsigned int bits, frames;

	/* The ranged delay replaces the pre-assigned one. It never adds to it. */
	if (a->phase != UF_OPERATION && a->pre_delay > 0xffffU)
		return -ERANGE; /* Validate the 16-bit field before scaling it. */
	bits = a->phase == UF_OPERATION ? a->eqd_bits : a->pre_delay * 256U;
	if (bits > ~0U - UF_RESPONSE_BITS)
		return -ERANGE;
	bits += UF_RESPONSE_BITS;
	frames = bits / UF_FRAME_BITS;
	if (frames > UF_EQ_FRAMES)
		return -ERANGE;
	*word = frames << 24 | bits % UF_FRAME_BITS;
	return 0;
}

/* G.984.3 9.2.3.1. At 1.24416 Gbit/s the default overhead is 96 bits.
 * Type 3 starts with its MSB even when the previous field ends mid-byte.
 * The RTL stores up to nine bytes before the three delimiter bytes and
 * repeats the last preamble byte. Never truncate a field to make it fit. */
static inline int uf_mac_header(const struct uf_activation *a, struct uf_mac_burst *out)
{
	const unsigned int guard = a->overhead[0], ones_end = guard + a->overhead[1];
	const unsigned int prefix = ones_end + a->overhead[2];
	struct uf_mac_burst h = {0};
	const unsigned int stored = (UF_BURST_BYTES - 3) * 8;
	unsigned int bits = 96 - 24, check = bits, i, length;

	*out = (struct uf_mac_burst){0};
	/* The board's guard setting was capped at 32 bits. Refuse a larger
	 * guard instead of silently shortening the quiet interval. */
	if (guard > 32)
		return -ERANGE;
	if (a->extended) {
		unsigned int before = prefix + 8U * a->preamble_before;
		unsigned int after = prefix + 8U * a->preamble_after;

		/* An explicit zero replaces the implicit type 3 length too. */
		if ((prefix & 7) || before <= guard || after <= guard ||
		    before + 24 > UF_BURST_MAX * 8 || after + 24 > UF_BURST_MAX * 8)
			return -ERANGE;
		bits = a->phase == UF_OPERATION ? after : before;
		/* Check both profiles now. Beyond the literal bytes only the
		 * first complete type 3 pattern needs to be checked. */
		check = before > after ? before : after;
		if (check > stored && check > prefix + 8)
			check = prefix + 8 > stored ? prefix + 8 : stored;
	} else if (prefix > bits) {
		return -ERANGE;
	}
	length = bits / 8 + 3;
	h.bytes = length < UF_BURST_BYTES ? length : UF_BURST_BYTES;
	for (i = 0; i < check; i++) {
		unsigned int bit;

		if (i < guard)
			bit = !(i & 1); /* 0xaa guard fill */
		else if (i < prefix)
			bit = i < ones_end;
		else
			bit = (a->overhead[3] >> (7 - ((i - prefix) & 7))) & 1;
		if (i < stored)
			h.byte[i / 8] |= bit << (7 - (i & 7));
		else if (bit != ((h.byte[UF_BURST_BYTES - 4] >> (7 - (i & 7))) & 1U))
			return -ERANGE;
	}
	memcpy(h.byte + h.bytes - 3, a->overhead + 4, 3);
	memset(h.byte + h.bytes, 0, UF_BURST_BYTES - h.bytes);
	h.setup = (h.bytes - 4) << 8 | length;
	*out = h;
	return 0;
}

/* Under the confirmed hold of a state change. Only what differs from the
 * previous state is written: nothing from O3 to O4, and the delay alone when
 * the OLT corrects it in O5. The line then returns 28 or 26 bus accesses
 * sooner. */
static inline int uf_mac_timing(void *ctx, const struct uf_mac_ops *ops,
				const struct uf_activation *old, const struct uf_activation *next)
{
	struct uf_mac_burst burst, live = { 0 };
	unsigned int word, last = ~0U, i;
	int err;

	if (next->phase < UF_SERIAL || next->phase > UF_OPERATION)
		return -EPROTO;
	err = uf_mac_delay(next, &word);
	if (err)
		return err;
	err = uf_mac_header(next, &burst);
	if (err)
		return err;
	if (old->phase >= UF_SERIAL && old->phase <= UF_OPERATION) {
		err = uf_mac_header(old, &live);
		if (err)
			return err;
		if (uf_mac_delay(old, &last))
			last = ~0U;
	}
	if (memcmp(&burst, &live, sizeof(burst))) {
		/* The same bytes may be repeated for a different length. */
		if (burst.bytes != live.bytes || memcmp(burst.byte, live.byte, burst.bytes))
			for (i = 0; !err && i < burst.bytes; i++)
				err = uf_mac_put(ctx, ops, UF_BURST_BYTE(i), 0xff, burst.byte[i]);
		if (!err)
			err = uf_mac_put(ctx, ops, UF_BURST_SETUP, 0xfff, burst.setup);
	}
	return err || word == last ? err : uf_mac_put(ctx, ops, UF_EQ_DELAY, 0x0703ffff, word);
}

#ifdef UF_MAC_STARTUP
#define UF_DS_DELTA	0x701000	/* Read to clear */
#define UF_US_DELTA	0x705000	/* Read to clear */
#define UF_FC_PON_DROP_CTRL 0x0002d4	/* Owned with the switch flow thresholds */
#define UF_TX_SELECT	0x7050c0	/* bits 10-8: message slot, bit 0: valid */
#define UF_TX_WORD(i)	(0x7050e0 + 4U * (i))

/* Both were set at standby on the UF-WIFI. Include them in the existing
 * masked writes and readbacks under TX hold. The channel checks them again. */
#define UF_DS_DIS_NORMALIZE	(1U << 5)
#define UF_US_LESS_RANDOM	(1U << 11)

/* These three open only with the key. */
static const struct uf_mac_word uf_mac_protected[] = {
	{ UF_MIN_DELAY, 0xffff, UF_RESPONSE_HI << 7 | 50 },
	/* Scrambler, burst polarity, laser not forced, no unsolicited report. */
	{ 0x705014, 0xc709 | UF_US_LESS_RANDOM, 0x408 },
	{ 0x705200, 0x3, 0x1 },
};

static const struct uf_mac_word uf_mac_open[] = {
	{ UF_LOS, 0x1f, 0x3 },		/* Loss of signal, from the optical input */
	{ 0x701014, 0x7df | UF_DS_DIS_NORMALIZE, 0x600 }, /* BWmap CRC, ONU-ID filter and FEC */
	/* PLOAM CRC, own ONU-ID and broadcast, and No_message (11) dropped */
	{ 0x70101c, 0x7ff, 0x70b },
	{ 0x701204, 0xffffffff, 0x11 }, { 0x701208, 0xffffffff, 0x11 },
	{ 0x70126c, 0x1fff, 0x1f3f },
	{ 0x703014, 0x3fffffff, 0 },	/* Encryption key switch time: none */
	/* Multicast passes by table, with the IPv4 and IPv6 address patterns. */
	{ 0x704080, 0x65f, 0x59 }, { 0x70409c, 0xffffff, 0x1005e }, { 0x7040a0, 0xffff, 0x3333 },
	{ 0x704098, 0x1f, 0x10 },	/* GEM reassembly timeout */
	{ 0x70504c, 0xffffffff, 0x1820 }, /* Laser on and off margins, in bits */
	{ 0x705100, 0x3, 0x3 },		/* PLOAM CRC and ONU-ID by hardware */
	{ 0x705180, 0x1, 0 }, { 0x705188, 0x7fff0000, 0x500000 }, { 0x70526c, 0x1, 0x1 },
	{ 0x706020, 0xffffffff, 0x1010 }, { 0x706024, 0x1f03ff, 0x100100 },
	{ 0x706260, 0x7f, 0x28 },
	/* Switch side of the PON port: tag space, longest frame, rate, levels. */
	{ 0x020504, 0x4, 0x4 }, { 0x01103c, 0x3fff, 0x7ef }, { 0x023288, 0xffffff, 0xfda000 },
	{ 0x02d990, 0xfffff, 0xcffff }, { 0xf0293c, 0xff00, 0x3000 },
};

/* The MAC sends these by itself: No_message in every grant that finds no
 * other message, and Dying_Gasp when the supply fails. It fills in the
 * ONU-ID and the CRC. Without the first, each such grant would carry
 * whatever the memory held, and an OLT may give up the ONU. */
static const struct uf_mac_word uf_mac_message[] = { { 7, 0, 0xff04 }, { 5, 0, 0xff03 } };

static inline int uf_mac_messages(void *ctx, const struct uf_mac_ops *ops)
{
	unsigned int i, j, seen;
	int err = 0;

	for (i = 0; !err && i < sizeof(uf_mac_message) / sizeof(uf_mac_message[0]); i++) {
		const struct uf_mac_word *m = &uf_mac_message[i];

		err = ops->hold(ctx);
		if (!err)
			err = ops->write(ctx, UF_TX_SELECT, m->reg << 8);
		if (!err)
			err = uf_word(ctx, ops->read, UF_TX_SELECT, &seen);
		if (!err && (seen & 0x701) != m->reg << 8)
			err = -EIO;
		if (!err)
			err = ops->write(ctx, UF_TX_WORD(0), m->value);
		for (j = 1; !err && j < 6; j++)
			err = ops->write(ctx, UF_TX_WORD(j), 0xaaaa);
		if (!err)
			err = ops->write(ctx, UF_TX_SELECT, m->reg << 8 | 1);
	}
	return err;
}

/* After a confirmed MAC reset. The key is withdrawn even after an error. */
static inline int uf_mac_setup(void *ctx, const struct uf_mac_ops *ops)
{
	unsigned int i, drop, seen;
	int err, closed;

	err = ops->hold(ctx);
	if (err)
		return err < 0 ? err : -EIO;
	err = ops->write(ctx, UF_US_PROTECT, UF_US_KEY);
	for (i = 0; !err && i < sizeof(uf_mac_protected) / sizeof(uf_mac_protected[0]); i++)
		err = uf_mac_put(ctx, ops, uf_mac_protected[i].reg, uf_mac_protected[i].mask,
				 uf_mac_protected[i].value);
	closed = ops->write(ctx, UF_US_PROTECT, 0);
	err = err ? err : closed;
	/* FC_DROP_SEL belongs to the switch's pause/drop threshold profile.
	 * We keep the LAN thresholds. Preserve their selector as well, and
	 * check that the port setup below did not disturb the switch word. */
	if (!err)
		err = ops->hold(ctx);
	if (!err)
		err = uf_word(ctx, ops->read, UF_FC_PON_DROP_CTRL, &drop);
	for (i = 0; !err && i < sizeof(uf_mac_open) / sizeof(uf_mac_open[0]); i++)
		err = uf_mac_put(ctx, ops, uf_mac_open[i].reg, uf_mac_open[i].mask,
				 uf_mac_open[i].value);
	if (!err)
		err = ops->hold(ctx);
	if (!err)
		err = uf_word(ctx, ops->read, UF_FC_PON_DROP_CTRL, &seen);
	if (!err && seen != drop)
		err = -EIO;
	if (!err)
		err = uf_mac_messages(ctx, ops);
	return err > 0 ? -EIO : err;
}

/* Give the clock and the burst signal to the MAC. The board comes up with
 * both overridden, and no reply can leave it like that. The MAC still has
 * no ONU-ID and no grant, and the external block stays in place. */
static inline int uf_mac_release(void *ctx, const struct uf_mac_ops *ops)
{
	unsigned int word;
	int err = uf_word(ctx, ops->read, UF_DIG00, &word);

	if (err)
		return err;
	if (word & 1)
		return -EPERM;
	err = uf_word(ctx, ops->read, UF_MAC_LANE, &word);
	if (err)
		return err;
	/* The factory frees the clock only while the lane reports ready. */
	if (!(word & UF_MAC_LANE_UP))
		return -ENOLINK;
	err = uf_mac_put(ctx, ops, UF_DIG00, 1U << 4, 0);
	if (!err)
		err = uf_mac_put(ctx, ops, UF_FORCE_BEN, 3, 0);
	return err ? err : uf_mac_put(ctx, ops, UF_DIG18, UF_BEN_OUTPUT, UF_BEN_OUTPUT);
}

/* O1 to O2. The caller has seen the downstream frames. */
static inline int uf_mac_standby(void *ctx, const struct uf_mac_ops *ops)
{
	unsigned int state;
	int err = uf_word(ctx, ops->read, UF_STATE, &state);

	if (err)
		return err;
	state &= 0xff0f;
	if (state != (UF_UNASSIGNED << 8 | UF_INITIAL) && state != (UF_UNASSIGNED << 8 | UF_STANDBY))
		return -EPROTO;
	err = uf_mac_put(ctx, ops, UF_UPSTREAM_ID, 0xff00, UF_UNASSIGNED << 8);
	return err ? err : uf_mac_put(ctx, ops, UF_STATE, 0xff0f, UF_UNASSIGNED << 8 | UF_STANDBY);
}
#endif
#endif
