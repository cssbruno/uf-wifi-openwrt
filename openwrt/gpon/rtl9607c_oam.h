/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_OAM_H
#define UF_RTL9607C_OAM_H

#include "rtl9607c_service.h"

/* Encrypted_Port-ID, BER_Interval and Remote Error Indication, G.984.3
 * (01/2014) 9.2.3.8, 9.2.3.18 and 9.2.4.8. Change_Power_Level (9.2.3.16)
 * takes no reply. It stays unsupported because only one laser level has
 * been calibrated.
 */
#define UF_ENCRYPTED_PORT 8U
#define UF_POWER_LEVEL    16U
#define UF_BER_INTERVAL   18U
#define UF_BER_BACKLOG    32U /* One full downstream receive batch. */
#define UF_REMOTE_ERROR   8U /* Upstream. */
#define UF_DECRYPT        0x10U /* Same bit as UF_TRAFFIC_DECRYPT. */

/* Blocks with a BIP error since the last read. The factory driver sends
 * this one, not the bit counter at 0x701184. */
#define UF_BIP_BLOCKS     0x701180

/* A port keeps the owner's setting until the OLT states one. The OLT can
 * do so before OMCI creates the port, so a MIB Reset keeps these. */
struct uf_port_security {
	unsigned int stated[UF_PORT_LIMIT / 32], encrypted[UF_PORT_LIMIT / 32];
};

struct uf_oam_state {
	struct uf_port_security ports;
	unsigned int interval; /* 125 us frames, zero when off. */
	unsigned int sequence; /* Next REI in this activation, modulo 16. */
};

struct uf_oam_request {
	unsigned int type, port, encrypted, interval;
	struct uf_ploam_words ack;
};

/* Optional, all or none. Every callback revalidates the epoch and never
 * retains a pointer. decrypt() changes the live management stream only.
 * watch() starts or retimes reporting without losing unreported errors.
 * Zero stops it. send() returns -ENOSPC if nothing was queued. */
struct uf_oam_ops {
	int (*decrypt)(void *ctx, unsigned long long epoch, unsigned int port, unsigned int on);
	int (*watch)(void *ctx, unsigned long long epoch, unsigned int interval);
	int (*send)(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
		    unsigned int count, unsigned int copies);
};

static inline unsigned int uf_port_stated(const struct uf_port_security *p, unsigned int port)
{
	return port < UF_PORT_LIMIT && (p->stated[port / 32] & (1U << (port % 32)));
}

static inline unsigned int uf_port_encrypted(const struct uf_port_security *p, unsigned int port)
{
	return port < UF_PORT_LIMIT && (p->encrypted[port / 32] & (1U << (port % 32)));
}

static inline void uf_port_state(struct uf_port_security *p, unsigned int port,
				 unsigned int encrypted)
{
	unsigned int mask = 1U << (port % 32);

	if (port >= UF_PORT_LIMIT)
		return;
	p->stated[port / 32] |= mask;
	if (encrypted)
		p->encrypted[port / 32] |= mask;
	else
		p->encrypted[port / 32] &= ~mask;
}

static inline unsigned int uf_port_traffic(const struct uf_port_security *p, unsigned int port,
					   unsigned int traffic)
{
	if (!uf_port_stated(p, port))
		return traffic;
	return (traffic & ~UF_DECRYPT) | (uf_port_encrypted(p, port) ? UF_DECRYPT : 0);
}

/* The receiver has checked the FIFO and CRC. BER_Interval can also be
 * broadcast. The ONU must ignore an Encrypted_Port-ID without bit b. */
static inline int uf_oam_decode(const struct uf_activation *a, const struct uf_ploam_words *words,
				struct uf_oam_request *out)
{
	unsigned char m[12];
	int err;

	*out = (struct uf_oam_request){0};
	err = uf_rtl_unpack(words, 1, m);
	if (err)
		return err;
	if (m[1] != UF_ENCRYPTED_PORT && m[1] != UF_BER_INTERVAL)
		return -EOPNOTSUPP;
	if (a->phase != UF_OPERATION || a->id >= UF_SN_ALLOC || !a->serial.present)
		return -EAGAIN;
	if (m[0] != a->id && (m[1] != UF_BER_INTERVAL || m[0] != UF_UNASSIGNED))
		return -ENOENT;
	if (m[1] == UF_ENCRYPTED_PORT) {
		/* G.984.3 9.2.3.8 octet 3 is xxxxxxba. Bit b validates
		 * the command. Only bit a specifies the port's mode. */
		if (!(m[2] & 0x02) || (m[4] & 15))
			return -EINVAL;
		out->encrypted = !!(m[2] & 0x01);
		out->port = (m[3] << 4) | (m[4] >> 4);
	} else {
		out->interval = ((unsigned int)m[2] << 24) | (m[3] << 16) | (m[4] << 8) | m[5];
	}
	out->type = m[1];
	uf_ploam_ack(m, a->id, &out->ack);
	return 0;
}

static inline int uf_ber_ack(const struct uf_ploam_words *msg)
{
	return (msg->data[0] & 255) == 9 && (msg->data[1] >> 8) == UF_BER_INTERVAL;
}

static inline void uf_remote_error(unsigned int id, unsigned int errors, unsigned int sequence,
				   struct uf_ploam_words *out)
{
	*out = (struct uf_ploam_words){ .data = {
		(id << 8) | UF_REMOTE_ERROR, errors >> 16, errors & 0xffff, (sequence & 15) << 8,
	} };
}
#endif
