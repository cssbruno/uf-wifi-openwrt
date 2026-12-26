// SPDX-License-Identifier: GPL-2.0-only
/* Same protocol object as the native driver. Synthetic 1.24416 Gbit/s grants. */
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "onu_activation.h"
#include "rtl9607c_ploam.h"

static const struct uf_onu_serial sn = { { 'L','a','b','S',1,0xab,0,255 }, 1 };
static const unsigned char setup[] = {
	255, 1, 32, 8, 8, 0xaa, 0xb6, 0xab, 0x31, 0x20, 0, 7, 0x40
};
static const unsigned char assign[] = {
	255, 3, 42, 'L','a','b','S',1,0xab,0,255,0,0x4b
};
static const unsigned char eqd[] = { 42,4,0,0,1,0x23,0x45,0,0,0,0,0,0x9e };
static const unsigned char request[] = { 15,0xe4,0,0,32,0,44,0x7b };
static const unsigned char ranging[] = { 2,0xa4,0,0,64,0,76,0xaf };

static int receive(struct uf_activation *a, unsigned char *m)
{
	m[12] = uf_crc8(m, 12);
	return uf_activation_ploam(a, m, 13);
}

static void enter(struct uf_activation *a, enum uf_onu_phase phase)
{
	assert(!uf_activation_init(a, &sn));
	if (phase >= UF_STANDBY)
		uf_activation_sync(a, 1);
	if (phase >= UF_SERIAL)
		assert(!uf_activation_ploam(a, setup, 13));
	if (phase >= UF_RANGING)
		assert(!uf_activation_ploam(a, assign, 13));
	if (phase >= UF_OPERATION)
		assert(!uf_activation_ploam(a, eqd, 13));
	if (phase >= UF_POPUP)
		uf_activation_sync(a, 0);
	assert(a->phase == phase);
}

static void test_frames(void)
{
	static const unsigned char reply[] = {
		255,1,'L','a','b','S',1,0xab,0,255,14,0x96,0x89
	};
	static const unsigned char ranged[] = {
		42,1,'L','a','b','S',1,0xab,0,255,0,6,0x2c
	};
	struct uf_activation a;
	struct uf_response r;
	unsigned char m[13] = { 255,20,14,16 };
	struct uf_onu_serial empty = { 0 };
	unsigned int i;

	assert(uf_crc8((const unsigned char *)"123456789", 9) == 0xf4);
	assert(uf_activation_test(&empty) == -ENODATA);
	assert(!uf_activation_test(&sn));
	assert(uf_activation_init(&a, &empty) == -ENODATA);
	uf_activation_sync(&a, 1);
	assert(a.phase == UF_INITIAL);
	assert(uf_activation_ploam(&a, setup, 13) == -ENODATA);
	enter(&a, UF_STANDBY);
	assert(uf_activation_ploam(&a, assign, 13) == -EAGAIN);
	assert(!uf_activation_ploam(&a, setup, 13));
	assert(!memcmp(a.overhead, setup + 2, 7) && a.power == 2 && a.pre_delay == 7);
	assert(!receive(&a, m) && a.extended && a.preamble_before == 14 && a.preamble_after == 16);
	/* The first SN request of the same pass has no order. A later one has. */
	a.requested = a.fresh = 1;
	assert(!receive(&a, m));
	a.fresh = 0;
	assert(receive(&a, m) == -EAGAIN && a.extended);
	a.requested = 0;
	assert(!uf_activation_grant(&a, request, 8, 233, &r));
	assert(!memcmp(r.ploam, reply, 13) && r.start == 32 && r.delay == 240);
	m[2]++;
	assert(receive(&a, m) == -EAGAIN && a.preamble_before == 14);
	assert(uf_activation_grant(&a, request, 8, 234, &r) == -ERANGE);
	assert(uf_activation_grant(&a, ranging, 8, 0, &r) == -ENOENT);
	assert(uf_activation_ploam(&a, eqd, 13) == -EAGAIN);
	for (i = 3; i < 11; i++) {
		memcpy(m, assign, 13);
		m[i] ^= 1;
		assert(receive(&a, m) == -ENOENT);
		assert(a.phase == UF_SERIAL && a.id == UF_UNASSIGNED);
	}
	uf_activation_elapsed(&a, 500);
	assert(!uf_activation_ploam(&a, assign, 13));
	assert(a.remaining_us == UF_TO1_US - 500 && a.id == 42);
	assert(uf_activation_ploam(&a, assign, 13) == -EAGAIN);
	assert(uf_activation_grant(&a, request, 8, 0, &r) == -ENOENT);
	assert(uf_activation_grant(&a, ranging, 8, 1, &r) == -ERANGE);
	assert(!uf_activation_grant(&a, ranging, 8, 0, &r));
	assert(!memcmp(r.ploam, ranged, 13) && r.start == 64 && r.delay == 7);
	memcpy(m, eqd, 13);
	m[0]++;
	assert(receive(&a, m) == -ENOENT);
	m[0]--;
	m[2] = 1;
	assert(receive(&a, m) == -EOPNOTSUPP && a.phase == UF_RANGING);
	assert(!uf_activation_ploam(&a, eqd, 13));
	assert(a.phase == UF_OPERATION && !a.remaining_us && a.eqd_bits == 0x12345);
	m[2] = 0;
	m[3] = 0x81;
	assert(!receive(&a, m) && a.eqd_bits == 0x81012345U);
	assert(uf_activation_grant(&a, ranging, 8, 0, &r) == -EAGAIN);
}

static void test_ploam_words(void)
{
	const struct uf_ploam_words up = {
		{ 0xff01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 0x0e96 }
	};
	const struct uf_ploam_words down = {
		{ 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 }
	};
	struct uf_ploam_words words;
	struct uf_activation a;
	struct uf_response r;
	unsigned int i;

	enter(&a, UF_SERIAL);
	assert(!uf_activation_grant(&a, request, 8, 233, &r));
	assert(!uf_rtl_sn_pack(&r, &words));
	assert(!memcmp(&words, &up, sizeof(up)));
	r.ploam[12] ^= 1;
	assert(uf_rtl_sn_pack(&r, &words) == -EBADMSG);
	for (i = 0; i < UF_PLOAM_WORDS; i++)
		assert(!words.data[i]);
	memcpy(r.ploam, assign, sizeof(assign));
	assert(uf_rtl_sn_pack(&r, &words) == -EINVAL);
	assert(uf_activation_rx(&a, &down, 0) == -EBADMSG);
	assert(uf_activation_rx(&a, &down, -1) == -EBADMSG);
	for (i = 0; i < UF_PLOAM_WORDS; i++) {
		words = down;
		words.data[i] |= 1U << 16;
		assert(uf_activation_rx(&a, &words, 1) == -EIO);
	}
	for (i = 3; i < 11; i++) {
		words = down;
		words.data[i/2] ^= (i & 1) ? 1 : 256;
		assert(uf_activation_rx(&a, &words, 1) == -ENOENT);
	}
	assert(a.phase == UF_SERIAL);
	assert(!uf_activation_rx(&a, &down, 1) && a.id == 42 && a.phase == UF_RANGING);
	assert(uf_activation_rx(&a, &down, 1) == -EAGAIN);
	words = (struct uf_ploam_words){ { 0x2a04, 0, 0x0123, 0x4500, 0, 0 } };
	assert(!uf_activation_rx(&a, &words, 1) && a.phase == UF_OPERATION);
	assert(a.eqd_bits == 0x12345);
}

static void test_rejection(void)
{
	struct uf_activation a, saved;
	struct uf_response r;
	unsigned char m[13], g[8];
	unsigned int i;

	enter(&a, UF_SERIAL);
	saved = a;
	for (i = 0; i < 104; i++) {
		memcpy(m, assign, 13);
		m[i/8] ^= 1U << (i%8);
		assert(uf_activation_ploam(&a, m, 13) == -EBADMSG);
	}
	for (i = 0; i < 13; i++)
		assert(uf_activation_ploam(&a, assign, i) == -EMSGSIZE);
	assert(uf_activation_ploam(&a, assign, 14) == -EMSGSIZE);
	for (i = 0; i < 64; i++) {
		memcpy(g, request, 8);
		g[i/8] ^= 1U << (i%8);
		memset(&r, 0xff, sizeof(r));
		assert(uf_activation_grant(&a, g, 8, 0, &r) == -EBADMSG);
		assert(!r.start && !r.delay && !memcmp(r.ploam, (unsigned char[13]){0}, 13));
	}
	assert(uf_activation_grant(&a, request, 7, 0, &r) == -EMSGSIZE);
	assert(uf_activation_grant(&a, request, 9, 0, &r) == -EMSGSIZE);
	for (i = 1; i < 7; i++) {
		memcpy(g, request, 8);
		g[i] ^= 1;
		g[7] = uf_crc8(g, 7);
		assert(uf_activation_grant(&a, g, 8, 0, &r) == -EINVAL);
	}
	assert(!memcmp(&a, &saved, sizeof(a)));
	memcpy(g, request, 8);
	g[3] = g[5] = 0x4b;
	g[4] = 0xe4;
	g[6] = 0xf0; /* StopTime 19440 is one byte beyond this frame */
	g[7] = uf_crc8(g, 7);
	assert(uf_activation_grant(&a, g, 8, 0, &r) == -EINVAL);
	g[4]--; g[6]--;
	g[7] = uf_crc8(g, 7);
	assert(!uf_activation_grant(&a, g, 8, 0, &r));
	assert(r.start == UF_US_BYTES - 13);
	for (i = 0; i < 4; i++) {
		enter(&a, UF_STANDBY);
		memcpy(m, setup, 13);
		m[9] = i;
		if (i == 3)
			assert(receive(&a, m) == -EINVAL && a.phase == UF_STANDBY);
		else
			assert(!receive(&a, m) && a.power == 2-i && !a.pre_delay);
	}
}

static void test_recovery(void)
{
	struct uf_activation a;
	struct uf_response r;
	unsigned char m[13] = { 255,6,255 };
	enum uf_onu_phase p;

	for (p = UF_SERIAL; p <= UF_RANGING; p++) {
		enter(&a, p);
		uf_activation_elapsed(&a, UF_TO1_US-1);
		assert(a.phase == p);
		uf_activation_elapsed(&a, 1);
		assert(a.phase == UF_STANDBY && !a.remaining_us && a.id == 255);
	}
	for (p = UF_STANDBY; p <= UF_RANGING; p++) {
		enter(&a, p);
		uf_activation_sync(&a, 0);
		assert(a.phase == UF_INITIAL && !a.remaining_us && a.id == 255);
	}
	for (p = UF_STANDBY; p <= UF_POPUP; p++) {
		enter(&a, p);
		memcpy(m + 3, sn.bytes, 8);
		m[2] = 255;
		m[10] ^= 1;
		assert(receive(&a, m) == -ENOENT && a.phase == p);
		m[10] ^= 1;
		assert(!receive(&a, m) && a.phase == UF_STOP);
		uf_activation_sync(&a, 0);
		uf_activation_sync(&a, 1);
		uf_activation_elapsed(&a, ~0U);
		assert(a.phase == UF_STOP && a.id == 255 && !a.eqd_bits);
		assert(uf_activation_grant(&a, request, 8, 0, &r) == -EAGAIN);
		m[2] = 0;
		m[3] ^= 1;
		assert(receive(&a, m) == -ENOENT && a.phase == UF_STOP);
		if (p == UF_POPUP)
			m[2] = 15;
		else
			m[3] ^= 1;
		assert(!receive(&a, m) && a.phase == UF_STANDBY);
	}
	enter(&a, UF_POPUP);
	uf_activation_elapsed(&a, UF_TO2_US - 1);
	uf_activation_sync(&a, 0);
	assert(a.phase == UF_POPUP && a.remaining_us == 1);
	uf_activation_elapsed(&a, 1);
	assert(a.phase == UF_INITIAL && !a.remaining_us && !a.eqd_bits);
	enter(&a, UF_POPUP);
	m[0] = 41; m[1] = 12;
	assert(receive(&a, m) == -ENOENT && a.phase == UF_POPUP);
	m[0] = 255;
	assert(!receive(&a, m) && a.phase == UF_RANGING && !a.eqd_bits);
	assert(a.remaining_us == UF_TO1_US && a.id == 42);
	for (p = UF_RANGING; p <= UF_POPUP; p++) {
		enter(&a, p);
		m[0] = 41; m[1] = 5;
		assert(receive(&a, m) == -ENOENT && a.phase == p);
		m[0] = p == UF_OPERATION ? 255 : 42;
		assert(!receive(&a, m) && a.phase == UF_STANDBY && a.id == 255 && !a.eqd_bits);
	}
}

/* 9.2.3.1 deprecates the SN mask and the extra transmissions. An old OLT
 * that still sets them must not keep the ONU in O2. */
static void test_deprecated(void)
{
	unsigned char m[13] = { 255, 1, 32, 8, 8, 0xaa, 0xb6, 0xab, 0x31, 0x20, 0, 7 };
	struct uf_activation a;
	unsigned int i;

	for (i = 0; i < 64; i++) {
		m[9] = i;
		enter(&a, UF_STANDBY);
		if ((i & 3) == 3) {
			assert(receive(&a, m) == -EINVAL && a.phase == UF_STANDBY);
			continue;
		}
		assert(!receive(&a, m) && a.phase == UF_SERIAL && a.power == 2 - (i & 3));
		assert(a.pre_delay == (i & 0x20 ? 7U : 0U));
	}
}

int main(void)
{
	test_frames();
	test_ploam_words();
	test_rejection();
	test_deprecated();
	test_recovery();
	puts("OK: activation frames, RTL9607C words, checksum rejection, grants, recovery, timers and emergency stop");
	return 0;
}
