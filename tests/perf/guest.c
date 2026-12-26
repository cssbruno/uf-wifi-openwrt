// SPDX-License-Identifier: GPL-2.0-only
/* First process of the benchmark guest. Builds the router's interfaces, loads
 * the rules that test_forward.py took from uf-router, and forwards one TCP
 * connection between the simulated LAN and GPON ports, then tests simultaneous
 * mappings for 200 LAN clients. "link" on the kernel command line chooses
 * the uplink. Prints one line per measurement, in
 * nanoseconds per frame. QEMU takes 8 ns for every instruction. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/ethtool.h>
#include <linux/if_pppox.h>
#include <linux/if_vlan.h>
#include <linux/ppp-ioctl.h>
#include <linux/ppp_defs.h>
#include <linux/sockios.h>
#include <net/if_arp.h>
#include <net/route.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "uf_bench.h"

#define CHECK(x) do { if (!(x)) fail(#x, __LINE__); } while (0)
enum { LAN, PON, BATCH = 32, ROUNDS = 6, HEADERS = 40, VID = 600, SESSION = 7 };
enum { SYN = 2, ACK = 0x10 };

static const uint8_t mac[2][6] = {{2, 0, 0, 0, 0, 1}, {2, 0, 0, 0, 0, 2}};
static const uint8_t peer[2][6] = {{2, 0, 0, 0, 1, 1}, {2, 0, 0, 0, 1, 2}};
static const char *const names[2] = {"lan1", "pon0"};
static const char client[] = "192.168.58.2", public[] = "198.51.100.20", gateway[] = "198.51.100.1", server[] = "203.0.113.9";
static struct uf_bench_result result[2];
static int control, port[2], vlan, pppoe, fast;

struct flow {
	uint16_t port, nat;
	uint32_t seq[2];
	const char *host;
};

static void fail(const char *what, int line)
{
	printf("FAIL %s, line %d, errno %d\n", what, line, errno);
	reboot(RB_AUTOBOOT);
	_exit(1);
}

static void put(const char *path, const char *text)
{
	int f = open(path, O_WRONLY);

	CHECK(f >= 0 && write(f, text, strlen(text)) == (ssize_t)strlen(text) && !close(f));
}

static void nft(const char *file)
{
	int status;
	pid_t pid = fork();

	if (!pid) {
		execl("/usr/sbin/nft", "nft", "-f", file, NULL);
		_exit(127);
	}
	CHECK(pid > 0 && waitpid(pid, &status, 0) == pid && !status);
}

static struct sockaddr address(const char *ip)
{
	struct sockaddr_in in = {.sin_family = AF_INET};
	struct sockaddr out;

	CHECK(inet_aton(ip, &in.sin_addr));
	memcpy(&out, &in, sizeof(out));
	return out;
}

static struct ifreq named(const char *name)
{
	struct ifreq r = {0};

	strcpy(r.ifr_name, name);
	return r;
}

static int index_of(const char *name)
{
	struct ifreq r = named(name);

	CHECK(!ioctl(control, SIOCGIFINDEX, &r));
	return r.ifr_ifindex;
}

static void up(const char *name)
{
	struct ifreq r = named(name);

	r.ifr_flags = IFF_UP;
	CHECK(!ioctl(control, SIOCSIFFLAGS, &r));
}

static void set_address(const char *name, const char *ip)
{
	struct ifreq r = named(name);

	r.ifr_addr = address(ip);
	CHECK(!ioctl(control, SIOCSIFADDR, &r));
	r.ifr_netmask = address("255.255.255.0");
	CHECK(!ioctl(control, SIOCSIFNETMASK, &r));
}

static void neighbour(const char *name, const char *ip, const uint8_t *hw)
{
	struct arpreq a = {.arp_flags = ATF_COM | ATF_PERM};

	a.arp_pa = address(ip);
	a.arp_ha.sa_family = ARPHRD_ETHER;
	memcpy(a.arp_ha.sa_data, hw, 6);
	strcpy(a.arp_dev, name);
	CHECK(!ioctl(control, SIOCSARP, &a));
}

static void open_port(int i)
{
	struct ethtool_value gro = {.cmd = ETHTOOL_SGRO, .data = i == LAN && atoi(getenv("gro") ?: "1")};
	struct ifreq r = named(names[i]);
	char path[40];

	r.ifr_hwaddr.sa_family = ARPHRD_ETHER;
	memcpy(r.ifr_hwaddr.sa_data, mac[i], 6);
	CHECK(!ioctl(control, SIOCSIFHWADDR, &r));
	r.ifr_data = (void *)&gro;
	CHECK(!ioctl(control, SIOCETHTOOL, &r));
	up(names[i]);
	snprintf(path, sizeof(path), "/proc/uf-bench/%s", names[i]);
	port[i] = open(path, O_RDWR);
	CHECK(port[i] >= 0);
}

static void open_pppoe(const char *below)
{
	struct sockaddr_pppox to = {.sa_family = AF_PPPOX, .sa_protocol = PX_PROTO_OE};
	struct npioctl ip = {.protocol = PPP_IP, .mode = NPMODE_PASS};
	int session = socket(AF_PPPOX, SOCK_STREAM, PX_PROTO_OE), channel, link, id, unit = -1;
	struct ifreq r;

	to.sa_addr.pppoe.sid = htons(SESSION);
	memcpy(to.sa_addr.pppoe.remote, peer[PON], 6);
	strcpy(to.sa_addr.pppoe.dev, below);
	CHECK(session >= 0 && !connect(session, (void *)&to, sizeof(to)));
	CHECK(!ioctl(session, PPPIOCGCHAN, &id));
	CHECK((channel = open("/dev/ppp", O_RDWR)) >= 0 && !ioctl(channel, PPPIOCATTCHAN, &id));
	CHECK((link = open("/dev/ppp", O_RDWR)) >= 0 && !ioctl(link, PPPIOCNEWUNIT, &unit));
	CHECK(!ioctl(channel, PPPIOCCONNECT, &unit) && !ioctl(link, PPPIOCSNPMODE, &ip));
	/* All three stay open for as long as the guest runs. */
	r = named("ppp0");
	strcpy(r.ifr_newname, "ppp-wan");
	CHECK(!ioctl(control, SIOCSIFNAME, &r));
	r = named("ppp-wan");
	r.ifr_mtu = ETH_DATA_LEN - 8;
	CHECK(!ioctl(control, SIOCSIFMTU, &r));
}

static void interfaces(void)
{
	struct vlan_ioctl_args v = {.cmd = SET_VLAN_NAME_TYPE_CMD, .u.name_type = VLAN_NAME_TYPE_RAW_PLUS_VID_NO_PAD};
	const char *wan = pppoe ? "ppp-wan" : vlan ? "pon0.600" : "pon0";
	struct rtentry route = {.rt_flags = RTF_UP, .rt_dev = (char *)wan};
	struct ifreq r = named("br-lan");

	open_port(LAN);
	open_port(PON);
	CHECK(!ioctl(control, SIOCBRADDBR, "br-lan"));
	r.ifr_ifindex = index_of("lan1");
	CHECK(!ioctl(control, SIOCBRADDIF, &r));
	set_address("br-lan", "192.168.58.1");
	up("br-lan");
	neighbour("br-lan", client, peer[LAN]);
	if (vlan) {
		CHECK(!ioctl(control, SIOCSIFVLAN, &v));
		v = (struct vlan_ioctl_args){.cmd = ADD_VLAN_CMD, .device1 = "pon0", .u.VID = VID};
		CHECK(!ioctl(control, SIOCSIFVLAN, &v));
		up("pon0.600");
	}
	if (pppoe)
		open_pppoe("pon0.600");
	set_address(wan, public);
	up(wan);
	route.rt_dst = route.rt_genmask = address("0.0.0.0");
	if (!pppoe) {
		neighbour(wan, gateway, peer[PON]);
		route.rt_flags |= RTF_GATEWAY;
		route.rt_gateway = address(gateway);
	}
	CHECK(!ioctl(control, SIOCADDRT, &route));
	put("/proc/sys/net/ipv4/ip_forward", "1");
}

/* Ethernet header and, on the GPON side, those of the uplink. */
static int headers(uint8_t *b, int side, int out, int len)
{
	int n = 12;

	memcpy(b, out ? peer[side] : mac[side], 6);
	memcpy(b + 6, out ? mac[side] : peer[side], 6);
	if (side == PON && vlan) {
		memcpy(b + n, (uint8_t[]){0x81, 0, VID >> 8, VID & 255}, 4);
		n += 4;
	}
	if (side == PON && pppoe) {
		memcpy(b + n, (uint8_t[]){0x88, 0x64, 0x11, 0, 0, SESSION, (len + 2) >> 8, len + 2, 0, 0x21}, 10);
		return n + 10;
	}
	memcpy(b + n, (uint8_t[]){8, 0}, 2);
	return n + 2;
}

static uint32_t sum(const uint8_t *p, int n)
{
	uint32_t s = 0;

	for (int i = 0; i < n; i++)
		s += i & 1 ? p[i] : p[i] << 8;
	return s;
}

static uint16_t folded(uint32_t s)
{
	while (s >> 16)
		s = (s & 0xffff) + (s >> 16);
	return s;
}

/* One poll with "count" segments that arrive on "side". All must leave on the
 * other side. A single one is compared with what a router must send. */
static uint64_t forward(struct flow *f, int side, int flags, int len, unsigned int count)
{
	static struct uf_bench_request r;
	const char *host = f->host ?: client;
	uint8_t expected[32], *ip, *out = result[!side].last;
	int start = headers(r.frame, side, 0, len), after = headers(expected, !side, 1, len);
	uint16_t from = side ? 5000 : f->port, to = side ? f->nat : 5000;
	uint16_t ports[2] = { htons(from), htons(to) };
	uint32_t translated;

	r.count = count;
	r.ip = start;
	ip = r.frame + start;
	memset(ip, 0, HEADERS);
	memset(ip + HEADERS, 0x5a, len - HEADERS);
	ip[0] = 0x45;
	ip[2] = len >> 8;
	ip[3] = len;
	ip[6] = 0x40;
	ip[8] = 64;
	ip[9] = IPPROTO_TCP;
	CHECK(inet_pton(AF_INET, side ? server : host, ip + 12) == 1);
	CHECK(inet_pton(AF_INET, side ? public : server, ip + 16) == 1);
	memcpy(ip + 20, ports, sizeof(ports));
	memcpy(ip + 24, (uint32_t[]){htonl(f->seq[side]), flags & ACK ? htonl(f->seq[!side]) : 0}, 8);
	ip[32] = 0x50;
	ip[33] = flags;
	ip[34] = 0xfd;
	len += start;
	CHECK(write(port[side], &r, len + 8) == len + 8);
	for (int i = 0; i < 2; i++)
		CHECK(read(port[i], &result[i], sizeof(result[i])) == sizeof(result[i]));
	len -= start;
	CHECK(!result[side].frames);
	CHECK(result[!side].frames == count && result[!side].bytes == count * (len + after));
	f->seq[side] += flags & SYN ? 1 : count * (len - HEADERS);
	if (count > 1)
		return result[side].ns / count;
	/* Only the fast path may leave a payload out, and there it has to. */
	CHECK((result[!side].written < result[!side].bytes) == (fast && len > HEADERS));
	CHECK(!memcmp(out, expected, after));
	out += after;
	CHECK(out[8] == 63 && folded(sum(out, 20)) == 0xffff);
	CHECK(folded(sum(out + 12, len - 12) + IPPROTO_TCP + len - 20) == 0xffff);
	CHECK(!memcmp(out + 24, ip + 24, len - 24 > 12 ? 12 : len - 24));
	CHECK(!memcmp(out + HEADERS, ip + HEADERS, len - HEADERS));
	/* The Ethernet header leaves IPv4 addresses unaligned on MIPS. */
	memcpy(&translated, out + (side ? 16 : 12), sizeof(translated));
	CHECK(translated == inet_addr(side ? host : public));
	CHECK(!memcmp(out + (side ? 12 : 16), ip + (side ? 12 : 16), 4));
	memcpy(ports, out + 20, sizeof(ports));
	if (!side && (flags & SYN))
		f->nat = ntohs(ports[0]);
	CHECK(f->nat && ntohs(ports[0]) == (side ? from : f->nat));
	CHECK(ntohs(ports[1]) == (side ? f->port : to));
	return result[side].ns;
}

static void handshake(struct flow *f)
{
	forward(f, LAN, SYN, HEADERS, 1);
	forward(f, PON, SYN | ACK, HEADERS, 1);
	for (int i = 0; i < 3; i++) {
		forward(f, LAN, ACK, HEADERS, 1);
		forward(f, PON, ACK, HEADERS, 1);
	}
}

static void connection(uint16_t from, uint64_t *best)
{
	const int full = pppoe ? ETH_DATA_LEN - 8 : ETH_DATA_LEN;
	struct flow f = {.port = from, .seq = {1000, 5000}};

	handshake(&f);
	for (int i = 0; i < ROUNDS; i++)
		for (int side = 0; side < 2; side++) {
			uint64_t ns = forward(&f, side, ACK, full, BATCH);

			if (ns < best[side])
				best[side] = ns;
			/* The acknowledgment, and a full frame to compare. */
			forward(&f, !side, ACK, HEADERS, 1);
			forward(&f, side, ACK, full, 1);
		}
}

/* All clients choose the same port and server. NAT has to preserve one port
 * and remap the rest. Keep every connection open until the last reply. */
static void shared_port(void)
{
	enum { CLIENTS = 200 };
	char hosts[CLIENTS][INET_ADDRSTRLEN];
	struct flow flows[CLIENTS];
	int preserved = 0;

	for (int i = 0; i < CLIENTS; i++) {
		snprintf(hosts[i], sizeof(hosts[i]), "192.168.58.%d", 2 + i);
		if (i)
			neighbour("br-lan", hosts[i], peer[LAN]);
		flows[i] = (struct flow){ .port = 43000, .seq = {1000, 5000}, .host = hosts[i] };
		handshake(&flows[i]);
		preserved += flows[i].nat == flows[i].port;
		for (int j = 0; j < i; j++)
			CHECK(flows[j].nat != flows[i].nat);
	}
	CHECK(preserved == 1);
	for (int i = 0; i < CLIENTS; i++)
		forward(&flows[i], LAN, ACK, 512, 1);
	for (int i = CLIENTS - 1; i >= 0; i--)
		forward(&flows[i], PON, ACK, 512, 1);
	printf("NAT %d clients, %d remapped\n", CLIENTS, CLIENTS - preserved);
}

/* The least of a few connections, since any one of them can share its place in
 * a hash table with another entry. */
static void established(const char *kind, uint16_t from)
{
	uint64_t best[2] = {-1, -1};

	for (int i = 0; i < 4; i++)
		connection(from + i, best);
	printf("M %s.up %llu\nM %s.down %llu\n", kind, (unsigned long long)best[LAN], kind, (unsigned long long)best[PON]);
}

int main(void)
{
	const char *link = getenv("link");
	uint64_t total = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	CHECK(!mount("p", "/proc", "proc", 0, NULL) && !mount("d", "/dev", "devtmpfs", 0, NULL));
	CHECK(link && (!strcmp(link, "ipoe") || (vlan = !strcmp(link, "vlan")) ||
		       (vlan = pppoe = !strcmp(link, "pppoe"))));
	control = socket(AF_INET, SOCK_DGRAM, 0);
	CHECK(control >= 0);
	/* No frame of the guest's own may slip into a measurement. */
	put("/proc/sys/net/ipv6/conf/all/disable_ipv6", "1");
	put("/proc/sys/net/ipv6/conf/default/disable_ipv6", "1");
	/* The bridge would announce its multicast group at a random time. */
	put("/proc/sys/net/ipv4/igmp_link_local_mcast_reports", "0");
	interfaces();
	nft("/rules.fast");
	fast = 1;
	established("fast", 4000);
	fast = 0;
	/* The first frame of a connection, which finds no entry anywhere. */
	for (int i = 0; i < BATCH; i++) {
		struct flow f = {.port = 20000 + i, .seq = {1000, 5000}};

		total += forward(&f, LAN, SYN, HEADERS, 1);
	}
	printf("M new.up %llu\n", (unsigned long long)total / BATCH);
	nft("/rules.slow");
	established("slow", 4100);
	nft("/rules.fast");
	fast = 1;
	shared_port();
	printf("DONE\n");
	reboot(RB_AUTOBOOT);
	return 0;
}
