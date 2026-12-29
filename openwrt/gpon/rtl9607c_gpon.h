/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_GPON_H
#define UF_RTL9607C_GPON_H

#ifdef __KERNEL__
#include <linux/errno.h>
#else
#include <errno.h>
#endif

/* Native-endian switch-core words, not MIPS virtual addresses. */
#define UF_MODEL         0x010000
#define UF_IO_GPIO_EN    0x000038
#define UF_DIG00         0x040030
#define UF_DIG02         0x040038
#define UF_DIG03         0x04003c
#define UF_DIG18         0x040090
#define UF_TX_ENABLES    0x1800U	/* BEN_OE and TXDIS_OE in UF_DIG18 */
#define UF_DIG1D         0x0400a4
#define UF_FORCE_BEN     0x0400e4
#define UF_BEN_MODE      (1U << 0)
#define UF_PORT(p)       (0x200 + 4 * (p))
#define UF_FORCE(p)      (0x238 + 4 * (p))
#define UF_SDS0          0x000270
#define UF_MODE_MASK     0x1fU
#define UF_MODE_GPON     0x08U
#define UF_MODE_OFF      0x1fU
#define UF_ACTIVE        0x00027c
#define UF_RESET         0x70000c
#define UF_VERSION       0x700010
#define UF_STATE         0x701010
#define UF_LOS           0x701040
#define UF_SUPERFRAME    0x701048
#define UF_UPSTREAM_ID   0x705010

/* Restrict this experiment to the observed board revision and GPON MAC. */
#define UF_9607C_A       0x96071800U
#define UF_GTC_V1        0x11110320U
#define UF_FRAME_MASK    0x3fffffffU
#define UF_RST_DONE      (1U << 8)
#define UF_SOFT_RST      (1U << 0)

struct uf_switch {
	unsigned int active;
	unsigned int link;
	unsigned int forced;
};

struct uf_gtc {
	unsigned int version;
	unsigned int rst_done;
	unsigned int soft_rst;
	unsigned int ready;
	unsigned int valid;
	unsigned int state;
	unsigned int optical;
	unsigned int cdr;
	unsigned int filter;
	unsigned int superframe;
};

/* The driver links one copy of the four long snapshot readers, from
 * rtl9607c_regs.c. The host tests and the separate reset writer keep
 * their own, so that neither depends on the driver. */
#if !defined(__KERNEL__) || defined(UF_REGS_LOCAL)
#define UF_REGS static inline
#else
#define UF_REGS_SHARED
#ifdef UF_REGS_BODY
#define UF_REGS
#endif
#endif
typedef int (*uf_read_fn)(void *ctx, unsigned int reg, unsigned int *val);

/* Only decode a value already read from GPON_RESET. No reset commands. */
static inline int uf_decode_reset(unsigned int word, struct uf_gtc *s)
{
	if (word == ~0U)
		return -EIO;
	s->rst_done = !!(word & UF_RST_DONE);
	s->soft_rst = !!(word & UF_SOFT_RST);
	s->ready = s->rst_done && !s->soft_rst;
	return 0;
}

/* Reject an all-ones bus response before masking it into plausible fields.
 * A legitimate 30-bit counter maximum is still accepted with reserved bits clear.
 */
static inline int uf_word(void *ctx, uf_read_fn read, unsigned int reg,
			  unsigned int *value)
{
	/* Never accept a previous value on a short/empty bus completion.
	 * The reader must return exactly zero and supply a fresh word. */
	unsigned int word = ~0U;
	int err = read(ctx, reg, &word);

	if (err)
		return err < 0 ? err : -EIO;
	if (word == ~0U)
		return -EIO;
	*value = word;
	return 0;
}

static inline int uf_model(void *ctx, uf_read_fn read)
{
	unsigned int id;
	int err = uf_word(ctx, read, UF_MODEL, &id);

	if (err)
		return err;
	return id == UF_9607C_A ? 0 : -ENODEV;
}

struct uf_startup {
	unsigned int mode;
	unsigned int rst_done;
	unsigned int soft_rst;
};

/* One on-demand switch configuration field, bracketed by reset reads.
 * Neither the lane's analog bank nor any optical control is sampled.
 * Publish nothing on a failed or inconsistent observation.
 */
#ifdef UF_REGS_SHARED
int uf_startup_read(void *ctx, uf_read_fn read, struct uf_startup *out);
#endif
#ifdef UF_REGS
UF_REGS int uf_startup_read(void *ctx, uf_read_fn read, struct uf_startup *out)
{
	unsigned int version, before, after, first, last;
	int err;

	err = uf_model(ctx, read);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_VERSION, &version);
	if (err || version != UF_GTC_V1)
		return err ? err : -ENODEV;
	err = uf_word(ctx, read, UF_RESET, &before);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_SDS0, &first);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_SDS0, &last);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_RESET, &after);
	if (err)
		return err;
	if (((before ^ after) & (UF_SOFT_RST | UF_RST_DONE)) ||
	    ((first ^ last) & UF_MODE_MASK))
		return -EAGAIN;
	*out = (struct uf_startup){
		.mode = last & UF_MODE_MASK,
		.rst_done = !!(after & UF_RST_DONE),
		.soft_rst = !!(after & UF_SOFT_RST)
	};
	return 0;
}
#endif

/* Three separate fixed digital queries. The analog page, interrupt
 * latches, indirect engines and PON NIC blocks remain out of scope.
 * A configuration bit cannot serve as a timing or safety interlock.
 */
enum uf_control_page { UF_MUX, UF_CLOCK, UF_TX };

struct uf_tx_settings {
	unsigned int output, burst, delay, force;
};

/* FORCE_BEN is a separate override from BEN_OE. Bracket the digital
 * controls with its selector and value. Retain only the documented bits.
 * This is a consistency check, never a measurement of optical output.
 */
static inline int uf_tx_pair(void *ctx, uf_read_fn read, struct uf_tx_settings *out)
{
	static const unsigned int regs[] = { UF_FORCE_BEN, UF_DIG02, UF_DIG03, UF_DIG18 };
	static const unsigned int masks[] = { 3, 0xf00, 0x70, 0x7ffc };
	unsigned int first[4], word, i;
	int err;

	for (i = 0; i < 4; i++) {
		err = uf_word(ctx, read, regs[i], &first[i]);
		if (err)
			return err;
		first[i] &= masks[i];
	}
	for (i = 4; i > 0; i--) {
		err = uf_word(ctx, read, regs[i-1], &word);
		if (err)
			return err;
		if ((word & masks[i-1]) != first[i-1])
			return -EAGAIN;
	}
	*out = (struct uf_tx_settings){
		.force = first[0], .burst = first[1], .delay = first[2], .output = first[3]
	};
	return 0;
}

struct uf_control {
	unsigned int mode, bits, extra;
	struct uf_tx_settings tx;
};

static inline int uf_control_read(void *ctx, uf_read_fn read, enum uf_control_page page,
				  struct uf_control *out)
{
	struct uf_startup before, after;
	struct uf_control row = { 0 };
	unsigned int reg, mask, a, b, c, d;
	int err;

	if (page != UF_MUX && page != UF_CLOCK && page != UF_TX)
		return -EINVAL;
	err = uf_startup_read(ctx, read, &before);
	if (err)
		return err;
	if (before.soft_rst || (before.mode != UF_MODE_OFF && before.mode != UF_MODE_GPON))
		return -EBUSY;
	if (page == UF_TX) {
		err = uf_tx_pair(ctx, read, &row.tx);
		if (err)
			return err;
	} else {
		reg = page == UF_CLOCK ? UF_DIG00 : UF_IO_GPIO_EN;
		mask = page == UF_CLOCK ? 0xdff : 0x14;
		err = uf_word(ctx, read, reg, &a);
		if (err)
			return err;
		if (page == UF_CLOCK) {
			err = uf_word(ctx, read, UF_DIG1D, &c);
			if (!err)
				err = uf_word(ctx, read, UF_DIG1D, &d);
			if (err)
				return err;
			if ((c ^ d) & 0x1f020)
				return -EAGAIN;
			row.extra = c & 0x1f020;
		}
		err = uf_word(ctx, read, reg, &b);
		if (err)
			return err;
		if ((a ^ b) & mask)
			return -EAGAIN;
		row.bits = a & mask;
	}
	err = uf_startup_read(ctx, read, &after);
	if (err)
		return err;
	if (after.mode != before.mode || after.soft_rst || after.rst_done != before.rst_done)
		return -EAGAIN;
	row.mode = before.mode;
	*out = row;
	return 0;
}

/* Only the four copper ports and port 5. Never infer optical sync from link. */
static inline int uf_read_switch(void *ctx, uf_read_fn read, struct uf_switch *out)
{
	struct uf_switch s = { 0 };
	unsigned int p, v;
	int err;

	err = uf_model(ctx, read);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_ACTIVE, &v);
	if (err)
		return err;
	s.active = (v >> 9) & 0x2f;
	for (p = 0; p <= 5; p++) {
		if (p == 4)
			continue;
		err = uf_word(ctx, read, UF_PORT(p), &v);
		if (err)
			return err;
		s.link |= ((v >> 4) & 1) << p;
		err = uf_word(ctx, read, UF_FORCE(p), &v);
		if (err)
			return err;
		s.forced |= ((v >> 4) & 1) << p;
	}
	*out = s;
	return 0;
}

/* Do not touch interrupt latches, counters with clear-on-read semantics,
 * PLOAM queues, transmit controls or any indirect access engine.
 * ONU_STATE is a software-controlled field, not proof of registration.
 */
#ifdef UF_REGS_SHARED
int uf_read_gtc(void *ctx, uf_read_fn read, struct uf_gtc *out);
#endif
#ifdef UF_REGS
UF_REGS int uf_read_gtc(void *ctx, uf_read_fn read, struct uf_gtc *out)
{
	struct uf_gtc s = { 0 };
	unsigned int v, state, los, check;
	int err;

	err = uf_model(ctx, read);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_VERSION, &s.version);
	if (err)
		return err;
	if (s.version != UF_GTC_V1) {
		*out = s;
		return 0;
	}
	err = uf_word(ctx, read, UF_RESET, &v);
	if (err)
		return err;
	err = uf_decode_reset(v, &s);
	if (err)
		return err;
	if (!s.ready) {
		*out = s;
		return 0;
	}
	err = uf_word(ctx, read, UF_STATE, &state);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_LOS, &los);
	if (err)
		return err;
	err = uf_word(ctx, read, UF_SUPERFRAME, &v);
	if (err)
		return err;
	s.superframe = v & UF_FRAME_MASK;
	err = uf_word(ctx, read, UF_LOS, &check);
	if (err)
		return err;
	if ((check ^ los) & 0x51f)
		return -EAGAIN;
	err = uf_word(ctx, read, UF_STATE, &check);
	if (err)
		return err;
	if ((state ^ check) & 0xf)
		return -EAGAIN;
	err = uf_word(ctx, read, UF_RESET, &check);
	if (err)
		return err;
	if ((check & (UF_RST_DONE | UF_SOFT_RST)) != UF_RST_DONE)
		return -EAGAIN;

	s.state = state & 0xf; /* Do not export ONU_ID in bits 15:8. */
	s.optical = ((los >> 8) & 1) | ((los & 3) << 1);
	s.cdr = ((los >> 10) & 1) | (((los >> 2) & 3) << 1);
	s.filter = (los >> 4) & 1;
	s.valid = 1;
	*out = s;
	return 0;
}
#endif

/* A single read-only preflight. Bracket the digital sample with clock
 * reads. Never inspect downstream state on an off lane or a pending MAC.
 * A software state code is not evidence of optical synchronization.
 */
struct uf_preflight {
	struct uf_startup lane;
	unsigned int digital, stop, force125, burst, observed, state;
};

#ifdef UF_REGS_SHARED
int uf_preflight_read(void *ctx, uf_read_fn read, struct uf_preflight *out);
#endif
#ifdef UF_REGS
UF_REGS int uf_preflight_read(void *ctx, uf_read_fn read, struct uf_preflight *out)
{
	struct uf_preflight p = { 0 };
	struct uf_startup end;
	struct uf_tx_settings tx;
	struct uf_gtc sample;
	unsigned int first, last;
	int err = uf_startup_read(ctx, read, &p.lane);

	if (err)
		return err;
	if (p.lane.soft_rst || (p.lane.mode != UF_MODE_GPON && p.lane.mode != UF_MODE_OFF)) {
		*out = p;
		return 0;
	}
	err = uf_word(ctx, read, UF_DIG00, &first);
	if (!err)
		err = uf_tx_pair(ctx, read, &tx);
	if (!err)
		err = uf_word(ctx, read, UF_DIG00, &last);
	if (err)
		return err;
	if ((first ^ last) & 0xdff)
		return -EAGAIN;
	p.digital = 1;
	p.stop = first & 1; /* WSDS_DIG_00.CFG_STOP_CLK */
	p.force125 = (first >> 4) & 1;
	p.burst = tx.force & UF_BEN_MODE;
	if (p.lane.mode == UF_MODE_GPON && p.lane.rst_done && !p.stop) {
		err = uf_read_gtc(ctx, read, &sample);
		if (err)
			return err;
		if (!sample.valid)
			return -EAGAIN;
		p.observed = 1;
		p.state = sample.state;
	}
	err = uf_startup_read(ctx, read, &end);
	if (err)
		return err;
	if (end.mode != p.lane.mode || end.rst_done != p.lane.rst_done || end.soft_rst)
		return -EAGAIN;
	*out = p;
	return 0;
}
#endif

/* Only a provisioned controller may request this check. Keep both IDs
 * private. The same ID must still be selected in both directions at O5.
 * No activation attempt or modification of the ID registers.
 */
static inline int uf_check_assignment(void *ctx, uf_read_fn read, unsigned int id)
{
	struct uf_preflight p;
	unsigned int first, state, last, reset;
	int err;

	if (id >= 254)
		return -EINVAL;
	err = uf_preflight_read(ctx, read, &p);
	if (err)
		return err;
	if (!p.observed || p.state != 5 || p.burst || p.force125)
		return -ENOLINK;
	err = uf_word(ctx, read, UF_UPSTREAM_ID, &first);
	if (!err)
		err = uf_word(ctx, read, UF_STATE, &state);
	if (!err)
		err = uf_word(ctx, read, UF_UPSTREAM_ID, &last);
	if (!err)
		err = uf_word(ctx, read, UF_RESET, &reset);
	if (err)
		return err;
	if ((reset & (UF_RST_DONE | UF_SOFT_RST)) != UF_RST_DONE ||
	    (state & 0xff0f) != ((id << 8) | 5) ||
	    (first & 0xff00) != id << 8 || (last & 0xff00) != id << 8)
		return -ENOLINK;
	return 0;
}

#ifdef __KERNEL__
struct device;
struct uf_pon_provider;
void rtl9607c_gpon_debugfs(struct device *dev);
int rtl9607c_onu_register(struct device *dev, void *ctx, uf_read_fn read,
			  struct uf_pon_provider *provider);
#endif
#endif
