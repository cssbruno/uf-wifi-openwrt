// SPDX-License-Identifier: GPL-2.0-only
/* Read-only IPv4 route check. No lookup by name, user payload or network
 * configuration. Output omits addresses. Kept outside the passive image. */
#define _GNU_SOURCE
#include <stdio.h>
#include "uf_ipv4_route.h"

static int service_name(const char *name)
{
	unsigned int vid = 0;
	const char *p;

	if (!strcmp(name, "pon0"))
		return 1;
	if (strncmp(name, "pon0.", 5) || !name[5] || (name[5] == '0' && name[6]))
		return 0;
	for (p = name + 5; *p; p++) {
		if (*p < '0' || *p > '9' || p - name >= 9)
			return 0;
		vid = vid * 10 + (*p - '0');
	}
	return vid < 4084;
}

static int address(const char *s, struct in_addr *ip)
{
	return inet_pton(AF_INET, s, ip) == 1 && ip->s_addr && ntohl(ip->s_addr) < 0xe0000000U;
}

int main(int argc, char **argv)
{
	struct uf_route_plan plan = { 0 };
	int active = argc == 7 && !strcmp(argv[1], "active");
	int withdrawn = argc == 4 && !strcmp(argv[1], "withdrawn");
	int rc;

	if ((!active && !withdrawn) || !address(argv[argc-1], &plan.resolver) ||
	    !address(argv[active ? 4 : 2], &plan.peer) || plan.peer.s_addr == plan.resolver.s_addr ||
	    (active && (!service_name(argv[2]) || !address(argv[3], &plan.source) ||
			(strcmp(argv[5], "-") && !address(argv[5], &plan.gateway))))) {
		fputs("uf-route active pon0[.VID] SOURCE PEER DNS_GATEWAY_OR_DASH DNS\n"
		      "uf-route withdrawn PEER DNS\n", stderr);
		return 2;
	}
	if (active) {
		plan.index = if_nametoindex(argv[2]);
		if (!plan.index)
			return 1;
	}
	rc = uf_route_check(&plan, uf_route_lookup);
	if (rc == -EEXIST || rc == -EXDEV) {
		fputs("ufroute=v1 state=mismatch\n", stderr);
		return 1;
	}
	if (rc || (active && if_nametoindex(argv[2]) != plan.index)) {
		fprintf(stderr, "IPv4 route check failed (%d)\n", rc ? rc : -ESTALE);
		return 1;
	}
	printf("ufroute=v1 state=%s ifindex=%u checked=4\n", argv[1], plan.index);
	return 0;
}
