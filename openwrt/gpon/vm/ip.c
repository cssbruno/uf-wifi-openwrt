// SPDX-License-Identifier: GPL-2.0-only
/* Two independent IP stacks inside the NIC-less test guest. Sockets keep
 * the network namespace in which they were created across setns().
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <fcntl.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "IP test line %d: %s\n", __LINE__, #x); \
	perror("ip"); exit(1); } } while (0)

static void move_wan(int target)
{
	struct {
		struct nlmsghdr header;
		struct ifinfomsg link;
		struct rtattr ns;
		int fd;
	} request = {
		.header = { .nlmsg_len = sizeof(request), .nlmsg_type = RTM_NEWLINK,
			    .nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK, .nlmsg_seq = 1 },
		.link = { .ifi_index = if_nametoindex("ufwan0") },
		.ns = { .rta_type = IFLA_NET_NS_FD, .rta_len = RTA_LENGTH(sizeof(int)) },
		.fd = target,
	};
	struct { struct nlmsghdr header; struct nlmsgerr error; char pad[512]; } reply;
	int fd = socket(AF_NETLINK, SOCK_RAW, NETLINK_ROUTE);

	CHECK(fd >= 0 && request.link.ifi_index);
	CHECK(send(fd, &request, sizeof(request), 0) == sizeof(request));
	CHECK(recv(fd, &reply, sizeof(reply), 0) >= (int)NLMSG_LENGTH(sizeof(reply.error)));
	CHECK(reply.header.nlmsg_type == NLMSG_ERROR && !reply.error.error);
	close(fd);
}

static int endpoint(const char *name, struct sockaddr_in *addr, int type)
{
	struct timeval timeout = { .tv_sec = 4 };
	struct sockaddr_in mask = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(0xffffff00) };
	struct ifreq req = { 0 };
	int fd = socket(AF_INET, type, 0);

	CHECK(fd >= 0 && if_nametoindex(name));
	strcpy(req.ifr_name, name);
	memcpy(&req.ifr_addr, addr, sizeof(*addr));
	CHECK(!ioctl(fd, SIOCSIFADDR, &req));
	memcpy(&req.ifr_netmask, &mask, sizeof(mask));
	CHECK(!ioctl(fd, SIOCSIFNETMASK, &req));
	CHECK(!ioctl(fd, SIOCGIFFLAGS, &req));
	req.ifr_flags |= IFF_UP;
	CHECK(!ioctl(fd, SIOCSIFFLAGS, &req));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, name, strlen(name)+1));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));
	CHECK(!bind(fd, (struct sockaddr *)addr, sizeof(*addr)));
	return fd;
}

static void transfer(int src, int dst, size_t len, int seed)
{
	unsigned char tx[32768], rx[32768];
	size_t i;

	for (i = 0; i < len; i++)
		tx[i] = (unsigned char)(i * 29 + seed);
	fprintf(stderr, "Transferring %zu bytes from socket %d to %d\n", len, src, dst);
	CHECK(send(src, tx, len, MSG_NOSIGNAL) == (ssize_t)len);
	CHECK(recv(dst, rx, len, MSG_WAITALL) == (ssize_t)len);
	CHECK(!memcmp(tx, rx, len));
}

int main(void)
{
	struct sockaddr_in client = { .sin_family = AF_INET, .sin_port = htons(41234) };
	struct sockaddr_in server = { .sin_family = AF_INET, .sin_port = htons(41235) };
	int base, remote, udp, peer, tcp, listener, accepted;

	alarm(20);
	CHECK(!access("/sys/devices/uf-virtual-rtl9607c", F_OK));
	CHECK(inet_pton(AF_INET, "192.0.2.1", &client.sin_addr) == 1);
	CHECK(inet_pton(AF_INET, "192.0.2.2", &server.sin_addr) == 1);
	base = open("/proc/self/ns/net", O_RDONLY);
	CHECK(base >= 0 && !unshare(CLONE_NEWNET));
	remote = open("/proc/self/ns/net", O_RDONLY);
	CHECK(remote >= 0 && !setns(base, CLONE_NEWNET));
	move_wan(remote);
	CHECK(!if_nametoindex("ufwan0"));
	udp = endpoint("pon0", &client, SOCK_DGRAM);
	tcp = endpoint("pon0", &client, SOCK_STREAM);
	CHECK(!setns(remote, CLONE_NEWNET) && !if_nametoindex("pon0"));
	peer = endpoint("ufwan0", &server, SOCK_DGRAM);
	listener = endpoint("ufwan0", &server, SOCK_STREAM);
	CHECK(!listen(listener, 1));
	CHECK(!connect(peer, (struct sockaddr *)&client, sizeof(client)));
	CHECK(!setns(base, CLONE_NEWNET));
	CHECK(!connect(udp, (struct sockaddr *)&server, sizeof(server)));
	/* Resolve the assigned pon0 MAC through a flooded ARP request. */
	transfer(peer, udp, 1472, 241);
	transfer(udp, peer, 1472, 42);
	CHECK(!connect(tcp, (struct sockaddr *)&server, sizeof(server)));
	accepted = accept(listener, NULL, NULL);
	CHECK(accepted >= 0);
	transfer(tcp, accepted, 32768, 17);
	transfer(accepted, tcp, 32768, 131);
	close(accepted);
	close(tcp);
	close(listener);
	close(udp);
	close(peer);
	CHECK(!setns(remote, CLONE_NEWNET));
	move_wan(base);
	CHECK(!setns(base, CLONE_NEWNET));
	close(remote);
	close(base);
	puts("Guest pon0 IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.");
	return 0;
}
