/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_PLOAM_H
#define UF_RTL9607C_PLOAM_H

#include "onu_activation.h"

/* RTL9607C data field values in CPU byte order. The message occupies
 * six of eight slots. Neither the CRC octet nor any control bits belong
 * in these words. There is no bus access or queue operation here.
 */
#define UF_PLOAM_WORDS 6

struct uf_ploam_words {
	unsigned int data[UF_PLOAM_WORDS];
};

/* The RTL automatic Serial_Number_ONU entry is a template. The ONU-ID
 * and delay of a particular grant must never leak into this entry.
 * Keep it a different type from an actual grant response.
 */
struct uf_auto_sn {
	struct uf_ploam_words payload;
};

static inline int uf_rtl_auto_sn(const struct uf_activation *a, struct uf_auto_sn *out)
{
	unsigned char m[12];
	unsigned int i;
	int err;

	memset(out, 0, sizeof(*out));
	if (a->phase != UF_SERIAL || a->id != UF_UNASSIGNED || a->requested)
		return -EPROTO;
	err = uf_sn_response(&a->serial, UF_UNASSIGNED, 0, a->power, m);
	if (err)
		return err;
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		out->payload.data[i] = (m[2*i] << 8) | m[2*i+1];
	return 0;
}

/* Convert the activation engine's full Serial_Number_ONU response.
 * On failure never leave an older message ready in the destination.
 */
static inline int uf_rtl_sn_pack(const struct uf_response *response,
				 struct uf_ploam_words *out)
{
	const unsigned char *m = response->ploam;
	unsigned int i;

	memset(out, 0, sizeof(*out));
	if (uf_crc8(m, 12) != m[12])
		return -EBADMSG;
	if (m[1] != 1 || m[0] == 254)
		return -EINVAL;
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		out->data[i] = (m[2*i] << 8) | m[2*i+1];
	return 0;
}

/* Unpack a message only after the receiver has verified framing and
 * CRC. Never generate a CRC for an unchecked downstream message.
 */
static inline int uf_rtl_unpack(const struct uf_ploam_words *in, int crc_ok,
			       unsigned char m[12])
{
	unsigned int i;

	if (crc_ok != 1)
		return -EBADMSG;
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		if (in->data[i] > 0xffffU)
			return -EIO;
	for (i = 0; i < UF_PLOAM_WORDS; i++) {
		m[2*i] = in->data[i] >> 8;
		m[2*i+1] = in->data[i] & 0xff;
	}
	return 0;
}

/* Acknowledge, G.984.3 9.2.4.9. The ONU-ID, message ID and first seven
 * content bytes of the original message follow its own message ID. */
static inline void uf_ploam_ack(const unsigned char m[12], unsigned int id,
				struct uf_ploam_words *out)
{
	unsigned int i;

	out->data[0] = (id << 8) | 9;
	out->data[1] = (m[1] << 8) | m[0];
	for (i = 2; i < UF_PLOAM_WORDS; i++)
		out->data[i] = (m[2*i-3] << 8) | m[2*i-2];
}

int uf_activation_rx(struct uf_activation *a, const struct uf_ploam_words *in, int crc_ok);

#endif
