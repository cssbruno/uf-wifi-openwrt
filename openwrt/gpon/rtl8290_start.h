/* SPDX-License-Identifier: GPL-2.0-only */
/* Start-up, burst modes and shutdown of the RTL8290 laser chip.
 *
 * Registers, values, order and waits were read from the factory driver
 * europa.ko 4.0.4 and 4.11.1. check_start.py runs both modules on a model of
 * the chip and compares every write that changes a register with this file.
 *
 * Differences, all on purpose:
 *   - TX_DIS stays asserted from the reset to the first release by the MAC.
 *     The factory keeps the pin low from the start.
 *   - Every wait has a limit and every failure is returned.
 *   - The 8051 in the chip stays stopped, as in the older Realtek driver. Its
 *     program is not in this repository. It averages the received light and
 *     sets status register 0x3c3 from it. Whether the light pin is as steady
 *     without the program has to be measured on the board.
 *   - The laser enables of the stored profile are masked. Only the start-up
 *     below turns them on.
 *   - The dark-current and supply-voltage measurements are left out. They
 *     feed displays and the voltage alarm threshold.
 *
 * Include rtl8290_profile.h first. Nothing here touches a pin.
 */
#ifndef UF_RTL8290_START_H
#define UF_RTL8290_START_H

/* I2C addresses: two diagnostic pages, settings, status. */
#define UF_LDD_A0	0x50U
#define UF_LDD_A2	0x51U
#define UF_LDD_SET	0x54U
#define UF_LDD_STAT	0x55U

/* What the factory loads. The rest of each page never leaves the flash. */
#define UF_LDD_A0_BYTES	128U
/* Bytes 96 and up are live readings that belong to the chip. */
#define UF_LDD_A2_BYTES	96U
#define UF_LDD_REGS	125U

/* Setting 0x54 */
#define UF_LDD_CONTROL	0x54U
#define UF_LDD_TX_POWER	0x04U
#define UF_LDD_LDX	0x08U
#define UF_LDD_LASER	(UF_LDD_TX_POWER | UF_LDD_LDX)
#define UF_LDD_RX_PIN	0x40U		/* the light signal towards the switch */
#define UF_LDD_TXDIS	0x03U
#define UF_LDD_TXDIS_TX	0x01U		/* TX_DIS stops only the transmitter */
#define UF_LDD_FINAL	0x4dU
/* Setting 0x53 */
#define UF_LDD_NO_8051	0x04U
/* Setting 0x5e */
#define UF_LDD_TXDIS_LOW 0x04U		/* TX_DIS would block when low */
/* A4[0x63], SW_FAULT_INHIBIT2. See docs/driver/LASER.md. */
#define UF_LDD_SW_FAULT2 0x63U
#define UF_LDD_SW_FAULT2_REV0 0x07U
/* Status 0x83 */
#define UF_LDD_BLOCKED	UF_EU_TX_DIS
#define UF_LDD_NO_LIGHT	UF_EU_RX_LOS
/* Status 0xc2 */
#define UF_LDD_TX_LIGHT	0x10U
/* Status 0x89: burst enable held too long, photodiode current too high */
#define UF_LDD_RUNAWAY	0x28U

#define UF_LDD_RESET_US	30000U
#define UF_LDD_KELVIN	233U
#define UF_LDD_ROUNDS	30

struct uf_ldd_ops {
	/* One byte each. The caller owns the bus and may sleep. */
	int (*read)(void *ctx, unsigned int dev, unsigned int reg, unsigned char *value);
	int (*write)(void *ctx, unsigned int dev, unsigned int reg, unsigned char value);
	void (*wait)(void *ctx, unsigned int us);
	/* Zero while the start-up may go on: block held, supply on, in time. */
	int (*check)(void *ctx);
	/* Only the UF-WIFI adapter with the RTL8290 revision 0 identity guard. */
	bool uf_wifi_rev0;
};

struct uf_ldd {
	const struct uf_ldd_ops *ops;
	void *ctx;
	const struct uf_europa *profile;
	unsigned char image[UF_LDD_REGS];	/* what the settings must read */
	unsigned int kelvin;			/* of the last correction */
	unsigned int measured_dk;		/* current trimmed mean in 0.1 K, zero if invalid */
	unsigned int bad;			/* device << 8 | register, for the log */
	bool loaded, started, steering, changing;
};

struct uf_ldd_view {
	unsigned char control, status, signal, faults;
};

static inline int uf_ldd_get(struct uf_ldd *l, unsigned int dev, unsigned int reg,
			     unsigned char *value)
{
	int err = l->ops->read(l->ctx, dev, reg, value);

	if (err)
		l->bad = dev << 8 | reg;
	return err > 0 ? -EIO : err;
}

static inline int uf_ldd_put(struct uf_ldd *l, unsigned int dev, unsigned int reg,
			     unsigned int value)
{
	int err = l->ops->write(l->ctx, dev, reg, value);

	if (err)
		l->bad = dev << 8 | reg;
	else if (dev == UF_LDD_SET && reg < UF_LDD_REGS)
		l->image[reg] = value;
	return err > 0 ? -EIO : err;
}

/* The settings were read back after loading, so their image is current. */
static inline int uf_ldd_bits(struct uf_ldd *l, unsigned int reg, unsigned int mask,
			      unsigned int value)
{
	return uf_ldd_put(l, UF_LDD_SET, reg, (l->image[reg] & ~mask) | value);
}

/* Wait until the bits read back as wanted. The limit counts the waits. */
static inline int uf_ldd_poll(struct uf_ldd *l, unsigned int reg, unsigned int mask,
			      unsigned int want, unsigned int us, unsigned int tries)
{
	unsigned char value;
	int err;

	while (tries--) {
		err = l->ops->check(l->ctx);
		if (!err)
			err = uf_ldd_get(l, UF_LDD_STAT, reg, &value);
		if (err || (value & mask) == want)
			return err;
		l->ops->wait(l->ctx, us);
	}
	l->bad = UF_LDD_STAT << 8 | reg;
	return -ETIMEDOUT;
}

/* The value of a setting before the start-up. The three APC levels replace
 * bytes of the page, and nothing in it may enable the laser. */
static inline unsigned char uf_ldd_setting(const struct uf_europa *p, unsigned int reg)
{
	switch (reg) {
	case 0x3a: return p->p0;
	case 0x3b: return p->p1;
	case 0x3d: return p->pavg;
	case 0x53: return p->a4[reg] | UF_LDD_NO_8051;
	case UF_LDD_CONTROL:
		return (p->a4[reg] & ~(UF_LDD_LASER | UF_LDD_RX_PIN | UF_LDD_TXDIS)) | UF_LDD_TXDIS_TX;
	}
	return p->a4[reg];
}

static inline unsigned int uf_ldd_steer(const struct uf_europa *p)
{
	return (p->p0 * 8U + p->p1 * 25U) / 32;
}

/* Refuse a profile that contradicts the board or cannot be expressed. */
static inline int uf_ldd_check(const struct uf_europa *p)
{
	unsigned int i;

	if (!p || (p->a4[0x5e] & UF_LDD_TXDIS_LOW) || uf_ldd_steer(p) > 0xff)
		return -EINVAL;
	/* An erased table would ask for the highest current. */
	for (i = 0; i < sizeof(p->apd); i++)
		if (p->apd[i] == 0xff || p->laser[2 * i] == 0xff || p->laser[2 * i + 1] == 0xff)
			return -EINVAL;
	return 0;
}

static inline int uf_ldd_view(struct uf_ldd *l, struct uf_ldd_view *v)
{
	int err = uf_ldd_get(l, UF_LDD_SET, UF_LDD_CONTROL, &v->control);

	if (!err)
		err = uf_ldd_get(l, UF_LDD_STAT, 0x89, &v->faults);
	if (!err)
		err = uf_ldd_get(l, UF_LDD_STAT, 0xc2, &v->signal);
	return err ? err : uf_ldd_get(l, UF_LDD_STAT, 0x83, &v->status);
}

/* What the chip itself says about its transmitter. It senses the TX_DIS pin
 * at its own input and has its own light detector. */
enum uf_ldd_state { UF_LDD_IS_OFF, UF_LDD_IS_BLOCKED, UF_LDD_IS_OPEN };

static inline int uf_ldd_witness(struct uf_ldd *l, enum uf_ldd_state want)
{
	struct uf_ldd_view v;
	int err = uf_ldd_view(l, &v);

	if (err)
		return err;
	l->bad = UF_LDD_STAT << 8 | 0x83;
	/* Any other mode ignores the pin or has not been seen on the board. */
	if ((v.control & UF_LDD_TXDIS) != UF_LDD_TXDIS_TX ||
	    !(v.status & UF_LDD_BLOCKED) != (want == UF_LDD_IS_OPEN))
		return -ENOLINK;
	if (want == UF_LDD_IS_OFF && (v.control & UF_LDD_LASER))
		return -EPERM;
	if (want != UF_LDD_IS_OPEN && (v.signal & UF_LDD_TX_LIGHT))
		return -EPERM;
	if (want == UF_LDD_IS_OPEN &&
	    ((v.faults & UF_LDD_RUNAWAY) || (v.control & UF_LDD_LASER) != UF_LDD_LASER))
		return -EIO;
	l->bad = 0;
	return 0;
}

/* The reset can cut its own acknowledge, so the reply is not checked. The
 * settings that come back decide. */
static inline int uf_ldd_reset(struct uf_ldd *l)
{
	unsigned char value;
	int err = uf_ldd_get(l, UF_LDD_STAT, 0x99, &value);

	if (err)
		return err;
	l->loaded = l->started = l->steering = l->changing = false;
	l->kelvin = 0;
	l->measured_dk = 0;
	l->ops->write(l->ctx, UF_LDD_STAT, 0x99, value | 1);
	l->ops->wait(l->ctx, UF_LDD_RESET_US);
	return uf_ldd_witness(l, UF_LDD_IS_OFF);
}

/* Before the profile is loaded. */
static inline int uf_ldd_begin(struct uf_ldd *l, const struct uf_europa *p)
{
	unsigned char value;
	int err = uf_ldd_check(p);

	if (!err)
		err = uf_ldd_reset(l);
	if (!err)
		err = uf_ldd_get(l, UF_LDD_SET, 0x53, &value);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x53, value | UF_LDD_NO_8051);
	if (!err)
		err = uf_ldd_poll(l, 0x83, 0xe0, 0xc0, 10000, 50);
	if (!err)
		err = uf_ldd_poll(l, 0x01, 0x80, 0x80, 10000, 50);
	l->profile = err ? NULL : p;
	return err;
}

/* Keep the factory write. For 0xff at this one address the UF-WIFI reads
 * 0x07, including both documented RX fault fields and bit 2. Bind the
 * complete byte now, before the independent forward and reverse scans.
 * A failed read or a later change must never select another encoding. */
static inline int uf_ldd_load_setting(struct uf_ldd *l, unsigned int off)
{
	unsigned char value = uf_ldd_setting(l->profile, off), seen;
	int err = uf_ldd_put(l, UF_LDD_SET, off, value);

	if (err || !l->ops->uf_wifi_rev0 || off != UF_LDD_SW_FAULT2 || value != 0xff)
		return err;
	err = uf_ldd_get(l, UF_LDD_SET, off, &seen);
	if (err)
		return err;
	if (seen != value && seen != UF_LDD_SW_FAULT2_REV0) {
		l->bad = UF_LDD_SET << 8 | off;
		return -EIO;
	}
	l->image[off] = seen;
	return 0;
}

/* One byte of the profile. Zero length means that the chip never gets it. */
static inline int uf_ldd_load(struct uf_ldd *l, enum uf_eu_part part, unsigned int off)
{
	const struct uf_europa *p = l->profile;
	int err;

	if (!p || l->started)
		return -EPERM;
	switch (part) {
	case UF_EU_A0:
		return off < UF_LDD_A0_BYTES ? uf_ldd_put(l, UF_LDD_A0, off, p->a0[off]) : 0;
	case UF_EU_A2:
		return off < UF_LDD_A2_BYTES ? uf_ldd_put(l, UF_LDD_A2, off, p->a2[off]) : 0;
	case UF_EU_A4:
		return uf_ldd_load_setting(l, off);
	case UF_EU_POWER:
		err = uf_ldd_put(l, UF_LDD_SET, off == 2 ? 0x3d : 0x3a + off,
				 off == 2 ? p->pavg : off ? p->p1 : p->p0);
		l->loaded = !err && off == 2;
		return err;
	default:
		return -EINVAL;
	}
}

/* Read one byte back and say which byte of the profile it stands for. The
 * settings must hold what was written last, also after the start-up. */
static inline int uf_ldd_verify(struct uf_ldd *l, enum uf_eu_part part, unsigned int off,
				unsigned char *out)
{
	static const unsigned char level[] = { 0x3a, 0x3b, 0x3d };
	const struct uf_europa *p = l->profile;
	unsigned int dev = UF_LDD_SET, reg = off;
	unsigned char want, value;
	int err;

	if (!p || !l->loaded)
		return -EPERM;
	switch (part) {
	case UF_EU_A0:
		want = *out = p->a0[off];
		dev = UF_LDD_A0;
		if (off >= UF_LDD_A0_BYTES)
			return 0;
		break;
	case UF_EU_A2:
		want = *out = p->a2[off];
		dev = UF_LDD_A2;
		if (off >= UF_LDD_A2_BYTES)
			return 0;
		break;
	case UF_EU_A4:
		want = l->image[off];
		*out = p->a4[off];
		break;
	case UF_EU_POWER:
		reg = level[off];
		want = l->image[reg];
		*out = off == 2 ? p->pavg : off ? p->p1 : p->p0;
		break;
	default:
		return -EINVAL;
	}
	err = uf_ldd_get(l, dev, reg, &value);
	if (!err && value != want) {
		l->bad = dev << 8 | reg;
		err = -EIO;
	}
	return err;
}

/* Fourteen samples, without the two lowest and the two highest. Clamped to
 * the table as in the factory, whose ends hold the limits of the unit. */
static inline int uf_ldd_temperature(struct uf_ldd *l, unsigned int *kelvin)
{
	unsigned int t[14], i, j, v, sum = 0;
	unsigned char hi, lo;
	int err;

	l->measured_dk = 0;
	for (i = 0; i < 14; i++) {
		err = uf_ldd_get(l, UF_LDD_STAT, 0x02, &hi);
		if (!err)
			err = uf_ldd_get(l, UF_LDD_STAT, 0x03, &lo);
		if (err)
			return err;
		v = (unsigned int)hi << 1 | lo >> 7;
		for (j = i; j && t[j - 1] > v; j--)
			t[j] = t[j - 1];
		t[j] = v;
	}
	for (i = 2; i < 12; i++)
		sum += t[i];
	/* Keep the measured temperature separate from the clamped table
	 * index. A correction may also skip a one-degree change. */
	if (t[2] >= UF_LDD_KELVIN && t[11] < UF_LDD_KELVIN + sizeof(l->profile->apd))
		l->measured_dk = sum;
	sum /= 10;
	if (sum < UF_LDD_KELVIN)
		sum = UF_LDD_KELVIN;
	if (sum >= UF_LDD_KELVIN + sizeof(l->profile->apd))
		sum = UF_LDD_KELVIN + sizeof(l->profile->apd) - 1;
	*kelvin = sum;
	return 0;
}

static inline int uf_ldd_steps(struct uf_ldd *l, const unsigned char (*step)[2], unsigned int count)
{
	int err = 0;

	for (; !err && count--; step++)
		err = uf_ldd_put(l, UF_LDD_SET, (*step)[0], (*step)[1]);
	return err;
}
#define UF_LDD_STEPS(l, table) uf_ldd_steps(l, table, sizeof(table) / sizeof((table)[0]))

/* The laser takes a new current on the falling edge. */
static inline int uf_ldd_latch(struct uf_ldd *l)
{
	int err = uf_ldd_put(l, UF_LDD_SET, 0x46, 0xbf);

	if (err)
		return err;
	l->ops->wait(l->ctx, 200);
	return uf_ldd_put(l, UF_LDD_SET, 0x46, 0x3f);
}

/* Offsets of the five comparators, averaged over the factory's rounds. Bit 6
 * is the sign of the other six, in the readings and in the settings. */
static inline int uf_ldd_offsets(struct uf_ldd *l)
{
	int sum[5] = { 0 };
	unsigned int round, i;
	unsigned char value;
	int err = 0;

	for (i = 0; !err && i < 5; i++)
		err = uf_ldd_bits(l, 0x3f + i, 0x80, 0x80);
	for (round = 0; !err && round < UF_LDD_ROUNDS; round++) {
		err = uf_ldd_put(l, UF_LDD_SET, 0x4c, 0xf2);
		if (err)
			break;
		l->ops->wait(l->ctx, 120);
		err = uf_ldd_poll(l, 0x1e, 0x80, 0x80, 1000, 20);
		if (!err)
			err = uf_ldd_put(l, UF_LDD_SET, 0x4c, 0x72);
		for (i = 0; !err && i < 5; i++) {
			err = uf_ldd_bits(l, 0x4a, 0xf0, 0x40 + 0x10 * i);
			if (!err)
				err = uf_ldd_get(l, UF_LDD_STAT, 0x1d, &value);
			if (!err)
				sum[i] += value & 0x40 ? -(value & 0x3f) : value & 0x3f;
		}
	}
	for (i = 0; !err && i < 5; i++) {
		sum[i] /= UF_LDD_ROUNDS;
		err = uf_ldd_put(l, UF_LDD_SET, 0x3f + i, sum[i] < 0 ? 0xc0 | -sum[i] : 0x80 | sum[i]);
	}
	return err;
}

/* The transmitter up to the closed loop. TX_DIS holds the light back. */
static inline int uf_ldd_transmitter(struct uf_ldd *l, unsigned int kelvin)
{
	static const unsigned char level[][2] = {
		{ 0x7c, 0x08 }, { 0x47, 0x05 }, { 0x48, 0x86 }, { 0x39, 0xfc },
	};
	static const unsigned char loop[][2] = {
		{ 0x49, 0x06 }, { 0x4c, 0x71 }, { 0x4c, 0x72 }, { 0x47, 0x06 }, { 0x48, 0x87 },
	};
	const struct uf_europa *p = l->profile;
	const unsigned char *lut = p->laser + 2 * (kelvin - UF_LDD_KELVIN);
	unsigned char trim;
	int err = uf_ldd_put(l, UF_LDD_STAT, 0xc0, 1);

	if (!err)
		err = uf_ldd_poll(l, 0x82, 0x04, 0x04, 1000, 2000);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x45, 0x10);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x84, 0x01);
	if (!err)
		err = UF_LDD_STEPS(l, level);
	if (!err)
		err = uf_ldd_bits(l, 0x4a, 0x08, 0x08);
	if (!err)
		err = UF_LDD_STEPS(l, loop);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x3e, p->p0 / 2);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x32, 0x07);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x44, 0xf8);
	if (!err)
		err = uf_ldd_bits(l, 0x52, 0x08, 0x08);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x3c, 0xfd);
	if (!err)
		err = uf_ldd_get(l, UF_LDD_STAT, 0x1f, &trim);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x32, 0x07 | (trim & 3) << 6);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x49, 0x06 | (trim & 3) << 3);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x7c, 0x18);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_STAT, 0x80, 0x01);
	if (err)
		return err;
	l->ops->wait(l->ctx, 100000);
	err = l->ops->check(l->ctx);
	if (!err)
		err = uf_ldd_bits(l, UF_LDD_CONTROL, UF_LDD_LDX, UF_LDD_LDX);
	if (err)
		return err;
	l->ops->wait(l->ctx, 5000);
	err = uf_ldd_offsets(l);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x39, p->dac & 1 ? 0xf4 : 0xfc);
	if (!err)
		err = l->ops->check(l->ctx);
	if (err)
		return err;
	l->ops->wait(l->ctx, 100);
	err = uf_ldd_put(l, UF_LDD_SET, 0x4d, 0xa5);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, UF_LDD_CONTROL, 0x8d);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x36, lut[0]);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x37, lut[1]);
	if (!err)
		err = uf_ldd_latch(l);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x4a, 0x19);
	if (err)
		return err;
	l->ops->wait(l->ctx, 500);
	err = uf_ldd_put(l, UF_LDD_SET, 0x45, 0x11);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x30, 0x00);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x7c, 0x09);
	if (err)
		return err;
	l->ops->wait(l->ctx, 50000);
	return uf_ldd_put(l, UF_LDD_SET, 0x4d, 0xa1);
}

static inline int uf_ldd_receiver(struct uf_ldd *l, unsigned int kelvin)
{
	static const unsigned char gain[][2] = {
		{ 0x28, 0xfb }, { 0x27, 0x00 }, { 0x31, 0xac }, { 0x26, 0x88 }, { 0x4b, 0x88 },
		{ 0x24, 0xbc }, { 0x23, 0x08 },
	};
	static const unsigned char faults[][2] = {
		{ UF_LDD_CONTROL, 0x0d }, { 0x35, 0xff }, { 0x5f, 0x02 }, { 0x60, 0x00 },
	};
	const struct uf_europa *p = l->profile;
	/* Alarm temperature: signed, in 1/256 degree, to half degrees. */
	int alarm = (p->a2[0] << 8 | p->a2[1]) - (p->a2[0] & 0x80 ? 0x10000 : 0);
	int err = uf_ldd_put(l, UF_LDD_SET, 0x69, 0x10);

	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x6a, 0x40);
	if (!err)
		err = uf_ldd_bits(l, 0x04, 0x10, 0x10);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x29, 0x08);
	if (err)
		return err;
	l->ops->wait(l->ctx, 2);
	err = uf_ldd_put(l, UF_LDD_SET, 0x29, 0x28);
	if (!err)
		err = UF_LDD_STEPS(l, gain);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x64, p->apd[kelvin - UF_LDD_KELVIN]);
	if (!err)
		err = UF_LDD_STEPS(l, faults);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x6e, (unsigned int)(alarm / 128) & 0xff);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_STAT, 0xc0, 0x05);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x30, p->crossing & 0x3f);
	if (!err && p->step >= 1 && p->step <= 7)
		err = uf_ldd_put(l, UF_LDD_SET, 0x5b, p->step);
	if (!err && p->rx[0])
		err = uf_ldd_put(l, UF_LDD_SET, 0x69, p->rx[0]);
	if (!err && p->rx[1])
		err = uf_ldd_put(l, UF_LDD_SET, 0x6a, p->rx[1]);
	if (err)
		return err;
	l->ops->wait(l->ctx, 200000);
	return uf_ldd_put(l, UF_LDD_SET, UF_LDD_CONTROL, UF_LDD_FINAL);
}

/* After the loaded profile was read back. On an error the caller shuts the
 * chip down. Nothing is repeated here. */
static inline int uf_ldd_start(struct uf_ldd *l)
{
	unsigned int kelvin;
	int err;

	if (!l->loaded || l->started)
		return -EPERM;
	err = l->ops->check(l->ctx);
	if (!err)
		err = uf_ldd_witness(l, UF_LDD_IS_OFF);
	if (!err)
		err = uf_ldd_temperature(l, &kelvin);
	if (!err)
		err = uf_ldd_transmitter(l, kelvin);
	if (!err)
		err = l->ops->check(l->ctx);
	if (!err)
		err = uf_ldd_receiver(l, kelvin);
	if (!err)
		err = uf_ldd_witness(l, UF_LDD_IS_BLOCKED);
	if (!err)
		err = l->ops->check(l->ctx);
	if (!err) {
		l->started = true;
		l->kelvin = kelvin;
	}
	return err;
}

/* The factory's lowest currents. A loop below them would not start. */
static inline int uf_ldd_floor(struct uf_ldd *l, unsigned int bias, unsigned int modulation)
{
	int err = 0;

	if (bias < 0x10) {
		err = uf_ldd_put(l, UF_LDD_SET, 0x36, 0x10);
		if (!err)
			err = uf_ldd_latch(l);
	}
	if (err || modulation >= 0x15)
		return err;
	/* The modulation can only be set with the loop open. */
	err = uf_ldd_put(l, UF_LDD_SET, 0x37, 0x15);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x4a, 0x19);
	if (err)
		return err;
	l->ops->wait(l->ctx, 500);
	err = uf_ldd_put(l, UF_LDD_SET, 0x45, 0x10);
	if (!err)
		err = uf_ldd_latch(l);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x4a, 0x09);
	if (err)
		return err;
	l->ops->wait(l->ctx, 500);
	return uf_ldd_put(l, UF_LDD_SET, 0x45, 0x13);
}

/* Fast loop for the short bursts of the registration, from O1 to O2. */
static inline int uf_ldd_steering(struct uf_ldd *l)
{
	static const unsigned char fast[][2] = {
		{ 0x44, 0x81 }, { 0x45, 0x13 }, { 0x4a, 0x09 },
	};
	unsigned char bias, modulation;
	unsigned int kelvin;
	int err;

	if (!l->started)
		return -EPERM;
	if (l->steering && !l->changing)
		return 0;
	/* A partial transition leaves neither loop confirmed. */
	l->changing = true;
	err = uf_ldd_temperature(l, &kelvin);
	if (!err)
		err = uf_ldd_put(l, UF_LDD_SET, 0x3d, uf_ldd_steer(l->profile));
	if (!err)
		err = UF_LDD_STEPS(l, fast);
	if (!err)
		err = uf_ldd_bits(l, 0x39, 0x04, 0);
	if (err)
		return err;
	l->ops->wait(l->ctx, 500);
	err = uf_ldd_put(l, UF_LDD_SET, 0x36, l->profile->laser[2 * (kelvin - UF_LDD_KELVIN)]);
	if (!err)
		err = uf_ldd_latch(l);
	if (!err)
		err = uf_ldd_get(l, UF_LDD_STAT, 0x21, &bias);
	if (!err)
		err = uf_ldd_get(l, UF_LDD_STAT, 0x20, &modulation);
	if (!err && (bias < 0x10 || modulation < 0x15))
		err = uf_ldd_floor(l, bias, modulation);
	if (!err) {
		l->steering = true;
		l->changing = false;
	}
	return err;
}

/* Slow, accurate loop for the long bursts of O5. */
static inline int uf_ldd_integration(struct uf_ldd *l)
{
	static const unsigned char slow[][2] = {
		{ 0x44, 0xf8 }, { 0x45, 0x10 }, { 0x4a, 0x19 },
	};
	int err;

	if (!l->started)
		return -EPERM;
	if (!l->steering && !l->changing)
		return 0;
	l->changing = true;
	err = UF_LDD_STEPS(l, slow);
	if (err)
		return err;
	l->ops->wait(l->ctx, 500);
	err = uf_ldd_put(l, UF_LDD_SET, 0x45, 0x11);
	if (!err) {
		l->steering = false;
		l->changing = false;
	}
	return err;
}

/* Receiver bias and, outside the closed loop, laser bias against the
 * temperature. The factory does this on an interrupt of the chip. */
static inline int uf_ldd_track(struct uf_ldd *l)
{
	unsigned int kelvin, far;
	int err;

	if (!l->started || l->changing)
		return -EPERM;
	err = uf_ldd_temperature(l, &kelvin);
	if (err)
		return err;
	far = kelvin > l->kelvin ? kelvin - l->kelvin : l->kelvin - kelvin;
	if (far < 2)
		return 0;
	err = uf_ldd_put(l, UF_LDD_SET, 0x64, l->profile->apd[kelvin - UF_LDD_KELVIN]);
	if (!err && l->steering) {
		err = uf_ldd_put(l, UF_LDD_SET, 0x36,
				 l->profile->laser[2 * (kelvin - UF_LDD_KELVIN)]);
		if (!err)
			err = uf_ldd_latch(l);
	}
	if (!err)
		l->kelvin = kelvin;
	return err;
}

/* Enables off first, then the reset. The answer comes from the chip after
 * both, even if one of the writes was not acknowledged. */
static inline int uf_ldd_stop(struct uf_ldd *l)
{
	int err;

	l->ops->write(l->ctx, UF_LDD_SET, UF_LDD_CONTROL, UF_LDD_TXDIS_TX);
	err = uf_ldd_reset(l);
	l->profile = NULL;
	return err;
}
#endif
