// SPDX-License-Identifier: GPL-2.0-only
/*
 * uf-priority DEVICE N: every frame that leaves by this VLAN device has the
 * 802.1p priority N. The ip command of the image cannot do that, and the
 * netlink module of ucode sends the map under a number that Linux ignores.
 */
#include <linux/if_vlan.h>
#include <linux/sockios.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>

int main(int argc, char **argv)
{
	struct vlan_ioctl_args args = { .cmd = SET_VLAN_EGRESS_PRIORITY_CMD };
	int s;

	if (argc != 3 || !*argv[1] || strlen(argv[1]) >= sizeof(args.device1) ||
	    argv[2][0] < '0' || argv[2][0] > '7' || argv[2][1]) {
		fputs("Usage: uf-priority DEVICE 0..7\n", stderr);
		return 2;
	}
	strcpy(args.device1, argv[1]);
	args.vlan_qos = argv[2][0] - '0';
	s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (s < 0) {
		perror("socket");
		return 1;
	}
	/* Each priority that Linux can give a frame has its own entry. */
	for (args.u.skb_priority = 0; args.u.skb_priority < 16; args.u.skb_priority++) {
		if (ioctl(s, SIOCSIFVLAN, &args)) {
			perror(argv[1]);
			return 1;
		}
	}
	return 0;
}
