// SPDX-License-Identifier: GPL-2.0-only
/* Check the kernel's actual paths to the DHCP router and every installed
 * resolver. Never force a device or source, send a packet, or log addresses.
 * The supervisor asks every few seconds, so one run answers what would
 * otherwise take several programs. Only "allow" changes anything: the time
 * that the LAN sharing may go on. */
#define _GNU_SOURCE
#include <linux/netfilter/nf_tables.h>
#include <linux/netfilter/nfnetlink.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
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

struct uf_wanted {
	unsigned int index;
	struct in_addr local, peer; /* For a route, peer is the gateway */
	unsigned int prefix, total, matches;
};

static void see_address(struct nlmsghdr *m, struct uf_wanted *w)
{
	const struct ifaddrmsg *row = NLMSG_DATA(m);
	struct in_addr mine = { 0 }, other = { 0 };
	struct rtattr *a = IFA_RTA(row);
	int left = IFA_PAYLOAD(m);

	if (row->ifa_family != AF_INET || row->ifa_index != w->index)
		return;
	for (; RTA_OK(a, left); a = RTA_NEXT(a, left)) {
		if (a->rta_type == IFA_LOCAL && RTA_PAYLOAD(a) == 4)
			memcpy(&mine, RTA_DATA(a), 4);
		if (a->rta_type == IFA_ADDRESS && RTA_PAYLOAD(a) == 4)
			memcpy(&other, RTA_DATA(a), 4);
	}
	w->total++;
	w->matches += row->ifa_prefixlen == w->prefix && mine.s_addr == w->local.s_addr &&
		      other.s_addr == w->peer.s_addr;
}

static void see_default(struct nlmsghdr *m, struct uf_wanted *w)
{
	const struct rtmsg *row = NLMSG_DATA(m);
	struct in_addr via = { 0 };
	unsigned int index = 0, metric = 0;
	struct rtattr *a = RTM_RTA(row);
	int left = RTM_PAYLOAD(m);

	if (row->rtm_family != AF_INET || row->rtm_table != RT_TABLE_MAIN || row->rtm_dst_len)
		return;
	for (; RTA_OK(a, left); a = RTA_NEXT(a, left)) {
		if (a->rta_type == RTA_OIF && RTA_PAYLOAD(a) == 4)
			memcpy(&index, RTA_DATA(a), 4);
		if (a->rta_type == RTA_GATEWAY && RTA_PAYLOAD(a) == 4)
			memcpy(&via, RTA_DATA(a), 4);
		if (a->rta_type == RTA_PRIORITY && RTA_PAYLOAD(a) == 4)
			memcpy(&metric, RTA_DATA(a), 4);
	}
	w->total++;
	w->matches += row->rtm_type == RTN_UNICAST && index == w->index &&
		      via.s_addr == w->peer.s_addr && metric == 600;
}

/* One pass over all addresses or routes. Negative if a change interrupted
 * the list, which may then miss a row. */
static int one_pass(unsigned short type, struct uf_wanted *w)
{
	struct {
		struct nlmsghdr header;
		union {
			struct ifaddrmsg address;
			struct rtmsg route;
		} body;
	} query = {
		.header = { .nlmsg_len = sizeof(query), .nlmsg_type = type,
			    .nlmsg_flags = NLM_F_REQUEST | NLM_F_DUMP, .nlmsg_seq = 1 },
	};
	union { struct nlmsghdr header; unsigned char bytes[8192]; } reply;
	struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	struct timeval timeout = { .tv_sec = 1 };
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	int done = 0, torn = 0;

	if (fd < 0)
		return 0;
	w->total = w->matches = 0;
	query.body.route.rtm_family = AF_INET; /* The first byte of both */
	if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
	    sendto(fd, &query, sizeof(query), 0, (void *)&kernel, sizeof(kernel)) != sizeof(query))
		goto out;
	while (!done) {
		struct sockaddr_nl sender = { 0 };
		socklen_t len = sizeof(sender);
		ssize_t size = recvfrom(fd, &reply, sizeof(reply), MSG_TRUNC, (void *)&sender, &len);
		struct nlmsghdr *m = &reply.header;

		if (size <= 0 || (size_t)size > sizeof(reply) || len != sizeof(sender) ||
		    sender.nl_family != AF_NETLINK || sender.nl_pid || sender.nl_groups)
			goto out;
		for (; NLMSG_OK(m, size); m = NLMSG_NEXT(m, size)) {
			if (m->nlmsg_seq != query.header.nlmsg_seq)
				goto out;
			torn |= m->nlmsg_flags & NLM_F_DUMP_INTR;
			if (m->nlmsg_type == NLMSG_DONE) {
				/* Even a list containing the expected row can end
				 * with a kernel error instead of a complete result. */
				int error;

				if (m->nlmsg_len < NLMSG_LENGTH(sizeof(error)) || m->nlmsg_len != (size_t)size)
					goto out;
				memcpy(&error, NLMSG_DATA(m), sizeof(error));
				if (error)
					goto out;
				done = 1;
				break;
			}
			if (type == RTM_GETADDR && m->nlmsg_type == RTM_NEWADDR &&
			    m->nlmsg_len >= NLMSG_LENGTH(sizeof(struct ifaddrmsg)))
				see_address(m, w);
			else if (type == RTM_GETROUTE && m->nlmsg_type == RTM_NEWROUTE &&
				 m->nlmsg_len >= NLMSG_LENGTH(sizeof(struct rtmsg)))
				see_default(m, w);
			else
				goto out;
		}
		if (!done && size)
			goto out;
	}
out:
	close(fd);
	return done && torn ? -1 : done && w->total == 1 && w->matches == 1;
}

static int only(unsigned short type, struct uf_wanted w)
{
	int found = -1;

	for (int try = 0; try < 3 && found < 0; try++)
		found = one_pass(type, &w);
	return found > 0;
}

/* The interface has exactly one IPv4 address, and it is this one. */
static int only_address(unsigned int index, struct in_addr local, struct in_addr peer, unsigned int prefix)
{
	return only(RTM_GETADDR, (struct uf_wanted) {
		.index = index, .local = local, .peer = peer, .prefix = prefix });
}

/* The only default route leaves through this interface and gateway, with the
 * metric that the supervisor sets. */
static int default_route(unsigned int index, struct in_addr gateway)
{
	return only(RTM_GETROUTE, (struct uf_wanted) { .index = index, .peer = gateway });
}

/* The set of the LAN sharing with the index of the interface that may forward. */
#define UF_TABLE "uf_ipoe"
#define UF_SET "live"

static void put(struct nlmsghdr *m, unsigned short type, const void *data, size_t size)
{
	struct nlattr *a = (void *)((char *)m + NLMSG_ALIGN(m->nlmsg_len));

	a->nla_type = type;
	a->nla_len = NLA_HDRLEN + size;
	memcpy((char *)a + NLA_HDRLEN, data, size);
	m->nlmsg_len = NLMSG_ALIGN(m->nlmsg_len) + NLA_ALIGN(a->nla_len);
}

/* Start a message in zeroed memory. The sequence number is its type. */
static struct nlmsghdr *start(void *at, unsigned short type, unsigned short flags, unsigned short resource)
{
	struct nlmsghdr *m = at;
	struct nfgenmsg *family = NLMSG_DATA(m);

	*m = (struct nlmsghdr) { .nlmsg_len = NLMSG_LENGTH(sizeof(*family)), .nlmsg_type = type,
				 .nlmsg_flags = NLM_F_REQUEST | flags, .nlmsg_seq = type };
	family->nfgen_family = resource ? AF_UNSPEC : AF_INET;
	family->res_id = htons(resource);
	return m;
}

static struct nlmsghdr *start_set(void *at, unsigned short type, unsigned short flags)
{
	struct nlmsghdr *m = start(at, NFNL_SUBSYS_NFTABLES << 8 | type, flags, 0);

	put(m, NFTA_SET_ELEM_LIST_TABLE, UF_TABLE, sizeof(UF_TABLE));
	put(m, NFTA_SET_ELEM_LIST_SET, UF_SET, sizeof(UF_SET));
	return m;
}

static void put_index(struct nlmsghdr *m, uint32_t index, unsigned int seconds)
{
	/* An element in a list, and in it the key with its value and the time. */
	struct {
		struct nlattr item, key, value;
		uint32_t index; /* In host byte order, as in nft_meta */
		struct nlattr timeout;
		uint32_t ms[2];
	} e = {
		.item = { sizeof(e), NFTA_LIST_ELEM | NLA_F_NESTED },
		.key = { 2 * NLA_HDRLEN + sizeof(index), NFTA_SET_ELEM_KEY | NLA_F_NESTED },
		.value = { NLA_HDRLEN + sizeof(index), NFTA_DATA_VALUE },
		.timeout = { NLA_HDRLEN + sizeof(e.ms), NFTA_SET_ELEM_TIMEOUT },
		.index = index,
		.ms = { 0, htonl(seconds * 1000) },
	};

	if (!seconds)
		e.item.nla_len -= e.timeout.nla_len;
	put(m, NFTA_SET_ELEM_LIST_ELEMENTS | NLA_F_NESTED, &e, e.item.nla_len);
}

static int nft_send(const void *data, size_t size)
{
	struct sockaddr_nl kernel = { .nl_family = AF_NETLINK };
	struct timeval timeout = { .tv_sec = 1 };
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_NETFILTER);

	if (fd >= 0 && !setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) &&
	    sendto(fd, data, size, 0, (void *)&kernel, sizeof(kernel)) == (ssize_t)size)
		return fd;
	if (fd >= 0)
		close(fd);
	return -1;
}

/* Is the interface still in the set? An expired element is not reported. */
static int is_live(uint32_t index)
{
	union { struct nlmsghdr header; unsigned char bytes[8192]; } q = { 0 };
	ssize_t size;
	int fd;

	start_set(&q, NFT_MSG_GETSETELEM, 0);
	put_index(&q.header, index, 0);
	fd = nft_send(&q, q.header.nlmsg_len);
	if (fd < 0)
		return 0;
	size = recv(fd, &q, sizeof(q), 0);
	close(fd);
	return size >= (ssize_t)sizeof(q.header) &&
	       q.header.nlmsg_type == (NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWSETELEM);
}

/* Leave only this interface in the set, for so many seconds. One transaction,
 * as "nft flush set" and "nft add element" would send it. */
static int allow(uint32_t index, unsigned int seconds)
{
	union { struct nlmsghdr header; unsigned char bytes[1024]; } q = { 0 };
	unsigned char *end = q.bytes;
	unsigned int confirmed = 0;
	struct nlmsghdr *m;
	int fd;

	m = start(end, NFNL_MSG_BATCH_BEGIN, 0, NFNL_SUBSYS_NFTABLES);
	end += NLMSG_ALIGN(m->nlmsg_len);
	m = start_set(end, NFT_MSG_DELSETELEM, NLM_F_ACK);
	end += NLMSG_ALIGN(m->nlmsg_len);
	m = start_set(end, NFT_MSG_NEWSETELEM, NLM_F_ACK | NLM_F_CREATE);
	put_index(m, index, seconds);
	end += NLMSG_ALIGN(m->nlmsg_len);
	m = start(end, NFNL_MSG_BATCH_END, 0, NFNL_SUBSYS_NFTABLES);
	end += NLMSG_ALIGN(m->nlmsg_len);
	fd = nft_send(&q, end - q.bytes);
	if (fd < 0)
		return 0;
	/* The kernel answers once both have taken effect, or neither. */
	while (confirmed < 2) {
		const struct nlmsgerr *answer = NLMSG_DATA(&q.header);
		ssize_t size = recv(fd, &q, sizeof(q), 0);

		if (size < (ssize_t)NLMSG_LENGTH(sizeof(*answer)) || q.header.nlmsg_type != NLMSG_ERROR ||
		    answer->error || q.header.nlmsg_seq != (NFNL_SUBSYS_NFTABLES << 8 |
			    (confirmed ? NFT_MSG_NEWSETELEM : NFT_MSG_DELSETELEM)))
			break;
		confirmed++;
	}
	close(fd);
	return confirmed == 2;
}

/* Return once the permission to forward has ended, or cannot be read. The
 * first one has 5 seconds to appear. Never outlive the shell that waits. */
static int watch(uint32_t index)
{
	pid_t parent = getppid();

	if (parent <= 1 || prctl(PR_SET_PDEATHSIG, SIGKILL) || getppid() != parent)
		return 2;
	sleep(5);
	while (is_live(index))
		sleep(1);
	return 0;
}

int main(int argc, char **argv)
{
	struct in_addr src, to[3];
	unsigned int index, prefix, vid, i, count, port;
	uint32_t mask;
	char *slash;
	int ppp, fd;

	if (argc == 2 && !strcmp(argv[1], "status")) {
		char buf[2048];
		int n = uf_ipoe_status(buf, sizeof(buf));

		return n < 0 || write(STDOUT_FILENO, buf, n) != n;
	}

	/* The LAN sharing: live IFINDEX, or allow IFINDEX SECONDS. */
	if (argc == 3 && !strcmp(argv[1], "live"))
		return number(argv[2], INT32_MAX, &index) ? watch(index) : 2;
	if (argc == 4 && !strcmp(argv[1], "allow"))
		return number(argv[2], INT32_MAX, &index) && number(argv[3], 10, &i) ?
		       !allow(index, i) : 2;
	/* The LAN side: only IFINDEX CIDR. */
	if (argc == 4 && !strcmp(argv[1], "only")) {
		slash = strchr(argv[3], '/');
		if (!number(argv[2], INT32_MAX, &index) || !slash || !number(slash + 1, 32, &prefix))
			return 2;
		*slash = 0;
		return inet_pton(AF_INET, argv[3], &src) != 1 ? 2 : !only_address(index, src, src, prefix);
	}

	/* Arguments come from the checked lease: DEV IFINDEX CIDR GW DNS [DNS].
	 * For PPPoE they are DEV IFINDEX ADDRESS PEER DNS [DNS]. */
	ppp = argc > 1 && !strcmp(argv[1], "ppp-wan");
	if ((argc != 6 && argc != 7) || strlen(argv[1]) >= IFNAMSIZ ||
	    (!ppp && strcmp(argv[1], "pon0") && (strncmp(argv[1], "pon0.", 5) ||
						 !number(argv[1] + 5, 4083, &vid))) ||
	    !number(argv[2], INT32_MAX, &index))
		return 2;
	slash = strchr(argv[3], '/');
	if (ppp ? !!slash : !slash || !number(slash + 1, 32, &prefix))
		return 2;
	if (ppp)
		prefix = 32;
	else
		*slash = 0;
	if (inet_pton(AF_INET, argv[3], &src) != 1 || !src.s_addr)
		return 2;
	mask = htonl(UINT32_MAX << (32 - prefix));
	count = argc - 4;
	for (i = 0; i < count; i++)
		if (inet_pton(AF_INET, argv[i + 4], &to[i]) != 1 || !to[i].s_addr ||
		    to[i].s_addr == src.s_addr)
			return 2;
	if (if_nametoindex(argv[1]) != index ||
	    !(ppp ? only_address(index, src, to[0], prefix) : subnet(argv[1], src, mask)) ||
	    !default_route(index, ppp ? (struct in_addr) { 0 } : to[0]))
		return 1;
	/* DNS may be the router itself, an on-link host or a remote host. A
	 * gateway outside the subnet is its own next hop on the default route.
	 * Repeat in reverse to detect a route change during the check. The
	 * peer of a PPP link is not a gateway, so its own path is no matter. */
	fd = uf_route_open(&port);
	if (fd < 0)
		return 1;
	for (i = 0; i < count * 2; i++) {
		unsigned int at = i < count ? i : 2 * count - 1 - i;
		struct in_addr dest = to[at];
		uint32_t via = !ppp && (dest.s_addr ^ src.s_addr) & mask ? to[0].s_addr : 0;
		struct uf_route_path path;

		if (ppp && !at)
			continue;
		if (uf_route_lookup_fd(fd, port, dest, i + 1, &path) || path.index != index ||
		    path.source.s_addr != src.s_addr || path.gateway.s_addr != via)
			break;
	}
	close(fd);
	return i == count * 2 && if_nametoindex(argv[1]) == index ? 0 : 1;
}
