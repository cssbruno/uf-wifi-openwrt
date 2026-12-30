/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_CHANNEL_H
#define UF_RTL9607C_CHANNEL_H

#include "rtl9607c_gpon.h"
#include "rtl9607c_ploam.h"
#include "rtl9607c_keys.h"
#include "rtl9607c_service.h"
#include "rtl9607c_oam.h"
#include "rtl9607c_mib.h"
#include "rtl9607c_actions.h"
#ifdef __KERNEL__
#include <linux/compiler.h>
#endif

/* Current status, never the interrupt delta (latched events). */
#define UF_DS_STATUS    0x701008
#define UF_DS_CONFIG    0x701014
#define UF_DS_PLOAM     0x70101c
#define UF_RX_HEAD      0x701080
#define UF_RX_DATA(i)   (0x7010a0 + 4U * (i))
#define UF_US_STATUS    0x705008
#define UF_US_CONFIG    0x705014
#define UF_US_PLOAM     0x705100
#define UF_US_PROC      0x705200
#define UF_CLOCK_FORCED 0x54U /* 155 MHz, 125 MHz, GMII */
#define UF_OPT_FORCED   0x40d8U /* optical loss, TX disable, TX signal detect */
#define UF_DS_LOSS      0x03U /* LOS, LOF */
/* The frame counter does not follow. G.984.3 keeps the ONU in service, and
 * so does the factory. Only what counts frames has to wait. */
#define UF_DS_LOM       0x08U
#define UF_FRAME_NS     125000U

struct uf_channel_sample {
	unsigned int frame, state, id, alarms, fec, rx_crc, tx_ready, auto_ready;
	unsigned int us_fec, normal_empty, urgent_empty, suppression, lom;
};

/* Only for an automatic start. Keep the failing sample across shutdown.
 * No ONU-ID or payload. Each control field is a difference mask relative
 * to the existing checks below. It never participates in authorization. */
struct uf_start_check {
	const char *step;
	unsigned int state, unassigned, alarms, clock, burst, optical, iface;
	unsigned int ds_config, ds_ploam, us_config, us_ploam, proc;
};

/* Do not poll a lane that has not left reset. Read the sequence in both
 * directions to reject changes during a snapshot. Hardware overwrites
 * and laser overrides are vetoes, not controls exposed to callers.
 */
#ifdef UF_REGS_SHARED
int uf_channel_read(void *ctx, uf_read_fn read, struct uf_channel_sample *out,
		    struct uf_start_check *why);
#endif
#ifdef UF_REGS
UF_REGS int uf_channel_read(void *ctx, uf_read_fn read, struct uf_channel_sample *out,
			    struct uf_start_check *why)
{
	enum { clk, burst, opt, iface, ds, state, dc, dp, uc, up, proc, us, count };
	static const struct { unsigned int reg, mask; } fields[count] = {
		[clk] = { UF_DIG00, UF_CLOCK_FORCED | 1 }, [burst] = { UF_FORCE_BEN, 3 },
		[opt] = { UF_DIG18, UF_OPT_FORCED }, [iface] = { UF_DIG1D, 0x2000 },
		[ds] = { UF_DS_STATUS, 0xf }, [state] = { UF_STATE, 0xff0f },
		[dc] = { UF_DS_CONFIG, 0xfff }, [dp] = { UF_DS_PLOAM, 0x7ff },
		[uc] = { UF_US_CONFIG, 0xcf1b }, [up] = { UF_US_PLOAM, 0x13 },
		[proc] = { UF_US_PROC, 3 },
		/* Queue levels can change independently. Only compare FEC. */
		[us] = { UF_US_STATUS, 4 }
	};
	struct uf_startup s;
	unsigned int v[count], i, check, frame;
	int err;

	if (why)
		*why = (struct uf_start_check){ .step = "sample" };
	err = uf_startup_read(ctx, read, &s);
	if (err)
		return err;
	if (s.mode != UF_MODE_GPON || !s.rst_done || s.soft_rst) {
		if (why)
			why->step = s.mode != UF_MODE_GPON ? "mode" : "reset";
		return -ENOLINK;
	}
	for (i = 0; i < count; i++) {
		err = uf_word(ctx, read, fields[i].reg, &v[i]);
		if (err)
			return err;
		if (i == clk && (v[i] & 1)) {
			if (why)
				why->step = "clock";
			return -ENOLINK;
		}
	}
	err = uf_word(ctx, read, UF_SUPERFRAME, &frame);
	if (err)
		return err;
	for (i = count; i > 0; i--) {
		err = uf_word(ctx, read, fields[i-1].reg, &check);
		if (err)
			return err;
		if ((v[i-1] ^ check) & fields[i-1].mask)
			return -EAGAIN;
	}
	err = uf_startup_read(ctx, read, &s);
	if (err)
		return err;
	if (s.mode != UF_MODE_GPON || !s.rst_done || s.soft_rst)
		return -EAGAIN;

	*out = (struct uf_channel_sample){
		.frame = frame & UF_FRAME_MASK,
		.state = v[state] & 15, .id = (v[state] >> 8) & 255,
		.alarms = v[ds] & UF_DS_LOSS, .fec = !!(v[ds] & 4), .lom = !!(v[ds] & UF_DS_LOM),
		.rx_crc = !!(v[dp] & 0x400), .us_fec = !!(v[us] & 4),
		.normal_empty = !!(v[us] & 0x80), .urgent_empty = !!(v[us] & 0x20),
		.suppression = !(v[proc] & 2),
		/* Require BWmap CRC, normal downstream decoding, no extra
		 * SN responses, no laser override, hardware PLOAM CRC.
		 */
		.tx_ready = !(v[clk] & UF_CLOCK_FORCED) && !(v[burst] & 1) &&
			    !(v[iface] & 0x2000) && !(v[opt] & UF_OPT_FORCED) &&
			    !(v[ds] & UF_DS_LOSS) && (v[dc] & 0xaf1) == 0x200 &&
			    (v[dp] & 0x400) && !(v[uc] & 0xca01) &&
			    (v[up] & 0x12) == 2 && !(v[proc] & 2)
	};
	/* Automatic SN responses require the MAC to insert the current
	 * ONU-ID. Also require allocation filtering and both PLOAM filters.
	 * Software-built replies already contain an explicit ONU-ID.
	 */
	out->auto_ready = out->tx_ready && (v[up] & 1) && (v[dc] & 0x400) &&
			  (v[dp] & 0x300) == 0x300;
	out->tx_ready = out->tx_ready && !(v[up] & 1);
	if (why) {
		*why = (struct uf_start_check){
			.step = "controls", .state = out->state, .unassigned = out->id == UF_UNASSIGNED,
			.alarms = v[ds] & (UF_DS_LOSS | UF_DS_LOM), .clock = v[clk] & UF_CLOCK_FORCED,
			.burst = v[burst] & 1, .optical = v[opt] & UF_OPT_FORCED, .iface = !!(v[iface] & 0x2000),
			.ds_config = (v[dc] ^ 0x600) & 0xef1, .ds_ploam = (v[dp] ^ 0x700) & 0x700,
			.us_config = v[uc] & 0xca01, .us_ploam = (v[up] ^ 3) & 0x13, .proc = v[proc] & 2,
		};
	}
	return 0;
}
#endif

static inline int uf_channel_sample(void *ctx, uf_read_fn read, struct uf_channel_sample *out)
{
	return uf_channel_read(ctx, read, out, NULL);
}

/* A harmless edge, such as FEC turning on, fails one comparison. Repeat
 * the complete sample, so a real alarm or a changed ID is still seen. */
static inline int uf_channel_retry(void *ctx, uf_read_fn read, struct uf_channel_sample *out,
				   struct uf_start_check *why)
{
	int i, err = -EAGAIN;

	for (i = 0; i < 3 && err == -EAGAIN; i++)
		err = uf_channel_read(ctx, read, out, why);
	return err;
}

static inline int uf_channel_stable(void *ctx, uf_read_fn read, struct uf_channel_sample *out)
{
	return uf_channel_retry(ctx, read, out, NULL);
}

/* No raw register address, power setting or laser enable in the transport.
 * An exclusive controller delivers events in order from one activation
 * epoch. Time is monotonic nanoseconds. The scheduler must atomically
 * verify the ticket, link and deadline when accepting the response.
 */
struct uf_grant_window {
	unsigned long long epoch, ticket, opened, deadline;
	unsigned int frame;
	unsigned char bytes[UF_GRANT_SIZE];
};

/* An optional, trusted line owner supplies the provisioned ten octets
 * for exactly this session. No defaults derived from MAC or serial.
 * queue() must revalidate ownership, reserve all three scheduled replies
 * together, copy the words and never retain the supplied pointer. */
struct uf_registration_ops {
	int (*load)(void *ctx, unsigned long long epoch, unsigned int onu, unsigned char out[10]);
	int (*queue)(void *ctx, unsigned long long epoch, const struct uf_ploam_words *reply,
		     unsigned int copies);
};

/* One automatic O5 session, under RTNL. No identifiers or message bytes.
 * Use the existing FIFO samples. Never read a latch for diagnostics. */
struct uf_o5_report {
	unsigned long long began, first_config, stopped;
	unsigned int configs, allocs, modes, ignored_modes, others, acks;
	unsigned int asked, answered, pending, broadcast, reason;
};

static inline void uf_o5_count(unsigned int *n)
{
	if (*n < 9999)
		(*n)++;
}

struct uf_channel {
	void *ctx;
	uf_read_fn read;
	unsigned long long (*now)(void *ctx);
	int (*dequeue)(void *ctx, unsigned long long epoch, unsigned int level);
	/* Stage a template in controller memory only. Never submit it as a burst. */
	int (*prepare)(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn);
	int (*submit)(void *ctx, const struct uf_grant_window *window,
		      const struct uf_ploam_words *words, unsigned int start, unsigned int delay);
	/* Apply a decoded O5 change and queue one ACK for the hardware
	 * PLOAM scheduler. Success means both operations were accepted.
	 */
	int (*configure)(void *ctx, unsigned long long epoch, const struct uf_change *change);
	/* Optional. -ENOSPC while no reply fits. Without it a full queue is
	 * only found by configure() and ends the session. */
	int (*room)(void *ctx, unsigned long long epoch);
	int (*map_path)(void *ctx, unsigned long long epoch, unsigned int revision,
			const struct uf_path *next);
	struct uf_assignments assignments;
	struct uf_path path;
	struct uf_mib mib;
	/* The draft of a bridge command and the reply under construction stay
	 * off the kernel stack. RTNL serializes every user of the channel. */
	struct uf_bridge_mib bridge, draft;
	/* Every connection of the OLT, when the inventory has several T-CONTs.
	 * `path` above is then the selected one. */
	struct uf_links links, spare;
	struct uf_link_view view;
	struct uf_table_copy table;
	struct uf_mib_profile profile;
	struct uf_omci_frame response;
	struct uf_omci_frame notification;
	struct uf_omci_effect effect;
	struct uf_download download;
	struct uf_omci_catalog catalog;
	struct uf_omci_retry retry[3]; /* two baseline priorities and one extended */
	struct uf_registration_ops registration;
	struct uf_key_ops keys;
	struct uf_key_state key;
	struct uf_oam_ops oam_ops;
	struct uf_oam_state oam;
	unsigned int tcont, revision;
	unsigned int path_format; /* Device identifier of the last committed OMCI change. */
	unsigned int extended_rx; /* Valid extended command since activation (G.988 11.1). */
	unsigned int refused; /* Attribute mask for the reply to a refused command. */
	unsigned int altered; /* The last command changed a connection. */
	unsigned long long epoch, last_ticket, expires;
	unsigned int last_frame;
	enum uf_onu_phase granted;
	unsigned int automatic;
	unsigned int popup_fresh; /* An empty receive FIFO was witnessed in O6. */
	unsigned int popup_revision; /* Retained data path while OMCC awaits its first new RX. */
	unsigned int expires_to2; /* Which timeout to report while an O5 proposal is being committed. */
	struct uf_start_check startup;
	struct uf_o5_report report;
	int fault, operational;
};

static inline void uf_channel_clear_mib(struct uf_channel *ch)
{
	uf_download_clear(&ch->download, ch->profile.management);
	memset(&ch->catalog, 0, sizeof(ch->catalog));
	ch->notification.len = 0;
	memset(&ch->effect, 0, sizeof(ch->effect));
	memset(ch->retry, 0, sizeof(ch->retry));
	ch->extended_rx = 0;
	ch->popup_revision = 0;
	ch->path_format = 0;
	memset(&ch->mib, 0, sizeof(ch->mib));
	if (ch->now && ch->profile.present && ch->profile.ani)
		uf_ani_restart(&ch->mib.pm.ani, ch->now(ch->ctx));
	memset(&ch->table, 0, sizeof(ch->table));
	uf_bridge_reset(&ch->bridge, &ch->profile);
	memset(&ch->links, 0, sizeof(ch->links));
}

/* The T-CONT instance of the selected connection. */
static inline unsigned int uf_channel_tcont(const struct uf_channel *ch)
{
	return ch->profile.tconts ? ch->path.tcont : ch->tcont;
}

static inline int uf_tx_allowed(const struct uf_channel *ch, const struct uf_channel_sample *s)
{
	return ch->automatic ? s->auto_ready : s->tx_ready;
}

/* The packet path reads these flags outside the controller lock. */
static inline void uf_channel_flag(int *flag, int value)
{
#ifdef __KERNEL__
	WRITE_ONCE(*flag, value);
#else
	*flag = value;
#endif
}

/* An uncertain completion or an expired session invalidates data traffic
 * even while the controller's withdrawal event is waiting for RTNL.
 */
static inline int uf_channel_fail(struct uf_channel *ch, int err)
{
	uf_channel_flag(&ch->fault, 1);
	return err;
}

static inline int uf_channel_revise(struct uf_channel *ch)
{
	if (ch->revision == ~0U)
		return uf_channel_fail(ch, -EOVERFLOW);
	uf_channel_flag(&ch->operational, 0);
	ch->popup_revision = 0;
	if (ch->now && uf_pm_sources(&ch->profile)) {
		unsigned long long now = ch->now(ch->ctx);

		/* Close any completed interval before retiring its reference.
		 * A threshold Set can precede the next periodic counter read. */
		uf_pm_tick(&ch->mib.pm, now, ch->profile.counters);
		uf_pm_rebase(&ch->mib.pm, now);
	}
#ifdef __KERNEL__
	WRITE_ONCE(ch->revision, ch->revision + 1);
#else
	ch->revision++;
#endif
	return 0;
}

/* Before any side effect. Without room the message changes nothing, and
 * the next copy from the OLT gets another chance. */
static inline int uf_channel_room(struct uf_channel *ch)
{
	int err = ch->room ? ch->room(ch->ctx, ch->epoch) : 0;

	if (err == -ENOSPC)
		return -EAGAIN;
	return err ? uf_channel_fail(ch, err) : 0;
}

/* Publish a changed path through the owner. The caller has validated it. */
static inline int uf_channel_commit(struct uf_channel *ch, const struct uf_activation *a,
				    const struct uf_path *next)
{
	struct uf_channel_sample sample;
	int err;

	err = uf_channel_stable(ch->ctx, ch->read, &sample);
	if (err || !uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	if (uf_path_equal(next, &ch->path))
		return 0;
	err = uf_channel_revise(ch);
	if (err)
		return err;
	err = ch->map_path(ch->ctx, ch->epoch, ch->revision, next);
	if (err)
		return uf_channel_fail(ch, err);
	ch->path = *next;
	ch->path_format = 0;
	uf_channel_flag(&ch->operational, 1);
	return 0;
}

/* Take the draft of all connections. Only a change of the selected one
 * reaches the driver, so provisioning another never stops the service. */
static inline int uf_channel_select(struct uf_channel *ch, const struct uf_activation *a,
				    const struct uf_path *now, unsigned int *changed)
{
	struct uf_path next;
	int err;

	uf_links_resolve(&ch->profile, &ch->spare, ch->tcont, now, &ch->draft, &next);
	err = uf_channel_commit(ch, a, &next);
	if (err)
		return err;
	*changed |= !!memcmp(&ch->links, &ch->spare, sizeof(ch->links));
	memcpy(&ch->links, &ch->spare, sizeof(ch->links));
	return 0;
}

static inline int uf_channel_links(struct uf_channel *ch, const struct uf_activation *a,
				   const unsigned char *m, size_t len, unsigned int *changed)
{
	static const struct uf_path none;
	int err;

	memcpy(&ch->draft, &ch->bridge, sizeof(ch->draft));
	if (uf_be16(m + 4) == 2) {
		/* Only MIB Reset gets here. The assignments stay. */
		if (m[2] != 0x4f)
			return -EOPNOTSUPP;
		memset(&ch->spare, 0, sizeof(ch->spare));
		return uf_channel_select(ch, a, &none, changed);
	}
	memcpy(&ch->spare, &ch->links, sizeof(ch->spare));
	err = uf_links_request(&ch->profile, &ch->assignments, a->id, &ch->spare, ch->tcont,
			       m, len, &ch->view);
	if (err)
		return err;
	if (uf_be16(m + 4) == 268 && m[2] != 0x46) {
		ch->refused = uf_queues_refused(&ch->profile, ch->view.tcont, &ch->view.path);
		if (ch->refused)
			return -EINVAL;
	}
	return uf_channel_select(ch, a, &ch->path, changed);
}

/* Both wire formats pass normalized, checked attributes here. */
static inline int uf_channel_omci(struct uf_channel *ch, const struct uf_activation *a,
				  unsigned long long epoch, unsigned int revision,
				  unsigned int omcc, const unsigned char *m, size_t len)
{
	struct uf_path next = ch->path;
	int err;

	ch->refused = ch->altered = 0;
	if (!ch->epoch || ch->fault || !ch->operational || !ch->map_path ||
	    !ch->assignments.configured || a->phase != UF_OPERATION)
		return -ENOLINK;
	if (epoch != ch->epoch || revision != ch->revision || omcc != ch->assignments.omcc)
		return -ESTALE;
	if (m && len == 40 && m[3] == 10 && m[2] == 0x48 &&
	    (uf_be16(m + 4) == 5 || uf_be16(m + 4) == 256 ||
	     uf_be16(m + 4) == 257 || uf_be16(m + 4) == 263))
		err = uf_equipment_set(&ch->profile, m, &next);
	else if (m && len == 40 && ch->profile.tconts)
		return uf_channel_links(ch, a, m, len, &ch->altered);
	else
		err = uf_path_request(&ch->assignments, a->id, ch->tcont, uf_bridged(&ch->profile),
				      m, len, &next);
	if (err)
		return err;
	if (uf_be16(m + 4) == 268 && m[2] != 0x46) {
		ch->refused = uf_queues_refused(&ch->profile, ch->tcont, &next);
		if (ch->refused)
			return -EINVAL;
	}
	if (!ch->profile.tconts)
		err = uf_bridge_derive(&ch->profile, &ch->bridge, &next);
	return err ? err : uf_channel_commit(ch, a, &next);
}

/* Work on a draft, so that a refused command leaves the MIB and the path
 * alone. Return an OMCI result code, or an error that gets no reply. */
static inline int uf_channel_bridge(struct uf_channel *ch, const struct uf_activation *a,
				    const struct uf_me_class *c, unsigned int operation,
				    unsigned int id, const unsigned char *v, size_t len,
				    unsigned int *changed)
{
	struct uf_path next = ch->path;
	int code, err;

	memcpy(&ch->draft, &ch->bridge, sizeof(ch->draft));
	if (ch->profile.tconts)
		uf_links_stage(&ch->links, c->entity, id, &ch->draft);
	if (operation == 0x5d) {
		/* G.988 A.2.42. Rows are ordered, including replacements and
		 * deletions of a key seen earlier in this command. Validate each
		 * row on the draft. Publish the resulting route only once. */
		struct uf_me *me;

		if (c->entity != 171)
			return 2;
		if (len < 18 || (len - 2) % 16 || uf_be16(v) != UF_ME_TABLE)
			return 3;
		me = uf_me_find(&ch->draft, c->entity, id);
		if (!me)
			return 5;
		ch->refused = 0;
		for (v += 2, len -= 2; len; v += 16, len -= 16) {
			if (uf_tag_store(&ch->draft, v))
				return 1;
			if (uf_me_refused(&ch->profile, &ch->draft, me))
				return 3;
		}
		code = 0;
	} else {
		code = uf_bridge_request(&ch->profile, &ch->draft, c, operation, id, v, len, &ch->refused);
	}
	if (code && code != 9)
		return code;
	if (ch->profile.tconts) {
		/* The fixed instances stay in the bridge, the others move on. */
		memcpy(&ch->spare, &ch->links, sizeof(ch->spare));
		if (uf_links_keep(&ch->spare, c->entity, id, &ch->draft))
			return 1;
	}
	if (c->entity == 47 || c->entity == 171) {
		unsigned int bad = ch->profile.tconts ?
			uf_me_conflict(uf_links_me(&ch->spare, c->entity, id), ch->spare.me, UF_LINK_MES) :
			uf_me_conflict(uf_me_find(&ch->draft, c->entity, id), ch->draft.me, UF_SLOTS);

		if (bad) {
			ch->refused = bad;
			return 3;
		}
	}
	if (ch->profile.tconts) {
		*changed = !!memcmp(&ch->draft, &ch->bridge, sizeof(ch->draft));
		err = uf_channel_select(ch, a, &ch->path, changed);
		if (!err)
			memcpy(&ch->bridge, &ch->draft, sizeof(ch->bridge));
		return err ? err : code;
	}
	if (uf_bridge_derive(&ch->profile, &ch->draft, &next)) {
		ch->refused = c->entity == 47 ? 0x2000 : c->entity == 171 ? 0x0200 : 0;
		return 3;
	}
	err = uf_channel_commit(ch, a, &next);
	if (err)
		return err;
	*changed = !!memcmp(&ch->draft, &ch->bridge, sizeof(ch->draft));
	memcpy(&ch->bridge, &ch->draft, sizeof(ch->bridge));
	return code;
}

/* Collect only from installed monitors. The CTP instance is the OMCI
 * identifier. The separate GEM port ID must match its live assignment,
 * including when the target is not the selected subscriber service. */
static inline void uf_channel_pm_collect(struct uf_channel *ch, unsigned long long now,
					 unsigned int entity, unsigned int id, int created)
{
	struct uf_pm *pm = &ch->mib.pm;
	unsigned int i, sources = uf_pm_sources(&ch->profile);

	if (!sources)
		return;
	for (i = 0; i < UF_PM_SLOTS; i++) {
		const struct uf_pm_control *c = &pm->control[i];
		unsigned int gem = 0;

		if (c->entity < 312 || !uf_pm_mask(sources, c->entity) ||
		    (entity && (entity != c->entity || id != c->id)))
			continue;
		if (created)
			pm->bin[i].since_ns = now;
		pm->bin[i].usable = 0;
		if (!uf_pm_parent(&ch->profile, &ch->path, &ch->links, &ch->bridge, c->entity, c->id))
			continue;
		if (c->entity == 341) {
			if (ch->profile.tconts) {
				unsigned int slot = uf_links_path(&ch->links, 268, c->id);

				if (slot == UF_LINKS)
					continue;
				gem = ch->links.path[slot].gem;
			} else {
				gem = ch->path.gem;
			}
		}
		uf_pm_measure(pm, i, ch->profile.counters, ch->epoch, ch->revision, gem, now);
		uf_pm_check_arc(pm, i);
	}
}

/* A request can arrive just as ARC is due to expire. Consult the same
 * cached FEC observation as the periodic path before deciding to release. */
static inline void uf_channel_watch_ani(struct uf_channel *ch, unsigned long long now)
{
	struct uf_pm *pm = &ch->mib.pm;
	unsigned int id = uf_ani_id(&ch->profile);

	if (pm->ani.settings.arc && uf_pm_fec_configured(pm, uf_pm_slot(pm, 312, id)))
		uf_channel_pm_collect(ch, now, 312, id, 0);
	uf_pm_watch_ani(pm, &ch->profile, now);
}

/* 9.2.1. Decode the entire Set before changing either the service path
 * or the reporting policy. Threshold-only writes never remap a GEM. */
static inline int uf_channel_ani_set(struct uf_channel *ch, const struct uf_activation *a,
				      unsigned long long epoch, unsigned int revision, unsigned int omcc,
				      unsigned char *m, unsigned long long now)
{
	struct uf_ani_control *ani = &ch->mib.pm.ani;
	struct uf_ani_settings next = uf_ani_settings(ani);
	unsigned int mask = uf_be16(m + 8);
	unsigned int before = (mask & 0x2000 ? 2 : 0) + !!(mask & 0x0400) + !!(mask & 0x0200);
	int err;

	if ((mask & ~(0x2600U | UF_ANI_CONTROLS)) || !uf_ani_decode(&next, mask, m + 10 + before))
		return -EINVAL;
	if (before) {
		uf_put16(m + 8, mask & 0x2600);
		err = uf_channel_omci(ch, a, epoch, revision, omcc, m, 40);
		if (err)
			return err;
	}
	if (next.arc != ani->settings.arc || next.interval != ani->settings.interval)
		ani->timing = 0;
	if (mask & UF_ANI_ARC) {
		ani->avc = 0;
		if (!ch->mib.pm.pending.sequence)
			ch->mib.pm.pending.cookie = 0;
	}
	ani->instance = uf_ani_id(&ch->profile);
	ani->settings = next;
	uf_channel_watch_ani(ch, now);
	return 0;
}

/* These actions have a result even when the owner does not implement
 * them. Interior image sections are the only unacknowledged requests. */
static inline int uf_omci_refusable(unsigned int op)
{
	return (op >= 0x52 && op <= 0x57) || op == 0x59 || op == 0x5d || op == 0x14;
}

/* G.988 11.2.1 and B.2.2. After frame and session checks the last TCI
 * alone identifies a retry within each priority. The saved response
 * carries that TCI. Return it unchanged even if the request or the ME
 * has changed. RTNL serializes these transactions with PLOAM changes.
 */
static inline int uf_channel_dispatch(struct uf_channel *ch, const struct uf_activation *a,
				   unsigned long long epoch, unsigned int revision,
				   unsigned int omcc, const unsigned char *wire, size_t len,
				   struct uf_omci_frame *reply)
{
	struct uf_channel_sample sample;
	struct uf_omci_retry *last;
	unsigned char m[40] = { 0 }, baseline[48] = { 0 };
	struct uf_omci_frame *response = &ch->response;
	unsigned char *r = baseline;
	unsigned int body = 0, changed = 0, entity;
	int self_test = 0;
	int ext, err, read_more, bridged = uf_bridged(&ch->profile), other = 0;

	if (!wire || len < 4 || len > UF_OMCI_MAX)
		return -EMSGSIZE;
	ext = wire[3] == 11;
	read_more = wire[2] == 0x5a || wire[2] == 0x5c;
	if (ext) {
		if (!ch->profile.extended)
			return -EOPNOTSUPP;
		err = uf_omci_extended_check(wire, len);
		other = err == -EOPNOTSUPP;
		if (err && !(other && (bridged || uf_omci_refusable(wire[2]))))
			return err;
		memcpy(m, wire, 8);
		m[3] = 10;
		memcpy(m + 8, wire + 10, len - 14 > 32 ? 32 : len - 14);
	} else {
		if (len != UF_OMCI_SIZE)
			return -EMSGSIZE;
		memcpy(m, wire, sizeof(m));
	}
	if (!ch->epoch || ch->fault || !ch->operational || !ch->map_path || !ch->now ||
	    !ch->assignments.configured || a->phase != UF_OPERATION || !a->serial.present)
		return -ENOLINK;
	if (epoch != ch->epoch || revision != ch->revision || omcc != ch->assignments.omcc)
		return -ESTALE;
	entity = uf_be16(m + 4);
	err = ext ? 0 : uf_omci_check(wire, len);
	other |= err == -EOPNOTSUPP;
	/* Baseline Create, Delete and Set have a result for unknown classes
	 * even on a profile without a subscriber bridge. Format and MIC
	 * must still be valid. A foreign format stays unanswered. */
	if (err && !(other && (bridged || uf_omci_refusable(m[2]) || m[2] == 0x4f ||
			       m[2] == 0x44 || m[2] == 0x46 || m[2] == 0x48)))
		return err;
	if (other && ((m[3] != 10) || ((m[2] & 0xe0) != 0x40 && m[2] != 0x14)))
		return -EOPNOTSUPP;
	if (m[2] == 0x14 && (entity != 7 || !uf_image_sink(&ch->profile)))
		return -EOPNOTSUPP;
	err = uf_check_assignment(ch->ctx, ch->read, a->id);
	if (err)
		return uf_channel_fail(ch, err);
	last = &ch->retry[ext ? 2 : m[0] >> 7];
	if (m[2] == 0x14) {
		unsigned char ignored;

		/* No response or cache entry. The last section in this window
		 * reports any earlier sequence failure to the OLT. */
		uf_image_action(&ch->profile, &ch->download, &ch->effect, epoch, m[2],
				uf_be16(m + 6), wire + (ext ? 10 : 8), ext ? len - 14 : 32,
				ext, &ignored);
	} else if (!last->valid || uf_be16(last->reply.bytes) != uf_be16(m)) {
		unsigned char *content = ext ? response->bytes + 10 : r + 8;
		const struct uf_me_class *me = bridged ? uf_me_class(entity) : NULL;
		const struct uf_bridge_mib *bridge = &ch->bridge;
		const struct uf_path *path = &ch->path;
		unsigned int tcont = ch->tcont;
		unsigned int sources = uf_pm_sources(&ch->profile);
		unsigned int pm_mask = uf_pm_mask(sources, entity);
		int catalog = entity == 287 && ch->profile.present;
		int optical = ch->profile.present && uf_ani_mask(ch->profile.ani);
		unsigned long long pm_now = sources || ch->profile.ani ? ch->now(ch->ctx) : 0;
		int direct = m[2] == 0x49 || m[2] == 0x4d || m[2] == 0x4e;

		memset(response, 0, sizeof(*response));
		memcpy(r, m, 8);
		r[2] = (m[2] & 0x1f) | 0x20;

		if (m[2] >= 0x4b && m[2] <= 0x4e && (entity != 2 || uf_be16(m + 6)))
			return -EOPNOTSUPP; /* These replies have no result field. */
		if (entity == 281 && !ch->profile.tconts)
			me = NULL;
		if (ch->profile.tconts && me && (m[2] == 0x49 || m[2] == 0x5a)) {
			memcpy(&ch->draft, bridge, sizeof(ch->draft));
			uf_links_stage(&ch->links, entity, uf_be16(m + 6), &ch->draft);
			bridge = &ch->draft;
		} else if (ch->profile.tconts && (entity == 262 || entity == 266 ||
						  entity == 268 || entity == 272)) {
			uf_links_view(&ch->profile, &ch->links, ch->tcont, m, &ch->view);
			path = &ch->view.path;
			tcont = ch->view.tcont;
		}
		if (sources)
			uf_pm_tick(&ch->mib.pm, pm_now, ch->profile.counters);
		if (optical && (m[2] == 0x4d || ((m[2] == 0x49 || m[2] == 0x52) && entity == 263)))
			uf_channel_watch_ani(ch, pm_now);
		if (m[2] == 0x4f && (entity != 2 || uf_be16(m + 6))) {
			/* A.2.18 and A.3.18. Refuse before changing any state. */
			r[8] = entity == 2 ? 5 : (catalog || pm_mask || me || uf_mib_mask(&ch->profile, entity) ? 2 : 4);
		} else if (m[2] == 0x46 && sources &&
			   uf_pm_references(&ch->mib.pm, entity, uf_be16(m + 6))) {
			r[8] = 6;
		} else if (catalog) {
			if (m[2] == 0x49 || m[2] == 0x5a) {
				direct = 1;
				body = uf_catalog_read(&ch->catalog, &ch->profile, ch->now(ch->ctx),
						       m, content, ext);
			} else if (m[2] == 0x5c) {
				direct = 1;
				body = 7;
				content[0] = 2;
			} else {
				r[8] = 2;
			}
		} else if (m[2] == 0x52 && entity == 263 && ch->profile.present) {
			unsigned char data[15];

			if (uf_be16(m + 6) != uf_ani_id(&ch->profile))
				r[8] = 5;
			else if (m[8] != 7 || !ch->profile.ani)
				r[8] = 2;
			else if (!uf_ani_test(ch->profile.ani, &ch->mib.pm.ani, pm_now, data))
				r[8] = 6;
			else
				uf_test_result(&ch->notification, m, ext, data, sizeof(data));
		} else if (m[2] == 0x52 && (entity == 256 || (entity == 6 && me))) {
			struct uf_me pack;
			unsigned int id = uf_be16(m + 6);

			if (m[8] != 7 || !ch->profile.present)
				r[8] = 2;
			else if (entity == 256 ? id != 0 : !uf_me_read(&ch->profile, bridge, 6, id, &pack))
				r[8] = 5;
			else
				self_test = 1;
		} else if ((entity == 7 && m[2] >= 0x53 && m[2] <= 0x57) ||
			   (entity == 256 && m[2] == 0x59)) {
			r[8] = uf_image_action(&ch->profile, &ch->download, &ch->effect, epoch,
					       m[2], uf_be16(m + 6), wire + (ext ? 10 : 8),
					       ext ? len - 14 : 32, ext, r + 9);
		} else if (pm_mask && (m[2] == 0x44 || m[2] == 0x46 || m[2] == 0x48 ||
				       m[2] == 0x49 || m[2] == 0x5c)) {
			int parent = uf_pm_parent(&ch->profile, &ch->path, &ch->links,
						  &ch->bridge, entity, uf_be16(m + 6));

			direct = m[2] == 0x49 || m[2] == 0x5c;
			if (m[2] == 0x5c && (uf_be16(m + 8) & pm_mask & 0x3fff) && entity >= 312 &&
			    uf_pm_fits(entity, uf_be16(m + 8) & pm_mask, ext))
				uf_channel_pm_collect(ch, pm_now, entity, uf_be16(m + 6), 0);
			body = uf_pm_request(&ch->mib.pm, pm_mask, parent, m, ext ? len - 14 : 32,
					     direct ? content : r + 8, ext);
			if (m[2] == 0x44 && !r[8] && entity >= 312)
				uf_channel_pm_collect(ch, pm_now, entity, uf_be16(m + 6), 1);
		} else if (me && m[2] == 0x49) {
			body = uf_bridge_get(&ch->profile, &a->serial, bridge, &ch->table,
					     ch->now(ch->ctx), me, uf_be16(m + 6),
					     uf_be16(m + 8), content, ext);
		} else if (me && m[2] == 0x5a) {
			direct = 1;
			body = uf_bridge_next(&ch->profile, bridge, &ch->table, ch->now(ch->ctx), me,
					      m, content, ext);
		} else if (read_more) {
			/* A.2.38 and A.2.41 reserve the attribute masks even on
			 * failure. The selected class does not support this action. */
			direct = 1;
			body = m[2] == 0x5a ? 3 : 7;
			if (!pm_mask && !me && !uf_mib_mask(&ch->profile, entity))
				content[0] = 4;
			else if (m[2] == 0x5c)
				content[0] = 2;
			else if (pm_mask)
				content[0] = uf_pm_slot(&ch->mib.pm, entity, uf_be16(m + 6)) < UF_PM_SLOTS ? 3 : 5;
			else if (!uf_mib_instance(&ch->profile, entity, tcont, path, uf_be16(m + 6)))
				content[0] = 5;
			else
				content[0] = 3; /* A.1.2: not a table attribute. */
		} else if (pm_mask) {
			r[8] = 2;
		} else if (m[2] == 0x5d && !ext) {
			r[8] = me || uf_mib_mask(&ch->profile, entity) ? 2 : 4;
		} else if (me) {
			err = uf_channel_bridge(ch, a, me, m[2], uf_be16(m + 6),
						wire + (ext ? 10 : 8), ext ? len - 14 : 32,
						&changed);
			/* A baseline mask can claim more than the message holds. */
			if (err == -EMSGSIZE && !ext)
				err = 3;
			if (err > 0) {
				r[8] = err;
				err = 0;
				if (r[8] == 9 || (r[8] == 3 && m[2] == 0x44))
					uf_put16(r + 9, ch->refused);
			}
		} else if (m[2] == 0x4b || m[2] == 0x4c) {
			direct = 1;
			if (m[2] == 0x4b) {
				uf_channel_pm_collect(ch, pm_now, 0, 0, 0);
				uf_pm_watch_ani(&ch->mib.pm, &ch->profile, pm_now);
			}
			body = uf_pm_alarms(&ch->mib.pm, ch->now(ch->ctx), m, content, ext);
		} else if (m[2] == 0x58 && entity == 256) {
			/* A.2.33 and A.3.33. Align the interval without setting
			 * the system clock. An omitted timestamp starts at zero. */
			if (uf_be16(m + 6))
				r[8] = 5;
			else if ((ext && len > 14 && len < 21) ||
				 (uf_be32(m + 8) && (!m[10] || m[10] > 12 || !m[11] || m[11] > 31)) ||
				 m[12] > 23 || m[13] > 59 || m[14] > 59)
				r[8] = 3;
			else {
				unsigned long long now = sources ? pm_now : ch->now(ch->ctx);

				uf_pm_sync(&ch->mib.pm, now, (m[13] % 15) * 60 + m[14]);
				uf_channel_pm_collect(ch, now, 0, 0, 0);
			}
		} else if (other || m[2] == 0x58) {
			r[8] = uf_mib_mask(&ch->profile, entity) ? 2 : 4;
		} else if (m[2] == 0x49)
			body = uf_mib_get(&ch->profile, &a->serial, tcont, path,
					  ch->mib.sync, m, content, ext, optical ? pm_now : ch->now(ch->ctx),
					  &ch->mib.pm.ani);
		else if (m[2] == 0x4d || m[2] == 0x4e)
			body = uf_mib_upload(&ch->mib, &ch->profile, &a->serial, ch->tcont,
					     &ch->path, &ch->bridge, &ch->links, optical ? pm_now : ch->now(ch->ctx),
					     m, content, ext);
		else if (!uf_mib_mask(&ch->profile, entity))
			r[8] = 4;
		else if (m[2] == 0x48 && !uf_mib_instance(&ch->profile, entity, tcont, path,
							   uf_be16(m + 6)))
			r[8] = 5;
		else if (m[2] == 0x48 && entity == 7)
			r[8] = 2;
		else if (m[2] == 0x48 && (uf_be16(m + 8) & ~uf_mib_mask(&ch->profile, entity))) {
			/* Unknown sizes preclude decoding the following fields.
			 * Keep the transaction atomic and report both masks. */
			unsigned int supported = uf_mib_mask(&ch->profile, entity);
			unsigned int mask = uf_be16(m + 8);

			r[8] = 9;
			uf_put16(r + 9, mask & ~supported);
			uf_put16(r + 11, mask & supported);
		} else if (m[2] == 0x48 && entity == 2)
			uf_mib_set_sync(&ch->mib, m, r);
		else if (m[2] == 0x48 && entity == 263 && (uf_be16(m + 8) & UF_ANI_CONTROLS))
			err = uf_channel_ani_set(ch, a, epoch, revision, omcc, m, pm_now);
		else if (ext && ((m[2] == 0x44 || m[2] == 0x46) &&
				  entity != 268 && entity != 266 && entity != 272))
			r[8] = 2;
		else {
			err = uf_channel_omci(ch, a, epoch, revision, omcc, m, 40);
			changed = ch->altered;
		}
		/* A failed hardware commit must never become a negative
		 * acknowledgement on a channel whose state is unknown.
		 */
		if (ch->fault)
			return err;
		if (err == -EEXIST)
			r[8] = uf_mib_instance(&ch->profile, entity, tcont, path, uf_be16(m + 6)) ? 7 : 1;
		else if (err == -EBUSY)
			r[8] = 6;
		else if (err == -ENOSPC && ch->profile.tconts)
			r[8] = 1;
		else if (err == -ENOENT && m[2] != 0x44)
			r[8] = 5;
		else if (err == -EINVAL || err == -EACCES || err == -ENOENT ||
			 (err == -EOPNOTSUPP && (m[2] == 0x44 || m[2] == 0x48))) {
			r[8] = 3;
			if (m[2] == 0x44 && ch->refused)
				uf_put16(r + 9, ch->refused);
			else if (m[2] == 0x44 && entity == 268)
				r[9] = err == -ENOENT ? 0x40 : err == -EINVAL ? 0x80 : 0x20;
			else if (m[2] == 0x44 && entity == 272)
				r[9] = 0x80;
			else if (m[2] == 0x44 && entity == 266)
				r[9] = (!path->created || uf_be16(m + 8) != path->ctp) ? 0x80 :
					path->passive ? uf_links_broadcast_mask(m) :
					err == -ENOENT ? 0x02 :
					m[10] != 1 && (!bridged || m[10] != 5) ? 0x40 :
					!uf_be16(m + 11) && !bridged ? 0x20 :
					uf_be16(m + 13) ? 0x10 : 0;
		} else if (err) {
			return err;
		} else if (m[2] == 0x4f && !r[8]) {
			/* Keep the other priority's transaction tombstone. A late
			 * retry of Create must not resurrect a retired service.
			 */
			uf_download_clear(&ch->download, ch->profile.management);
			memset(&ch->catalog, 0, sizeof(ch->catalog));
			uf_mib_reset(&ch->mib, pm_now);
			memset(&ch->table, 0, sizeof(ch->table));
			uf_bridge_reset(&ch->bridge, &ch->profile);
		} else {
			if (ch->path.created && ch->revision != revision)
				ch->path_format = ext ? 11 : 10;
			if ((sources & UF_PM_GEM) && m[2] == 0x48 && entity == 268 &&
			    !r[8] && (uf_be16(m + 8) & 0x8000))
				uf_channel_pm_collect(ch, pm_now, 341, uf_be16(m + 6), 0);
			/* Count each successful command. For a partial Set, only
			 * an actual change counts (G.988 I.1.2.2). */
			if (changed || ch->revision != revision ||
			    (!r[8] && (m[2] == 0x44 || m[2] == 0x46 || m[2] == 0x5d ||
				       (m[2] == 0x48 && entity != 2) || m[2] == 0x53 ||
				       (m[2] >= 0x55 && m[2] <= 0x57))))
				ch->mib.sync = uf_mib_increment(ch->mib.sync);
		}
		if (ext) {
			unsigned int crc;

			if (!direct) {
				/* G.988 A.2.2 and A.2.6 omit the masks on success. */
				body = 1;
				if (m[2] == 0x44 && r[8] == 3)
					body += 2;
				if (m[2] == 0x48 && r[8] == 9)
					body += 4;
				if (m[2] == 0x58 && !r[8])
					body++;
				if ((m[2] == 0x53 || m[2] == 0x54) && entity == 7 &&
				    uf_image_sink(&ch->profile))
					body++;
				memcpy(content, r + 8, body);
			}
			memcpy(response->bytes, r, 8);
			response->bytes[3] = 11;
			uf_put16(response->bytes + 8, body);
			crc = uf_omci_crc_n(response->bytes, 10 + body);
			uf_put16(content + body, crc >> 16);
			uf_put16(content + body + 2, crc);
			response->len = 14 + body;
		} else {
			uf_omci_finish(r);
			memcpy(response->bytes, r, UF_OMCI_SIZE);
			response->len = UF_OMCI_SIZE;
		}
		last->reply = *response;
		last->valid = 1;
	}
	err = uf_channel_stable(ch->ctx, ch->read, &sample);
	if (err || !uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	err = uf_check_assignment(ch->ctx, ch->read, a->id);
	if (err)
		return uf_channel_fail(ch, err);
	/* Use the final live sample above. A counter out of sync leaves O5
	 * usable for management but prevents completing the self-test. */
	if (self_test) {
		unsigned char result[2] = { 0, sample.lom ? 2 : uf_inventory_valid(&ch->profile) };

		uf_test_result(&ch->notification, m, ext, result, sizeof(result));
	}
	if (ext)
		ch->extended_rx = 1;
	if (m[2] == 0x14)
		memset(reply, 0, sizeof(*reply));
	else
		*reply = last->reply;
	return 0;
}

/* Defer all writes to the caller until the request has been consumed,
 * including when the request aliases the reply. */
static inline int uf_channel_frame(struct uf_channel *ch, const struct uf_activation *a,
				   unsigned long long epoch, unsigned int revision,
				   unsigned int omcc, const unsigned char *wire, size_t len,
				   struct uf_omci_frame *reply)
{
	int err;

	if (!reply)
		return -EINVAL;
	ch->notification.len = 0;
	memset(&ch->effect, 0, sizeof(ch->effect));
	err = uf_channel_dispatch(ch, a, epoch, revision, omcc, wire, len, reply);
	if (err) {
		ch->notification.len = 0;
		memset(&ch->effect, 0, sizeof(ch->effect));
		memset(reply, 0, sizeof(*reply));
	}
	return err;
}

/* The controller reports sync and O2 only after its PHY is ready. Start
 * from the profile owned by pon0. A new session never reuses a ticket.
 */
static inline int uf_channel_begin(struct uf_channel *ch, struct uf_activation *a,
				   const struct uf_onu_serial *serial, unsigned long long epoch)
{
	struct uf_channel_sample s;
	int err;

	if (epoch <= ch->epoch)
		return -ESTALE;
	if (!serial->present || !ch->read || !ch->now || !ch->dequeue || !ch->prepare ||
	    (!!ch->submit == !!ch->automatic))
		return -ENODATA;
	err = uf_channel_retry(ch->ctx, ch->read, &s, ch->automatic ? &ch->startup : NULL);
	if (err)
		return err;
	if (s.alarms || !s.rx_crc || (ch->automatic && !s.auto_ready) ||
	    s.state != UF_STANDBY || s.id != UF_UNASSIGNED)
		return -ENOLINK;
	ch->startup.step = NULL;
	err = uf_activation_init(a, serial);
	if (err)
		return err;
	uf_activation_sync(a, 1);
	ch->epoch = epoch;
	ch->report = (struct uf_o5_report){0};
	uf_channel_clear_mib(ch);
	memset(&ch->assignments, 0, sizeof(ch->assignments));
	memset(&ch->path, 0, sizeof(ch->path));
	memset(&ch->key, 0, sizeof(ch->key));
	memset(&ch->oam, 0, sizeof(ch->oam));
	ch->revision = 0;
	ch->last_ticket = ch->expires = 0;
	ch->popup_fresh = 0;
	ch->expires_to2 = 0;
	ch->granted = UF_INITIAL;
	uf_channel_flag(&ch->operational, 0);
	uf_channel_flag(&ch->fault, 0);
	return 0;
}

/* G.984.3 9.2.3.9 and 9.2.4.2. Only after the validated directed
 * request has been dequeued. A queued reply does not imply acceptance. */
static inline int uf_registration_reply(struct uf_channel *ch, const struct uf_activation *a)
{
	struct uf_ploam_words reply = { { 0 } };
	struct uf_channel_sample s;
	unsigned char data[10] = {0};
	unsigned long long epoch = ch->epoch;
	unsigned int i, id = a->id;
	int err;

	if (!ch->operational || !epoch || ch->fault || a->phase != UF_OPERATION ||
	    !a->serial.present || id >= UF_SN_ALLOC)
		return -ENOLINK;
	if (!ch->registration.load || !ch->registration.queue)
		return -EOPNOTSUPP;
	err = ch->registration.load(ch->ctx, epoch, id, data);
	if (err != sizeof(data)) {
		err = err < 0 ? err : -EPROTO;
		goto done;
	}
	err = uf_channel_stable(ch->ctx, ch->read, &s);
	if (err)
		goto done;
	if (!uf_tx_allowed(ch, &s) || s.state != UF_OPERATION || s.id != id ||
	    ch->fault || !ch->operational || ch->epoch != epoch || a->id != id ||
	    a->phase != UF_OPERATION) {
		err = -ENOLINK;
		goto done;
	}
	reply.data[0] = (id << 8) | 2;
	for (i = 0; i < 5; i++)
		reply.data[i+1] = (data[2*i] << 8) | data[2*i+1];
	err = ch->registration.queue(ch->ctx, epoch, &reply, 3);
done:
#ifdef __KERNEL__
	memzero_explicit(data, sizeof(data));
	memzero_explicit(&reply, sizeof(reply));
#else
	memset(data, 0, sizeof(data));
	memset(&reply, 0, sizeof(reply));
#endif
	return err;
}

/* A refused request returns -EAGAIN, changes nothing and gets no reply,
 * so the OLT asks again or raises its own alarm. An uncertain key or
 * reply ends the epoch. */
static inline int uf_key_answer(struct uf_channel *ch, const struct uf_activation *a,
				const struct uf_key_request *req)
{
	struct uf_ploam_words part[UF_KEY_FRAGMENTS];
	unsigned char key[UF_KEY_SIZE];
	unsigned long long epoch = ch->epoch;
	struct uf_channel_sample s;
	unsigned int i;
	int err;

	err = uf_channel_stable(ch->ctx, ch->read, &s);
	if (err || !ch->operational || !uf_tx_allowed(ch, &s) || s.state != UF_OPERATION ||
	    s.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	if (req->type == UF_KEY_SWITCH) {
		if (!ch->key.staged || s.lom)
			return -EAGAIN;
		if (!ch->key.armed || req->frame != ch->key.frame) {
			/* The last key is already in use. Another switch would
			 * go back to the one before it. */
			if (ch->key.armed && !uf_key_ahead(ch->key.frame, s.frame))
				return -EAGAIN;
			if (!uf_key_ahead(req->frame, s.frame))
				return -EAGAIN;
			err = ch->keys.arm(ch->ctx, epoch, req->frame);
			if (err)
				return uf_channel_fail(ch, err);
			ch->key.frame = req->frame;
			ch->key.armed = 1;
		}
		err = ch->keys.send(ch->ctx, epoch, &req->ack, 1, 1);
		/* The switch stands. The next copy is acknowledged again. */
		return err && err != -ENOSPC ? uf_channel_fail(ch, err) : 0;
	}
	err = uf_channel_room(ch);
	if (err)
		return err;
	err = ch->keys.generate(ch->ctx, key);
	if (err) {
		uf_key_wipe(key, sizeof(key));
		return err;
	}
	/* Announce the key only once it is in the hardware. */
	ch->key.staged = ch->key.armed = 0;
	ch->key.index = (ch->key.index + 1) & 255;
	err = ch->keys.load(ch->ctx, epoch, key);
	for (i = 0; i < UF_KEY_FRAGMENTS; i++)
		uf_key_fragment(a->id, ch->key.index, i, key, &part[i]);
	uf_key_wipe(key, sizeof(key));
	if (!err)
		err = ch->keys.send(ch->ctx, epoch, part, UF_KEY_FRAGMENTS, UF_KEY_COPIES);
	uf_key_wipe(part, sizeof(part));
	/* The OLT got one half at most, so it asks again and gets a new key.
	 * No switch to this one is accepted. */
	if (err == -ENOSPC)
		return -EAGAIN;
	if (err)
		return uf_channel_fail(ch, err);
	ch->key.staged = 1;
	return 0;
}

/* Apply before acknowledging, so the OLT never encrypts a port that this
 * side still reads in the clear. A new state for the data port withdraws
 * the service, and the owner offers it again with the other decoder. */
static inline int uf_oam_answer(struct uf_channel *ch, const struct uf_activation *a,
				const struct uf_oam_request *req)
{
	struct uf_port_security *ports = &ch->oam.ports;
	unsigned long long epoch = ch->epoch;
	unsigned int retained = 0;
	struct uf_channel_sample s;
	int err;

	err = uf_channel_stable(ch->ctx, ch->read, &s);
	if (err || !ch->operational || !uf_tx_allowed(ch, &s) || s.state != UF_OPERATION ||
	    s.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	if (req->type == UF_BER_INTERVAL) {
		/* Copies of the current interval do not restart it. */
		if (req->interval != ch->oam.interval) {
			err = ch->oam_ops.watch(ch->ctx, epoch, req->interval);
			if (err)
				return uf_channel_fail(ch, err);
			/* G.984.3 9.2.4.8 numbers the REI messages sent by this
			 * ONU. Only a successful report advances the sequence. */
			ch->oam.interval = req->interval;
		}
	} else if (req->encrypted && !ch->keys.send) {
		/* No key engine. Never confirm what cannot be decrypted. */
		return -EOPNOTSUPP;
	} else if (!uf_port_stated(ports, req->port) ||
		   !!uf_port_encrypted(ports, req->port) != req->encrypted) {
		if (ch->assignments.configured && ch->assignments.omcc == req->port)
			err = ch->oam_ops.decrypt(ch->ctx, epoch, req->port, req->encrypted);
		if (err)
			return uf_channel_fail(ch, err);
		uf_port_state(ports, req->port, req->encrypted);
		if (ch->path.created && ch->path.gem == req->port) {
			/* Encrypted_Port-ID can be the first order after POPUP.
			 * Only the decoder changes. The OLT need not repeat OMCI
			 * for the retained GEM, Alloc-ID and bridge. */
			retained = ch->popup_revision && ch->popup_revision == ch->revision;
			err = uf_channel_revise(ch);
			if (!err)
				err = ch->map_path(ch->ctx, epoch, ch->revision, &ch->path);
			if (err)
				return uf_channel_fail(ch, err);
		}
	}
	err = ch->oam_ops.send(ch->ctx, epoch, &req->ack, 1, 1);
	/* The OLT sends three copies. One missing reply is harmless. */
	if (err && err != -ENOSPC)
		return uf_channel_fail(ch, err);
	if (retained)
		ch->popup_revision = ch->revision;
	return 0;
}

/* Results of a consumed message that changed nothing. An OLT sends each
 * activation message three times and broadcasts others that this state
 * has no use for, such as PON-ID every second. Those copies must not end
 * the session. Neither does an assignment before its request was seen: it
 * changes nothing, and the next copy may find the request. Only valid after
 * the FIFO head moved and without a channel fault. */
static inline int uf_channel_ignored(int err)
{
	return err == -ENOENT || err == -EOPNOTSUPP || err == -EAGAIN || err == -EINVAL;
}

static inline int uf_channel_rx(struct uf_channel *ch, struct uf_activation *a)
{
	struct uf_channel_sample s, after;
	struct uf_ploam_words words;
	struct uf_auto_sn sn;
	struct uf_change change = {0};
	struct uf_key_request key = {0};
	struct uf_oam_request oam = {0};
	struct uf_activation next;
	unsigned long long start, end;
	unsigned int i, head, check, was_operational, muted, retained;
	int err, parsed;

	if (!ch->epoch || !ch->read || !ch->dequeue || !ch->prepare || !ch->now || ch->fault)
		return -ENOLINK;
	was_operational = ch->operational;
	start = ch->now(ch->ctx);
	if (ch->expires && start >= ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	err = uf_channel_stable(ch->ctx, ch->read, &s);
	if (err)
		return err;
	if (s.alarms || !s.rx_crc || (ch->automatic && !s.auto_ready) ||
	    s.state != a->phase || s.id != a->id)
		return uf_channel_fail(ch, -ENOLINK);
	err = uf_word(ch->ctx, ch->read, UF_RX_HEAD, &head);
	if (err)
		return err;
	/* PLM_DEQ can still show the last high level. PLM_BUF_EMPTY
	 * determines availability. Reject any edge during the read.
	 */
	if (head & 0x20)
		return -ENODATA;
	for (i = 0; i < UF_PLOAM_WORDS; i++) {
		err = uf_word(ch->ctx, ch->read, UF_RX_DATA(i), &words.data[i]);
		if (err)
			return err;
		if (words.data[i] > 0xffff)
			return -EIO;
	}
	/* The native receive port requires seven reads before dequeue.
	 * The hardware CRC filter owns the last slot. It is never payload.
	 */
	if (ch->automatic) {
		err = uf_word(ch->ctx, ch->read, UF_RX_DATA(UF_PLOAM_WORDS), &check);
		if (err || check > 0xffff)
			return err ? err : -EIO;
	}
	err = uf_word(ch->ctx, ch->read, UF_RX_HEAD, &check);
	if (err || ((head ^ check) & 0x31))
		return err ? err : -EAGAIN;
	err = uf_channel_sample(ch->ctx, ch->read, &after);
	/* Nothing has been consumed. The caller can read it all again. */
	if (err == -EAGAIN)
		return err;
	if (err || after.alarms || !after.rx_crc || (ch->automatic && !after.auto_ready) ||
	    s.state != after.state || s.id != after.id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	/* Consume foreign and unsupported messages too, or the queue stalls.
	 * Do not commit a decoded transition after an uncertain dequeue.
	 */
	next = *a;
	parsed = uf_activation_rx(&next, &words, 1);
	/* A loss interrupt may have overtaken an old POPUP in the FIFO.
	 * Still honor a disable or deactivation while draining the backlog. */
	if (!parsed && ch->automatic && a->phase == UF_POPUP && !ch->popup_fresh &&
	    (next.phase == UF_RANGING || next.phase == UF_OPERATION))
		parsed = -EAGAIN;
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION)
		parsed = uf_o5_decode(a, &ch->assignments, &words, &change);
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION && ch->keys.send)
		parsed = uf_key_decode(a, &words, &key);
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION && ch->oam_ops.send)
		parsed = uf_oam_decode(a, &words, &oam);
	/* Never act on a matching but unsolicited assignment or ranging time. */
	if (!parsed && ((a->phase == UF_SERIAL && next.phase == UF_RANGING) ||
			(a->phase == UF_RANGING && next.phase == UF_OPERATION)) &&
	    ch->granted != a->phase)
		parsed = -EAGAIN;
	/* Both archived kernels acknowledge the six words with a low
	 * level followed by a rising edge. Never retry half a transaction.
	 */
	err = ch->dequeue(ch->ctx, ch->epoch, 0);
	if (!err)
		err = ch->dequeue(ch->ctx, ch->epoch, 1);
	if (err)
		return uf_channel_fail(ch, err);
	if (ch->automatic && a->phase == UF_OPERATION) {
		struct uf_o5_report *r = &ch->report;
		unsigned int type = words.data[0] & 255;

		if (!parsed && next.phase == UF_STANDBY && type == 5) {
			r->stopped = start;
			r->broadcast = (words.data[0] >> 8) == UF_UNASSIGNED;
			r->pending = !after.urgent_empty;
			/* G.984.3 Amd.2 9.2.3.5, G Suppl.84 table 8-1.
			 * Older OLTs leave octets 3-4 unspecified. Never retain
			 * unlisted values or use them to change the transition. */
			r->reason = words.data[1] <= 16 ? words.data[1] : 17;
		} else if ((words.data[0] >> 8) == a->id) {
			if (!parsed && change.type == UF_CONFIG_PORT && change.enable) {
				if (!r->configs)
					r->first_config = start;
				uf_o5_count(&r->configs);
			} else if (!parsed && change.type == UF_ASSIGN_ALLOC) {
				uf_o5_count(&r->allocs);
			} else if (type == UF_ENCRYPTED_PORT) {
				uf_o5_count(parsed ? &r->ignored_modes : &r->modes);
			} else if (type == 9) {
				uf_o5_count(&r->asked);
			} else if (parsed == -EOPNOTSUPP) {
				uf_o5_count(&r->others);
			}
		}
	}
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION && (words.data[0] & 255) == 9) {
		if ((words.data[0] >> 8) != a->id || a->id >= UF_SN_ALLOC)
			return -ENOENT;
		if (!ch->registration.load || !ch->registration.queue)
			return -EOPNOTSUPP;
		if (!uf_tx_allowed(ch, &s) || !uf_tx_allowed(ch, &after))
			return uf_channel_fail(ch, -ENOLINK);
		err = uf_registration_reply(ch, a);
		/* queue() takes all three replies or none. */
		if (err == -ENOSPC)
			return -EAGAIN;
		/* Without a password there is no answer. The OLT decides. */
		if (err == -ENOKEY)
			return -EOPNOTSUPP;
		if (err)
			return uf_channel_fail(ch, err);
		if (ch->automatic)
			uf_o5_count(&ch->report.answered);
		parsed = 0;
	}
	if (!parsed && key.type) {
		parsed = uf_key_answer(ch, a, &key);
		if (ch->fault)
			return parsed;
	}
	if (!parsed && oam.type) {
		parsed = uf_oam_answer(ch, a, &oam);
		if (ch->fault)
			return parsed;
	}
	if (!parsed && change.type) {
		if (!ch->configure || !uf_tx_allowed(ch, &s) || !uf_tx_allowed(ch, &after))
			return uf_channel_fail(ch, -ENOLINK);
		/* A withdrawal must take effect at once. If its reply does not
		 * fit, configure() returns -ENOSPC with everything closed, and
		 * the next copy is acknowledged. A new management port in
		 * place of a live one ends the session without room. */
		retained = change.changed && !change.enable && change.type == UF_ASSIGN_ALLOC &&
			   ch->popup_revision && ch->popup_revision == ch->revision &&
			   change.id != ch->path.alloc &&
			   uf_path_ready(&ch->assignments, a->id, &ch->path);
		if (!change.changed || (change.enable && (change.type != UF_CONFIG_PORT ||
							  !ch->assignments.configured))) {
			err = uf_channel_room(ch);
			if (err)
				return err;
		}
		if (change.changed) {
			err = uf_channel_revise(ch);
			if (err)
				return err;
		}
		err = ch->configure(ch->ctx, ch->epoch, &change);
		muted = err == -ENOSPC && change.changed && !change.enable;
		if (err && !muted)
			return uf_channel_fail(ch, err);
		err = 0;
		uf_o5_commit(&ch->assignments, &change);
		if (change.changed && (change.type == UF_CONFIG_PORT ||
		    (!change.enable && ch->path.assigned && ch->path.alloc == change.id))) {
			uf_channel_clear_mib(ch);
			memset(&ch->path, 0, sizeof(ch->path));
		}
		if (change.changed) {
			struct uf_path bound = ch->path;

			if (ch->profile.tconts) {
				uf_links_bind(&ch->profile, &ch->assignments, a->id, &ch->links);
				memcpy(&ch->draft, &ch->bridge, sizeof(ch->draft));
				uf_links_resolve(&ch->profile, &ch->links, ch->tcont, &ch->path,
						 &ch->draft, &bound);
			} else {
				uf_path_bind(&ch->assignments, &bound);
			}
			if (bound.created && memcmp(&bound, &ch->path, sizeof(bound)))
				err = ch->map_path ? ch->map_path(ch->ctx, ch->epoch, ch->revision, &bound) :
						     -ENOLINK;
			if (err)
				return uf_channel_fail(ch, err);
			/* Still retire the old revision before acknowledging a
			 * withdrawal. Only the unchanged, ready POPUP service may
			 * resume while waiting for the first new OMCC frame. */
			if (retained && uf_path_equal(&bound, &ch->path) &&
			    uf_path_ready(&ch->assignments, a->id, &bound))
				ch->popup_revision = ch->revision;
			ch->path = bound;
		}
	}
	if (!parsed && a->phase == UF_STANDBY && next.phase == UF_SERIAL) {
		/* Start the same TO1 before touching the automatic slot. Include
		 * time spent sampling and acknowledging the overhead message. */
		if (ch->expires || !next.remaining_us ||
		    start > ~0ULL - (unsigned long long)next.remaining_us * 1000)
			return uf_channel_fail(ch, -ETIMEDOUT);
		ch->expires = start + (unsigned long long)next.remaining_us * 1000;
		ch->expires_to2 = 0;
		end = ch->now(ch->ctx);
		if (end < start || end >= ch->expires)
			return uf_channel_fail(ch, -ETIMEDOUT);
		err = uf_rtl_auto_sn(&next, &sn);
		if (!err)
			err = ch->prepare(ch->ctx, ch->epoch, &sn);
	}
	if (err)
		return uf_channel_fail(ch, err);
	end = ch->now(ch->ctx);
	if (end < start || (ch->expires && end >= ch->expires))
		return uf_channel_fail(ch, -ETIMEDOUT);
	if (parsed)
		return parsed;
	/* POPUP broadcast replaces the still-live TO2 with a fresh TO1.
	 * A directed POPUP keeps its deadline through the hardware commit. */
	if (a->phase == UF_POPUP && (next.phase == UF_RANGING || next.phase == UF_OPERATION)) {
		if (!ch->expires)
			return uf_channel_fail(ch, -ETIMEDOUT);
		if (next.phase == UF_RANGING) {
			if (start > ~0ULL - (unsigned long long)UF_TO1_US * 1000)
				return uf_channel_fail(ch, -ETIMEDOUT);
			ch->expires = start + (unsigned long long)UF_TO1_US * 1000;
			ch->expires_to2 = 0;
		}
	}
	if (next.remaining_us && !ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	if (!next.remaining_us && !(ch->automatic && (a->phase == UF_RANGING || a->phase == UF_POPUP) &&
				    next.phase == UF_OPERATION))
		ch->expires = 0;
	if (next.phase != a->phase)
		ch->granted = UF_INITIAL;
	if (next.phase != UF_OPERATION && a->phase == UF_OPERATION) {
		uf_channel_flag(&ch->operational, 0);
		uf_channel_clear_mib(ch);
		memset(&ch->assignments, 0, sizeof(ch->assignments));
		memset(&ch->path, 0, sizeof(ch->path));
		memset(&ch->key, 0, sizeof(ch->key));
		memset(&ch->oam, 0, sizeof(ch->oam));
		if (uf_channel_revise(ch))
			return -EOVERFLOW;
	}
	/* Only commit_phase() publishes automatic O5 entry. A revision
	 * pauses an existing O5 session until the update succeeds. The
	 * new revision still invalidates the old service generation.
	 */
	*a = next;
	uf_channel_flag(&ch->operational, next.phase == UF_OPERATION &&
			(!ch->automatic || was_operational));
	return 0;
}

static inline int uf_channel_grant(struct uf_channel *ch, struct uf_activation *a,
				   const struct uf_grant_window *event, unsigned int random_delay)
{
	const struct uf_grant_window snapshot = *event;
	const struct uf_grant_window *window = &snapshot;
	struct uf_channel_sample s;
	struct uf_activation next;
	struct uf_ploam_words words;
	struct uf_response r;
	unsigned long long now, end;
	unsigned int last;
	int err;

	if (ch->automatic || !ch->epoch || !ch->read || !ch->now || !ch->submit || ch->fault)
		return -ENOLINK;
	if (window->epoch != ch->epoch || window->ticket <= ch->last_ticket ||
	    (ch->last_ticket && window->frame == ch->last_frame))
		return -ESTALE;
	if (window->frame > UF_FRAME_MASK || window->deadline <= window->opened ||
	    window->deadline - window->opened > UF_FRAME_NS)
		return -EINVAL;
	if (a->phase != UF_SERIAL && a->phase != UF_RANGING)
		return -EAGAIN;
	now = ch->now(ch->ctx);
	if (!ch->expires || now >= ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	if (now < window->opened || now >= window->deadline)
		return -ETIMEDOUT;
	next = *a;
	err = uf_activation_grant(&next, window->bytes, sizeof(window->bytes), random_delay, &r);
	if (err)
		return err;
	err = uf_rtl_sn_pack(&r, &words);
	if (err)
		return err;
	err = uf_channel_sample(ch->ctx, ch->read, &s);
	if (err)
		return err;
	if (!s.tx_ready || s.us_fec || s.frame != window->frame || s.state != a->phase ||
	    s.id != a->id || !a->remaining_us)
		return -ENOLINK;
	err = uf_word(ch->ctx, ch->read, UF_SUPERFRAME, &last);
	if (err || (last & UF_FRAME_MASK) != window->frame)
		return err ? err : -ESTALE;
	end = ch->now(ch->ctx);
	if (end >= ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	if (end < now || end >= window->deadline ||
	    end - window->opened >= (unsigned long long)a->remaining_us * 1000)
		return -ETIMEDOUT;
	/* The controller might have accepted a request even if the completion
	 * was lost. Never retry it, never advance the protocol on failure.
	 */
	ch->last_ticket = window->ticket;
	ch->last_frame = window->frame;
	err = ch->submit(ch->ctx, window, &words, r.start, r.delay);
	if (err)
		return uf_channel_fail(ch, err);
	ch->granted = a->phase;
	*a = next;
	return 0;
}
#endif
