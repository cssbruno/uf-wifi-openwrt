/* SPDX-License-Identifier: GPL-2.0-only */
/* Analog lane settings of the factory driver for chip revision 2.
 *
 * The factory kernel has one table per revision. Its chip routine reads the
 * UF-WIFI identifier 0x96071800 as revision 2. Revision 1 has other values in
 * the words 0x040588, 0x0405a0 and 0x040580. check_mac.py compares this file
 * with the path that revision 2 takes.
 */
#ifndef UF_RTL9607C_SERDES_H
#define UF_RTL9607C_SERDES_H

#include "rtl9607c_gpon.h"

struct uf_rx_field {
	unsigned int reg;
	unsigned char low, width;
	unsigned short value;
};

/* With the lane off. */
static const struct uf_rx_field uf_rx_analog[] = {
	{ UF_DIG02, 10, 1, 0 }, { UF_DIG03, 4, 3, 2 },
	{ 0x0405c4, 4, 1, 0 }, { 0x0405c4, 0, 1, 1 },
	{ 0x0405e0, 11, 4, 15 }, { 0x0405e0, 1, 3, 0 },
	{ 0x0405e4, 13, 3, 7 }, { 0x0405e4, 1, 1, 0 },
	{ 0x0405d4, 15, 1, 1 }, { 0x0405d4, 11, 4, 12 }, { 0x0405d4, 6, 1, 0 }, { 0x0405d4, 2, 3, 3 },
	{ 0x0405a4, 13, 1, 0 }, { 0x040598, 0, 8, 2 },
	{ 0x040588, 13, 3, 1 }, { 0x040588, 10, 3, 0 }, { 0x040588, 7, 3, 6 },
	{ 0x0405a0, 12, 3, 1 }, { 0x0405a0, 9, 3, 1 },
	{ 0x0405b0, 4, 4, 1 }, { 0x0405b0, 0, 4, 1 },
	{ 0x0405b4, 5, 3, 2 }, { 0x0405b8, 9, 3, 0 }, { 0x0405b8, 8, 1, 1 },
	{ 0x040580, 1, 1, 0 },
	{ 0x040508, 12, 1, 0 },
};

/* With the lane on, then the loss-of-signal input. */
static const struct uf_rx_field uf_rx_final[] = {
	{ 0x040508, 13, 1, 1 }, { 0x040508, 12, 1, 1 },
	{ UF_DIG1D, 16, 1, 0 }, { UF_DIG1D, 16, 1, 1 },
	{ UF_DIG1D, 15, 1, 0 }, { UF_DIG1D, 15, 1, 1 },
	{ UF_LOS, 0, 5, 3 },
};
#endif
