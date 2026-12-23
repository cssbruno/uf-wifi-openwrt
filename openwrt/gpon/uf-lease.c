// SPDX-License-Identifier: GPL-2.0-only
/* Check the kernel's actual paths to the DHCP router and every installed
 * resolver. Never force a device or source, send a packet, or log addresses. */
#define _GNU_SOURCE
#include <stdlib.h>
#include <sys/ioctl.h>
#include "uf_ipv4_route.h"
#include "uf_status_read.h"

static int number(const char *s, unsigned int max, unsigned int *out)
{
	char *end;
	unsigned long v;

	if (*s < '1' || *s > '9')
		return 0;
	v = strtoul(s, &end, 10);
	if (*end || v > max)
		return 0;
	*out = v;
	return 1;
}

static int subnet(const char *name, struct in_addr source, uint32_t mask)
{
	struct ifreq req = { 0 };
	struct sockaddr_in addr;
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	int ok = 0;

	if (fd < 0)
		return 0;
	strcpy(req.ifr_name, name);
	if (ioctl(fd, SIOCGIFADDR, &req))
		goto done;
	memcpy(&addr, &req.ifr_addr, sizeof(addr));
	if (addr.sin_family != AF_INET || addr.sin_addr.s_addr != source.s_addr ||
	    ioctl(fd, SIOCGIFNETMASK, &req))
		goto done;
	memcpy(&addr, &req.ifr_netmask, sizeof(addr));
	ok = addr.sin_family == AF_INET && addr.sin_addr.s_addr == mask;
done:
	close(fd);
	return ok;
}

int main(int argc, char **argv)
{
	struct in_addr src, to[3];
	unsigned int index, prefix, vid, i, count;
	uint32_t mask;
	char *slash;

	if (argc == 2 && !strcmp(argv[1], "status")) {
		char buf[2048];
		int n = uf_ipoe_status(buf, sizeof(buf));

		return n < 0 || write(STDOUT_FILENO, buf, n) != n;
	}

	/* Arguments come from the checked lease: DEV IFINDEX CIDR GW DNS [DNS]. */
	if ((argc != 6 && argc != 7) || strlen(argv[1]) >= IFNAMSIZ ||
	    (strcmp(argv[1], "pon0") && (strncmp(argv[1], "pon0.", 5) ||
					 !number(argv[1] + 5, 4083, &vid))) ||
	    !number(argv[2], INT32_MAX, &index))
		return 2;
	slash = strchr(argv[3], '/');
	if (!slash || !number(slash + 1, 30, &prefix))
		return 2;
	*slash = 0;
	if (inet_pton(AF_INET, argv[3], &src) != 1 || !src.s_addr)
		return 2;
	mask = htonl(UINT32_MAX << (32 - prefix));
	count = argc - 4;
	for (i = 0; i < count; i++)
		if (inet_pton(AF_INET, argv[i + 4], &to[i]) != 1 || !to[i].s_addr ||
		    to[i].s_addr == src.s_addr)
			return 2;
	if ((to[0].s_addr ^ src.s_addr) & mask)
		return 2;
	if (if_nametoindex(argv[1]) != index || !subnet(argv[1], src, mask))
		return 1;
	/* DNS may be the router itself, an on-link host or a remote host.
	 * Repeat in reverse to detect a route change during the check. */
	for (i = 0; i < count * 2; i++) {
		struct in_addr dest = to[i < count ? i : 2 * count - 1 - i];
		uint32_t via = ((dest.s_addr ^ src.s_addr) & mask) ? to[0].s_addr : 0;
		struct uf_route_path path;

		if (uf_route_lookup(dest, i + 1, &path) || path.index != index ||
		    path.source.s_addr != src.s_addr || path.gateway.s_addr != via)
			return 1;
	}
	return if_nametoindex(argv[1]) == index ? 0 : 1;
}
