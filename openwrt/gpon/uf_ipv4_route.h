/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_IPV4_ROUTE_H
#define UF_IPV4_ROUTE_H

#include <arpa/inet.h>
#include <errno.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/* Destination-only lookup. Do not constrain the output device or source:
 * that would hide a working alternative path outside the grant. */
struct uf_route_request {
	struct nlmsghdr header;
	struct rtmsg route;
	struct rtattr destination;
	struct in_addr address;
};

static inline struct uf_route_request uf_route_query(struct in_addr to, unsigned int seq)
{
	return (struct uf_route_request) {
		.header = { .nlmsg_len = sizeof(struct uf_route_request), .nlmsg_type = RTM_GETROUTE,
			    .nlmsg_flags = NLM_F_REQUEST, .nlmsg_seq = seq },
		.route = { .rtm_family = AF_INET, .rtm_dst_len = 32, .rtm_flags = RTM_F_LOOKUP_TABLE },
		.destination = { .rta_type = RTA_DST, .rta_len = RTA_LENGTH(4) },
		.address = to,
	};
}

struct uf_route_path {
	unsigned int index;
	struct in_addr source, gateway;
};

/* Only a complete, matching kernel error proves withdrawal. Never treat
 * a timeout, another address, a policy error or an empty reply as absence. */
static inline int uf_route_reply(const struct uf_route_request *q, unsigned int port,
				 const struct nlmsghdr *msg, size_t size, struct uf_route_path *out)
{
	const struct rtmsg *rt;
	const struct rtattr *a;
	struct uf_route_path row = { 0 };
	unsigned int seen = 0, table = 0;
	struct in_addr dest = { 0 };
	int remaining;

	if (size < sizeof(*msg) || msg->nlmsg_len != size || msg->nlmsg_seq != q->header.nlmsg_seq ||
	    msg->nlmsg_pid != port || !port || msg->nlmsg_flags & (NLM_F_MULTI | NLM_F_DUMP_INTR))
		return -EPROTO;
	if (msg->nlmsg_type == NLMSG_ERROR) {
		const struct nlmsgerr *error = NLMSG_DATA(msg);

		if (size != NLMSG_LENGTH(sizeof(error->error) + sizeof(*q)) ||
		    msg->nlmsg_flags || memcmp((const unsigned char *)NLMSG_DATA(msg) +
						 sizeof(error->error), q, sizeof(*q)))
			return -EPROTO;
		return error->error == -ENETUNREACH ? -ENETUNREACH : -EIO;
	}
	if (msg->nlmsg_type != RTM_NEWROUTE || size < NLMSG_LENGTH(sizeof(*rt)) || size > 8192)
		return -EPROTO;
	rt = NLMSG_DATA(msg);
	if (rt->rtm_family != AF_INET || rt->rtm_dst_len != 32 || rt->rtm_src_len ||
	    rt->rtm_type != RTN_UNICAST || rt->rtm_table != RT_TABLE_MAIN)
		return -EXDEV;
	remaining = RTM_PAYLOAD(msg);
	for (a = RTM_RTA(rt); RTA_OK(a, remaining); a = RTA_NEXT(a, remaining)) {
		unsigned int type = a->rta_type;
		void *field;

		switch (type) {
		case RTA_TABLE: field = &table; break;
		case RTA_DST: field = &dest; break;
		case RTA_OIF: field = &row.index; break;
		case RTA_PREFSRC: field = &row.source; break;
		case RTA_GATEWAY: field = &row.gateway; break;
		case RTA_METRICS: case RTA_CACHEINFO: case RTA_UID: case RTA_FLOW:
			continue;
		default: return -EPROTO;
		}
		if (RTA_PAYLOAD(a) != 4 || seen & (1U << type))
			return -EPROTO;
		seen |= 1U << type;
		memcpy(field, RTA_DATA(a), 4);
	}
	if (remaining || table != RT_TABLE_MAIN || !dest.s_addr || dest.s_addr != q->address.s_addr ||
	    !row.index || row.index > INT32_MAX || !row.source.s_addr ||
	    ((seen & (1U << RTA_GATEWAY)) && !row.gateway.s_addr))
		return -EPROTO;
	*out = row;
	return 0;
}

/* A series of lookups in one namespace can share the socket. Keep only one
 * request outstanding and use a new sequence number for each answer. */
static inline int uf_route_open(unsigned int *port)
{
	struct sockaddr_nl local = { .nl_family = AF_NETLINK };
	struct timeval timeout = { .tv_sec = 1 };
	socklen_t len = sizeof(local);
	int fd = socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);

	if (fd < 0)
		return -EIO;
	if (setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)) ||
	    bind(fd, (void *)&local, len) || getsockname(fd, (void *)&local, &len) ||
	    len != sizeof(local) || local.nl_family != AF_NETLINK || !local.nl_pid) {
		close(fd);
		return -EIO;
	}
	*port = local.nl_pid;
	return fd;
}

static inline int uf_route_lookup_fd(int fd, unsigned int port, struct in_addr to,
				     unsigned int seq, struct uf_route_path *path)
{
	const struct uf_route_request q = uf_route_query(to, seq);
	struct sockaddr_nl kernel = { .nl_family = AF_NETLINK }, sender = { 0 };
	union { struct nlmsghdr header; unsigned char bytes[8192]; } reply;
	socklen_t n = sizeof(sender);
	ssize_t size;

	if (sendto(fd, &q, sizeof(q), 0, (void *)&kernel, sizeof(kernel)) != sizeof(q))
		return -EIO;
	size = recvfrom(fd, &reply, sizeof(reply), MSG_TRUNC, (void *)&sender, &n);
	if (size > 0 && (size_t)size <= sizeof(reply) && n == sizeof(sender) &&
	    sender.nl_family == AF_NETLINK && !sender.nl_pid && !sender.nl_groups)
		return uf_route_reply(&q, port, &reply.header, size, path);
	return -EIO;
}

static inline int uf_route_lookup(struct in_addr to, unsigned int seq, struct uf_route_path *path)
{
	unsigned int port;
	int fd = uf_route_open(&port), rc;

	if (fd < 0)
		return fd;
	rc = uf_route_lookup_fd(fd, port, to, seq, path);
	close(fd);
	return rc;
}

struct uf_route_plan {
	struct in_addr peer, resolver, source, gateway;
	unsigned int index; /* Zero only for a withdrawal check. */
};

typedef int (*uf_route_reader)(struct in_addr, unsigned int, struct uf_route_path *);

static inline int uf_route_check(const struct uf_route_plan *plan, uf_route_reader read_path)
{
	unsigned int i;

	if (!plan->peer.s_addr || !plan->resolver.s_addr || plan->peer.s_addr == plan->resolver.s_addr ||
	    !!plan->index != !!plan->source.s_addr || (!plan->index && plan->gateway.s_addr))
		return -EINVAL;
	/* Independent queries, repeated in reverse order. A prior success
	 * must not survive a route replacement or an incomplete second read. */
	for (i = 0; i < 4; i++) {
		int dns = i == 1 || i == 2;
		struct uf_route_path path = { 0 };
		int rc = read_path(dns ? plan->resolver : plan->peer, i + 1, &path);

		if (!plan->index) {
			if (rc != -ENETUNREACH)
				return rc ? rc : -EEXIST;
		} else if (rc || path.index != plan->index || path.source.s_addr != plan->source.s_addr ||
			   path.gateway.s_addr != (dns ? plan->gateway.s_addr : 0)) {
			return rc ? rc : -EXDEV;
		}
	}
	return 0;
}

#endif
