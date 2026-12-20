/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_GPON_H
#define UF_RTL9607C_GPON_H

/* Native-endian switch-core words, not MIPS virtual addresses. */
#define UF_MODEL         0x010000
#define UF_IO_GPIO_EN    0x000038
#define UF_DIG00         0x040030
#define UF_DIG18         0x040090
#define UF_DIG1D         0x0400a4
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
	int err = read(ctx, reg, value);

	if (err)
		return err;
	return *value == ~0U ? -EIO : 0;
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
static inline int uf_startup_read(void *ctx, uf_read_fn read, struct uf_startup *out)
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

/* Three separate fixed digital queries. The analog page, interrupt
 * latches, indirect engines and PON NIC blocks remain out of scope.
 * A configuration bit cannot serve as a timing or safety interlock.
 */
enum uf_control_page { UF_MUX, UF_CLOCK, UF_TX };

struct uf_control {
	unsigned int mode, bits, extra;
};

static inline int uf_control_read(void *ctx, uf_read_fn read, enum uf_control_page page,
				  struct uf_control *out)
{
	struct uf_startup before, after;
	unsigned int reg, mask, a, b, c = 0, d = 0;
	int err;

	switch (page) {
	case UF_MUX:
		reg = UF_IO_GPIO_EN;
		mask = 0x14;
		break;
	case UF_CLOCK:
		reg = UF_DIG00;
		mask = 0xdc3; /* analog, GPON and block reset fields, 155 MHz, TXDIS, stop */
		break;
	case UF_TX:
		reg = UF_DIG18;
		mask = 0x19c4; /* burst and TXDIS output enables, overrides and inversion */
		break;
	default:
		return -EINVAL;
	}
	err = uf_startup_read(ctx, read, &before);
	if (err)
		return err;
	if (before.soft_rst || (before.mode != UF_MODE_OFF && before.mode != UF_MODE_GPON))
		return -EBUSY;
	err = uf_word(ctx, read, reg, &a);
	if (err)
		return err;
	if (page == UF_CLOCK) {
		err = uf_word(ctx, read, UF_DIG1D, &c);
		if (err)
			return err;
		err = uf_word(ctx, read, UF_DIG1D, &d);
		if (err)
			return err;
	}
	err = uf_word(ctx, read, reg, &b);
	if (err)
		return err;
	err = uf_startup_read(ctx, read, &after);
	if (err)
		return err;
	if (after.mode != before.mode || after.soft_rst || after.rst_done != before.rst_done ||
	    ((a ^ b) & mask) || ((c ^ d) & 0x1f000))
		return -EAGAIN;
	*out = (struct uf_control){ before.mode, a & mask, c & 0x1f000 };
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
static inline int uf_read_gtc(void *ctx, uf_read_fn read, struct uf_gtc *out)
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

#ifdef __KERNEL__
struct device;
void rtl9607c_gpon_debugfs(struct device *dev);
#endif
#endif
