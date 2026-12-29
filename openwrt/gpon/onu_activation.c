// SPDX-License-Identifier: GPL-2.0-only
/* G.984.3 (01/2014), clauses 8.1.3.6, 9 and 10. Shared protocol logic for
 * the controller event handlers and the private, in-memory self-test.
 */
#include "onu_activation.h"
#include "rtl9607c_ploam.h"

unsigned char uf_crc8(const unsigned char *bytes, size_t len)
{
	unsigned char crc = 0;
	unsigned int bit;

	while (len--) {
		crc ^= *bytes++;
		for (bit = 0; bit < 8; bit++)
			crc = (crc << 1) ^ ((crc & 0x80) ? 7 : 0);
	}
	return crc;
}

static void forget_assignment(struct uf_activation *a, enum uf_onu_phase phase)
{
	*a = (struct uf_activation){
		.serial = a->serial, .phase = phase, .id = UF_UNASSIGNED
	};
}

int uf_activation_init(struct uf_activation *a, const struct uf_onu_serial *serial)
{
	*a = (struct uf_activation){
		.serial = *serial, .phase = UF_INITIAL, .id = UF_UNASSIGNED
	};
	return serial->present ? 0 : -ENODATA;
}

void uf_activation_sync(struct uf_activation *a, int synchronized)
{
	if (synchronized) {
		if (a->phase == UF_INITIAL && a->serial.present)
			a->phase = UF_STANDBY;
	} else if (a->phase == UF_OPERATION) {
		a->phase = UF_POPUP;
		a->requested = a->fresh = 0;
		a->remaining_us = UF_TO2_US;
	} else if (a->phase != UF_POPUP && a->phase != UF_STOP) {
		forget_assignment(a, UF_INITIAL);
	}
}

/* Advance by a caller-supplied elapsed interval. A repeated loss indication
 * in O6 must not restart TO2, and O3 -> O4 must not restart TO1.
 */
void uf_activation_elapsed(struct uf_activation *a, unsigned int us)
{
	if (!a->remaining_us)
		return;
	if (us >= a->remaining_us)
		forget_assignment(a, a->phase == UF_POPUP ? UF_INITIAL : UF_STANDBY);
	else
		a->remaining_us -= us;
}

static int overhead(struct uf_activation *a, const unsigned char *m)
{
	unsigned int power = m[9] & 3;

	/* Bits 0x1c, the SN mask and extra transmissions, are deprecated in
	 * 9.2.3.1. An old OLT can still set them. One response per request. */
	if (a->phase != UF_STANDBY)
		return -EAGAIN;
	if (m[0] != UF_UNASSIGNED || power == 3)
		return -EINVAL;
	memcpy(a->overhead, m + 2, sizeof(a->overhead));
	a->power = 2 - power; /* Reverse coding in Serial_Number_ONU */
	a->pre_delay = (m[9] & 0x20) ? ((m[10] << 8) | m[11]) : 0;
	a->phase = UF_SERIAL;
	a->remaining_us = UF_TO1_US;
	return 0;
}

static int serial_control(struct uf_activation *a, const unsigned char *m)
{
	if (m[0] != UF_UNASSIGNED || (m[2] != 0 && m[2] != 15 && m[2] != 255))
		return -EINVAL;
	if (m[2] != 15 && memcmp(m + 3, a->serial.bytes, 8))
		return -ENOENT;
	if (m[2] == 255 && a->phase >= UF_STANDBY && a->phase <= UF_POPUP)
		forget_assignment(a, UF_STOP);
	else if (m[2] != 255 && a->phase == UF_STOP)
		forget_assignment(a, UF_STANDBY);
	else
		return -EAGAIN;
	return 0;
}

/* The wire and the six-word controller interface share the same parser.
 * Each transport must check integrity before reaching this function.
 */
static int uf_ploam_payload(struct uf_activation *a, const unsigned char m[12])
{
	int id;

	if (!a->serial.present)
		return -ENODATA;
	switch (m[1]) {
	case 1: /* Upstream_Overhead */
		return overhead(a, m);
	case 20: /* Extended_Burst_Length */
		if (a->phase != UF_SERIAL || (a->requested && !a->fresh))
			return -EAGAIN;
		if (m[0] != UF_UNASSIGNED)
			return -EINVAL;
		/* The first grant allows one extension, even if it repeats the old lengths. */
		a->fresh = 0;
		a->extended = 1;
		a->preamble_before = m[2];
		a->preamble_after = m[3];
		return 0;
	case 3: /* Assign_ONU-ID */
		if (a->phase != UF_SERIAL)
			return -EAGAIN;
		id = uf_assigned_id(&a->serial, m, 12);
		if (id < 0)
			return id;
		a->id = id;
		a->phase = UF_RANGING;
		return 0;
	case 4: /* Ranging_Time */
		if (a->phase != UF_RANGING && a->phase != UF_OPERATION)
			return -EAGAIN;
		if (m[0] != a->id)
			return -ENOENT;
		if (m[2] != 0) /* No protection path */
			return -EOPNOTSUPP;
		a->eqd_bits = ((unsigned int)m[3] << 24) | (m[4] << 16) |
			      (m[5] << 8) | m[6];
		a->remaining_us = 0;
		a->phase = UF_OPERATION;
		return 0;
	case 5: /* Deactivate_ONU-ID */
		if (a->phase < UF_RANGING || a->phase > UF_POPUP)
			return -EAGAIN;
		if (m[0] != UF_UNASSIGNED && m[0] != a->id)
			return -ENOENT;
		forget_assignment(a, UF_STANDBY);
		return 0;
	case 6: /* Disable_Serial_Number */
		return serial_control(a, m);
	case 12: /* POPUP */
		if (a->phase != UF_POPUP)
			return -EAGAIN;
		if (m[0] == UF_UNASSIGNED) {
			a->eqd_bits = 0;
			a->phase = UF_RANGING;
			a->remaining_us = UF_TO1_US;
		} else if (m[0] == a->id) {
			a->phase = UF_OPERATION;
			a->remaining_us = 0;
		} else {
			return -ENOENT;
		}
		return 0;
	default:
		return -EOPNOTSUPP;
	}
}

int uf_activation_ploam(struct uf_activation *a, const unsigned char *m, size_t len)
{
	if (len != UF_PLOAM_SIZE)
		return -EMSGSIZE;
	if (uf_crc8(m, 12) != m[12])
		return -EBADMSG;
	return uf_ploam_payload(a, m);
}

int uf_activation_rx(struct uf_activation *a, const struct uf_ploam_words *in, int crc_ok)
{
	unsigned char m[12];
	int err = uf_rtl_unpack(in, crc_ok, m);

	if (err)
		return err;
	return uf_ploam_payload(a, m);
}

/* Single 13-byte allocation, no DBRu or FEC. At 1.24416 Gbit/s, 233
 * complete 32-byte units fit in 48 us. Only O3 permits a random delay.
 * Return a proposed response, never a live transmit descriptor.
 */
int uf_activation_grant(struct uf_activation *a, const unsigned char *g, size_t len,
			unsigned int random_delay, struct uf_response *out)
{
	unsigned int alloc, flags, start, stop;
	int err;

	memset(out, 0, sizeof(*out));
	if (len != UF_GRANT_SIZE)
		return -EMSGSIZE;
	if (uf_crc8(g, 7) != g[7])
		return -EBADMSG;
	if (a->phase != UF_SERIAL && a->phase != UF_RANGING)
		return -EAGAIN;
	alloc = (g[0] << 4) | (g[1] >> 4);
	flags = ((g[1] & 15) << 8) | g[2];
	start = (g[3] << 8) | g[4];
	stop = (g[5] << 8) | g[6];
	if (alloc != (a->phase == UF_SERIAL ? UF_SN_ALLOC : a->id))
		return -ENOENT;
	if (flags != 0x400 || stop != start + 12 || stop >= UF_US_BYTES)
		return -EINVAL;
	if (random_delay > 233 || (a->phase == UF_RANGING && random_delay))
		return -ERANGE;
	err = uf_sn_response(&a->serial, a->id, random_delay, a->power, out->ploam);
	if (err)
		return err;
	out->ploam[12] = uf_crc8(out->ploam, 12);
	out->start = start;
	out->delay = a->pre_delay + random_delay;
	a->requested = 1;
	return 0;
}

/* Fixed test frames with independent CRC values. Build the assignment
 * directly from the profile, independently of the proposed response.
 * All transitions are local to this call, including simulated O5.
 */
int uf_activation_test(const struct uf_onu_serial *serial)
{
	static const unsigned char setup[] = {
		255, 1, 32, 8, 8, 0xaa, 0xb6, 0xab, 0x31, 0x20, 0, 7, 0x40
	};
	static const unsigned char sn_req[] = { 15, 0xe4, 0, 0, 32, 0, 44, 0x7b };
	static const unsigned char range_req[] = { 2, 0xa4, 0, 0, 64, 0, 76, 0xaf };
	static const unsigned char eqd[] = {
		42, 4, 0, 0, 1, 0x23, 0x45, [12] = 0x9e
	};
	static const unsigned char popup[] = {
		42, 12, [12] = 0x49
	};
	unsigned char assign[UF_PLOAM_SIZE] = { 255, 3, 42 };
	struct uf_activation a;
	struct uf_response r;
	struct uf_ploam_words words;
	struct uf_auto_sn sn;
	unsigned int i;
	int err = uf_activation_init(&a, serial);

	if (err)
		return err;
	uf_activation_sync(&a, 1);
	if (a.phase != UF_STANDBY || uf_activation_ploam(&a, setup, sizeof(setup)) ||
	    a.phase != UF_SERIAL || uf_rtl_auto_sn(&a, &sn) ||
	    sn.payload.data[0] != 0xff01 || sn.payload.data[5] != 6 ||
	    uf_activation_grant(&a, sn_req, sizeof(sn_req), 233, &r) ||
	    r.delay != 240 || r.start != 32 || r.ploam[0] != UF_UNASSIGNED ||
	    r.ploam[1] != 1 || memcmp(r.ploam + 2, serial->bytes, 8) ||
	    r.ploam[10] != 14 || r.ploam[11] != 0x96 || uf_crc8(r.ploam, 13))
		return -EIO;
	if (uf_rtl_sn_pack(&r, &words) || words.data[0] != 0xff01 ||
	    words.data[5] != 0x0e96)
		return -EIO;
	for (i = 0; i < 4; i++)
		if (sn.payload.data[i+1] != words.data[i+1] ||
		    words.data[i+1] != ((unsigned int)serial->bytes[i*2] << 8 |
					 serial->bytes[i*2+1]))
			return -EIO;
	memcpy(assign + 3, serial->bytes, 8);
	assign[10] ^= 1;
	assign[12] = uf_crc8(assign, 12);
	if (uf_activation_ploam(&a, assign, sizeof(assign)) != -ENOENT ||
	    a.phase != UF_SERIAL)
		return -EIO;
	assign[10] ^= 1;
	if (uf_activation_ploam(&a, assign, sizeof(assign)) != -EBADMSG)
		return -EIO;
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		words.data[i] = (assign[2*i] << 8) | assign[2*i+1];
	if (uf_activation_rx(&a, &words, 0) != -EBADMSG || a.phase != UF_SERIAL ||
	    uf_activation_rx(&a, &words, 1) || a.phase != UF_RANGING ||
	    uf_activation_grant(&a, range_req, sizeof(range_req), 0, &r) ||
	    uf_rtl_sn_pack(&r, &words) || words.data[0] != 0x2a01 ||
	    r.delay != 7 || r.start != 64 || r.ploam[0] != 42 ||
	    memcmp(r.ploam + 2, serial->bytes, 8) || uf_crc8(r.ploam, 13) ||
	    uf_activation_ploam(&a, eqd, sizeof(eqd)) ||
	    a.phase != UF_OPERATION || a.eqd_bits != 0x12345)
		return -EIO;
	uf_activation_sync(&a, 0);
	if (a.phase != UF_POPUP || uf_activation_ploam(&a, popup, sizeof(popup)) ||
	    a.phase != UF_OPERATION)
		return -EIO;
	uf_activation_sync(&a, 0);
	uf_activation_elapsed(&a, UF_TO2_US);
	return a.phase == UF_INITIAL && a.id == UF_UNASSIGNED && !a.eqd_bits ? 0 : -EIO;
}
