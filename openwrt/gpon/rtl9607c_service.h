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
	unsigned int gal_present, gal, payload, iw_present, iw, bridge;
	unsigned int admin, expected_type, block, sf, sd;
};

static inline int uf_path_ready(const struct uf_assignments *set, unsigned int onu_id,
				const struct uf_path *path)
{
	return set->configured && !path->admin && path->assigned && path->created &&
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
#define UF_OMCI_MAX 1980U
/* Extended Upload Next is at most 22 + 29 bytes for these MEs.
 * Never put a full extended PDU on the kernel stack. */
struct uf_omci_frame {
	unsigned char bytes[64];
	unsigned int len;
};

struct uf_omci_retry {
	unsigned char request[40];
	struct uf_omci_frame reply;
	unsigned int valid;
};

static inline unsigned int uf_omci_crc_n(const unsigned char *p, size_t len)
{
	unsigned int crc = ~0U, i, bit;

	for (i = 0; i < len; i++) {
		crc ^= (unsigned int)p[i] << 24;
		for (bit = 0; bit < 8; bit++)
			crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7U : 0);
	}
	return ~crc;
}

static inline unsigned int uf_omci_crc(const unsigned char *p)
{
	return uf_omci_crc_n(p, 44);
}

/* GEM CTP and IW TP have a one-byte option between two-byte pointers.
 * Count only the writable attributes consumed by uf_gem_set(). */
static inline unsigned int uf_gem_set_size(unsigned int entity, unsigned int mask)
{
	unsigned int fields = mask & (entity == 268 ? 0xda80 : 0xb200);
	unsigned int bytes = !!(mask & (entity == 268 ? 0x2000 : 0x4000));

	if (entity == 266 && (mask & 0x0100))
		bytes++;
	for (; fields; fields &= fields - 1)
		bytes += 2;
	return bytes;
}

/* G.988 11.2 and A.2. Validate the original PDU before extracting the
 * implemented attributes. Unknown optional trailing fields are part of
 * the MIC and of the transaction identity, even when ignored by the ME.
 */
static inline int uf_omci_extended_check(const unsigned char *p, size_t len)
{
	unsigned int crc, body, entity, need;

	if (!p || len < 14 || len > UF_OMCI_MAX)
		return -EMSGSIZE;
	body = uf_be16(p + 8);
	if (body != len - 14)
		return -EMSGSIZE;
	crc = ((unsigned int)uf_be16(p + len - 4) << 16) | uf_be16(p + len - 2);
	if (p[3] != 11 || uf_omci_crc_n(p, len - 4) != crc)
		return -EBADMSG;
	entity = uf_be16(p + 4);
	switch (p[2]) {
	case 0x44:
		need = entity == 268 ? 11 : entity == 266 ? 9 : entity == 272 ? 2 : 0;
		break;
	case 0x46: case 0x4d: case 0x4f:
		need = 0;
		break;
	case 0x48:
		if (body < 2)
			return -EMSGSIZE;
		need = 2;
		if (entity == 268 || entity == 266)
			need += uf_gem_set_size(entity, uf_be16(p + 10));
		else if ((entity == 262 || entity == 272) && (p[10] & 0x80))
			need += 2;
		else if (entity == 263) {
			unsigned int mask = uf_be16(p + 10);

			need += (mask & 0x2000 ? 2 : 0) + !!(mask & 0x0400) + !!(mask & 0x0200);
		} else if (entity == 256)
			need += !!(p[10] & 4) + !!(p[10] & 2);
		else
			need++;
		break;
	case 0x49: case 0x4e:
		need = 2;
		break;
	default:
		return -EOPNOTSUPP;
	}
	return body < need ? -EMSGSIZE : 0;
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
	    ((entity == 262 || entity == 5 || entity == 256 || entity == 257 ||
	      entity == 263) && p[2] == 0x48) ||
	    ((entity == 266 || entity == 268 || entity == 272) &&
	     (p[2] == 0x44 || p[2] == 0x46 || p[2] == 0x48)))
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

/* The owner supplies actual, immutable inventory at attach. A board
 * without this information must not inherit simulator capabilities. */
struct uf_mib_profile {
	unsigned int present, extended, traffic, queues, schedulers, security, unit;
	unsigned char version[14];
	struct {
		unsigned char version[14], committed, active, valid;
	} image[2];
};

static inline int uf_inventory_valid(const struct uf_mib_profile *p)
{
	unsigned int i;

	if (!p || p->present != 1 || p->extended > 1 || p->traffic > 2 ||
	    p->queues > 65535 || p->schedulers > 255 || !p->unit || p->unit > 255 ||
	    p->security != 1)
		return 0;
	for (i = 0; i < 2; i++)
		if (p->image[i].committed > p->image[i].valid ||
		    p->image[i].active > p->image[i].valid || p->image[i].valid > 1)
			return 0;
	return p->image[0].active + p->image[1].active == 1 &&
	       p->image[0].committed + p->image[1].committed <= 1;
}

/* Single integrated ANI and one Ethernet service. Unsupported hardware
 * changes fail before the candidate reaches the owner's commit callback. */
static inline int uf_gem_set(const struct uf_assignments *set, unsigned int tcont,
			     const unsigned char *m, struct uf_path *next)
{
	struct uf_path candidate = *next;
	unsigned int id = uf_be16(m + 6), mask = uf_be16(m + 8);
	const unsigned char *v = m + 10;

	if (!mask)
		return -EINVAL;
	if (uf_be16(m + 4) == 268) {
		if (!next->created || next->ctp != id)
			return -ENOENT;
		if (mask & ~0xfa80U)
			return -EOPNOTSUPP;
		if (mask & 0x8000) {
			candidate.gem = uf_be16(v);
			if (candidate.gem >= UF_PORT_LIMIT || candidate.gem == set->omcc)
				return -EINVAL;
			v += 2;
		}
		if (mask & 0x4000) {
			if (uf_be16(v) != tcont)
				return -EINVAL;
			v += 2;
		}
		if ((mask & 0x2000) && *v++ != 3)
			return -EINVAL;
		if (mask & 0x1000) {
			candidate.upstream = uf_be16(v);
			v += 2;
		}
		if (mask & 0x0800) {
			candidate.us_descriptor = uf_be16(v);
			v += 2;
		}
		if (mask & 0x0200) {
			candidate.downstream = uf_be16(v);
			v += 2;
		}
		if (mask & 0x0080)
			candidate.ds_descriptor = uf_be16(v);
	} else {
		if (!next->iw_present || next->iw != id)
			return -ENOENT;
		if (mask & ~0xf300U)
			return -EOPNOTSUPP;
		if (mask & 0x8000) {
			if (!next->created || uf_be16(v) != next->ctp)
				return -EINVAL;
			v += 2;
		}
		if ((mask & 0x4000) && *v++ != 1)
			return -EINVAL;
		if (mask & 0x2000) {
			candidate.bridge = uf_be16(v);
			if (!candidate.bridge)
				return -EINVAL;
			v += 2;
		}
		if (mask & 0x1000) {
			if (uf_be16(v))
				return -EINVAL;
			v += 2;
		}
		if (mask & 0x0200) {
			if (!next->gal_present || uf_be16(v) != next->gal)
				return -EINVAL;
			v += 2;
		}
		if ((mask & 0x0100) && *v)
			return -EINVAL;
	}
	*next = candidate;
	return 0;
}

static inline int uf_equipment_set(const struct uf_mib_profile *p,
				    const unsigned char *m, struct uf_path *next)
{
	unsigned int instance = uf_be16(m + 6), mask = uf_be16(m + 8);
	const unsigned char *v = m + 10;

	if (!p->present || !mask)
		return -EOPNOTSUPP;
	switch (uf_be16(m + 4)) {
	case 5:
		if (instance != 0x100)
			return -ENOENT;
		if (mask != 0x4000 || (*v && *v != 255 && *v != p->unit))
			return -EINVAL;
		next->expected_type = *v;
		return 0;
	case 256:
		if (instance)
			return -ENOENT;
		if ((mask & ~0x0600U) || ((mask & 0x0400) && *v++))
			return -EINVAL;
		if (mask & 0x0200) {
			if (*v > 1)
				return -EINVAL;
			next->admin = *v;
		}
		return 0;
	case 257:
		if (instance)
			return -ENOENT;
		return mask == 0x0800 && *v == p->security ? 0 : -EINVAL;
	case 263:
		if (instance != 1)
			return -ENOENT;
		if (mask & ~0x2600U)
			return -EINVAL;
		if (mask & 0x2000) {
			if (!uf_be16(v))
				return -EINVAL;
			next->block = uf_be16(v);
			v += 2;
		}
		if (mask & 0x0400) {
			if (*v < 3 || *v > 8)
				return -EINVAL;
			next->sf = *v++;
		}
		if (mask & 0x0200) {
			if (*v < 4 || *v > 10)
				return -EINVAL;
			next->sd = *v;
		}
		return (next->sd ? next->sd : 9) > (next->sf ? next->sf : 5) ? 0 : -EINVAL;
	default:
		return -EOPNOTSUPP;
	}
}

/* G.988, normalized content. Only reached with a checked SDU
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
	if (entity == 272) { /* GAL Ethernet profile */
		if (m[2] == 0x44) {
			if (next->gal_present)
				return -EEXIST;
		} else if (!next->gal_present || next->gal != instance) {
			return -ENOENT;
		}
		if (m[2] == 0x46) {
			if (next->iw_present)
				return -EBUSY;
			next->gal = next->payload = next->gal_present = 0;
			return 0;
		}
		if (m[2] != 0x44 && (m[2] != 0x48 || uf_be16(m + 8) != 0x8000))
			return -EOPNOTSUPP;
		id = uf_be16(m + (m[2] == 0x44 ? 8 : 10));
		if (!instance || !id || id > 4095)
			return -EINVAL;
		next->gal_present = 1;
		next->gal = instance;
		next->payload = id;
		return 0;
	}
	if ((entity == 266 || entity == 268) && m[2] == 0x48)
		return uf_gem_set(set, tcont, m, next);
	if (entity == 266) { /* GEM IW TP for bridged Ethernet */
		if (m[2] == 0x44) {
			if (next->iw_present)
				return -EEXIST;
			if (!next->created || uf_be16(m + 8) != next->ctp ||
			    !next->gal_present || uf_be16(m + 15) != next->gal)
				return -ENOENT;
			if (!instance || m[10] != 1 || !uf_be16(m + 11) || uf_be16(m + 13))
				return -EINVAL;
			next->iw_present = 1;
			next->iw = instance;
			next->bridge = uf_be16(m + 11);
			return 0;
		}
		if (!next->iw_present || next->iw != instance)
			return -ENOENT;
		if (m[2] == 0x46) {
			next->iw_present = next->iw = next->bridge = 0;
			return 0;
		}
		return -EOPNOTSUPP;
	}
	if (entity != 268)
		return -EOPNOTSUPP;
	if (m[2] == 0x46) { /* Delete the GEM network CTP, retain T-CONT */
		if (!next->created || next->ctp != instance)
			return -ENOENT;
		if (next->iw_present)
			return -EBUSY;
		next->created = next->ctp = next->gem = 0;
		next->upstream = next->downstream = next->keyring = 0;
		next->us_descriptor = next->ds_descriptor = 0;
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
