/* SPDX-License-Identifier: GPL-2.0-only */
/* SPDX-FileCopyrightText: 2026 Andre Ziviani */
#ifndef UF_RTL9607C_KEYS_H
#define UF_RTL9607C_KEYS_H

#include "rtl9607c_gpon.h"
#include "rtl9607c_ploam.h"

#ifdef __KERNEL__
#include <linux/delay.h>
#endif

/* Downstream AES key exchange, G.984.3 (01/2014) 9.2.3.13, 9.2.3.19,
 * 9.2.4.5 and 12. The fragment order, the discarded switch time and the
 * key engine sequence are adapted from odi-oss, an open RTL9602C driver
 * (GPL-2.0-or-later, commit 10074dc7). check_init.py finds the same
 * register sequence in the archived RTL9607C kernels.
 */
#define UF_REQUEST_KEY      13U
#define UF_KEY_SWITCH       19U
#define UF_KEY_SIZE         16U
#define UF_KEY_FRAGMENTS    2U
#define UF_KEY_COPIES       3U

#define UF_AES_SWITCH       0x703010
#define UF_AES_SWITCH_TIME  0x703014
#define UF_AES_WORD_IND     0x703020
#define UF_AES_WORD_DATA    0x703024
#define UF_AES_REQUEST      0x8000U /* Both indirect registers. */
#define UF_AES_DONE         0x4000U /* WORD_IND only. */
#define UF_AES_POLLS        1000U

typedef int (*uf_write_fn)(void *ctx, unsigned int reg, unsigned int val);

struct uf_key_request {
	unsigned int type, frame;
	struct uf_ploam_words ack;
};

/* `staged` means the inactive slot holds a key announced in this epoch.
 * The key itself is never kept here. */
struct uf_key_state {
	unsigned int index, staged, armed, frame;
};

/* Optional, all or none. The owner has qualified the key engine and the
 * upstream queue. Every callback revalidates the epoch and never retains
 * a pointer. generate() returns -EAGAIN until the key is unpredictable.
 * send() queues the messages in order, `copies` times over. */
struct uf_key_ops {
	int (*generate)(void *ctx, unsigned char key[UF_KEY_SIZE]);
	int (*load)(void *ctx, unsigned long long epoch, const unsigned char key[UF_KEY_SIZE]);
	int (*arm)(void *ctx, unsigned long long epoch, unsigned int frame);
	int (*send)(void *ctx, unsigned long long epoch, const struct uf_ploam_words *msg,
		    unsigned int count, unsigned int copies);
};

static inline void uf_key_wipe(void *secret, size_t len)
{
#ifdef __KERNEL__
	memzero_explicit(secret, len);
#else
	memset(secret, 0, len);
#endif
}

/* The receiver has checked the FIFO and CRC. Request_Key is directed.
 * Key_Switching_Time can also be broadcast, and each copy of it gets its
 * own acknowledgment. */
static inline int uf_key_decode(const struct uf_activation *a, const struct uf_ploam_words *words,
				struct uf_key_request *out)
{
	unsigned char m[12];
	int err;

	*out = (struct uf_key_request){0};
	err = uf_rtl_unpack(words, 1, m);
	if (err)
		return err;
	if (m[1] != UF_REQUEST_KEY && m[1] != UF_KEY_SWITCH)
		return -EOPNOTSUPP;
	if (a->phase != UF_OPERATION || a->id >= UF_SN_ALLOC || !a->serial.present)
		return -EAGAIN;
	if (m[0] != a->id && (m[1] != UF_KEY_SWITCH || m[0] != UF_UNASSIGNED))
		return -ENOENT;
	out->type = m[1];
	if (m[1] == UF_KEY_SWITCH) {
		out->frame = ((m[2] & 0x3fU) << 24) | (m[3] << 16) | (m[4] << 8) | m[5];
		uf_ploam_ack(m, a->id, &out->ack);
	}
	return 0;
}

static inline void uf_key_fragment(unsigned int id, unsigned int index, unsigned int part,
				   const unsigned char key[UF_KEY_SIZE], struct uf_ploam_words *out)
{
	unsigned int i;

	out->data[0] = (id << 8) | 5;
	out->data[1] = ((index & 255) << 8) | part;
	for (i = 0; i < 4; i++)
		out->data[i+2] = (key[8*part + 2*i] << 8) | key[8*part + 2*i + 1];
}

/* Frames until the switch, or zero if the counter has reached it. The MAC
 * compares for equality, so a missed time would come back in 37 hours. */
static inline unsigned int uf_key_ahead(unsigned int frame, unsigned int now)
{
	unsigned int ahead = (frame - now) & UF_FRAME_MASK;

	return ahead > UF_FRAME_MASK / 2 ? 0 : ahead;
}

/* Load the inactive slot. A new key discards the switch time given for
 * the previous one (12.4), also one left by an earlier epoch. Move that
 * time into the past before the first key word. */
static inline int uf_key_engine_load(void *ctx, uf_read_fn read, uf_write_fn write,
				     const unsigned char key[UF_KEY_SIZE])
{
	unsigned int i, polls, v;
	int err;

	err = uf_word(ctx, read, UF_SUPERFRAME, &v);
	if (!err)
		err = write(ctx, UF_AES_SWITCH_TIME, (v - 1) & UF_FRAME_MASK);
	/* A clear bit 14 selects the slot that is not in use. */
	if (!err)
		err = write(ctx, UF_AES_SWITCH, 0);
	if (!err)
		err = write(ctx, UF_AES_SWITCH, UF_AES_REQUEST);
	for (i = 0; !err && i < UF_KEY_SIZE / 2; i++) {
		err = write(ctx, UF_AES_WORD_DATA, (key[2*i] << 8) | key[2*i+1]);
		if (!err)
			err = write(ctx, UF_AES_WORD_IND, i);
		if (!err)
			err = write(ctx, UF_AES_WORD_IND, UF_AES_REQUEST | i);
		for (polls = 0; !err; polls++) {
			err = uf_word(ctx, read, UF_AES_WORD_IND, &v);
			if (err || (v & UF_AES_DONE))
				break;
			if (polls == UF_AES_POLLS)
				err = -ETIMEDOUT;
#ifdef __KERNEL__
			udelay(1);
#endif
		}
	}
	return err;
}

/* Read the counter after the write. A time that passed in between would
 * leave this side on the old key while the OLT uses the new one. */
static inline int uf_key_engine_arm(void *ctx, uf_read_fn read, uf_write_fn write,
				    unsigned int frame)
{
	unsigned int v;
	int err;

	if (frame > UF_FRAME_MASK)
		return -EINVAL;
	err = write(ctx, UF_AES_SWITCH_TIME, frame);
	if (!err)
		err = uf_word(ctx, read, UF_AES_SWITCH_TIME, &v);
	if (!err && (v & UF_FRAME_MASK) != frame)
		err = -EIO;
	if (!err)
		err = uf_word(ctx, read, UF_SUPERFRAME, &v);
	if (!err && !uf_key_ahead(frame, v & UF_FRAME_MASK))
		err = -ETIMEDOUT;
	return err;
}
#endif
