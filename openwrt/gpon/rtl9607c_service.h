/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_SERVICE_H
#define UF_RTL9607C_SERVICE_H

#include "rtl9607c_ploam.h"

/* G.984.3 (01/2014) 5.5.3-5, 9.2.3.10, 9.2.3.14 and 9.2.4.9.
 * Store additional GEM allocations separately from the implicit ONU-ID.
 * No local allocation, stream or GEM default is valid for user traffic.
 */
#define UF_FIRST_EXTRA 256U
#define UF_PORT_LIMIT 4096U
#define UF_ASSIGN_ALLOC 10U
#define UF_CONFIG_PORT 14U

struct uf_assignments {
	unsigned int extra[(UF_PORT_LIMIT - UF_FIRST_EXTRA) / 32];
	unsigned int omcc, configured;
};

struct uf_change {
	unsigned int type, id, enable, changed;
	struct uf_ploam_words ack;
};

static inline unsigned int uf_allocated(const struct uf_assignments *set, unsigned int onu_id,
			       unsigned int id)
{
	unsigned int index = id - UF_FIRST_EXTRA;

	if (onu_id >= UF_SN_ALLOC || id >= UF_PORT_LIMIT)
		return 0;
	if (id < UF_FIRST_EXTRA)
		return id == onu_id;
	return !!(set->extra[index / 32] & (1U << (index % 32)));
}

/* The receiver has checked the FIFO and CRC. Build the six words without
 * the hardware CRC. Even repeated commands need their own acknowledgment.
 */
static inline int uf_o5_decode(const struct uf_activation *a, const struct uf_assignments *set,
			       const struct uf_ploam_words *words, struct uf_change *out)
{
	unsigned char m[12], ack[12];
	unsigned int i, id;
	int err;

	*out = (struct uf_change){0};
	err = uf_rtl_unpack(words, 1, m);
	if (err)
		return err;
	if (m[1] != UF_ASSIGN_ALLOC && m[1] != UF_CONFIG_PORT)
		return -EOPNOTSUPP;
	if (a->phase != UF_OPERATION || a->id >= UF_SN_ALLOC || !a->serial.present)
		return -EAGAIN;
	if (m[0] != a->id)
		return -ENOENT;
	if (m[1] == UF_ASSIGN_ALLOC) {
		id = (m[2] << 4) | (m[3] >> 4);
		if ((m[3] & 15) || id < UF_FIRST_EXTRA)
			return -EINVAL;
		if (m[4] != 1 && m[4] != 255)
			return -EOPNOTSUPP;
		out->enable = m[4] == 1;
		out->changed = uf_allocated(set, a->id, id) != out->enable;
	} else {
		id = (m[3] << 4) | (m[4] >> 4);
		if ((m[4] & 15) || m[2] > 1)
			return -EINVAL;
		out->enable = m[2];
		out->changed = out->enable ? !set->configured || set->omcc != id :
					    set->configured && set->omcc == id;
	}
	out->type = m[1];
	out->id = id;
	ack[0] = a->id;
	ack[1] = 9;
	ack[2] = m[1];
	memcpy(ack + 3, m, 9);
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		out->ack.data[i] = (ack[2*i] << 8) | ack[2*i+1];
	return 0;
}

static inline void uf_o5_commit(struct uf_assignments *set, const struct uf_change *c)
{
	unsigned int index, mask;

	if (!c->changed)
		return;
	if (c->type == UF_CONFIG_PORT) {
		set->configured = c->enable;
		set->omcc = c->enable ? c->id : 0;
	} else if (c->type == UF_ASSIGN_ALLOC &&
		   c->id >= UF_FIRST_EXTRA && c->id < UF_PORT_LIMIT) {
		index = c->id - UF_FIRST_EXTRA;
		mask = 1U << (index % 32);
		if (c->enable)
			set->extra[index / 32] |= mask;
		else
			set->extra[index / 32] &= ~mask;
	}
}

/* A single bidirectional GEM network CTP for the Ethernet interface.
 * IDs of T-CONT instances are local MIB objects, not allocation IDs.
 * The controller supplies its own T-CONT instance and validates the
 * referenced scheduling resources before accepting a transaction.
 */
struct uf_path {
	unsigned int assigned, alloc, created, ctp, gem;
	unsigned int upstream, downstream, us_descriptor, ds_descriptor, keyring;
};

static inline int uf_path_ready(const struct uf_assignments *set, unsigned int onu_id,
				const struct uf_path *path)
{
	return set->configured && path->assigned && path->created &&
		path->gem < UF_PORT_LIMIT && path->gem != set->omcc &&
		uf_allocated(set, onu_id, path->alloc);
}

static inline unsigned int uf_be16(const unsigned char *bytes)
{
	return (bytes[0] << 8) | bytes[1];
}

/* G.988 clauses 11.2 and B.2. The baseline G.984 OMCC carries 40 bytes
 * of OMCI, a four-byte AAL5 trailer prefix and the I.363.5 CRC. Keep one
 * completed transaction for each priority, including negative replies.
 */
#define UF_OMCI_SIZE 48U
struct uf_omci_frame {
	unsigned char bytes[UF_OMCI_SIZE];
};

struct uf_omci_retry {
	unsigned char request[40];
	struct uf_omci_frame reply;
	unsigned int valid;
};

static inline unsigned int uf_omci_crc(const unsigned char *p)
{
	unsigned int crc = ~0U, i, bit;

	for (i = 0; i < 44; i++) {
		crc ^= (unsigned int)p[i] << 24;
		for (bit = 0; bit < 8; bit++)
			crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7U : 0);
	}
	return ~crc;
}

static inline int uf_omci_check(const unsigned char *p, size_t len)
{
	unsigned int entity, crc;

	if (!p || len != UF_OMCI_SIZE)
		return -EMSGSIZE;
	if (p[3] != 0x0a)
		return -EOPNOTSUPP;
	/* Ignore CPCS-UU and CPI on receive, but include both in the CRC. */
	crc = ((unsigned int)uf_be16(p + 44) << 16) | uf_be16(p + 46);
	if (uf_be16(p + 42) != 40 || crc != uf_omci_crc(p))
		return -EBADMSG;
	entity = uf_be16(p + 4);
	if (p[2] == 0x49 || (entity == 2 && p[2] == 0x48) ||
	    (entity == 2 && !uf_be16(p + 6) && p[2] >= 0x4d && p[2] <= 0x4f) ||
	    (entity == 262 && p[2] == 0x48) ||
	    (entity == 268 && (p[2] == 0x44 || p[2] == 0x46)))
		return 0;
	return -EOPNOTSUPP;
}

static inline void uf_omci_finish(unsigned char *p)
{
	unsigned int crc;

	p[40] = p[41] = p[42] = 0;
	p[43] = 40;
	crc = uf_omci_crc(p);
	p[44] = crc >> 24;
	p[45] = crc >> 16;
	p[46] = crc >> 8;
	p[47] = crc;
}

/* G.988 baseline, classes 2, 262 and 268. Only reached with a checked SDU
 * from the OMCC handler. The transport never supplies an Ethernet frame.
 */
static inline int uf_path_request(const struct uf_assignments *set, unsigned int onu_id,
				  unsigned int tcont, const unsigned char *m, size_t len,
				  struct uf_path *next)
{
	unsigned int entity, instance, id;

	if (!set->configured || onu_id >= UF_SN_ALLOC || tcont > 0xffff)
		return -ENOLINK;
	if (!m || len != 40)
		return -EMSGSIZE;
	if (m[3] != 0x0a)
		return -EOPNOTSUPP;
	entity = uf_be16(m + 4);
	instance = uf_be16(m + 6);
	if (entity == 2 && !instance && m[2] == 0x4f) {
		/* MIB Reset withdraws Ethernet through the same commit path
		 * as Delete. PLOAM allocations and the OMCC stay in place.
		 */
		*next = (struct uf_path){0};
		return 0;
	}
	if (entity == 262 && m[2] == 0x48) { /* Set Alloc-ID */
		if (instance != tcont)
			return -ENOENT;
		if (uf_be16(m + 8) != 0x8000)
			return -EOPNOTSUPP;
		id = uf_be16(m + 10);
		if (id == 0xff || id == 0xffff) {
			next->assigned = next->alloc = 0;
			return 0;
		}
		if (!uf_allocated(set, onu_id, id))
			return -EACCES;
		next->assigned = 1;
		next->alloc = id;
		return 0;
	}
	if (entity != 268)
		return -EOPNOTSUPP;
	if (m[2] == 0x46) { /* Delete the GEM network CTP, retain T-CONT */
		if (!next->created || next->ctp != instance)
			return -ENOENT;
		*next = (struct uf_path){ .assigned = next->assigned, .alloc = next->alloc };
		return 0;
	}
	if (m[2] != 0x44 || m[12] != 3) /* Create, bidirectional only */
		return -EOPNOTSUPP;
	if (next->created)
		return -EEXIST;
	if (uf_be16(m + 10) != tcont)
		return -ENOENT;
	id = uf_be16(m + 8);
	if (id >= UF_PORT_LIMIT || id == set->omcc)
		return -EINVAL;
	next->created = 1;
	next->ctp = instance;
	next->gem = id;
	next->upstream = uf_be16(m + 13);
	next->us_descriptor = uf_be16(m + 15);
	next->downstream = uf_be16(m + 17);
	next->ds_descriptor = uf_be16(m + 19);
	next->keyring = m[21];
	return 0;
}
#endif
