/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_ONU_IDENTITY_H
#define UF_ONU_IDENTITY_H

#ifdef __KERNEL__
#include <linux/errno.h>
#include <linux/string.h>
#else
#include <errno.h>
#include <string.h>
#endif

/* A serial is four literal vendor bytes and a four-byte binary suffix.
 * The Ethernet address never forms part of a Serial_Number_ONU message.
 */
struct uf_onu_serial {
	unsigned char bytes[8];
	unsigned char present;
};

struct uf_onu_edit {
	struct uf_onu_serial serial;
	unsigned char mac[6];
	unsigned char change_serial, change_mac;
};

static inline int uf_hex_digit(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	return -1;
}

static inline int uf_hex_byte(const char *p, unsigned char *out)
{
	int hi = uf_hex_digit(p[0]), lo = uf_hex_digit(p[1]);

	if (hi < 0 || lo < 0)
		return -EINVAL;
	*out = (hi << 4) | lo;
	return 0;
}

/* Parse a whole sysfs request before changing either field. No NUL
 * termination, whitespace trimming or partial conversions are assumed.
 */
static inline int uf_onu_parse(const char *buf, size_t len,
			       const unsigned char initial[6],
			       struct uf_onu_edit *out)
{
	struct uf_onu_edit edit = { 0 };
	const char *sn = NULL, *mac = NULL;
	unsigned int i;

	if (len && buf[len - 1] == '\n')
		len--;
	if (len == 7 && !memcmp(buf, "restore", 7)) {
		edit.change_serial = edit.change_mac = 1;
		memcpy(edit.mac, initial, 6);
	} else if (len == 19 && !memcmp(buf, "serial ", 7)) {
		sn = buf + 7;
	} else if (len == 21 && !memcmp(buf, "mac ", 4)) {
		mac = buf + 4;
	} else if (len == 35 && !memcmp(buf, "both ", 5) && buf[17] == ' ') {
		sn = buf + 5;
		mac = buf + 18;
	} else {
		return -EINVAL;
	}
	if (sn) {
		for (i = 0; i < 4; i++) {
			unsigned char c = sn[i];

			if (!(c >= 'A' && c <= 'Z') && !(c >= 'a' && c <= 'z') &&
			    !(c >= '0' && c <= '9'))
				return -EINVAL;
			edit.serial.bytes[i] = c;
			if (uf_hex_byte(sn + 4 + i * 2, &edit.serial.bytes[4 + i]))
				return -EINVAL;
		}
		edit.serial.present = edit.change_serial = 1;
	}
	if (mac) {
		unsigned int nonzero = 0;

		for (i = 0; i < 6; i++) {
			if ((i && mac[3 * i - 1] != ':') ||
			    uf_hex_byte(mac + 3 * i, &edit.mac[i]))
				return -EINVAL;
			nonzero |= edit.mac[i];
		}
		if (!nonzero || (edit.mac[0] & 1))
			return -EADDRNOTAVAIL;
		edit.change_mac = 1;
	}
	*out = edit;
	return 0;
}

/* G.984.3 9.2.4.1, 12 bytes before the GTC framing CRC. The grant
 * supplies delay in 32-byte units, power mode and ONU-ID (0xff in O3).
 */
static inline int uf_sn_response(const struct uf_onu_serial *sn, unsigned int id,
				 unsigned int delay, unsigned int power,
				 unsigned char msg[12])
{
	if (!sn->present)
		return -ENODATA;
	if (id > 255 || id == 254 || delay > 4095 || power > 2)
		return -EINVAL;
	msg[0] = id;
	msg[1] = 1;
	memcpy(msg + 2, sn->bytes, 8);
	msg[10] = delay >> 4;
	msg[11] = ((delay & 15) << 4) | 4 | power;
	return 0;
}

/* G.984.3 9.2.3.3, after framing/CRC checks. A broadcast assignment
 * belongs to this ONU only if all eight serial bytes match.
 */
static inline int uf_assigned_id(const struct uf_onu_serial *sn,
				 const unsigned char *msg, size_t len)
{
	if (len != 12 || msg[0] != 255 || msg[1] != 3 || msg[2] >= 254)
		return -EINVAL;
	if (!sn->present || memcmp(sn->bytes, msg + 3, 8))
		return -ENOENT;
	return msg[2];
}

#endif
