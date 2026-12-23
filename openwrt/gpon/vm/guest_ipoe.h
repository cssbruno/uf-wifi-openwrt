/* SPDX-License-Identifier: GPL-2.0-only */
/* Candidate only. Leave the client address, routes and resolver entirely
 * to the verified /usr/bin/uf-ipoe and its MIPS udhcpc callback. */
#include <sys/mount.h>
#include <sys/stat.h>

#define ORIGINAL_DNS "/tmp/resolv.conf.d/resolv.conf.auto"

static pid_t ipoe_start(FILE **ready)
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
	execl("/usr/bin/uf-ipoe", "uf-ipoe", "run", "600", NULL);
	_exit(127);
}

static void ipoe_stopped(pid_t child)
{
	char link[128];
	int status;

	CHECK(waitpid(child, &status, 0) == child && WIFEXITED(status) && WEXITSTATUS(status) == 1);
	CHECK(access("/tmp/uf-ipoe", F_OK) && errno == ENOENT);
	CHECK(readlink("/tmp/resolv.conf", link, sizeof(link)) == sizeof(ORIGINAL_DNS) - 1);
	CHECK(!memcmp(link, ORIGINAL_DNS, sizeof(ORIGINAL_DNS) - 1));
	CHECK(!wan_read(0, 0, 0, "IPoE stopped"));
}

static int ipoe_idle(void)
{
	CHECK(!mkdir("/ram", 0755));
	CHECK(!wan_read(0, 0, 0, "IPoE idle"));
	ipoe_stopped(ipoe_start(NULL));
	return 0;
}

/* Use the address returned by the isolated DNS exchange. Neither the
 * client nor its sockets get a forced source address or output device. */
static void ipoe_tcp(int base, int remote, struct in_addr address, struct in_addr source)
{
	struct sockaddr_in host = { .sin_family = AF_INET, .sin_port = htons(80), .sin_addr = address };
	struct sockaddr_in origin;
	socklen_t len = sizeof(origin);
	int listener, tcp, accepted;

	CHECK(!setns(remote, CLONE_NEWNET));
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
	int udp;

	alarm(120);
	printf("IPoE begin %s\n", fault);
	udp = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	CHECK(udp >= 0 && !ioctl(udp, SIOCGIFHWADDR, &req));
	generation = wan_read(1, 0, 0, "IPoE ready");
	require_no_route(offer.router);
	require_no_route(offer.dns);
	path_snapshot(base, remote, WAN_NAME, "before");
	child = ipoe_start(&ready);
	/* A closed status pipe before DISCOVER means the client refused
	 * startup. Do not wait through the DHCP timeout or retry a grant. */
	wait[1].fd = fileno(ready);
	CHECK(poll(wait, 2, 45000) == 1 && wait[0].revents == POLLIN);
	discover(dhcp, &offer, req.ifr_hwaddr.sa_data);
	CHECK(fgets(line, sizeof(line), ready));
	CHECK(!strcmp(line, "uf-ipoe: IPv4 lease, default route and DNS installed on pon0.600.\n"));
	fputs(line, stdout);
	read_attribute("/etc/resolv.conf", line, sizeof(line));
	CHECK(!strcmp(line, "nameserver 198.18.0.53\n"));
	CHECK(wan_read(1, 1, 1, "IPoE active") == generation);
	CHECK(!connect(udp, (void *)&server, sizeof(server)));
	CHECK(!getsockname(udp, (void *)&client, &length) && client.sin_addr.s_addr == offer.ip.s_addr);
	CHECK(!connect(peer, (void *)&client, sizeof(client)));
	check_mtu(udp);
	check_mtu(peer);
	transfer(udp, peer, 1472, 42);
	transfer(peer, udp, 1472, 241);
	host = routed_dns(base, remote, WAN_NAME, client, server, &offer, USE_DEFAULT);
	ipoe_tcp(base, remote, host, offer.ip);
	CHECK(wan_sample(1, 1, 1) == generation);
	path_snapshot(base, remote, WAN_NAME, "after");
	puts("IPoE default route verified: DHCP, UDP 1472, DNS and TCP 32768 each way.");
	fflush(stdout);

	drop_link(udp, peer, &server, &offer, fault);
	require_no_route(host);
	ipoe_stopped(child);
	CHECK(fgetc(ready) == EOF && !ferror(ready) && !fclose(ready));
	require_no_route(offer.router);
	require_no_route(offer.dns);
	require_no_route(host);
	CHECK(inet_pton(AF_INET, "192.168.58.2", &host) == 1);
	CHECK(!uf_route_lookup(host, 1, &path) && path.index == if_nametoindex("ufpeer0") &&
	      !path.gateway.s_addr);
	puts("IPoE withdrawal verified: WAN closed, lease cleared, DNS restored, LAN preserved.");
}
