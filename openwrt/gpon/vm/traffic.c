// SPDX-License-Identifier: GPL-2.0-only
/* Diskless guest only. Exercise both netdevice directions via AF_PACKET. */
#include <arpa/inet.h>
#include <linux/if_packet.h>
#include <linux/if_ether.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "traffic check failed at %d\n", __LINE__); exit(1); } } while (0)

static unsigned long drops(void)
{
	unsigned long n;
	FILE *fp = fopen("/sys/class/net/pon0/statistics/rx_dropped", "r");
	CHECK(fp && fscanf(fp, "%lu", &n) == 1);
	fclose(fp);
	return n;
}

static void exchange(int fd, unsigned int len, int vlan, unsigned int mode, int accept)
{
	static const unsigned char macs[] = {
		2,0,0,0,0,42, 2,0,0,0,3,6, 0x88,0xb5, 0x02,0x58, 0x88,0xb5
	};
	unsigned char frame[1518], rx[1600], control[256];
	unsigned int i, start = vlan ? 18 : 14;
	struct iovec iov = { .iov_base = rx, .iov_len = sizeof(rx) };
	struct msghdr msg = { .msg_iov = &iov, .msg_iovlen = 1,
			      .msg_control = control, .msg_controllen = sizeof(control) };
	struct pollfd pfd = { .fd = fd, .events = POLLIN };
	struct cmsghdr *cmsg;
	struct tpacket_auxdata aux = { 0 };

	memcpy(frame, macs, start);
	if (vlan) {
		frame[12] = 0x81;
		frame[13] = 0;
		frame[14] = vlan >> 8;
		frame[15] = vlan;
	}
	frame[start] = mode;
	for (i = start + 1; i < len; i++)
		frame[i] = i * 7 + len;

	CHECK(send(fd, frame, len, 0) == len);
	CHECK(poll(&pfd, 1, accept ? 2000 : 120) == accept);
	if (!accept)
		return;
	CHECK(recvmsg(fd, &msg, 0) == len - (vlan ? 4 : 0));
	CHECK(!memcmp(rx, macs + 6, 6) && !memcmp(rx + 6, macs, 6));
	CHECK(rx[12] == 0x88 && rx[13] == 0xb5);
	CHECK(!memcmp(rx + 14, frame + start, len - start));
	for (cmsg = CMSG_FIRSTHDR(&msg); cmsg; cmsg = CMSG_NXTHDR(&msg, cmsg))
		if (cmsg->cmsg_level == SOL_PACKET && cmsg->cmsg_type == PACKET_AUXDATA &&
		    cmsg->cmsg_len >= CMSG_LEN(sizeof(aux)))
			memcpy(&aux, CMSG_DATA(cmsg), sizeof(aux));
	CHECK(!!(aux.tp_status & TP_STATUS_VLAN_VALID) == !!vlan);
	CHECK(!vlan || aux.tp_vlan_tci == vlan);
}

int main(int argc, char **argv)
{
	/* Packet taps see the VLAN metadata before VLAN demultiplexing
	 * clears it for final protocol handlers. Ignore our own sends. */
	struct sockaddr_ll dst = { .sll_family = AF_PACKET, .sll_protocol = htons(ETH_P_ALL),
				   .sll_ifindex = if_nametoindex("pon0") };
	int fd, one = 1;

	CHECK(access("/sys/devices/uf-virtual-rtl9607c", F_OK) == 0 && dst.sll_ifindex > 0);
	fd = socket(AF_PACKET, SOCK_RAW, dst.sll_protocol);
	CHECK(fd >= 0 && !setsockopt(fd, SOL_PACKET, PACKET_AUXDATA, &one, sizeof(one)));
	CHECK(!setsockopt(fd, SOL_PACKET, PACKET_IGNORE_OUTGOING, &one, sizeof(one)));
	CHECK(!bind(fd, (void *)&dst, sizeof(dst)));
	if (argc == 2 && !strcmp(argv[1], "expired")) {
		exchange(fd, 60, 0, 1, 0);
		puts("Expired service blocked.");
	} else if (argc == 2 && !strcmp(argv[1], "learn")) {
		exchange(fd, 1518, 303, 1, 1);
		exchange(fd, 128, 4094, 1, 1);
		exchange(fd, 128, 202, 1, 1);
		exchange(fd, 128, 304, 2, 0);
		exchange(fd, 128, 305, 3, 0);
	} else {
		unsigned long baseline;
		exchange(fd, 60, 0, 1, 1);
		exchange(fd, 1514, 0, 1, 1);
		baseline = drops();
		exchange(fd, 128, 0, 2, 0);
		CHECK(drops() == baseline + 1);
		exchange(fd, 128, 0, 3, 0);
		CHECK(drops() == baseline + 1);
		/* The packet tap gets the VLAN frame, but with no VLAN device
		 * in this guest Linux can separately count an unhandled VLAN. */
		exchange(fd, 1518, 600, 1, 1);
		puts("Guest pon0 RX/TX verified with Ethernet, VLAN, foreign stream and copper frames.");
	}
	close(fd);
	return 0;
}
