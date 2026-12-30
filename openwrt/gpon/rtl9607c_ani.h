/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_ANI_H
#define UF_RTL9607C_ANI_H

/* G.988 9.2.1 and A.2.39.5/A.3.39.5. The owner refreshes the fields
 * under RTNL using the same monotonic clock as the channel. An OMCI
 * request never touches the optical bus or starts a measurement. */
#define UF_ANI_VOLTAGE     1U
#define UF_ANI_RX          2U
#define UF_ANI_TX          4U
#define UF_ANI_BIAS        8U
#define UF_ANI_TEMPERATURE 16U
#define UF_ANI_ALL         31U
#define UF_ANI_RX_MASK     0x0040U
#define UF_ANI_TX_MASK     0x0004U
#define UF_ANI_ARC         0x0100U
#define UF_ANI_INTERVAL    0x0080U
#define UF_ANI_RX_LIMITS   0x0030U
#define UF_ANI_TX_LIMITS   0x0003U
#define UF_ANI_CONTROLS    (UF_ANI_ARC | UF_ANI_INTERVAL | UF_ANI_RX_LIMITS | UF_ANI_TX_LIMITS)

struct uf_ani_source {
	unsigned long long max_age_ns, stamp_ns;
	unsigned int supported, valid;
	int voltage_mv, rx_mdbm, tx_mdbm, bias_ua, temperature_mc;
	/* Optional independent power cache. Its timestamp and invalidation
	 * are separate from the laser's temperature tracking cycle. */
	const struct uf_ani_source *power;
};

static inline int uf_ani_power_valid(const struct uf_ani_source *s)
{
	return s && !s->power && s->max_age_ns && s->supported &&
	       !(s->supported & ~(UF_ANI_RX | UF_ANI_TX));
}

static inline const struct uf_ani_source *uf_ani_optics(const struct uf_ani_source *s)
{
	return s && s->power ? s->power : s;
}

struct uf_ani_settings {
	unsigned char arc, interval, rx_low, rx_high, tx_low, tx_high;
};

/* Alarm state belongs to the OMCI session, never to the board's cache. */
struct uf_ani_control {
	struct uf_ani_settings settings;
	unsigned short instance;
	unsigned char alarms, reported, avc, timing;
	unsigned long long clear_ns, last_ns;
	unsigned long long power_ns;
	int rx_mdbm, tx_mdbm;
	unsigned char seen, valid;
	struct {
		unsigned long long stamp_ns;
		int voltage_mv, bias_ua, temperature_mc;
		unsigned char seen, valid;
	} local;
};

/* Start a new observation window without clearing alarms or limits. */
static inline void uf_ani_restart(struct uf_ani_control *a, unsigned long long now)
{
	a->timing = a->seen = a->valid = 0;
	a->local.seen = a->local.valid = 0;
	a->local.stamp_ns = a->power_ns = now;
}

struct uf_ani_levels {
	struct uf_ani_settings settings;
	unsigned int mask;
	unsigned short rx, tx;
};

static inline unsigned int uf_ani_current(const struct uf_ani_source *s, unsigned long long now)
{
	if (!s || now < s->stamp_ns || now - s->stamp_ns >= s->max_age_ns)
		return 0;
	return s->valid & s->supported;
}

/* All power consumers share the same monotonic observation. A late
 * sample can still be younger than max_age_ns. A conflicting reading
 * at the same timestamp invalidates only the affected direction. */
static inline unsigned int uf_ani_power_bits(const struct uf_ani_source *s,
					     const struct uf_ani_control *a, unsigned long long now)
{
	unsigned int valid = uf_ani_current(s, now) & (UF_ANI_RX | UF_ANI_TX);

	if (!a || !valid || s->stamp_ns > a->power_ns)
		return valid;
	if (s->stamp_ns < a->power_ns)
		return 0;
	if (a->seen) {
		valid &= a->valid;
		if (s->rx_mdbm != a->rx_mdbm)
			valid &= ~UF_ANI_RX;
		if (s->tx_mdbm != a->tx_mdbm)
			valid &= ~UF_ANI_TX;
	}
	return valid;
}

static inline unsigned int uf_ani_mask(const struct uf_ani_source *s)
{
	s = uf_ani_optics(s);
	if (!s || !(s->supported & (UF_ANI_RX | UF_ANI_TX)))
		return 0;
	return UF_ANI_ARC | UF_ANI_INTERVAL |
	       (s->supported & UF_ANI_RX ? UF_ANI_RX_MASK | UF_ANI_RX_LIMITS : 0) |
	       (s->supported & UF_ANI_TX ? UF_ANI_TX_MASK | UF_ANI_TX_LIMITS : 0);
}

static inline struct uf_ani_settings uf_ani_settings(const struct uf_ani_control *a)
{
	/* The internal policy has no software power thresholds. */
	return a && a->instance ? a->settings : (struct uf_ani_settings){
		.rx_low = 0xff, .rx_high = 0xff, .tx_low = 0x81, .tx_high = 0x81,
	};
}

/* 9.2.1. RX encodes attenuation, TX a signed number of half dBm. */
static inline int uf_ani_tx_limit(unsigned int v)
{
	return ((int)v - (v & 128 ? 256 : 0)) * 500;
}

static inline int uf_ani_decode(struct uf_ani_settings *next, unsigned int mask, const unsigned char *v)
{
	if (mask & UF_ANI_ARC)
		next->arc = *v++;
	if (mask & UF_ANI_INTERVAL)
		next->interval = *v++;
	if (mask & 0x0020)
		next->rx_low = *v++;
	if (mask & 0x0010)
		next->rx_high = *v++;
	if (mask & 0x0002)
		next->tx_low = *v++;
	if (mask & 0x0001)
		next->tx_high = *v;
	return next->arc <= 1 &&
	       (next->rx_low == 0xff || next->rx_high == 0xff || next->rx_low >= next->rx_high) &&
	       (next->tx_low == 0x81 || next->tx_high == 0x81 ||
		uf_ani_tx_limit(next->tx_low) <= uf_ani_tx_limit(next->tx_high));
}

/* Round symmetrically before converting to the signed 16-bit wire field.
 * Inputs are bounded before arithmetic, including the dBm to dBµW offset. */
static inline int uf_ani_round(int n, int scale)
{
	return (n + (n < 0 ? -scale / 2 : scale / 2)) / scale;
}

static inline int uf_ani_power(int mdbm, int offset, unsigned short *out)
{
	int v;

	if (mdbm < -65536 - offset || mdbm > 65534 - offset)
		return 0;
	v = uf_ani_round(mdbm + offset, 2);
	*out = (unsigned short)v;
	return 1;
}

static inline struct uf_ani_levels uf_ani_levels(const struct uf_ani_source *s,
						const struct uf_ani_control *a, unsigned long long now)
{
	struct uf_ani_levels levels = { .settings = uf_ani_settings(a),
					.mask = uf_ani_mask(s) & UF_ANI_CONTROLS };
	unsigned int valid;

	s = uf_ani_optics(s);
	valid = uf_ani_power_bits(s, a, now);

	if ((valid & UF_ANI_RX) && uf_ani_power(s->rx_mdbm, 0, &levels.rx))
		levels.mask |= UF_ANI_RX_MASK;
	if ((valid & UF_ANI_TX) && uf_ani_power(s->tx_mdbm, 0, &levels.tx))
		levels.mask |= UF_ANI_TX_MASK;
	return levels;
}

/* A stale reading cannot prove recovery or start a trouble-free interval.
 * Removing a threshold explicitly retires its corresponding alarm. */
static inline void uf_ani_check_limit(struct uf_ani_control *a, unsigned int bit,
				       int enabled, int fresh, int crossed)
{
	if (!enabled || (fresh && !crossed))
		a->alarms &= ~bit;
	else if (fresh)
		a->alarms |= bit;
}

/* G.988 A.1.4.3. ARC suppresses reports only. Trouble on the ANI or
 * its FEC monitor restarts the quiet timer. A value of 255 holds ARC
 * until the OLT explicitly releases it. */
static inline void uf_ani_watch(struct uf_ani_control *a, const struct uf_ani_source *s,
				unsigned int instance, unsigned long long now, int fec_alarm)
{
	struct uf_ani_settings *v = &a->settings;
	unsigned int valid;
	int rx, tx;

	if (!uf_ani_mask(s))
		return;
	if (!a->instance) {
		*v = uf_ani_settings(NULL);
		a->instance = instance;
	}
	s = uf_ani_optics(s);
	/* Compare the raw power in 0.001 dBm steps before Get encoding.
	 * A fresh sample can exceed the signed 16-bit wire range. */
	valid = uf_ani_power_bits(s, a, now);
	if (s->stamp_ns >= a->power_ns && s->stamp_ns <= now) {
		a->valid = valid;
		a->power_ns = s->stamp_ns;
		a->rx_mdbm = s->rx_mdbm;
		a->tx_mdbm = s->tx_mdbm;
		a->seen = 1;
	}
	rx = valid & UF_ANI_RX;
	tx = valid & UF_ANI_TX;
	uf_ani_check_limit(a, 0x80, v->rx_low != 0xff, rx, s->rx_mdbm < -500 * v->rx_low);
	uf_ani_check_limit(a, 0x40, v->rx_high != 0xff, rx, s->rx_mdbm > -500 * v->rx_high);
	uf_ani_check_limit(a, 0x08, v->tx_low != 0x81, tx, s->tx_mdbm < uf_ani_tx_limit(v->tx_low));
	uf_ani_check_limit(a, 0x04, v->tx_high != 0x81, tx, s->tx_mdbm > uf_ani_tx_limit(v->tx_high));
	if (!v->arc || v->interval == 255 || a->alarms || fec_alarm ||
	    ((s->supported & UF_ANI_RX) && !rx) || ((s->supported & UF_ANI_TX) && !tx)) {
		a->timing = 0;
		return;
	}
	if (!a->timing || now < a->clear_ns || s->stamp_ns < a->last_ns ||
	    s->stamp_ns - a->last_ns > s->max_age_ns) {
		a->timing = 1;
		a->clear_ns = now;
	}
	a->last_ns = s->stamp_ns;
	if (now - a->clear_ns >= v->interval * 60000000000ULL) {
		v->arc = 0;
		a->timing = 0;
		a->avc = 1;
	}
}

/* Test 7 observes the board's local measurements separately from the
 * optional power cache. At one timestamp a revoked or conflicting field
 * stays unavailable until the provider publishes a newer observation. */
static inline unsigned int uf_ani_local_bits(const struct uf_ani_source *s,
					     struct uf_ani_control *a, unsigned long long now)
{
	unsigned int valid = uf_ani_current(s, now) & (UF_ANI_VOLTAGE | UF_ANI_BIAS | UF_ANI_TEMPERATURE);

	if (!a)
		return valid;
	if (s->stamp_ns > now || s->stamp_ns < a->local.stamp_ns ||
	    (!s->power && s->stamp_ns < a->power_ns))
		return 0;
	if (a->local.seen && s->stamp_ns == a->local.stamp_ns) {
		valid &= a->local.valid;
		if (s->voltage_mv != a->local.voltage_mv)
			valid &= ~UF_ANI_VOLTAGE;
		if (s->bias_ua != a->local.bias_ua)
			valid &= ~UF_ANI_BIAS;
		if (s->temperature_mc != a->local.temperature_mc)
			valid &= ~UF_ANI_TEMPERATURE;
	}
	a->local.stamp_ns = s->stamp_ns;
	a->local.voltage_mv = s->voltage_mv;
	a->local.bias_ua = s->bias_ua;
	a->local.temperature_mc = s->temperature_mc;
	a->local.seen = 1;
	a->local.valid = valid;
	return valid;
}

/* Unsupported or unavailable measurements keep their three zero bytes.
 * Test Result uses dBµW. The two Get attributes above use dBm. */
static inline unsigned int uf_ani_test(const struct uf_ani_source *s,
				       struct uf_ani_control *a, unsigned long long now,
				       unsigned char out[15])
{
	static const unsigned char type[] = { 1, 3, 5, 9, 12 };
	const struct uf_ani_source *power = uf_ani_optics(s);
	unsigned int bits, i, count = 0;
	unsigned short value[5] = { 0 };

	if (!s)
		return 0;
	bits = uf_ani_local_bits(s, a, now);
	bits |= uf_ani_power_bits(power, a, now);
	if ((bits & UF_ANI_VOLTAGE) && s->voltage_mv >= -655360 && s->voltage_mv <= 655340)
		value[0] = uf_ani_round(s->voltage_mv, 20);
	else
		bits &= ~UF_ANI_VOLTAGE;
	if (!(bits & UF_ANI_RX) || !uf_ani_power(power->rx_mdbm, 30000, &value[1]))
		bits &= ~UF_ANI_RX;
	if (!(bits & UF_ANI_TX) || !uf_ani_power(power->tx_mdbm, 30000, &value[2]))
		bits &= ~UF_ANI_TX;
	if ((bits & UF_ANI_BIAS) && s->bias_ua >= 0 && s->bias_ua <= 131070)
		value[3] = uf_ani_round(s->bias_ua, 2);
	else
		bits &= ~UF_ANI_BIAS;
	if ((bits & UF_ANI_TEMPERATURE) && s->temperature_mc >= -128000 && s->temperature_mc <= 127996)
		value[4] = uf_ani_round(s->temperature_mc * 256, 1000);
	else
		bits &= ~UF_ANI_TEMPERATURE;
	for (i = 0; i < 5; i++) {
		out[i * 3] = bits & (1U << i) ? type[i] : 0;
		out[i * 3 + 1] = value[i] >> 8;
		out[i * 3 + 2] = value[i];
		count += !!out[i * 3];
	}
	return count;
}
#endif
