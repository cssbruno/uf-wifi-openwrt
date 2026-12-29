/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_ONU_ACTIVATION_H
#define UF_ONU_ACTIVATION_H

#include "onu_identity.h"

/* G.984.3 activation events for one ONU, main path, 1244.16 Mbit/s upstream.
 * No bus access, timers, network buffers or mutable state outside this session.
 */
enum uf_onu_phase {
	UF_INITIAL = 1, UF_STANDBY, UF_SERIAL, UF_RANGING, UF_OPERATION,
	UF_POPUP, UF_STOP
};

#define UF_TO1_US 10000000U
#define UF_TO2_US 100000U
#define UF_UNASSIGNED 255U
#define UF_SN_ALLOC 254U
#define UF_US_BYTES 19440U
#define UF_PLOAM_SIZE 13U
#define UF_GRANT_SIZE 8U

struct uf_activation {
	struct uf_onu_serial serial;
	enum uf_onu_phase phase;
	unsigned int remaining_us, eqd_bits;
	unsigned int pre_delay; /* 32-byte units */
	unsigned char id, power, requested;
	unsigned char fresh; /* first request and extension in the same receive batch */
	unsigned char overhead[7]; /* guard, preamble parameters and delimiter */
	unsigned char extended, preamble_before, preamble_after;
};

struct uf_response {
	unsigned int start, delay;
	unsigned char ploam[UF_PLOAM_SIZE];
};

unsigned char uf_crc8(const unsigned char *bytes, size_t len);
int uf_activation_init(struct uf_activation *a, const struct uf_onu_serial *serial);
void uf_activation_sync(struct uf_activation *a, int synchronized);
void uf_activation_elapsed(struct uf_activation *a, unsigned int us);
int uf_activation_ploam(struct uf_activation *a, const unsigned char *msg, size_t len);
int uf_activation_grant(struct uf_activation *a, const unsigned char *grant, size_t len,
			unsigned int random_delay, struct uf_response *out);
int uf_activation_test(const struct uf_onu_serial *serial);

#endif
