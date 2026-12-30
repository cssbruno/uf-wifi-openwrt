/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_SERVICE_H
#define UF_RTL9607C_SERVICE_H

#ifdef __KERNEL__
#include <linux/stddef.h>
#else
#include <stddef.h>
#endif
#include "rtl9607c_ploam.h"
#include "rtl9607c_data.h"
#include "rtl9607c_ani.h"

/* G.984.3 (01/2014) 5.5.3-5, 9.2.3.10, 9.2.3.14 and 9.2.4.9.
 * Store additional GEM allocations separately from the implicit ONU-ID.
 * No local allocation, stream or GEM default is valid for user traffic.
 */
#define UF_FIRST_EXTRA 256U
#define UF_PORT_LIMIT 4096U
#define UF_ASSIGN_ALLOC 10U
#define UF_CONFIG_PORT 14U
#define UF_ALLOC_ORDER 32U /* T-CONT slots in the MAC. */

/* `order` keeps assignment order up to the capacity of the MAC. Only
 * `extra` records grants beyond that window, without their arrival time. */
struct uf_assignments {
	unsigned int extra[(UF_PORT_LIMIT - UF_FIRST_EXTRA) / 32];
	unsigned int order[UF_ALLOC_ORDER], count;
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
	unsigned char m[12];
	unsigned int id;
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
		if ((m[3] & 15) || (id < UF_FIRST_EXTRA && id != a->id))
			return -EINVAL;
		if (m[4] != 1 && m[4] != 255)
			return -EOPNOTSUPP;
		/* The default Alloc-ID exists from the ONU-ID on and cannot
		 * be withdrawn. Some OLTs assign it again. Only answer. */
		out->enable = m[4] == 1 || id == a->id;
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
	uf_ploam_ack(m, a->id, &out->ack);
	return 0;
}

/* After withdrawing from a full window, promote a still assigned ID
 * from outside it. Keep all queued IDs ahead of the overflow and break
 * ties in the overflow by ID. At most UF_ALLOC_ORDER bits need checking. */
static inline void uf_alloc_promote(struct uf_assignments *set)
{
	unsigned int word, bits, id, i;

	for (word = 0; word < (UF_PORT_LIMIT - UF_FIRST_EXTRA) / 32; word++) {
		for (bits = set->extra[word]; bits; bits &= bits - 1) {
			id = UF_FIRST_EXTRA + 32 * word + __builtin_ctz(bits);
			for (i = 0; i < set->count && set->order[i] != id; i++)
				;
			if (i == set->count) {
				set->order[set->count++] = id;
				return;
			}
		}
	}
}

static inline void uf_o5_commit(struct uf_assignments *set, const struct uf_change *c)
{
	unsigned int index, mask, i;

	if (!c->changed)
		return;
	if (c->type == UF_CONFIG_PORT) {
		set->configured = c->enable;
		set->omcc = c->enable ? c->id : 0;
	} else if (c->type == UF_ASSIGN_ALLOC &&
		   c->id >= UF_FIRST_EXTRA && c->id < UF_PORT_LIMIT) {
		index = c->id - UF_FIRST_EXTRA;
		mask = 1U << (index % 32);
		if (c->enable) {
			set->extra[index / 32] |= mask;
			if (set->count < UF_ALLOC_ORDER)
				set->order[set->count++] = c->id;
			return;
		}
		set->extra[index / 32] &= ~mask;
		for (i = 0; i < set->count && set->order[i] != c->id; i++)
			;
		if (i == set->count)
			return;
		for (set->count--; i < set->count; i++)
			set->order[i] = set->order[i+1];
		set->order[i] = 0;
		if (set->count == UF_ALLOC_ORDER - 1)
			uf_alloc_promote(set);
	}
}

/* A single bidirectional GEM network CTP for the Ethernet interface.
 * IDs of T-CONT instances are local MIB objects, not allocation IDs.
 * The controller supplies its own T-CONT instance and validates the
 * referenced scheduling resources before accepting a transaction.
 * `chosen` means the OLT has Set the Alloc-ID, also to none.
 */
enum uf_handoff {
	UF_HANDOFF_NONE,  /* No bridge model. The owner alone states the VLANs. */
	UF_HANDOFF_WAIT,  /* Incomplete, locked or blocked. No Ethernet service. */
	UF_HANDOFF_OPEN,  /* Any VID except those in the grant below. */
	UF_HANDOFF_EXACT, /* Exactly the grant below. */
};

struct uf_path {
	unsigned int assigned, alloc, chosen, created, ctp, gem;
	unsigned int upstream, downstream, us_descriptor, ds_descriptor, keyring;
	unsigned int gal_present, gal, payload, iw_present, iw, bridge;
	unsigned int mapper, iw_tp; /* `bridge` points to a mapper. Null TP pointer. */
	/* With several connections only: the T-CONT instance, and a mark on
	 * downstream-only connections, which never carry the service. */
	unsigned int tcont, passive;
	unsigned int battery; /* Monitoring requested. This ONU has no battery. */
	unsigned int admin, expected_type, block, sf, sd;
	/* Derived from the bridge, filter and tagging MEs. Keep both last. */
	unsigned int handoff;
	struct uf_service_vlans grant;
};

/* G.988 9.2.2 leaves the T-CONT without an Alloc-ID until the OLT sets it.
 * Some OLTs never do, and the vendor's ONU software then takes the PLOAM
 * assignments in order. Do the same until a Set, which always wins. The
 * default Alloc-ID carries management and never takes part. */
static inline void uf_path_bind(const struct uf_assignments *set, struct uf_path *path)
{
	if (path->chosen)
		return;
	path->assigned = !!set->count;
	path->alloc = set->count ? set->order[0] : 0;
}

static inline int uf_path_ready(const struct uf_assignments *set, unsigned int onu_id,
				const struct uf_path *path)
{
	return set->configured && !path->admin && path->assigned && path->created &&
		path->handoff != UF_HANDOFF_WAIT &&
		path->gem < UF_PORT_LIMIT && path->gem != set->omcc &&
		uf_allocated(set, onu_id, path->alloc);
}

/* The offered VLANs must be the provisioned ones. Never narrow or widen
 * the grant in silence. An open bridge leaves the choice to the owner. */
static inline int uf_handoff_permits(const struct uf_path *path, const struct uf_service_vlans *v)
{
	unsigned int i;

	switch (path->handoff) {
	case UF_HANDOFF_NONE:
		return 1;
	case UF_HANDOFF_EXACT:
		return uf_vlans_equal(&path->grant, v);
	case UF_HANDOFF_OPEN:
		if (v->native > path->grant.native || v->count > UF_SERVICE_VIDS)
			return 0;
		for (i = 0; i < v->count; i++)
			if (uf_vlan_permitted(&path->grant, v->vid[i]))
				return 0;
		return 1;
	default:
		return 0;
	}
}

static inline int uf_path_equal(const struct uf_path *a, const struct uf_path *b)
{
	/* The grant ends in padding. */
	return !memcmp(a, b, offsetof(struct uf_path, grant)) && uf_vlans_equal(&a->grant, &b->grant);
}

static inline unsigned int uf_be16(const unsigned char *bytes)
{
	return (bytes[0] << 8) | bytes[1];
}

static inline void uf_put16(unsigned char *p, unsigned int value)
{
	p[0] = value >> 8;
	p[1] = value;
}

/* G.988 clauses 11.2 and B.2. The baseline G.984 OMCC carries 40 bytes
 * of OMCI, a four-byte AAL5 trailer prefix and the I.363.5 CRC. Keep one
 * completed transaction for each priority, including negative replies.
 */
#define UF_OMCI_SIZE 48U
#define UF_OMCI_MAX 1980U
#define UF_OMCI_EXTRA 4U
/* The longest reply is an extended Get Next with twelve tagging rules,
 * 13 + 192 + 4 bytes. Upload Next needs at most 18 + 45 + 4.
 * Never put a full extended PDU on the kernel stack. */
struct uf_omci_frame {
	unsigned char bytes[212];
	unsigned int len;
};

/* Attached only to the original positive reply. The IRQ callback may
 * queue work, never sleep or operate on the GMAC under its queue lock. */
struct uf_omci_effect {
	void *ctx;
	void (*confirmed)(void *, unsigned long long, unsigned int, unsigned int);
	unsigned int action, instance;
};

struct uf_omci_retry {
	struct uf_omci_frame reply;
	unsigned int valid;
};

static inline unsigned int uf_omci_crc_update(unsigned int crc, const unsigned char *p, size_t len)
{
	unsigned int i, bit;

	for (i = 0; i < len; i++) {
		crc ^= (unsigned int)p[i] << 24;
		for (bit = 0; bit < 8; bit++)
			crc = (crc << 1) ^ ((crc >> 31) ? 0x04c11db7U : 0);
	}
	return crc;
}

static inline unsigned int uf_omci_crc_n(const unsigned char *p, size_t len)
{
	return ~uf_omci_crc_update(~0U, p, len);
}

static inline unsigned int uf_omci_crc(const unsigned char *p)
{
	return uf_omci_crc_n(p, 44);
}

/* Check the original PDU before it can qualify an RX path. A zero MIC
 * is still a value to compare. Opcode support is decided by the worker. */
static inline int uf_omci_integrity(const unsigned char *p, size_t len)
{
	unsigned int mic;

	if (!p || len < 14 || len > UF_OMCI_MAX)
		return -EMSGSIZE;
	if (p[3] == 11) {
		if (uf_be16(p + 8) != len - 14)
			return -EMSGSIZE;
	} else if (p[3] == 10) {
		if (len != UF_OMCI_SIZE)
			return -EMSGSIZE;
		/* Ignore CPCS-UU and CPI on receive, but include both in the CRC. */
		if (uf_be16(p + 42) != 40)
			return -EBADMSG;
	} else {
		return -EOPNOTSUPP;
	}
	mic = ((unsigned int)uf_be16(p + len - 4) << 16) | uf_be16(p + len - 2);
	return mic == uf_omci_crc_n(p, len - 4) ? 0 : -EBADMSG;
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
 * implemented attributes. The MIC covers optional trailing fields even
 * when the ME ignores them.
 */
static inline int uf_omci_extended_check(const unsigned char *p, size_t len)
{
	unsigned int body, entity, need;
	int err;

	if (!p || len < 14 || len > UF_OMCI_MAX)
		return -EMSGSIZE;
	if (p[3] != 11)
		return -EBADMSG;
	err = uf_omci_integrity(p, len);
	if (err)
		return err;
	body = uf_be16(p + 8);
	entity = uf_be16(p + 4);
	switch (p[2]) {
	case 0x44:
		/* ME 268 may end before the optional downstream descriptor.
		 * Do not turn its first byte into a different pointer by padding. */
		if (entity == 268 && body == 12)
			return -EMSGSIZE;
		need = entity == 268 ? 11 : entity == 266 ? 9 : entity == 272 ? 2 : 0;
		break;
	case 0x46: case 0x4d: case 0x4f: case 0x58:
		need = 0;
		break;
	case 0x4b: /* Get All Alarms: retrieval mode */
		need = 1;
		break;
	case 0x5a: /* Get Next: attribute mask and sequence */
		need = 4;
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
			need += !!(mask & UF_ANI_ARC) + !!(mask & UF_ANI_INTERVAL) +
				!!(mask & 0x0020) + !!(mask & 0x0010) + !!(mask & 2) + !!(mask & 1);
		} else if (entity == 256)
			need += !!(p[10] & 4) + !!(p[10] & 2);
		else if (uf_be16(p + 10))
			need++;
		break;
	case 0x49: case 0x4c: case 0x4e: case 0x5c:
		need = 2;
		break;
	default:
		return -EOPNOTSUPP;
	}
	return body < need ? -EMSGSIZE : 0;
}

/* Length of the message in a received buffer. The GMAC may count four
 * more bytes than the message has. Any other excess stays visible, for
 * the size check that follows to refuse. */
static inline size_t uf_omci_received(const unsigned char *p, size_t raw)
{
	size_t len = raw >= 14 && p[3] == 11 ? 14 + (size_t)uf_be16(p + 8) : UF_OMCI_SIZE;

	return raw == len + UF_OMCI_EXTRA ? len : raw;
}

static inline int uf_omci_check(const unsigned char *p, size_t len)
{
	unsigned int entity;

	if (!p || len != UF_OMCI_SIZE)
		return -EMSGSIZE;
	if (p[3] != 0x0a)
		return -EOPNOTSUPP;
	if (uf_omci_integrity(p, len))
		return -EBADMSG;
	entity = uf_be16(p + 4);
	if (p[2] == 0x4b || p[2] == 0x4c || p[2] == 0x58 || p[2] == 0x5a || p[2] == 0x5c ||
	    p[2] == 0x49 || (entity == 2 && p[2] == 0x48) ||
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

/* One priority queue of the hardware. Bit 15 of the ID means upstream.
 * `port` is then the T-CONT instance, otherwise a UNI instance. */
#define UF_QUEUE_LIMIT 128U
struct uf_queue_profile {
	unsigned int id, port, priority, size;
};

/* The owner supplies actual, immutable inventory at attach. A board
 * without this information must not inherit simulator capabilities.
 * `ethernet` and `veip` are the instances of the subscriber side. With
 * neither, the MIB has no bridge model and refuses its MEs. The queue
 * list has `queues` entries and must outlive the attachment. */
struct uf_software_image {
	unsigned char version[14], committed, active, valid;
};

#define UF_PM_FEC 1U
#define UF_PM_GEM 2U
#define UF_PM_DOWN 4U
#define UF_PM_UP 8U
#define UF_PM_ALL (UF_PM_FEC | UF_PM_GEM | UF_PM_DOWN | UF_PM_UP)
#define UF_PM_PERIOD 900000000000ULL

/* A non-destructive snapshot from a board-owned counter cache. Use
 * monotonic nanoseconds, the actual CTP's GEM port (zero for other MEs)
 * and cumulative 64-bit totals in G.988 attribute order. The provider
 * extends narrow hardware counters and advances series on a reset. */
struct uf_pm_sample {
	unsigned long long epoch, stamp_ns, series;
	unsigned int revision, entity, id, gem, count;
	unsigned long long total[14];
};

struct uf_pm_source {
	unsigned int supported;
	unsigned long long max_age_ns;
	void *ctx;
	/* Called under RTNL. Copy cached readings only, without hardware I/O. */
	int (*read)(void *, unsigned int, unsigned int, struct uf_pm_sample *);
};

static inline int uf_pm_source_valid(const struct uf_pm_source *s)
{
	return s && s->supported && !(s->supported & ~UF_PM_ALL) && s->read &&
	       s->max_age_ns && s->max_age_ns < UF_PM_PERIOD;
}

struct uf_mib_profile {
	unsigned int present, extended, traffic, queues, schedulers, security, unit;
	unsigned char version[14];
	struct uf_software_image image[2];
	unsigned int ethernet, ethernet_type, veip;
	const struct uf_pm_source *counters;
	const struct uf_ani_source *ani;
	const struct uf_omci_owner *management;
	const struct uf_queue_profile *queue;
	/* Number of consecutive T-CONT instances from the attachment's one on.
	 * Zero keeps the MIB of a single connection. With more, `service_vid`
	 * is the owner's configured VLAN, or zero for an untagged service. */
	unsigned int tconts, service_vid;
};
#define UF_TCONT_LIMIT 8U

static inline int uf_bridged(const struct uf_mib_profile *p)
{
	return p->ethernet || p->veip;
}

static inline unsigned int uf_pm_sources(const struct uf_mib_profile *p)
{
	unsigned int sources = p->present && uf_pm_source_valid(p->counters) ? p->counters->supported : 0;

	/* Both Ethernet histories require a bridge port (ME 47) as parent. */
	return uf_bridged(p) ? sources : sources & ~(UF_PM_DOWN | UF_PM_UP);
}

/* G.988 9.2.10, 9.5.1 and 9.5.5. Slot and port bytes, distinct instances.
 * No traffic descriptors or schedulers, so only priority control fits. */
static inline int uf_subscriber_valid(const struct uf_mib_profile *p)
{
	unsigned int i, j, up = 0;

	if (!uf_bridged(p))
		return !p->queue && !p->ethernet_type && !p->tconts && !p->service_vid;
	if (p->tconts > UF_TCONT_LIMIT || p->service_vid >= UF_DSA_FIRST_VID ||
	    (!p->tconts && p->service_vid))
		return 0;
	if (p->ethernet == p->veip || p->ethernet >= 0xffff || p->veip >= 0xffff ||
	    (p->ethernet && !(p->ethernet & 255)) || (p->veip && !(p->veip & 255)) ||
	    p->ethernet_type > 254 || (p->ethernet_type && !p->ethernet) ||
	    p->traffic || p->schedulers || !p->queue || !p->queues || p->queues > UF_QUEUE_LIMIT)
		return 0;
	for (i = 0; i < p->queues; i++) {
		const struct uf_queue_profile *q = &p->queue[i];

		if (q->id > 0xffff || q->priority > 0x0fff || !q->size || q->size > 0xffff ||
		    q->port > 0xffff || (!(q->id & 0x8000) &&
		     (!q->port || (q->port != p->ethernet && q->port != p->veip))))
			return 0;
		up += !!(q->id & 0x8000);
		for (j = 0; j < i; j++)
			if (p->queue[j].id == q->id)
				return 0;
	}
	return !!up;
}

static inline unsigned int uf_tcont_count(const struct uf_mib_profile *p)
{
	return p && p->tconts ? p->tconts : 1;
}

/* The first T-CONT instance is a separate argument of the attachment. */
static inline int uf_subscriber_tcont(const struct uf_mib_profile *p, unsigned int tcont)
{
	unsigned int i;

	for (i = 0; uf_bridged(p) && i < p->queues; i++)
		if ((p->queue[i].id & 0x8000) &&
		    (p->queue[i].port < tcont || p->queue[i].port - tcont >= uf_tcont_count(p)))
			return 0;
	return tcont + uf_tcont_count(p) <= 0xffff;
}

static inline int uf_inventory_valid(const struct uf_mib_profile *p)
{
	unsigned int i;

	if (!p || p->present != 1 || p->extended > 1 || p->traffic > 2 ||
	    p->queues > 65535 || p->schedulers > 255 || !p->unit || p->unit > 255 ||
	    p->security != 1 || (p->counters && !uf_pm_source_valid(p->counters)))
		return 0;
	if (p->ani && (!p->ani->max_age_ns || !p->ani->supported || (p->ani->supported & ~UF_ANI_ALL)))
		return 0;
	if (p->ani && p->ani->power && ((p->ani->supported & (UF_ANI_RX | UF_ANI_TX)) ||
				       !uf_ani_power_valid(p->ani->power)))
		return 0;
	for (i = 0; i < 2; i++)
		if (p->image[i].committed > p->image[i].valid ||
		    p->image[i].active > p->image[i].valid || p->image[i].valid > 1)
			return 0;
	return p->image[0].active + p->image[1].active == 1 &&
	       p->image[0].committed + p->image[1].committed <= 1 && uf_subscriber_valid(p);
}

/* Single integrated ANI and one Ethernet service. Unsupported hardware
 * changes fail before the candidate reaches the owner's commit callback. */
static inline int uf_gem_set(const struct uf_assignments *set, unsigned int tcont,
			     int bridged, const unsigned char *m, struct uf_path *next)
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
			if (uf_be16(v) != (candidate.passive ? candidate.tcont : tcont))
				return -EINVAL;
			v += 2;
		}
		if ((mask & 0x2000) && *v++ != (candidate.passive ? 2 : 3))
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
		if (mask & 0x4000) {
			candidate.mapper = *v == 5;
			if (candidate.passive ? *v != 6 : (*v != 1 && (!bridged || *v != 5)))
				return -EINVAL;
			v++;
		}
		if (mask & 0x2000) {
			candidate.bridge = uf_be16(v);
			if ((!candidate.bridge && !bridged) || (candidate.passive &&
			    candidate.bridge && candidate.bridge != 0xffff))
				return -EINVAL;
			v += 2;
		}
		if (mask & 0x1000) {
			candidate.iw_tp = uf_be16(v);
			if (candidate.iw_tp && (!bridged || candidate.iw_tp != 0xffff))
				return -EINVAL;
			v += 2;
		}
		if (mask & 0x0200) {
			unsigned int gal = uf_be16(v);

			if (candidate.passive ? (gal && gal != 0xffff) : (!next->gal_present || gal != next->gal))
				return -EINVAL;
			candidate.gal = gal;
			v += 2;
		}
		if ((mask & 0x0100) && *v)
			return -EINVAL;
	}
	*next = candidate;
	return 0;
}

/* One ANI per physical PON port. The multi-service ONU uses slot 128. */
static inline unsigned int uf_ani_id(const struct uf_mib_profile *p)
{
	return p->tconts ? 0x8001 : 1;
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
		if (mask & ~0x0600U)
			return -EINVAL;
		if (mask & 0x0400) {
			if (*v > !!p->tconts)
				return -EINVAL;
			next->battery = *v++;
		}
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
		if (instance != uf_ani_id(p))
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
				  unsigned int tcont, int bridged, const unsigned char *m,
				  size_t len, struct uf_path *next)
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
		uf_path_bind(set, next);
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
			next->chosen = 1;
			return 0;
		}
		if (!uf_allocated(set, onu_id, id))
			return -EACCES;
		next->assigned = next->chosen = 1;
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
		/* G.988 clauses 9 and 9.2.7 allow instance zero. Presence
		 * is explicit, and the payload must still be nonzero. */
		if (!id || id > 4095)
			return -EINVAL;
		next->gal_present = 1;
		next->gal = instance;
		next->payload = id;
		return 0;
	}
	if ((entity == 266 || entity == 268) && m[2] == 0x48)
		return uf_gem_set(set, tcont, bridged, m, next);
	if (entity == 266) { /* GEM IW TP for bridged Ethernet */
		if (m[2] == 0x44) {
			if (next->iw_present)
				return -EEXIST;
			if (!next->created || uf_be16(m + 8) != next->ctp ||
			    !next->gal_present || uf_be16(m + 15) != next->gal)
				return -ENOENT;
			/* With a bridge model the pointer can name a mapper, may
			 * be zero and is resolved once both MEs exist. */
			if ((m[10] != 1 && (!bridged || m[10] != 5)) ||
			    (!uf_be16(m + 11) && !bridged) ||
			    (uf_be16(m + 13) && (!bridged || uf_be16(m + 13) != 0xffff)))
				return -EINVAL;
			next->iw_present = 1;
			next->iw = instance;
			next->bridge = uf_be16(m + 11);
			next->mapper = m[10] == 5;
			next->iw_tp = uf_be16(m + 13);
			return 0;
		}
		if (!next->iw_present || next->iw != instance)
			return -ENOENT;
		if (m[2] == 0x46) {
			next->iw_present = next->iw = next->bridge = 0;
			next->mapper = next->iw_tp = 0;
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
