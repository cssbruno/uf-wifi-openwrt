/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL9607C_CHANNEL_H
#define UF_RTL9607C_CHANNEL_H

#include "rtl9607c_gpon.h"
#include "rtl9607c_ploam.h"
#include "rtl9607c_service.h"
#include "rtl9607c_mib.h"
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
#define UF_DS_LOSS      0x0bU /* LOS, LOF, LOM */
#define UF_FRAME_NS     125000U

struct uf_channel_sample {
	unsigned int frame, state, id, alarms, fec, rx_crc, tx_ready, auto_ready;
	unsigned int us_fec, normal_empty, urgent_empty, suppression;
};

/* Do not poll a lane that has not left reset. Read the sequence in both
 * directions to reject changes during a snapshot. Hardware overwrites
 * and laser overrides are vetoes, not controls exposed to callers.
 */
static inline int uf_channel_sample(void *ctx, uf_read_fn read, struct uf_channel_sample *out)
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

	err = uf_startup_read(ctx, read, &s);
	if (err)
		return err;
	if (s.mode != UF_MODE_GPON || !s.rst_done || s.soft_rst)
		return -ENOLINK;
	for (i = 0; i < count; i++) {
		err = uf_word(ctx, read, fields[i].reg, &v[i]);
		if (err)
			return err;
		if (i == clk && (v[i] & 1))
			return -ENOLINK;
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
		.alarms = v[ds] & UF_DS_LOSS, .fec = !!(v[ds] & 4),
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
	return 0;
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
	int (*map_path)(void *ctx, unsigned long long epoch, unsigned int revision,
			const struct uf_path *next);
	struct uf_assignments assignments;
	struct uf_path path;
	struct uf_mib mib;
	struct uf_mib_profile profile;
	struct uf_omci_retry retry[3]; /* two baseline priorities and one extended */
	unsigned char extended_request[UF_OMCI_MAX];
	unsigned int extended_len;
	struct uf_registration_ops registration;
	unsigned int tcont, revision;
	unsigned int path_format; /* Device identifier of the last committed OMCI change. */
	unsigned long long epoch, last_ticket, expires;
	unsigned int last_frame;
	enum uf_onu_phase granted;
	unsigned int automatic;
	int fault, operational;
};

static inline void uf_channel_clear_mib(struct uf_channel *ch)
{
	memset(ch->retry, 0, sizeof(ch->retry));
	memset(ch->extended_request, 0, sizeof(ch->extended_request));
	ch->extended_len = 0;
	ch->path_format = 0;
	memset(&ch->mib, 0, sizeof(ch->mib));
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
#ifdef __KERNEL__
	WRITE_ONCE(ch->revision, ch->revision + 1);
#else
	ch->revision++;
#endif
	return 0;
}

/* Both wire formats pass normalized, checked attributes here. */
static inline int uf_channel_omci(struct uf_channel *ch, const struct uf_activation *a,
				  unsigned long long epoch, unsigned int revision,
				  unsigned int omcc, const unsigned char *m, size_t len)
{
	struct uf_channel_sample sample;
	struct uf_path next = ch->path;
	int err;

	if (!ch->epoch || ch->fault || !ch->operational || !ch->map_path ||
	    !ch->assignments.configured || a->phase != UF_OPERATION)
		return -ENOLINK;
	if (epoch != ch->epoch || revision != ch->revision || omcc != ch->assignments.omcc)
		return -ESTALE;
	if (m && len == 40 && m[3] == 10 && m[2] == 0x48 &&
	    (uf_be16(m + 4) == 5 || uf_be16(m + 4) == 256 ||
	     uf_be16(m + 4) == 257 || uf_be16(m + 4) == 263))
		err = uf_equipment_set(&ch->profile, m, &next);
	else
		err = uf_path_request(&ch->assignments, a->id, ch->tcont, m, len, &next);
	if (err)
		return err;
	err = uf_channel_sample(ch->ctx, ch->read, &sample);
	if (err || !uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	if (!memcmp(&next, &ch->path, sizeof(next)))
		return 0;
	err = uf_channel_revise(ch);
	if (err)
		return err;
	err = ch->map_path(ch->ctx, ch->epoch, ch->revision, &next);
	if (err)
		return uf_channel_fail(ch, err);
	ch->path = next;
	ch->path_format = 0;
	uf_channel_flag(&ch->operational, 1);
	return 0;
}

/* G.988 A.1 and B.2. Stop-and-wait is independent for each priority.
 * RTNL serializes both with PLOAM changes. A retransmission gets the
 * original result even if another transaction has since changed the ME.
 * Never execute a different command with a still outstanding TCI.
 */
static inline int uf_channel_dispatch(struct uf_channel *ch, const struct uf_activation *a,
				   unsigned long long epoch, unsigned int revision,
				   unsigned int omcc, const unsigned char *wire, size_t len,
				   struct uf_omci_frame *reply)
{
	struct uf_channel_sample sample;
	struct uf_omci_retry *last;
	unsigned char m[40] = { 0 }, baseline[48] = { 0 };
	struct uf_omci_frame response = { 0 };
	unsigned char *r = baseline;
	unsigned int body = 0, entity;
	int ext, err;

	if (!wire || len < 4 || len > UF_OMCI_MAX)
		return -EMSGSIZE;
	ext = wire[3] == 11;
	if (ext) {
		if (!ch->profile.extended)
			return -EOPNOTSUPP;
		err = uf_omci_extended_check(wire, len);
		if (err)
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
	if (err)
		return err;
	err = uf_check_assignment(ch->ctx, ch->read, a->id);
	if (err)
		return uf_channel_fail(ch, err);
	last = &ch->retry[ext ? 2 : m[0] >> 7];
	if (last->valid && uf_be16(last->request) == uf_be16(m)) {
		if (ext ? ch->extended_len != len || memcmp(ch->extended_request, wire, len) :
		    memcmp(last->request, m, sizeof(last->request)))
			return -EPROTO;
	} else {
		unsigned char *content = ext ? response.bytes + 10 : r + 8;

		memcpy(r, m, 8);
		r[2] = (m[2] & 0x1f) | 0x20;

		if (m[2] == 0x49)
			body = uf_mib_get(&ch->profile, &a->serial, ch->tcont, &ch->path,
					  ch->mib.sync, m, content, ext);
		else if (m[2] >= 0x4d && m[2] <= 0x4f && (entity != 2 || uf_be16(m + 6)))
			return -EOPNOTSUPP;
		else if (m[2] == 0x4d || m[2] == 0x4e)
			body = uf_mib_upload(&ch->mib, &ch->profile, &a->serial, ch->tcont,
					     &ch->path, ch->now(ch->ctx), m, content, ext);
		else if (ext && !uf_mib_mask(&ch->profile, entity))
			r[8] = 4;
		else if (ext && m[2] == 0x48 && !uf_mib_instance(entity, ch->tcont, &ch->path,
								 uf_be16(m + 6)))
			r[8] = 5;
		else if (ext && m[2] == 0x48 && entity == 7)
			r[8] = 2;
		else if (ext && m[2] == 0x48 &&
			 (uf_be16(m + 8) & ~uf_mib_mask(&ch->profile, entity))) {
			/* Unknown sizes preclude decoding the following fields.
			 * Keep the transaction atomic and report both masks. */
			unsigned int supported = uf_mib_mask(&ch->profile, entity);
			unsigned int mask = uf_be16(m + 8);

			r[8] = 9;
			uf_put16(r + 9, mask & ~supported);
			uf_put16(r + 11, mask & supported);
		} else if (m[2] == 0x48 && entity == 2)
			uf_mib_set_sync(&ch->mib, m, r);
		else if (ext && ((m[2] == 0x44 || m[2] == 0x46) &&
				  entity != 268 && entity != 266 && entity != 272))
			r[8] = 2;
		else
			err = uf_channel_omci(ch, a, epoch, revision, omcc, m, 40);
		/* A failed hardware commit must never become a negative
		 * acknowledgement on a channel whose state is unknown.
		 */
		if (ch->fault)
			return err;
		if (err == -EEXIST)
			r[8] = uf_mib_instance(entity, ch->tcont, &ch->path, uf_be16(m + 6)) ? 7 : 1;
		else if (err == -EBUSY)
			r[8] = 6;
		else if (err == -ENOENT && m[2] != 0x44)
			r[8] = 5;
		else if (err == -EINVAL || err == -EACCES || err == -ENOENT ||
			 (err == -EOPNOTSUPP && (m[2] == 0x44 || m[2] == 0x48))) {
			r[8] = 3;
			if (m[2] == 0x44 && entity == 268)
				r[9] = err == -ENOENT ? 0x40 : err == -EINVAL ? 0x80 : 0x20;
			else if (m[2] == 0x44 && entity == 272)
				r[9] = 0x80;
			else if (m[2] == 0x44 && entity == 266)
				r[9] = (!ch->path.created || uf_be16(m + 8) != ch->path.ctp) ? 0x80 :
					err == -ENOENT ? 0x02 : m[10] != 1 ? 0x40 :
					!uf_be16(m + 11) ? 0x20 : uf_be16(m + 13) ? 0x10 : 0;
		} else if (err) {
			return err;
		} else if (m[2] == 0x4f) {
			/* Keep the other priority's transaction tombstone. A late
			 * retry of Create must not resurrect a retired service.
			 */
			memset(&ch->mib, 0, sizeof(ch->mib));
		} else if (ch->revision != revision) {
			if (ch->path.created)
				ch->path_format = ext ? 11 : 10;
			ch->mib.sync = uf_mib_increment(ch->mib.sync);
		}
		memcpy(last->request, m, sizeof(last->request));
		if (ext) {
			unsigned int crc;

			if (m[2] != 0x49 && m[2] != 0x4d && m[2] != 0x4e) {
				/* G.988 A.2.2 and A.2.6 omit the masks on success. */
				body = 1;
				if (m[2] == 0x44 && r[8] == 3)
					body += 2;
				if (m[2] == 0x48 && r[8] == 9)
					body += 4;
				memcpy(content, r + 8, body);
			}
			memcpy(response.bytes, r, 8);
			response.bytes[3] = 11;
			uf_put16(response.bytes + 8, body);
			crc = uf_omci_crc_n(response.bytes, 10 + body);
			uf_put16(content + body, crc >> 16);
			uf_put16(content + body + 2, crc);
			response.len = 14 + body;
			memcpy(ch->extended_request, wire, len);
			ch->extended_len = len;
		} else {
			uf_omci_finish(r);
			memcpy(response.bytes, r, UF_OMCI_SIZE);
			response.len = UF_OMCI_SIZE;
		}
		last->reply = response;
		last->valid = 1;
	}
	err = uf_channel_sample(ch->ctx, ch->read, &sample);
	if (err || !uf_tx_allowed(ch, &sample) || sample.state != UF_OPERATION || sample.id != a->id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	err = uf_check_assignment(ch->ctx, ch->read, a->id);
	if (err)
		return uf_channel_fail(ch, err);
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
	err = uf_channel_dispatch(ch, a, epoch, revision, omcc, wire, len, reply);
	if (err)
		memset(reply, 0, sizeof(*reply));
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
	err = uf_channel_sample(ch->ctx, ch->read, &s);
	if (err)
		return err;
	if (s.alarms || !s.rx_crc || (ch->automatic && !s.auto_ready) ||
	    s.state != UF_STANDBY || s.id != UF_UNASSIGNED)
		return -ENOLINK;
	err = uf_activation_init(a, serial);
	if (err)
		return err;
	uf_activation_sync(a, 1);
	ch->epoch = epoch;
	uf_channel_clear_mib(ch);
	memset(&ch->assignments, 0, sizeof(ch->assignments));
	memset(&ch->path, 0, sizeof(ch->path));
	ch->revision = 0;
	ch->last_ticket = ch->expires = 0;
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
		err = err < 0 ? err : -ENOKEY;
		goto done;
	}
	err = uf_channel_sample(ch->ctx, ch->read, &s);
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

static inline int uf_channel_rx(struct uf_channel *ch, struct uf_activation *a)
{
	struct uf_channel_sample s, after;
	struct uf_ploam_words words;
	struct uf_auto_sn sn;
	struct uf_change change = {0};
	struct uf_activation next;
	unsigned long long start, end;
	unsigned int i, head, check, was_operational;
	int err, parsed;

	if (!ch->epoch || !ch->read || !ch->dequeue || !ch->prepare || !ch->now || ch->fault)
		return -ENOLINK;
	was_operational = ch->operational;
	start = ch->now(ch->ctx);
	if (ch->expires && start >= ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	err = uf_channel_sample(ch->ctx, ch->read, &s);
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
	if (err || after.alarms || !after.rx_crc || (ch->automatic && !after.auto_ready) ||
	    s.state != after.state || s.id != after.id)
		return uf_channel_fail(ch, err ? err : -ENOLINK);
	/* Consume foreign and unsupported messages too, or the queue stalls.
	 * Do not commit a decoded transition after an uncertain dequeue.
	 */
	next = *a;
	parsed = uf_activation_rx(&next, &words, 1);
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION)
		parsed = uf_o5_decode(a, &ch->assignments, &words, &change);
	/* Never accept a matching but unsolicited assignment or ranging time. */
	if (!parsed && ((a->phase == UF_SERIAL && next.phase == UF_RANGING) ||
			(a->phase == UF_RANGING && next.phase == UF_OPERATION)) &&
	    ch->granted != a->phase)
		parsed = -EPROTO;
	/* Both archived kernels acknowledge the six words with a low
	 * level followed by a rising edge. Never retry half a transaction.
	 */
	err = ch->dequeue(ch->ctx, ch->epoch, 0);
	if (!err)
		err = ch->dequeue(ch->ctx, ch->epoch, 1);
	if (err)
		return uf_channel_fail(ch, err);
	if (parsed == -EOPNOTSUPP && a->phase == UF_OPERATION && (words.data[0] & 255) == 9) {
		if ((words.data[0] >> 8) != a->id || a->id >= UF_SN_ALLOC)
			return -ENOENT;
		if (!ch->registration.load || !ch->registration.queue)
			return -EOPNOTSUPP;
		if (!uf_tx_allowed(ch, &s) || !uf_tx_allowed(ch, &after))
			return uf_channel_fail(ch, -ENOLINK);
		err = uf_registration_reply(ch, a);
		if (err)
			return uf_channel_fail(ch, err);
		parsed = 0;
	}
	if (!parsed && change.type) {
		if (!ch->configure || !uf_tx_allowed(ch, &s) || !uf_tx_allowed(ch, &after))
			return uf_channel_fail(ch, -ENOLINK);
		if (change.changed) {
			err = uf_channel_revise(ch);
			if (err)
				return err;
		}
		err = ch->configure(ch->ctx, ch->epoch, &change);
		if (err)
			return uf_channel_fail(ch, err);
		uf_o5_commit(&ch->assignments, &change);
		if (change.changed && (change.type == UF_CONFIG_PORT ||
		    (!change.enable && ch->path.assigned && ch->path.alloc == change.id))) {
			uf_channel_clear_mib(ch);
			memset(&ch->path, 0, sizeof(ch->path));
		}
	}
	if (!parsed && a->phase == UF_STANDBY && next.phase == UF_SERIAL) {
		/* Start the same TO1 before touching the automatic slot. Include
		 * time spent sampling and acknowledging the overhead message. */
		if (ch->expires || !next.remaining_us ||
		    start > ~0ULL - (unsigned long long)next.remaining_us * 1000)
			return uf_channel_fail(ch, -ETIMEDOUT);
		ch->expires = start + (unsigned long long)next.remaining_us * 1000;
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
	/* Automatic ranging proposes O5. Only the hardware commit can
	 * end TO1. An explicit-grant owner finishes in this parser. */
	if (next.remaining_us && !ch->expires)
		return uf_channel_fail(ch, -ETIMEDOUT);
	if (!next.remaining_us && !(ch->automatic && a->phase == UF_RANGING &&
				    next.phase == UF_OPERATION))
		ch->expires = 0;
	if (next.phase != a->phase)
		ch->granted = UF_INITIAL;
	if (next.phase != UF_OPERATION && a->phase == UF_OPERATION) {
		uf_channel_flag(&ch->operational, 0);
		uf_channel_clear_mib(ch);
		memset(&ch->assignments, 0, sizeof(ch->assignments));
		memset(&ch->path, 0, sizeof(ch->path));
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
