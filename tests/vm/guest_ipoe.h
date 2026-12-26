/* SPDX-License-Identifier: GPL-2.0-only */
/* Candidate only. Leave the client address, routes and resolver entirely
 * to the verified /usr/bin/uf-ipoe and its MIPS udhcpc callback. */
#include <sys/mount.h>
#include <sys/stat.h>

#define ORIGINAL_DNS "/tmp/resolv.conf.d/resolv.conf.auto"
#define IPOE_LEASE "uf-ipoe: IPv4 lease, default route and DNS installed on pon0.600.\n"
#define IPOE_WAIT "uf-ipoe: Waiting for a newer GPON grant.\n"

static pid_t ipoe_start(FILE **ready, const char *mode, const char *service)
{
	static const char *const mounts[] = { "/dev", "/proc", "/sys" };
	static const char *const paths[] = {
		"/bin", "/lib", "/lib64", "/mips", "/usr", "/etc", "/tmp", "/init", "/qemu"
	};
	pid_t child;
	int pipefd[2];

	fflush(stdout);
	if (ready)
		CHECK(!pipe2(pipefd, O_CLOEXEC));
	child = fork();
	CHECK(child >= 0);
	if (child) {
		if (ready) {
			close(pipefd[1]);
			*ready = fdopen(pipefd[0], "r");
			CHECK(*ready);
		}
		return child;
	}
	if (ready)
		CHECK(dup2(pipefd[1], STDOUT_FILENO) == STDOUT_FILENO);

	/* initramfs rootfs is not listed as tmpfs in /proc/mounts. Give
	 * the unmodified script a real tmpfs root with the guest's live
	 * procfs, sysfs and shared temporary files. No host mounts. */
	CHECK(!unshare(CLONE_NEWNS));
	CHECK(!mount("tmpfs", "/ram", "tmpfs", 0, NULL) && !chdir("/ram"));
	for (size_t i = 0; i < sizeof(mounts) / sizeof(mounts[0]); i++) {
		const char *relative = mounts[i] + 1;

		CHECK(!mkdir(relative, 0755));
		CHECK(!mount(mounts[i], relative, NULL, MS_BIND, NULL));
	}
	CHECK(!mkdir("image", 0755) && !mount("/", "image", NULL, MS_BIND, NULL));
	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		char target[32];

		CHECK(snprintf(target, sizeof(target), "image%s", paths[i]) < (int)sizeof(target));
		CHECK(!symlink(target, paths[i] + 1));
	}
	CHECK(!chroot(".") && !chdir("/"));
	execl("/usr/bin/uf-ipoe", "uf-ipoe", mode, service, NULL);
	_exit(127);
}

static void ipoe_restored(void)
{
	char link[128];

	CHECK(readlink("/tmp/resolv.conf", link, sizeof(link)) == sizeof(ORIGINAL_DNS) - 1);
	CHECK(!memcmp(link, ORIGINAL_DNS, sizeof(ORIGINAL_DNS) - 1));
}

static void ipoe_progress(const char *name, unsigned int vid, unsigned int generation,
			  const char *mode, const char *phase)
{
	unsigned int index = if_nametoindex(name);
	char line[128], expected[128];

	CHECK(index);
	read_attribute("/tmp/uf-ipoe/state", line, sizeof(line));
	snprintf(expected, sizeof(expected), "ipoe=v1 generation=%u vid=%u index=%u mode=%s phase=%s\n",
		 generation, vid, index, mode, phase);
	CHECK(!strcmp(line, expected));
}

static void ipoe_stopped(pid_t child, unsigned int generation)
{
	int status;

	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == !generation);
	CHECK(access("/tmp/uf-ipoe", F_OK) && errno == ENOENT);
	ipoe_restored();
	CHECK(wan_read(!!generation, 0, 0, generation ? "Reconnect stopped" : "IPoE stopped") == generation);
}

static int ipoe_idle(void)
{
	CHECK(!mkdir("/ram", 0755));
	CHECK(!wan_read(0, 0, 0, "IPoE idle"));
	ipoe_stopped(ipoe_start(NULL, "run", "600"), 0);
	return 0;
}

/* Use the address returned by the isolated DNS exchange. Neither the
 * client nor its sockets get a forced source address or output device. */
static void ipoe_tcp(int base, int remote, struct in_addr address, struct in_addr source, int again)
{
	struct sockaddr_in host = { .sin_family = AF_INET, .sin_port = htons(again ? 8080 : 80),
				    .sin_addr = address };
	struct sockaddr_in origin;
	socklen_t len = sizeof(origin);
	int listener, tcp, accepted;

	CHECK(!setns(remote, CLONE_NEWNET));
	if (!again)
		guest_address("add", address, "/32", "lo");
	listener = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(listener >= 0 && !bind(listener, (void *)&host, sizeof(host)) && !listen(listener, 1));
	CHECK(!setns(base, CLONE_NEWNET));
	tcp = socket(AF_INET, SOCK_STREAM, 0);
	CHECK(tcp >= 0 && !connect(tcp, (void *)&host, sizeof(host)));
	accepted = accept(listener, (void *)&origin, &len);
	CHECK(accepted >= 0 && origin.sin_addr.s_addr == source.s_addr);
	transfer(tcp, accepted, 32768, 17);
	transfer(accepted, tcp, 32768, 131);
	close(accepted);
	close(tcp);
	close(listener);
}

/* Launching the nested MIPS shell and applets can take longer than the
 * DHCP exchange. Allow for guest scheduling before the first DISCOVER.
 * A closed status pipe still fails immediately, with no client restart. */
static void ipoe_discover_wait(struct pollfd wait[2])
{
	int count = poll(wait, 2, 120000);

	if (!count)
		errno = ETIMEDOUT;
	else if (count > 0 && (count != 1 || wait[0].revents != POLLIN))
		errno = EPIPE;
	CHECK(count == 1 && wait[0].revents == POLLIN);
}

/* The multi-service grant has native traffic and several VIDs. The client
 * must keep the parent up, create VID 303 itself, and leave boot VID 600
 * untouched. The dedicated peer only offers DHCP on the selected path. */
static void ipoe_handoff(int base, int remote, int dhcp, struct sockaddr_in server,
			 const char *name, const char *service)
{
	struct guest_lease offer = make_offer(103, 53, 180);
	struct sockaddr_in client = { .sin_family = AF_INET, .sin_addr = offer.ip };
	struct ifreq req = { .ifr_name = "pon0" };
	struct pollfd wait[] = { { .fd = dhcp, .events = POLLIN }, { .events = POLLIN } };
	unsigned int parent = if_nametoindex("pon0"), index, native = !strcmp(name, "pon0");
	unsigned int boot = if_nametoindex(WAN_NAME);
	char line[1024], expected[160];
	struct in_addr host;
	int fd, status;
	FILE *ready;
	pid_t child;

	alarm(240);
	CHECK(parent && (native || (boot && !if_nametoindex(name))));
	CHECK(wan_read(!native, 0, 0, NULL) == (native ? 0 : 9));
	fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	CHECK(fd >= 0 && !ioctl(fd, SIOCGIFHWADDR, &req));
	require_no_route(offer.router);
	require_no_route(offer.dns);
	printf("Handoff begin %s parent=%u\n", name, parent);
	child = ipoe_start(&ready, native ? "await" : "run", service);
	wait[1].fd = fileno(ready);
	if (native) {
		int marker;

		CHECK(fgets(line, sizeof(line), ready) &&
		      !strcmp(line, "uf-ipoe: Waiting for the first GPON grant.\n"));
		read_attribute("/tmp/uf-ipoe/state", line, sizeof(line));
		CHECK(!strcmp(line, "ipoe=pending request=untagged\n"));
		/* The peer is already listening before the virtual OLT provisions
		 * the service. No DISCOVER or address is allowed during the wait. */
		CHECK(!poll(wait, 2, 1500) && !waitpid(child, &status, WNOHANG));
		CHECK(!wan_read(0, 0, 0, NULL));
		ipoe_restored();
		require_no_route(offer.router);
		require_no_route(offer.dns);
		puts("First grant pending on pon0 without DHCP or routes.");
		fflush(stdout);
		marker = open("/tmp/ipoe-pending", O_CREAT | O_EXCL | O_WRONLY, 0600);
		CHECK(marker >= 0 && !close(marker));
	}
	ipoe_discover_wait(wait);
	CHECK(wan_read(1, 0, 0, NULL) == 9);
	discover(dhcp, &offer, req.ifr_hwaddr.sa_data);
	snprintf(expected, sizeof(expected),
		 "uf-ipoe: IPv4 lease, default route and DNS installed on %s.\n", name);
	CHECK(fgets(line, sizeof(line), ready) && !strcmp(line, expected));
	index = if_nametoindex(name);
	CHECK(index && (index == parent) == native && wan_read(1, 0, 0, NULL) == 9);
	read_attribute("/sys/class/net/pon0/onu_handoffs", line, sizeof(line));
	snprintf(expected, sizeof(expected), " %u:%u:1:1:1:0 ", native ? 0 : 303, index);
	CHECK(strstr(line, expected));
	ipoe_progress(name, native ? 0 : 303, 9, native ? "watch" : "run", "active");
	read_attribute("/etc/resolv.conf", line, sizeof(line));
	CHECK(!strcmp(line, "nameserver 198.18.0.53\n"));
	printf("Handoff active %s index=%u\n", name, index);
	host = routed_dns(base, remote, name, client, server, &offer, USE_DEFAULT);
	ipoe_tcp(base, remote, host, offer.ip, 0);
	CHECK(!kill(child, SIGTERM));
	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && !WEXITSTATUS(status));
	CHECK(fgetc(ready) == EOF && !ferror(ready) && !fclose(ready));
	CHECK(access("/tmp/uf-ipoe", F_OK) && errno == ENOENT);
	ipoe_restored();
	require_no_route(offer.router);
	require_no_route(offer.dns);
	require_no_route(host);
	CHECK(wan_read(1, 0, 0, NULL) == 9);
	CHECK(if_nametoindex("pon0") == parent && if_nametoindex(WAN_NAME) == boot &&
	      (native || !if_nametoindex(name)));
	CHECK(!ioctl(fd, SIOCGIFFLAGS, &req) && (req.ifr_flags & IFF_UP));
	close(fd);
	printf("Handoff verified %s DHCP DNS TCP cleanup\n", name);
}

/* The old UDP probe leaves neighbor state in the peer namespace. Waiting
 * to answer DHCP alone does not silence kernel traffic. Hold only the peer
 * VLAN down until the stale RX and copper checks have taken their samples.
 * The supervisor has no test hooks or signals. */
static void ipoe_reconnect(int base, int remote, int dhcp, pid_t child, FILE *ready,
			   unsigned int old, const char *mac, struct sockaddr_in server)
{
	const char *counter = "/sys/class/net/ufwan0/statistics/tx_packets";
	struct ifreq link = { .ifr_name = "ufwan0.600" };
	struct guest_lease fresh = make_offer(102, 54, 120);
	struct sockaddr_in client = { .sin_family = AF_INET, .sin_addr = fresh.ip };
	struct pollfd wait[] = { { .fd = dhcp, .events = POLLIN },
				 { .fd = fileno(ready), .events = POLLIN } };
	unsigned int generation;
	struct in_addr host;
	int marker, status;
	char line[128], before[32], after[32];

	CHECK(!waitpid(child, &status, WNOHANG));
	CHECK(!poll(wait, 2, 100));
	/* The DHCP socket belongs to the peer's network namespace. */
	CHECK(!ioctl(dhcp, SIOCGIFFLAGS, &link) && (link.ifr_flags & IFF_UP));
	link.ifr_flags &= ~IFF_UP;
	CHECK(!ioctl(dhcp, SIOCSIFFLAGS, &link));
	CHECK(!ioctl(dhcp, SIOCGIFFLAGS, &link) && !(link.ifr_flags & IFF_UP));
	read_attribute(counter, before, sizeof(before));
	fflush(stdout);
	marker = open("/tmp/ipoe-withdrawn", O_CREAT | O_EXCL | O_WRONLY, 0600);
	CHECK(marker >= 0 && !close(marker));
	for (int i = 0; access("/tmp/ipoe-resumed", F_OK); i++) {
		CHECK(errno == ENOENT && i < 1200 && !waitpid(child, &status, WNOHANG));
		usleep(50000);
	}
	read_attribute(counter, after, sizeof(after));
	CHECK(!strcmp(before, after));
	link.ifr_flags |= IFF_UP;
	CHECK(!ioctl(dhcp, SIOCSIFFLAGS, &link));
	ipoe_discover_wait(wait);
	generation = wan_read(1, 1, 0, "Reconnect discover");
	CHECK(generation > old);
	discover(dhcp, &fresh, mac);
	CHECK(fgets(line, sizeof(line), ready) && !strcmp(line, IPOE_LEASE));
	read_attribute("/etc/resolv.conf", line, sizeof(line));
	CHECK(!strcmp(line, "nameserver 198.18.0.54\n") && !waitpid(child, &status, WNOHANG));
	CHECK(wan_read(1, 1, 1, "Reconnect active") == generation);
	ipoe_progress(WAN_NAME, 600, generation, "watch", "active");
	host = routed_dns(base, remote, WAN_NAME, client, server, &fresh, USE_DEFAULT);
	ipoe_tcp(base, remote, host, fresh.ip, 1);
	CHECK(wan_read(1, 1, 1, NULL) == generation);
	CHECK(!kill(child, SIGTERM));
	ipoe_stopped(child, generation);
	require_no_route(fresh.router);
	require_no_route(fresh.dns);
	require_no_route(host);
	puts("Reconnect verified: same supervisor, fresh DHCP address and DNS, TCP and clean stop.");
}

static void ipoe_session(int base, int remote, int peer, int dhcp, struct sockaddr_in server,
			 const char *fault)
{
	struct guest_lease offer = make_offer(101, 53, 120);
	struct sockaddr_in client;
	struct in_addr host;
	socklen_t length = sizeof(client);
	struct ifreq req = { .ifr_name = WAN_NAME };
	struct pollfd wait[] = { { .fd = dhcp, .events = POLLIN }, { .events = POLLIN } };
	struct uf_route_path path;
	unsigned int generation;
	char line[128];
	pid_t child;
	FILE *ready;
	int udp, watch = !strcmp(fault, "watchdog");

	alarm(watch ? 480 : 240);
	printf("IPoE begin %s\n", fault);
	udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	CHECK(udp >= 0 && !ioctl(udp, SIOCGIFHWADDR, &req));
	generation = wan_read(1, 0, 0, "IPoE ready");
	require_no_route(offer.router);
	require_no_route(offer.dns);
	path_snapshot(base, remote, WAN_NAME, "before");
	child = ipoe_start(&ready, watch ? "watch" : "run", watch ? "auto" : "600");
	wait[1].fd = fileno(ready);
	ipoe_discover_wait(wait);
	discover(dhcp, &offer, req.ifr_hwaddr.sa_data);
	CHECK(fgets(line, sizeof(line), ready));
	CHECK(!strcmp(line, IPOE_LEASE));
	fputs(line, stdout);
	read_attribute("/etc/resolv.conf", line, sizeof(line));
	CHECK(!strcmp(line, "nameserver 198.18.0.53\n"));
	CHECK(wan_read(1, 1, 1, "IPoE active") == generation);
	ipoe_progress(WAN_NAME, 600, generation, watch ? "watch" : "run", "active");
	CHECK(!connect(udp, (void *)&server, sizeof(server)));
	CHECK(!getsockname(udp, (void *)&client, &length) && client.sin_addr.s_addr == offer.ip.s_addr);
	CHECK(!connect(peer, (void *)&client, sizeof(client)));
	check_mtu(udp);
	check_mtu(peer);
	transfer(udp, peer, 1472, 42);
	transfer(peer, udp, 1472, 241);
	host = routed_dns(base, remote, WAN_NAME, client, server, &offer, USE_DEFAULT);
	ipoe_tcp(base, remote, host, offer.ip, 0);
	CHECK(wan_sample(1, 1, 1) == generation);
	path_snapshot(base, remote, WAN_NAME, "after");
	puts("IPoE default route verified: DHCP, UDP 1472, DNS and TCP 32768 each way.");
	fflush(stdout);

	drop_link(udp, peer, &server, &offer, fault);
	require_no_route(host);
	if (watch) {
		CHECK(fgets(line, sizeof(line), ready) && !strcmp(line, IPOE_WAIT));
		fputs(line, stdout);
		ipoe_restored();
		CHECK(!access("/tmp/uf-ipoe", F_OK) && !wan_read(0, 0, 0, "IPoE waiting"));
		ipoe_progress(WAN_NAME, 600, generation, "watch", "waiting");
	} else {
		ipoe_stopped(child, 0);
	}
	require_no_route(offer.router);
	require_no_route(offer.dns);
	require_no_route(host);
	CHECK(inet_pton(AF_INET, "192.168.58.2", &host) == 1);
	CHECK(!uf_route_lookup(host, 1, &path) && path.index == if_nametoindex("ufpeer0") &&
	      !path.gateway.s_addr);
	puts("IPoE withdrawal verified: WAN closed, lease cleared, DNS restored, LAN preserved.");
	if (watch)
		ipoe_reconnect(base, remote, dhcp, child, ready, generation, req.ifr_hwaddr.sa_data, server);
	CHECK(fgetc(ready) == EOF && !ferror(ready) && !fclose(ready));
}
