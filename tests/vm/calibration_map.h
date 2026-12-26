/* SPDX-License-Identifier: GPL-2.0-only */
/* Synthetic window handles and byte permutations for the lab only. */
static const struct uf_cal_map lab_cal_map = {
	.revision = 73, .windows = 4, .count = 8,
	.window = {
		{ 256, 32, 20 },
		{ 256, 32, 20 },
		{ 256, 16, 13 },
		{ 256, 8, 2 },
	},
	.span = {
		{ UF_EU_A0, 0, 37, 0, 0 },
		{ UF_EU_A0, 37, 183, 1, 45 },
		{ UF_EU_A0, 220, 36, 0, 220 },
		{ UF_EU_A2, 0, 45, 1, 0 },
		{ UF_EU_A2, 45, 183, 0, 37 },
		{ UF_EU_A2, 228, 28, 1, 228 },
		{ UF_EU_A4, 0, 125, 2, 0 },
		{ UF_EU_POWER, 0, 3, 3, 0 },
	},
};
