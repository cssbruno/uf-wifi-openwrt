/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. These snapshots take RTNL with rtnl_trylock().
 * Do not retry commands, preflight, loopback or acquisition of the file. */
#include "../uf_status_read.h"

static int guest_snapshot_path(const char *path)
{
	static const char prefix[] = "/sys/class/net/pon0/onu_";
	static const char *const names[] = {
		"binding", "guard", "gtc", "dma", "data", "ingress", "wan",
		"vlans", "service", "handoffs"
	};

	if (strncmp(path, prefix, sizeof(prefix) - 1))
		return 0;
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (!strcmp(path + sizeof(prefix) - 1, names[i]))
			return 1;
	return 0;
}
