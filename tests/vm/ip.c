// SPDX-License-Identifier: GPL-2.0-only
/* Two independent IP stacks inside the NIC-less test guest. Sockets keep
 * the network namespace in which they were created across setns().
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <net/if_arp.h>
#include <net/route.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "IP test line %d: %s\n", __LINE__, #x); \
	perror("ip"); exit(1); } } while (0)

#include "uf_ipv4_route.h"
#include "guest_dhcp.h"

static void move_peer(const char *name, int target)
{
	struct {
		struct nlmsghdr header;
		struct ifinfomsg link;
		struct rtattr ns;
		int fd;
	} request = {
		.header = { .nlmsg_len = sizeof(request), .nlmsg_type = RTM_NEWLINK,
			    .nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK, .nlmsg_seq = 1 },
		.link = { .ifi_index = if_nametoindex(name) },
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
	if (ioctl(fd, SIOCSIFFLAGS, &req)) {
		perror(name);
		exit(1);
	}
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, name, strlen(name)+1));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));
	CHECK(!bind(fd, (struct sockaddr *)addr, sizeof(*addr)));
	return fd;
}

static unsigned long long clock_ns(void)
{
	struct timespec now;

	CHECK(!clock_gettime(CLOCK_MONOTONIC, &now));
	return (unsigned long long)now.tv_sec * 1000000000ULL + now.tv_nsec;
}

#include "guest_path.h"
#include "guest_https.h"

/* Exercise the virtual copper port independently of the WAN sockets.
 * Each invocation creates a separate IP stack and forces neighbor
 * discovery from that side. Require a fresh, exact UDP payload at
 * both applications, with no duplicates remaining on either socket. */
static int lan_exchange(void)
{
	struct sockaddr_in host = { .sin_family = AF_INET, .sin_port = htons(41300) };
	struct sockaddr_in peer = { .sin_family = AF_INET, .sin_port = htons(41301) };
	struct pollfd fds[2] = { { .events = POLLIN }, { .events = POLLIN } };
	unsigned char sent[1472], received[1472];
	unsigned long long stamp = clock_ns(), https;
	int base, remote, local, other;
	unsigned int i, j;

	CHECK(inet_pton(AF_INET, "192.168.58.1", &host.sin_addr) == 1);
	CHECK(inet_pton(AF_INET, "192.168.58.2", &peer.sin_addr) == 1);
	base = open("/proc/self/ns/net", O_RDONLY);
	CHECK(base >= 0 && !unshare(CLONE_NEWNET));
	remote = open("/proc/self/ns/net", O_RDONLY);
	CHECK(remote >= 0 && !setns(base, CLONE_NEWNET));
	move_peer("uflan0", remote);
	CHECK(!if_nametoindex("uflan0") && !setns(remote, CLONE_NEWNET));
	CHECK(!if_nametoindex("ufpeer0") && !if_nametoindex("pon0"));
	other = endpoint("uflan0", &peer, SOCK_DGRAM);
	CHECK(!connect(other, (void *)&host, sizeof(host)));
	CHECK(!setns(base, CLONE_NEWNET));
	local = endpoint("ufpeer0", &host, SOCK_DGRAM);
	CHECK(!connect(local, (void *)&peer, sizeof(peer)));
	fds[0].fd = other;
	fds[1].fd = local;
	for (i = 0; i < 8; i++) {
		size_t len = i % 2 ? sizeof(sent) : 64;

		for (j = 0; j < len; j++)
			sent[j] = (unsigned char)(j * 31 + i);
		memcpy(sent, &stamp, sizeof(stamp));
		for (j = 0; j < 2; j++) {
			CHECK(send(fds[j].fd, sent, len, 0) == (ssize_t)len);
			CHECK(recv(fds[1-j].fd, received, sizeof(received), MSG_TRUNC) == (ssize_t)len);
			CHECK(!memcmp(received, sent, len));
			sent[8] ^= 0xff;
		}
	}
	CHECK(!poll(fds, 2, 10));
	close(local);
	close(other);
	CHECK(!setns(remote, CLONE_NEWNET));
	https = lan_https(host.sin_addr, peer.sin_addr);
	move_peer("uflan0", base);
	CHECK(!setns(base, CLONE_NEWNET) && if_nametoindex("uflan0"));
	close(remote);
	close(base);
	printf("lanudp=v1 ns=%llu packets=8+8 bytes=6144+6144 duplicates=0\n", stamp);
	printf("lanhttps=v1 ns=%llu tls=verified name=uf-wifi-ram status=200 index=matched\n", https);
	return 0;
}

static unsigned long long transfer(int src, int dst, size_t len, int seed)
{
	unsigned char tx[32768], rx[32768];
	unsigned long long start, end;
	int type;
	socklen_t size = sizeof(type);
	size_t i;

	CHECK(!getsockopt(dst, SOL_SOCKET, SO_TYPE, &type, &size));
	CHECK(type == SOCK_DGRAM || type == SOCK_STREAM);
	for (i = 0; i < len; i++)
		tx[i] = (unsigned char)(i * 29 + seed);
	start = clock_ns();
	CHECK(send(src, tx, len, MSG_NOSIGNAL) == (ssize_t)len);
	CHECK(recv(dst, rx, len, type == SOCK_DGRAM ? MSG_TRUNC : MSG_WAITALL) == (ssize_t)len);
	end = clock_ns();
	CHECK(!memcmp(tx, rx, len));
	return end - start;
}

/* Echo across two network namespaces. The first word distinguishes this
 * run from earlier connections using the same addresses and UDP ports.
 * Include the peer's turnaround in elapsed time. No line-rate inference. */
static void measure_path(int client, int peer, const char *name,
			 unsigned long long up, unsigned long long down)
{
	unsigned long long rtt[32], marker = clock_ns();
	unsigned char sent[1024], wire[1024], reply[1024];
	struct pollfd fds[] = { { .fd = client, .events = POLLIN }, { .fd = peer, .events = POLLIN } };
	unsigned int i, j;

	for (i = 0; i < 32; i++) {
		unsigned long long start, elapsed;

		memset(sent, 0x40 + i, sizeof(sent));
		memcpy(sent, &marker, sizeof(marker));
		start = clock_ns();
		CHECK(send(client, sent, sizeof(sent), 0) == sizeof(sent));
		CHECK(recv(peer, wire, sizeof(wire), MSG_TRUNC) == sizeof(wire));
		CHECK(send(peer, wire, sizeof(wire), 0) == sizeof(wire));
		CHECK(recv(client, reply, sizeof(reply), MSG_TRUNC) == sizeof(reply));
		elapsed = clock_ns() - start;
		CHECK(!memcmp(sent, wire, sizeof(sent)) && !memcmp(sent, reply, sizeof(sent)));
		for (j = i; j && rtt[j - 1] > elapsed; j--)
			rtt[j] = rtt[j - 1];
		rtt[j] = elapsed;
	}
	CHECK(!poll(fds, 2, 0));
	printf("Guest path %s udp=%u/32 bytes=%zu p50_ns=%llu p95_ns=%llu "
	       "tcp=32768 up_ns=%llu down_ns=%llu\n", name, i, sizeof(sent), rtt[15], rtt[30], up, down);
}

static void dns_route(const char *name, struct in_addr gateway, struct in_addr address, int add)
{
	struct rtentry route = { .rt_flags = RTF_UP | RTF_GATEWAY | RTF_HOST, .rt_dev = (char *)name };
	struct sockaddr_in target = { .sin_family = AF_INET, .sin_addr = address };
	struct sockaddr_in peer = { .sin_family = AF_INET, .sin_addr = gateway };
	struct sockaddr_in mask = { .sin_family = AF_INET, .sin_addr.s_addr = INADDR_BROADCAST };
	int fd = socket(AF_INET, SOCK_DGRAM, 0);

	memcpy(&route.rt_gateway, &peer, sizeof(peer));
	memcpy(&route.rt_dst, &target, sizeof(target));
	memcpy(&route.rt_genmask, &mask, sizeof(mask));
	CHECK(fd >= 0 && !ioctl(fd, add ? SIOCADDRT : SIOCDELRT, &route));
	close(fd);
}

/* A UDP DNS exchange with a private resolver beyond the on-link prefix.
 * The client has neither a bound device nor a forced source address.
 * The peer owns the /32. The guest has no NIC or external resolver. */
enum dns_route_mode { REMOVE_ROUTE, KEEP_ROUTE, USE_DEFAULT };

static struct in_addr routed_dns(int base, int remote, const char *name,
		       struct sockaddr_in client, struct sockaddr_in peer,
		       const struct guest_lease *lease, enum dns_route_mode mode)
{
	unsigned char query[] = {
		0x37,0x05,1,0,0,1,0,0,0,0,0,0,16,
		0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,4,'t','e','s','t',0,0,1,0,1
	};
	unsigned char answer[] = {
		0xc0,12,0,1,0,1,0,0,0,60,0,4,192,0,2,80
	};
	struct sockaddr_in resolver = { .sin_family = AF_INET, .sin_port = htons(53) };
	struct sockaddr_in mgmt = { .sin_family = AF_INET, .sin_port = htons(443) };
	struct sockaddr_in src;
	struct in_addr resolved;
	struct uf_route_plan plan;
	struct uf_route_path management;
	struct ifreq lo = { .ifr_name = "lo" };
	struct timeval timeout = { .tv_sec = 3 };
	unsigned char buf[128];
	socklen_t n = sizeof(src);
	int dns, fd, yes = 1;
	char label[17];
	unsigned long long stamp = clock_ns();

	/* The native link may already own 192.0.2.0/24 in the guest. */
	if (mode == USE_DEFAULT)
		CHECK(inet_pton(AF_INET, "198.18.1.80", answer + 12) == 1);
	CHECK(snprintf(label, sizeof(label), "%016llx", stamp) == 16);
	memcpy(query + 13, label, 16);
	query[0] = stamp >> 8;
	query[1] = stamp;
	if (lease) {
		resolver.sin_addr = lease->dns;
		peer.sin_addr = lease->router;
	} else {
		CHECK(inet_pton(AF_INET, "198.18.0.53", &resolver.sin_addr) == 1);
	}
	CHECK(inet_pton(AF_INET, "192.168.58.1", &mgmt.sin_addr) == 1);
	/* A management route really exists in the base namespace. The
	 * independent peer has no such route, even with the service up. */
	struct in_addr workstation;
	CHECK(inet_pton(AF_INET, "192.168.58.2", &workstation) == 1);
	CHECK(!uf_route_lookup(workstation, 1, &management));
	CHECK(management.index == if_nametoindex("ufpeer0") &&
	      management.source.s_addr == mgmt.sin_addr.s_addr && !management.gateway.s_addr);
	CHECK(!setns(remote, CLONE_NEWNET));
	CHECK(uf_route_lookup(mgmt.sin_addr, 1, &management) == -ENETUNREACH);
	fd = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(fd >= 0 && connect(fd, (void *)&mgmt, sizeof(mgmt)) < 0 && errno == ENETUNREACH);
	close(fd);
	dns = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(dns >= 0 && !setsockopt(dns, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	lo.ifr_flags = IFF_UP;
	CHECK(!ioctl(dns, SIOCSIFFLAGS, &lo));
	/* Each resolver owns a distinct /32. Leave the peer's 127/8 alone. */
	guest_address("add", resolver.sin_addr, "/32", "lo");
	CHECK(!bind(dns, (void *)&resolver, sizeof(resolver)));
	CHECK(!setns(base, CLONE_NEWNET));
	fd = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(fd >= 0 && !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	CHECK(!setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &yes, sizeof(yes)));
	if (mode != USE_DEFAULT) {
		CHECK(connect(fd, (void *)&resolver, sizeof(resolver)) < 0 && errno == ENETUNREACH);
		dns_route(name, peer.sin_addr, resolver.sin_addr, 1);
	}
	plan = (struct uf_route_plan) {
		.peer = peer.sin_addr, .resolver = resolver.sin_addr,
		.source = client.sin_addr, .gateway = peer.sin_addr, .index = if_nametoindex(name),
	};
	CHECK(plan.index && !uf_route_check(&plan, uf_route_lookup));
	CHECK(!connect(fd, (void *)&resolver, sizeof(resolver)));
	CHECK(!getsockname(fd, (void *)&src, &n) && src.sin_addr.s_addr == client.sin_addr.s_addr);
	CHECK(send(fd, query, sizeof(query), 0) == sizeof(query));
	CHECK(recvfrom(dns, buf, sizeof(buf), 0, (void *)&src, &n) == sizeof(query));
	CHECK(src.sin_addr.s_addr == client.sin_addr.s_addr && !memcmp(query, buf, sizeof(query)));
	buf[2] = 0x85;
	buf[7] = 1;
	memcpy(buf + sizeof(query), answer, sizeof(answer));
	CHECK(sendto(dns, buf, sizeof(query) + sizeof(answer), 0, (void *)&src, n) ==
	      sizeof(query) + sizeof(answer));
	dns_reply(fd, buf, sizeof(query) + sizeof(answer), name, client.sin_addr);
	CHECK(buf[2] == 0x85 && buf[7] == 1 && !memcmp(buf + sizeof(query), answer, sizeof(answer)));
	memcpy(&resolved, buf + sizeof(query) + sizeof(answer) - 4, 4);
	buf[2] = 1;
	buf[7] = 0;
	CHECK(!memcmp(buf, query, sizeof(query)));
	CHECK(if_nametoindex(name) == plan.index && !uf_route_check(&plan, uf_route_lookup));
	printf("fib=v1 active %s stamp_ns=%llu index=%u peer=direct dns=gateway mgmt=separate lookups=8\n",
	       name, stamp, plan.index);
	printf("Path DNS %s stamp_ns=%llu source=ok ifindex=%u management=unreachable\n",
	       name, stamp, if_nametoindex(name));
	/* For the four faults, let the service withdrawal remove this route
	 * while the assigned address is still present. */
	if (mode == REMOVE_ROUTE)
		dns_route(name, peer.sin_addr, resolver.sin_addr, 0);
	close(fd);
	close(dns);
	if (mode == REMOVE_ROUTE)
		require_no_route(resolver.sin_addr);
	return resolved;
}

#include "guest_lease_timer.h"

static void check_mtu(int fd)
{
	unsigned char packet[1473] = {};
	int mtu, mode = IP_PMTUDISC_DO;
	socklen_t size = sizeof(mtu);

	CHECK(!setsockopt(fd, IPPROTO_IP, IP_MTU_DISCOVER, &mode, sizeof(mode)));
	CHECK(!getsockopt(fd, IPPROTO_IP, IP_MTU, &mtu, &size) && size == sizeof(mtu) && mtu == 1500);
	CHECK(send(fd, packet, sizeof(packet), 0) < 0 && errno == EMSGSIZE);
}

/* Leave the original sockets and remote Linux stack alive while the
 * virtual board withdraws the service. No manual down or route deletion. */
static void drop_link(int udp, int peer, const struct sockaddr_in *server,
		      const struct guest_lease *lease, const char *fault)
{
	const struct uf_route_plan withdrawn = { .peer = server->sin_addr, .resolver = lease->dns };
	struct ifreq req = { .ifr_name = "pon0.600" };
	struct pollfd pfd = { .fd = peer, .events = POLLIN };
	const char *code, *cause;
	int event, probe;
	unsigned long long start, closed;

	if (!strcmp(fault, "los")) {
		code = "29\n";
		cause = "LOS";
	} else if (!strcmp(fault, "supply")) {
		code = "32\n";
		cause = "supply loss";
	} else if (!strcmp(fault, "watchdog")) {
		code = "36\n";
		cause = "supervision timeout";
	} else {
		CHECK(!strcmp(fault, "isolation"));
		code = "34\n";
		cause = "isolation loss";
	}
	CHECK(!ioctl(udp, SIOCGIFFLAGS, &req) && (req.ifr_flags & IFF_UP));
	transfer(udp, peer, 64, 7);
	event = open("/sys/module/onu_lab/parameters/event", O_WRONLY);
	start = clock_ns();
	CHECK(event >= 0 && write(event, code, 3) == 3);
	close(event);
	CHECK(!ioctl(udp, SIOCGIFFLAGS, &req) && !(req.ifr_flags & IFF_UP));
	closed = clock_ns();
	CHECK(!uf_route_check(&withdrawn, uf_route_lookup));
	CHECK(send(udp, "after", 5, 0) < 0);
	CHECK(!poll(&pfd, 1, 120));
	/* The peer still has the route and the ARP entry. A packet sent
	 * from that side must not reach the old local socket either. */
	CHECK(send(peer, "old", 3, 0) == 3);
	pfd.fd = udp;
	CHECK(!poll(&pfd, 1, 120));
	probe = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(probe >= 0 && connect(probe, (const void *)server, sizeof(*server)) < 0 &&
	      errno == ENETUNREACH);
	close(probe);
	CHECK(!uf_route_check(&withdrawn, uf_route_lookup));
	printf("fib=v1 withdrawn %s closed_ns=%llu peer=absent dns=absent lookups=8\n", fault, closed);
	printf("Path outage %s start_ns=%llu closed_ns=%llu\n", fault, start, closed);
	printf("Guest VLAN 600 lost its route and stopped forwarding on %s.\n", cause);
}

#include "guest_ipoe.h"

int main(int argc, char **argv)
{
	const char *local = "pon0", *wan = "ufwan0", *a = "192.0.2.1", *b = "192.0.2.2";
	struct sockaddr_in client = { .sin_family = AF_INET, .sin_port = htons(41234) };
	struct sockaddr_in server = { .sin_family = AF_INET, .sin_port = htons(41235) };
	int base, remote, udp, peer, tcp, listener, accepted;
	struct guest_lease lease;
	unsigned int round = 0, generation = 0;
	int dhcp = -1, lost = 0, handoff = 0;
	unsigned long long up, down;
	struct tcp_info reads[3][2];
	unsigned long long boundaries[3];

	alarm(35);
	CHECK(!access("/sys/devices/uf-virtual-rtl9607c", F_OK));
	if (argc == 2 && !strcmp(argv[1], "ipoe-idle"))
		return ipoe_idle();
	if (argc == 2 && !strcmp(argv[1], "lan"))
		return lan_exchange();
	if (argc == 2 && strcmp(argv[1], "303"))
		return lease_event(argv[1]);
	if (argc == 3 && !strcmp(argv[1], "handoff")) {
		CHECK(!access("/usr/bin/uf-ipoe", X_OK));
		handoff = 1;
		if (!strcmp(argv[2], "303")) {
			local = "pon0.303";
			wan = "ufwan0.303";
		} else {
			CHECK(!strcmp(argv[2], "untagged"));
		}
		b = "198.51.100.2";
	} else if (argc == 4 && !strcmp(argv[1], "600")) {
		CHECK(strlen(argv[2]) == 1 && argv[2][0] >= '1' && argv[2][0] <= '8');
		round = argv[2][0] - '0';
		lost = strcmp(argv[3], "normal") && strcmp(argv[3], "keep");
		local = WAN_NAME;
		wan = "ufwan0.600";
		b = "198.51.100.2";
	} else if (argc == 2 && !strcmp(argv[1], "303")) {
		local = "pon0.303";
		wan = "ufwan0.303";
		a = "203.0.113.1";
		b = "203.0.113.2";
	} else {
		CHECK(argc == 1);
	}
	if (!round)
		CHECK(inet_pton(AF_INET, a, &client.sin_addr) == 1);
	CHECK(inet_pton(AF_INET, b, &server.sin_addr) == 1);
	base = open("/proc/self/ns/net", O_RDONLY);
	CHECK(base >= 0 && !unshare(CLONE_NEWNET));
	remote = open("/proc/self/ns/net", O_RDONLY);
	CHECK(remote >= 0 && !setns(base, CLONE_NEWNET));
	move_peer(wan, remote);
	CHECK(!if_nametoindex(wan));
	CHECK(!setns(remote, CLONE_NEWNET) && !if_nametoindex("pon0"));
	peer = endpoint(wan, &server, SOCK_DGRAM);
	if (handoff || (lost && !access("/usr/bin/uf-ipoe", X_OK))) {
		dhcp = dhcp_server(wan);
		CHECK(!setns(base, CLONE_NEWNET));
		if (handoff)
			ipoe_handoff(base, remote, dhcp, server, local, argv[2]);
		else
			ipoe_session(base, remote, peer, dhcp, server, argv[3]);
		CHECK(!setns(remote, CLONE_NEWNET));
		move_peer(wan, base);
		return 0;
	}
	listener = endpoint(wan, &server, SOCK_STREAM);
	CHECK(!listen(listener, 1));
	if (round)
		dhcp = dhcp_server(wan);
	CHECK(!setns(base, CLONE_NEWNET));
	if (round) {
		generation = acquire_lease(dhcp, round, &lease);
		client.sin_addr = lease.ip;
	}
	udp = endpoint(local, &client, SOCK_DGRAM);
	tcp = endpoint(local, &client, SOCK_STREAM);
	if (round)
		CHECK(wan_sample(1, 1, 1) == generation);
	CHECK(!connect(peer, (struct sockaddr *)&client, sizeof(client)));
	CHECK(!connect(udp, (struct sockaddr *)&server, sizeof(server)));
	path_snapshot(base, remote, local, "before");
	check_mtu(udp);
	check_mtu(peer);
	/* Resolve the assigned pon0 MAC through a flooded ARP request. */
	transfer(peer, udp, 1472, 241);
	transfer(udp, peer, 1472, 42);
	printf("Path ready %s dhcp=%u ifindex=%u mtu=1500 rejected=1501 ns=%llu\n",
	       local, round, if_nametoindex(local), clock_ns());
	CHECK(!connect(tcp, (struct sockaddr *)&server, sizeof(server)));
	accepted = accept(listener, NULL, NULL);
	CHECK(accepted >= 0);
	boundaries[0] = tcp_boundary(tcp, accepted, reads[0]);
	up = transfer(tcp, accepted, 32768, 17);
	down = transfer(accepted, tcp, 32768, 131);
	boundaries[1] = tcp_boundary(tcp, accepted, reads[1]);
	measure_path(udp, peer, local, up, down);
	duplex(udp, peer, 0, clock_ns());
	duplex(tcp, accepted, 1, clock_ns());
	boundaries[2] = tcp_boundary(tcp, accepted, reads[2]);
	tcp_account(local, reads, boundaries);
	routed_dns(base, remote, local, client, server, round ? &lease : NULL,
		   lost ? KEEP_ROUTE : REMOVE_ROUTE);
	path_snapshot(base, remote, local, "after");
	if (lost) {
		/* The peer is unreachable after withdrawal. Abort both test
		 * endpoints instead of leaving a FIN to retry in the next
		 * generation. */
		struct linger abort_close = { .l_onoff = 1, .l_linger = 0 };

		drop_link(udp, peer, &server, &lease, argv[3]);
		CHECK(!setsockopt(tcp, SOL_SOCKET, SO_LINGER, &abort_close, sizeof(abort_close)));
		CHECK(!setsockopt(accepted, SOL_SOCKET, SO_LINGER, &abort_close, sizeof(abort_close)));
	}
	close(accepted);
	close(tcp);
	close(listener);
	close(udp);
	close(peer);
	if (round)
		retire_lease(&lease, generation, round, lost);
	if (round == 1)
		lease_timer_test(base, remote, dhcp, generation);
	if (round)
		close(dhcp);
	printf("Guest %s verified MTU, routed DNS, route removal and management isolation.\n", local);
	CHECK(!setns(remote, CLONE_NEWNET));
	move_peer(wan, base);
	CHECK(!setns(base, CLONE_NEWNET));
	close(remote);
	close(base);
	printf("Guest %s IP passed: ARP, UDP 1472 and TCP 32768 bytes each way.\n", local);
	return 0;
}
