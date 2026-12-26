// SPDX-License-Identifier: GPL-2.0-only
/* Only synthetic messages. No socket, interface discovery or live route lookup. */
#define _GNU_SOURCE
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "uf_ipv4_route.h"

struct attribute {
	struct rtattr tag;
	uint32_t value;
};

struct response {
	struct nlmsghdr header;
	struct rtmsg rt;
	struct attribute fields[5];
};

static const struct uf_route_plan active = {
	.index = 6, .source = { 41 }, .peer = { 42 }, .resolver = { 53 }, .gateway = { 42 },
};
static struct uf_route_request request;
static struct response good;
static unsigned int refused;

static void reject(const struct nlmsghdr *msg, size_t len)
{
	struct uf_route_path value, saved;

	memset(&value, 0x5a, sizeof(value));
	memcpy(&saved, &value, sizeof(value));
	assert(uf_route_reply(&request, 72, msg, len, &value) < 0);
	assert(!memcmp(&value, &saved, sizeof(value)));
	refused++;
}

static void check_response(void)
{
	struct uf_route_path observed;
	struct response reply;
	unsigned int i, j;
	const unsigned int types[] = { RTA_TABLE, RTA_DST, RTA_OIF, RTA_PREFSRC, RTA_GATEWAY };
	const uint32_t values[] = { RT_TABLE_MAIN, 53, 6, 41, 42 };

	request = uf_route_query(active.resolver, 9);
	assert(request.header.nlmsg_seq == 9 && request.header.nlmsg_type == RTM_GETROUTE);
	assert(request.header.nlmsg_flags == NLM_F_REQUEST && request.header.nlmsg_len == sizeof(request));
	assert(request.destination.rta_type == RTA_DST && request.address.s_addr == 53);
	assert(request.route.rtm_flags == RTM_F_LOOKUP_TABLE && !request.route.rtm_src_len);
	good.header = (struct nlmsghdr){ .nlmsg_len = sizeof(good), .nlmsg_type = RTM_NEWROUTE,
		.nlmsg_seq = 9, .nlmsg_pid = 72 };
	good.rt = (struct rtmsg){ .rtm_family = AF_INET, .rtm_type = RTN_UNICAST,
		.rtm_table = RT_TABLE_MAIN, .rtm_dst_len = 32 };
	for (i = 0; i < 5; i++)
		good.fields[i] = (struct attribute){ { RTA_LENGTH(4), types[i] }, values[i] };
	assert(!uf_route_reply(&request, 72, &good.header, sizeof(good), &observed));
	assert(observed.index == 6 && observed.source.s_addr == 41 && observed.gateway.s_addr == 42);
	reply = good;
	reply.header.nlmsg_len -= sizeof(struct attribute);
	assert(!uf_route_reply(&request, 72, &reply.header, reply.header.nlmsg_len, &observed));
	assert(!observed.gateway.s_addr);
	for (i = 0; i < sizeof(good); i++)
		reject(&good.header, i);
	for (i = 0; i < 5; i++) {
		for (j = 0; j < 5; j++) {
			reply = good;
			switch (j) {
			case 0: reply.fields[i].tag.rta_len--; break;
			case 1: reply.fields[i].tag.rta_len++; break;
			case 2: reply.fields[i].tag.rta_type = types[(i+1)%5]; break;
			case 3: reply.fields[i].value = 0; break;
			case 4: reply.fields[i].tag.rta_type = RTA_MULTIPATH; break;
			}
			reject(&reply.header, sizeof(reply));
		}
	}
	for (i = 0; i < 11; i++) {
		reply = good;
		switch (i) {
		case 0: reply.header.nlmsg_type = RTM_DELROUTE; break;
		case 1: reply.header.nlmsg_pid--; break;
		case 2: reply.header.nlmsg_seq++; break;
		case 3: reply.header.nlmsg_flags = NLM_F_MULTI; break;
		case 4: reply.rt.rtm_family = AF_INET6; break;
		case 5: reply.rt.rtm_dst_len--; break;
		case 6: reply.rt.rtm_src_len = 32; break;
		case 7: reply.rt.rtm_table = RT_TABLE_LOCAL; break;
		case 8: reply.rt.rtm_type = RTN_LOCAL; break;
		case 9: reply.fields[1].value++; break;
		case 10: reply.fields[2].value = UINT32_MAX; break;
		}
		reject(&reply.header, sizeof(reply));
	}
}

static void check_withdrawal(void)
{
	struct failure {
		struct nlmsghdr header;
		int error;
		struct uf_route_request original;
	} reply = { .header = good.header, .error = -ENETUNREACH, .original = request };
	struct uf_route_path value = { .index = 19 };

	reply.header.nlmsg_type = NLMSG_ERROR;
	reply.header.nlmsg_len = sizeof(reply);
	assert(uf_route_reply(&request, 72, &reply.header, sizeof(reply), &value) == -ENETUNREACH);
	for (size_t i = 0; i < sizeof(reply); i++)
		assert(uf_route_reply(&request, 72, &reply.header, i, &value) == -EPROTO);
	for (size_t i = 0; i < sizeof(request); i++) {
		unsigned char *byte = (unsigned char *)&reply.original + i;
		*byte ^= 1;
		assert(uf_route_reply(&request, 72, &reply.header, sizeof(reply), &value) == -EPROTO);
		*byte ^= 1;
	}
	reply.header.nlmsg_flags = NLM_F_CAPPED;
	assert(uf_route_reply(&request, 72, &reply.header, sizeof(reply), &value) == -EPROTO);
	reply.header.nlmsg_flags = 0;
	reply.error = -EACCES;
	assert(uf_route_reply(&request, 72, &reply.header, sizeof(reply), &value) == -EIO);
	assert(value.index == 19);
}

static unsigned int calls, change, fault, absent;

static int mock(struct in_addr dst, unsigned int seq, struct uf_route_path *out)
{
	int dns = seq == 2 || seq == 3;

	assert(++calls == seq && seq <= 4);
	assert(dst.s_addr == (dns ? active.resolver : active.peer).s_addr);
	if (absent && seq != change)
		return -ENETUNREACH;
	if (seq == change && !fault)
		return 0;
	*out = (struct uf_route_path){ .index = active.index, .source = active.source };
	if (dns)
		out->gateway = active.gateway;
	if (seq != change)
		return 0;
	switch (fault) {
	case 1: out->index++; break;
	case 2: out->source.s_addr++; break;
	case 3: out->gateway.s_addr ^= 42; break;
	case 4: return -EIO;
	case 5: return -ETIMEDOUT;
	case 6: return -EPROTO;
	case 7: return absent ? 0 : -ENETUNREACH;
	}
	return 0;
}

int main(void)
{
	struct uf_route_plan withdrawn = { .peer = active.peer, .resolver = active.resolver };

	check_response();
	check_withdrawal();
	for (absent = 0; absent < 2; absent++) {
		const struct uf_route_plan *p = absent ? &withdrawn : &active;

		calls = change = 0;
		assert(!uf_route_check(p, mock) && calls == 4);
		for (change = 1; change <= 4; change++) {
			for (fault = 0; fault < 8; fault++) {
				calls = 0;
				assert(uf_route_check(p, mock) < 0 && calls == change);
			}
		}
	}
	printf("IPv4 route: %u malformed replies, exact withdrawal, 64 lookup faults refused\n", refused);
	return 0;
}
