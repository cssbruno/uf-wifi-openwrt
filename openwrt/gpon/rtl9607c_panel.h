/* SPDX-License-Identifier: GPL-2.0-only */
/* The written orders of the fiber image. Exactly two exist:
 *
 *   laser-on vlan=600
 *   laser-on vlan=0 password=30313233343536373839
 *   laser-on vlan=600 priority=5 password=30313233343536373839
 *   laser-off
 *
 * VLAN zero leaves the choice to the OLT. The priority is 802.1p, from 1 to 7,
 * and none means 0. The password is always given as ten bytes in hexadecimal. Anything else is refused as a whole. */
#ifndef UF_RTL9607C_PANEL_H
#define UF_RTL9607C_PANEL_H

#define UF_PANEL_LINE		64U
#define UF_PANEL_PASSWORD	10U
#define UF_PANEL_LAST_VID	4083U

struct uf_panel_order {
	bool up, secret;
	unsigned int vid, priority;
	unsigned char password[UF_PANEL_PASSWORD];
};

static inline int uf_panel_digit(char c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* The line is null-terminated. An embedded null shortens it, so the caller
 * compares the length first. */
static inline int uf_panel_parse(const char *line, struct uf_panel_order *out)
{
	static const char on[] = "laser-on vlan=", mark[] = " priority=", key[] = " password=";
	struct uf_panel_order order = {};
	unsigned int i;

	if (!strcmp(line, "laser-off\n")) {
		*out = order;
		return 0;
	}
	if (strncmp(line, on, sizeof(on) - 1))
		return -EINVAL;
	line += sizeof(on) - 1;
	if (*line < '0' || *line > '9' || (*line == '0' && line[1] >= '0' && line[1] <= '9'))
		return -EINVAL;
	while (*line >= '0' && *line <= '9') {
		order.vid = 10 * order.vid + *line++ - '0';
		if (order.vid > UF_PANEL_LAST_VID)
			return -ERANGE;
	}
	if (!strncmp(line, mark, sizeof(mark) - 1)) {
		line += sizeof(mark) - 1;
		if (*line < '1' || *line > '7')
			return -EINVAL;
		order.priority = *line++ - '0';
	}
	if (!strncmp(line, key, sizeof(key) - 1)) {
		line += sizeof(key) - 1;
		for (i = 0; i < 2 * UF_PANEL_PASSWORD; i++, line++) {
			int digit = uf_panel_digit(*line);

			if (digit < 0) {
				memzero_explicit(&order, sizeof(order));
				return -EINVAL;
			}
			order.password[i / 2] = order.password[i / 2] << 4 | digit;
		}
		order.secret = true;
	}
	order.up = true;
	i = strcmp(line, "\n");
	if (!i)
		*out = order;
	memzero_explicit(&order, sizeof(order));
	return i ? -EINVAL : 0;
}
#endif
