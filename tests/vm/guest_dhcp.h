/* SPDX-License-Identifier: GPL-2.0-only */
/* Guest-only DHCPv4 fixture. The server socket belongs to the isolated
 * ufwan0.600 namespace. The image's udhcpc runs on the other side of the
 * virtual PON. No socket, lease file or script runs on the host. */
#include <signal.h>
#include <sys/un.h>
#include <sys/wait.h>

#define WAN_NAME "pon0.600"
#define TIMER_LEASE 32

struct guest_lease {
	struct in_addr ip, router, dns;
	unsigned int seconds;
};

enum event_kind { DECONFIG, BOUND, RENEW };
struct lease_notice {
	enum event_kind kind;
	struct guest_lease lease;
};

static const struct sockaddr_un events = {
	.sun_family = AF_UNIX, .sun_path = "/tmp/uf-dhcp-events"
};

/* Use datagrams so multiple callbacks cannot overwrite an unread event.
 * Both the listener and udhcpc live in the disposable, diskless guest. */
static int lease_event(const char *event)
{
	struct lease_notice msg = { .kind = DECONFIG };
	struct guest_lease *lease = &msg.lease;
	int fd;

	CHECK(getenv("interface") && !strcmp(getenv("interface"), WAN_NAME));
	if (strcmp(event, "deconfig")) {
		CHECK(!strcmp(event, "bound") || !strcmp(event, "renew"));
		msg.kind = !strcmp(event, "bound") ? BOUND : RENEW;
		CHECK(getenv("lease") && (!strcmp(getenv("lease"), "120") ||
					  !strcmp(getenv("lease"), "32")));
		lease->seconds = atoi(getenv("lease"));
		CHECK(getenv("subnet") && !strcmp(getenv("subnet"), "255.255.255.0"));
		CHECK(getenv("serverid") && !strcmp(getenv("serverid"), "198.51.100.2"));
		CHECK(getenv("ip") && inet_pton(AF_INET, getenv("ip"), &lease->ip) == 1);
		CHECK(getenv("router") && inet_pton(AF_INET, getenv("router"), &lease->router) == 1);
		CHECK(getenv("dns") && inet_pton(AF_INET, getenv("dns"), &lease->dns) == 1);
	}
	fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	CHECK(fd >= 0 && sendto(fd, &msg, sizeof(msg), 0, (const void *)&events,
				sizeof(events)) == sizeof(msg));
	close(fd);
	return 0;
}

static void read_event(int fd, enum event_kind expected, const struct guest_lease *offer,
		       struct guest_lease *actual)
{
	struct lease_notice msg;

	CHECK(recv(fd, &msg, sizeof(msg), MSG_TRUNC) == sizeof(msg));
	CHECK(msg.kind == expected);
	if (expected == DECONFIG)
		return;
	CHECK(msg.lease.ip.s_addr == offer->ip.s_addr && msg.lease.router.s_addr == offer->router.s_addr &&
	      msg.lease.dns.s_addr == offer->dns.s_addr && msg.lease.seconds == offer->seconds);
	*actual = msg.lease;
}

static pid_t start_client(int *notices, int persistent)
{
	struct timeval timeout = { .tv_sec = 8 };
	pid_t child;

	*notices = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	CHECK(*notices >= 0 && !bind(*notices, (const void *)&events, sizeof(events)));
	CHECK(!setsockopt(*notices, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	child = fork();
	CHECK(child >= 0);
	if (!child) {
		alarm(persistent ? 95 : 18);
		execl("/bin/udhcpc", "udhcpc", persistent ? "-f" : "-fq", "-n", "-B",
		      "-t", persistent ? "15" : "3", "-T", "2", "-i", WAN_NAME, "-s", "/ip-test", NULL);
		_exit(127);
	}
	read_event(*notices, DECONFIG, NULL, NULL);
	return child;
}

static void finish_client(int notices, pid_t client)
{
	int status;
	struct pollfd pfd = { .fd = notices, .events = POLLIN };

	CHECK(waitpid(client, &status, 0) == client && !status);
	CHECK(!poll(&pfd, 1, 0));
	close(notices);
	CHECK(!unlink(events.sun_path));
}

static void read_attribute(const char *path, char *line, size_t size)
{
	/* The read-only attribute uses rtnl_trylock(). A DHCP address
	 * notification may still hold RTNL. Retry only an initial EBUSY,
	 * never a partial, malformed or contradictory observation. */
	for (unsigned int attempt = 0; ; attempt++) {
		FILE *f = fopen(path, "r");

		CHECK(f);
		if (fgets(line, size, f)) {
			CHECK(!ferror(f) && fgetc(f) == EOF && !ferror(f) && !fclose(f));
			break;
		}
		CHECK(errno == EBUSY && ferror(f) && attempt < 9);
		CHECK(!fclose(f));
		usleep(10000);
	}
}

static unsigned int wan_read(unsigned int active, unsigned int up, unsigned int count,
			     const char *prefix)
{
	unsigned int index, generation, allowed, running, carrier, ipv4, stale;
	char line[160];
	int end;

	read_attribute("/sys/class/net/pon0/onu_wan", line, sizeof(line));
	CHECK(sscanf(line, "wan=v2 vid=600 ifindex=%u generation=%u allowed=%u "
		     "up=%u carrier=%u ipv4=%u stale=%u%n", &index, &generation, &allowed,
		     &running, &carrier, &ipv4, &stale, &end) == 7 && !strcmp(line + end, "\n"));
	CHECK(stale == (!active && count));
	CHECK(index && index == if_nametoindex(WAN_NAME));
	CHECK(!!generation == active && allowed == active && running == up &&
	      carrier == up && ipv4 == count);
	if (prefix)
		printf("%s %s", prefix, line);
	return generation;
}

static unsigned int wan_sample(unsigned int active, unsigned int up, unsigned int count)
{
	return wan_read(active, up, count, count ? "Guest WAN" : NULL);
}

static int dhcp_server(const char *name)
{
	struct timeval timeout = { .tv_sec = 8 };
	struct sockaddr_in addr = { .sin_family = AF_INET, .sin_port = htons(67) };
	int yes = 1, fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	CHECK(fd >= 0 && !setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, name, strlen(name)+1));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes)));
	CHECK(!setsockopt(fd, IPPROTO_IP, IP_PKTINFO, &yes, sizeof(yes)));
	CHECK(!setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
	CHECK(!bind(fd, (void *)&addr, sizeof(addr)));
	return fd;
}

static void check_request(const unsigned char *buf, size_t len, int type, int numbered,
			  const struct guest_lease *offer)
{
	int message = 0, address = 0, server = 0;
	size_t pos = 240;

	CHECK(pos < len && buf[pos] == 53);
	while (pos < len) {
		unsigned int code = buf[pos++], size;

		if (!code)
			continue;
		if (code == 255) {
			CHECK(message);
			if (type == 1)
				CHECK(!server);
			else if (type == 7)
				CHECK(!address && server);
			else if (numbered)
				CHECK(!address && !server);
			else
				CHECK(address && server);
			return;
		}
		CHECK(pos < len);
		size = buf[pos++];
		CHECK(size <= len - pos);
		if (code == 53) {
			CHECK(!message && size == 1 && buf[pos] == type);
			message = 1;
		} else if (code == 50) {
			/* A new DISCOVER may suggest the expired address. */
			CHECK(!address && size == 4 &&
			      (type == 1 || !memcmp(buf + pos, &offer->ip, 4)));
			address = 1;
		} else if (code == 54) {
			CHECK(!server && size == 4 && !memcmp(buf + pos, &offer->router, 4));
			server = 1;
		}
		pos += size;
	}
	CHECK(0); /* Missing END. */
}

/* A client that does not ask for a broadcast answer gets it at the address of
 * the offer, before it can answer ARP for it. */
static void introduce(int fd, struct in_addr ip, const char *mac)
{
	struct arpreq req = { .arp_flags = ATF_COM };
	struct sockaddr_in to = { .sin_family = AF_INET, .sin_addr = ip };
	socklen_t len = sizeof(req.arp_dev);

	memcpy(&req.arp_pa, &to, sizeof(to));
	req.arp_ha.sa_family = ARPHRD_ETHER;
	memcpy(req.arp_ha.sa_data, mac, 6);
	CHECK(!getsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, req.arp_dev, &len));
	CHECK(!ioctl(fd, SIOCSARP, &req));
}

/* Return the actual IP destination of the request. The renewal is unicast,
 * while rebinding must still work after the selected server stops replying. */
static int dhcp_exchange(int fd, const struct guest_lease *offer, const char *mac,
			 unsigned char xid[4], int type, int numbered, int reply)
{
	struct sockaddr_in src, dest = { .sin_family = AF_INET, .sin_port = htons(68) };
	unsigned char rx[1500], tx[300] = { 2, 1, 6 };
	unsigned char options[] = {
		53, 1, type == 1 ? 2 : 5, 54, 4, 0, 0, 0, 0,
		51, 4, 0, 0, 0, 0, 1, 4, 255, 255, 255, 0,
		3, 4, 0, 0, 0, 0, 6, 4, 0, 0, 0, 0, 255
	};
	struct iovec iov = { .iov_base = rx, .iov_len = sizeof(rx) };
	union { struct cmsghdr align; unsigned char data[CMSG_SPACE(sizeof(struct in_pktinfo))]; } control;
	struct msghdr msg = {
		.msg_name = &src, .msg_namelen = sizeof(src), .msg_iov = &iov, .msg_iovlen = 1,
		.msg_control = control.data, .msg_controllen = sizeof(control.data),
	};
	struct cmsghdr *cmsg;
	struct in_pktinfo info;
	uint32_t duration = htonl(offer->seconds);
	int broadcast;
	ssize_t len = recvmsg(fd, &msg, MSG_TRUNC);

	CHECK(len >= 244 && len <= (ssize_t)sizeof(rx) && !(msg.msg_flags & MSG_CTRUNC));
	cmsg = CMSG_FIRSTHDR(&msg);
	CHECK(cmsg && cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO &&
	      cmsg->cmsg_len == CMSG_LEN(sizeof(info)));
	memcpy(&info, CMSG_DATA(cmsg), sizeof(info));
	broadcast = info.ipi_addr.s_addr == INADDR_BROADCAST;
	CHECK(broadcast || info.ipi_addr.s_addr == offer->router.s_addr);
	CHECK(src.sin_port == htons(68));
	CHECK(!memcmp(rx, "\x01\x01\x06", 3) && !memcmp(rx + 28, mac, 6));
	CHECK(!memcmp(rx + 236, "\x63\x82\x53\x63", 4));
	check_request(rx, len, type, numbered, offer);
	if (numbered) {
		CHECK(src.sin_addr.s_addr == offer->ip.s_addr || (broadcast && !src.sin_addr.s_addr));
		CHECK(!memcmp(rx + 12, &offer->ip, 4));
	} else {
		CHECK(broadcast && !src.sin_addr.s_addr);
		CHECK(!memcmp(rx + 12, "\0\0\0\0", 4));
		if (type == 1)
			memcpy(xid, rx + 4, 4);
		else
			CHECK(!memcmp(xid, rx + 4, 4));
	}
	if (!reply)
		return broadcast;
	if (!numbered && !(rx[10] & 0x80))
		introduce(fd, offer->ip, mac);
	dest.sin_addr.s_addr = numbered || !(rx[10] & 0x80) ? offer->ip.s_addr : INADDR_BROADCAST;
	memcpy(tx + 4, rx + 4, 4);
	tx[10] = rx[10] & 0x80;
	memcpy(tx + 16, &offer->ip, 4);
	memcpy(tx + 28, mac, 6);
	memcpy(tx + 236, rx + 236, 4);
	memcpy(options + 5, &offer->router, 4);
	memcpy(options + 11, &duration, 4);
	memcpy(options + 23, &offer->router, 4);
	memcpy(options + 29, &offer->dns, 4);
	memcpy(tx + 240, options, sizeof(options));
	CHECK(sendto(fd, tx, sizeof(tx), 0, (void *)&dest, sizeof(dest)) == sizeof(tx));
	return broadcast;
}

static struct guest_lease make_offer(unsigned int suffix, unsigned int dns, unsigned int seconds)
{
	struct guest_lease offer = { .seconds = seconds };

	CHECK(inet_pton(AF_INET, "198.51.100.2", &offer.router) == 1);
	CHECK(inet_pton(AF_INET, "198.18.0.0", &offer.dns) == 1);
	offer.ip.s_addr = htonl((ntohl(offer.router.s_addr) & 0xffffff00) | suffix);
	offer.dns.s_addr = htonl(ntohl(offer.dns.s_addr) | dns);
	return offer;
}

static void discover(int fd, const struct guest_lease *offer, const char *mac)
{
	unsigned char xid[4];

	dhcp_exchange(fd, offer, mac, xid, 1, 0, 1);
	dhcp_exchange(fd, offer, mac, xid, 3, 0, 1);
}

static unsigned int open_wan(char mac[6])
{
	struct ifreq req = { .ifr_name = WAN_NAME };
	int sock = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);

	CHECK(sock >= 0 && !ioctl(sock, SIOCGIFFLAGS, &req));
	req.ifr_flags |= IFF_UP;
	CHECK(!ioctl(sock, SIOCSIFFLAGS, &req));
	CHECK(!ioctl(sock, SIOCGIFHWADDR, &req));
	memcpy(mac, req.ifr_hwaddr.sa_data, 6);
	close(sock);
	return wan_sample(1, 1, 0);
}

static unsigned int acquire_lease(int fd, unsigned int round, struct guest_lease *lease)
{
	struct guest_lease offer = make_offer(100 + round, 53, 120);
	char mac[6];
	unsigned int generation = open_wan(mac);
	int notices;
	pid_t client = start_client(&notices, 0);

	discover(fd, &offer, mac);
	read_event(notices, BOUND, &offer, lease);
	finish_client(notices, client);
	CHECK(wan_sample(1, 1, 0) == generation);
	return generation;
}

static void require_no_route(struct in_addr address)
{
	struct sockaddr_in target = { .sin_family = AF_INET, .sin_port = htons(53),
				      .sin_addr = address };
	int fd = socket(AF_INET, SOCK_DGRAM, 0);

	CHECK(fd >= 0 && connect(fd, (void *)&target, sizeof(target)) < 0 && errno == ENETUNREACH);
	close(fd);
}

/* The VM owns this exact address. Never flush the entire interface or
 * assume that administrative down also discarded the old address. */
static void guest_address(const char *action, struct in_addr address, const char *prefix,
			  const char *name)
{
	char cidr[INET_ADDRSTRLEN + 3];
	int status;
	pid_t child;

	CHECK(inet_ntop(AF_INET, &address, cidr, INET_ADDRSTRLEN));
	CHECK(strlen(cidr) + strlen(prefix) < sizeof(cidr));
	strcat(cidr, prefix);
	child = fork();
	CHECK(child >= 0);
	if (!child) {
		execl("/bin/ip", "ip", "addr", action, cidr, "dev", name, NULL);
		_exit(127);
	}
	CHECK(waitpid(child, &status, 0) == child && !status);
}

static void retire_lease(const struct guest_lease *lease, unsigned int generation,
			 unsigned int round, int lost)
{
	CHECK(wan_sample(!lost, !lost, 1) == (lost ? 0 : generation));
	require_no_route(lease->dns);
	guest_address("del", lease->ip, "/24", WAN_NAME);
	CHECK(wan_sample(!lost, !lost, 0) == (lost ? 0 : generation));
	require_no_route(lease->router);
	require_no_route(lease->dns);
	printf("Guest DHCP 600 round=%u generation=%u lease=120 dns=ok cleanup=ok retired=%d\n",
	       round, generation, lost);
}
