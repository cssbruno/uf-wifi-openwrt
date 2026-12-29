// SPDX-License-Identifier: GPL-2.0-only
/* The lease checker on a pretend kernel. Every system call fails in turn, the
 * routes change between two questions, and the arguments are hostile. Only a
 * complete and consistent set of answers may give status zero. */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/netfilter/nf_tables.h>
#include <linux/netfilter/nfnetlink.h>
#include <linux/rtnetlink.h>
#include <net/if.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#define GOOD "pon0.600", "8", "198.51.100.20/24", "198.51.100.1", "203.0.113.53", "203.0.113.54"
#define PPP "ppp-wan", "9", "100.64.7.20", "100.64.0.1", "203.0.113.53", "203.0.113.54"
#define PORT 77
#define LIVE_TYPE (NFNL_SUBSYS_NFTABLES << 8 | NFT_MSG_NEWSETELEM)

struct answer {
	unsigned int index;
	const char *source, *gateway;
};

/* Rows of the kernel's lists. An address has no metric and no type. */
struct row {
	unsigned int index, length, metric, table, type;
	const char *local, *other;
};

static struct row list[2][3];
static unsigned int rows[2], torn, dumps, listing;
static enum { CLEAN, ERROR_END, SHORT_END, WRONG_SEQUENCE, SHORT_ROW, TRAILING } damage;
static unsigned int bindings, stale;
static int ppp, netfilter;
static unsigned int answers, wrong_answer, live_for, slept, parents;
static uint32_t live_index;
static uint64_t live_ms;
static const char *records[3];
static unsigned int calls, broken, busy, questions, changed, index_now, opened, written, record_reads;
static struct answer change;
static const char *own, *netmask, *router;
static uint32_t asked, sequence;
static char question[64];
static size_t question_size;
static int open_files;
static size_t offset;

static int fails(void)
{
	return ++calls == broken;
}

static int fake_socket(int family, int type, int protocol)
{
	(void)type;
	netfilter = family == AF_NETLINK && protocol == NETLINK_NETFILTER;
	if (fails())
		return -1;
	open_files++;
	return 100;
}

static int fake_close(int fd)
{
	assert(fd >= 100);
	open_files--;
	return fails() ? -1 : 0;
}

static int fake_ioctl(int fd, unsigned long request, struct ifreq *req)
{
	struct sockaddr_in addr = { .sin_family = AF_INET };

	assert(fd == 100 && !strcmp(req->ifr_name, "pon0.600"));
	assert(request == SIOCGIFADDR || request == SIOCGIFNETMASK);
	if (fails())
		return -1;
	assert(inet_pton(AF_INET, request == SIOCGIFADDR ? own : netmask, &addr.sin_addr) == 1);
	memcpy(&req->ifr_addr, &addr, sizeof(addr));
	return 0;
}

static unsigned int fake_index(const char *name)
{
	assert(!strcmp(name, ppp ? "ppp-wan" : "pon0.600"));
	return fails() ? 0 : index_now;
}

static int fake_option(int fd, int level, int name, const void *value, socklen_t size)
{
	(void)level, (void)name, (void)value, (void)size;
	assert(fd == 100);
	return fails() ? -1 : 0;
}

static int fake_bind(int fd, const void *address, socklen_t size)
{
	(void)address, (void)size;
	assert(fd == 100);
	bindings++;
	return fails() ? -1 : 0;
}

static int fake_name(int fd, void *address, socklen_t *size)
{
	assert(fd == 100 && *size == sizeof(struct sockaddr_nl));
	((struct sockaddr_nl *)address)->nl_pid = PORT;
	return fails() ? -1 : 0;
}

/* What the kernel would take from a request for the set. test_idle.py shows
 * the same bytes to a real one. */
static void see_batch(const void *data, size_t size)
{
	const struct nlmsghdr *m = data;
	unsigned int left = size, count = 0;

	answers = 0;
	for (; NLMSG_OK(m, left); m = NLMSG_NEXT(m, left), count++) {
		const unsigned char *body = NLMSG_DATA(m), *at;

		if (m->nlmsg_type < NLMSG_MIN_TYPE + 2)
			continue;
		assert(m->nlmsg_len >= NLMSG_LENGTH(28) && !memcmp(body + 8, "uf_ipoe", 8) && !memcmp(body + 20, "live", 5));
		if (m->nlmsg_len == NLMSG_LENGTH(28))
			continue;
		/* The list, its item, the key and its value come before the index. */
		at = body + 28 + 16;
		memcpy(&live_index, at, 4);
		live_ms = 0;
		if (m->nlmsg_len > NLMSG_LENGTH(28 + 20))
			for (unsigned int i = 0; i < 8; i++)
				live_ms = live_ms << 8 | at[8 + i];
	}
	assert(!left && (count == 1 || count == 4));
}

static ssize_t fake_recv(int fd, void *data, size_t size, int flags)
{
	struct { struct nlmsghdr header; struct nlmsgerr body; } reply = { 0 };
	unsigned int type = answers ? NFT_MSG_NEWSETELEM : NFT_MSG_DELSETELEM;

	assert(fd == 100 && netfilter && size >= sizeof(reply) && !flags);
	if (fails())
		return -1;
	reply.header.nlmsg_len = sizeof(reply);
	reply.header.nlmsg_type = NLMSG_ERROR;
	if (!live_ms) {		/* A question: is it there? */
		if (live_for && live_for--)
			reply.header.nlmsg_type = LIVE_TYPE;
		else
			reply.body.error = -ENOENT;
	} else {
		reply.header.nlmsg_seq = NFNL_SUBSYS_NFTABLES << 8 | type;
		answers++;
		if (answers == wrong_answer)
			reply.body.error = -ENOENT;
		if (answers + 2 == wrong_answer)
			reply.header.nlmsg_seq++;
	}
	memcpy(data, &reply, sizeof(reply));
	return sizeof(reply);
}

static int fake_prctl(int option, unsigned long value)
{
	assert(option == PR_SET_PDEATHSIG && value == SIGKILL);
	return fails() ? -1 : 0;
}

static pid_t fake_getppid(void)
{
	return parents ? (pid_t)++parents : 50;
}

static unsigned int fake_sleep(unsigned int seconds)
{
	slept += seconds;
	return 0;
}

static ssize_t fake_sendto(int fd, const void *data, size_t size, int flags, const void *to, socklen_t length)
{
	const struct nlmsghdr *header = data;

	(void)flags, (void)to, (void)length;
	if (netfilter) {
		see_batch(data, size);
		return fails() ? -1 : (ssize_t)size;
	}
	listing = header->nlmsg_flags & NLM_F_ROOT ? header->nlmsg_type : 0;
	assert(fd == 100 && size <= sizeof(question));
	memcpy(question, data, size);
	question_size = size;
	memcpy(&asked, question + size - 4, 4);
	sequence = header->nlmsg_seq;
	return fails() ? -1 : (ssize_t)size;
}

static size_t attribute(char *at, unsigned short type, uint32_t value)
{
	struct rtattr tag = { .rta_len = RTA_LENGTH(4), .rta_type = type };

	memcpy(at, &tag, sizeof(tag));
	memcpy(at + sizeof(tag), &value, 4);
	return sizeof(tag) + 4;
}

static uint32_t ipv4(const char *text)
{
	struct in_addr value;

	assert(inet_pton(AF_INET, text, &value) == 1);
	return value.s_addr;
}

static size_t dump(char *out)
{
	const int route = listing == RTM_GETROUTE;
	size_t total = 0;

	dumps++;
	for (unsigned int i = 0; i <= rows[route]; i++) {
		const struct row *row = &list[route][i];
		struct nlmsghdr header = { .nlmsg_seq = sequence,
					   .nlmsg_flags = NLM_F_MULTI | (dumps <= torn ? NLM_F_DUMP_INTR : 0) };
		size_t n = NLMSG_LENGTH(4);

		if (i == rows[route]) {
			int error = damage == ERROR_END ? -ENOMEM : 0;

			header.nlmsg_type = NLMSG_DONE;
			memcpy(out + total + NLMSG_HDRLEN, &error, sizeof(error));
			if (damage == SHORT_END)
				n = NLMSG_HDRLEN;
			if (damage == WRONG_SEQUENCE)
				header.nlmsg_seq++;
		} else if (route) {
			struct rtmsg body = { .rtm_family = AF_INET, .rtm_dst_len = row->length, .rtm_table = row->table,
					      .rtm_type = row->type };

			header.nlmsg_type = RTM_NEWROUTE;
			memcpy(out + total + NLMSG_HDRLEN, &body, sizeof(body));
			n = NLMSG_LENGTH(sizeof(body));
			n += attribute(out + total + n, RTA_OIF, row->index);
			n += attribute(out + total + n, RTA_PRIORITY, row->metric);
			if (row->other)
				n += attribute(out + total + n, RTA_GATEWAY, ipv4(row->other));
		} else {
			struct ifaddrmsg body = { .ifa_family = AF_INET, .ifa_prefixlen = row->length, .ifa_index = row->index };

			header.nlmsg_type = RTM_NEWADDR;
			memcpy(out + total + NLMSG_HDRLEN, &body, sizeof(body));
			n = NLMSG_LENGTH(sizeof(body));
			n += attribute(out + total + n, IFA_ADDRESS, ipv4(row->other));
			n += attribute(out + total + n, IFA_LOCAL, ipv4(row->local));
		}
		if (!i && damage == SHORT_ROW)
			n = NLMSG_HDRLEN;
		header.nlmsg_len = n;
		memcpy(out + total, &header, sizeof(header));
		total += n;
	}
	return total + (damage == TRAILING);
}

static ssize_t fake_recvfrom(int fd, void *data, size_t size, int flags, void *from, socklen_t *length)
{
	int near = !((asked ^ ipv4("198.51.100.20")) & ipv4(netmask));
	struct answer say = { 8, "198.51.100.20", near ? NULL : router };
	struct nlmsghdr header = { .nlmsg_type = RTM_NEWROUTE, .nlmsg_seq = sequence, .nlmsg_pid = PORT };
	struct rtmsg route = { .rtm_family = AF_INET, .rtm_dst_len = 32, .rtm_table = RT_TABLE_MAIN, .rtm_type = RTN_UNICAST };
	size_t n = NLMSG_LENGTH(sizeof(route));
	char *out = data;

	assert(fd == 100 && size == 8192 && flags == MSG_TRUNC);
	if (listing) {
		memset(from, 0, *length);
		((struct sockaddr_nl *)from)->nl_family = AF_NETLINK;
		return fails() ? -1 : (ssize_t)dump(data);
	}
	if (ppp)
		say = (struct answer){ 9, "100.64.7.20", NULL };
	if (++questions == changed)
		say = change;
	if (questions == stale)
		header.nlmsg_seq--;
	if (fails())
		return -1;
	n += attribute(out + n, RTA_TABLE, RT_TABLE_MAIN);
	n += attribute(out + n, RTA_DST, asked);
	n += attribute(out + n, RTA_OIF, say.index);
	n += attribute(out + n, RTA_PREFSRC, ipv4(say.source));
	if (say.gateway)
		n += attribute(out + n, RTA_GATEWAY, ipv4(say.gateway));
	header.nlmsg_len = n;
	memcpy(out, &header, sizeof(header));
	memcpy(NLMSG_DATA((struct nlmsghdr *)out), &route, sizeof(route));
	memset(from, 0, *length);
	((struct sockaddr_nl *)from)->nl_family = AF_NETLINK;
	return n;
}

static int fake_open(const char *path, int flags)
{
	static const char *const names[] = { "onu_binding", "onu_guard", "onu_handoffs" };

	assert(flags == (O_RDONLY | O_CLOEXEC) && !strncmp(path, "/sys/class/net/pon0/", 20));
	if (fails())
		return -1;
	offset = 0;
	open_files++;
	for (opened = 0; strcmp(path + 20, names[opened]); opened++)
		assert(opened < 2);
	return 101;
}

static ssize_t fake_read(int fd, void *data, size_t size)
{
	const char *text = records[opened];
	size_t left;

	assert(fd == 101);
	/* The binding is read first and last. It may change in between. */
	if (!opened && !offset && ++record_reads == changed)
		text = records[0] = "binding=v1 epoch=2 generation=10\n";
	if (busy) {
		busy--;
		errno = EBUSY;
		return -1;
	}
	if (fails()) {
		errno = EIO;
		return -1;
	}
	left = strlen(text) - offset;
	if (left > size)
		left = size;
	memcpy(data, text + offset, left);
	offset += left;
	return left;
}

static ssize_t fake_write(int fd, const void *data, size_t size)
{
	assert(fd == STDOUT_FILENO);
	for (unsigned int i = 0; i < 3; i++) {
		size_t n = strlen(records[i]);

		assert(size >= n && !memcmp(data, records[i], n));
		data = (const char *)data + n;
		size -= n;
		written += n;
	}
	assert(!size);
	return fails() ? -1 : (ssize_t)written;
}

#define socket fake_socket
#define close fake_close
#define ioctl fake_ioctl
#define if_nametoindex fake_index
#define setsockopt fake_option
#define bind fake_bind
#define getsockname fake_name
#define sendto fake_sendto
#define recvfrom fake_recvfrom
#define recv fake_recv
#define prctl(...) fake_prctl(__VA_ARGS__)
#define getppid fake_getppid
#define sleep fake_sleep
#define open fake_open
#define read fake_read
#define write fake_write
#define usleep(us) ((void)(us))
#define main lease_main
#include "uf-lease.c"
#undef main

static int run(const char *const *list)
{
	char text[8][64], *args[9] = { 0 };
	int count = 0, result;

	for (; list[count]; count++) {
		assert(count < 8 && strlen(list[count]) < sizeof(text[0]));
		args[count] = strcpy(text[count], list[count]);
	}
	calls = questions = record_reads = written = dumps = slept = bindings = 0;
	result = lease_main(count, args);
	assert(!open_files);
	return result;
}

static void reset(void)
{
	records[0] = "binding=v1 epoch=2 generation=9\n";
	records[1] = "guard=running last=none phase=0 trips=0\n";
	records[2] = "handoffs=v1 generation=9 600:8:1:1:1:0\n";
	broken = busy = changed = torn = wrong_answer = live_for = parents = 0;
	damage = CLEAN;
	stale = 0;
	ppp = 0;
	index_now = 8;
	rows[0] = rows[1] = 2;
	list[0][0] = (struct row){ 3, 24, 0, 0, 0, "192.168.58.1", "192.168.58.1" };
	list[0][1] = (struct row){ 9, 32, 0, 0, 0, "100.64.7.20", "100.64.0.1" };
	list[1][0] = (struct row){ 8, 0, 600, RT_TABLE_MAIN, RTN_UNICAST, NULL, "198.51.100.1" };
	list[1][1] = (struct row){ 3, 24, 0, RT_TABLE_MAIN, RTN_UNICAST, NULL, NULL };
	own = "198.51.100.20";
	netmask = "255.255.255.0";
	router = "198.51.100.1";
}

/* The default route itself leads to a router outside the subnet. */
static void outside(void)
{
	static const char *const cases[][3] = {
		{ "198.51.100.20/32", "255.255.255.255", "100.64.0.1" }, { "198.51.100.20/31", "255.255.255.254", "198.51.100.21" },
		{ "198.51.100.20/24", "255.255.255.0", "100.64.0.1" },
	};

	for (unsigned int i = 0; i < 3; i++) {
		const char *list_it[] = { "uf-lease", "pon0.600", "8", cases[i][0], cases[i][2], "203.0.113.53", NULL };

		reset();
		netmask = cases[i][1];
		list[1][0].other = router = cases[i][2];
		assert(!run(list_it) && questions == 4);
		for (changed = 1; changed <= 4; changed++) {
			change = (struct answer){ 8, "198.51.100.20", "198.51.100.3" };
			assert(run(list_it) == 1);
			change = (struct answer){ 9, "198.51.100.20", router };
			assert(run(list_it) == 1);
		}
		changed = 0;
		list[1][0].other = "198.51.100.3";
		assert(run(list_it) == 1);
	}
	printf("Lease routers: 3 outside the usual subnet accepted, 27 wrong routes refused\n");
}

static void paths(void)
{
	static const char *const good[] = { "uf-lease", GOOD, NULL };
	static const struct answer wrong[] = {
		{ 9, "198.51.100.20", "198.51.100.1" },	/* another interface */
		{ 8, "198.51.100.21", "198.51.100.1" },	/* another address of ours */
		{ 8, "198.51.100.20", "198.51.100.3" },	/* another router */
		{ 2, "192.168.58.1", NULL },		/* the LAN */
	};
	unsigned int total;

	reset();
	assert(!run(good));
	assert(questions == 6 && bindings == 1);
	total = calls;
	/* The second question about the same resolver must not accept
	 * the first answer, even though its entire route still matches. */
	stale = 4;
	assert(run(good) == 1 && questions == stale);
	reset();
	for (broken = 1; broken <= total; broken++) {
		int result = run(good);

		/* A failed close after the answer changes nothing. */
		assert(result == 1 || (!result && calls == total));
	}
	reset();
	for (changed = 1; changed <= 6; changed++) {
		for (unsigned int i = 0; i < 4; i++) {
			change = wrong[i];
			assert(run(good) == 1);
		}
		/* A resolver on the link needs no router, and must have none. */
		change = (struct answer){ 8, "198.51.100.20", changed == 1 || changed == 6 ? "198.51.100.1" : NULL };
		assert(run(good) == 1);
	}
	reset();
	index_now = 9;
	assert(run(good) == 1);
	reset();
	own = "198.51.100.21";
	assert(run(good) == 1);
	reset();
	netmask = "255.255.255.128";
	assert(run(good) == 1);
	printf("Lease paths: %u failed calls and 30 changed routes refused\n", total);
}

/* Each list must hold exactly the wanted row, in one undisturbed reading. */
static void lists(void)
{
	static const char *const dhcp[] = { "uf-lease", GOOD, NULL }, *const session[] = { "uf-lease", PPP, NULL };
	static const char *const lan[] = { "uf-lease", "only", "3", "192.168.58.1/24", NULL };
	static const struct row defaults[] = {
		{ 9, 0, 600, RT_TABLE_MAIN, RTN_UNICAST, NULL, "198.51.100.1" },
		{ 8, 0, 601, RT_TABLE_MAIN, RTN_UNICAST, NULL, "198.51.100.1" },
		{ 8, 0, 600, RT_TABLE_MAIN, RTN_UNICAST, NULL, "198.51.100.3" },
		{ 8, 0, 600, RT_TABLE_MAIN, RTN_UNICAST, NULL, NULL },
		{ 8, 0, 600, RT_TABLE_MAIN, RTN_BLACKHOLE, NULL, "198.51.100.1" },
	}, addresses[] = {
		{ 9, 31, 0, 0, 0, "100.64.7.20", "100.64.0.1" },
		{ 9, 32, 0, 0, 0, "100.64.7.21", "100.64.0.1" },
		{ 9, 32, 0, 0, 0, "100.64.7.20", "100.64.0.2" },
		{ 8, 32, 0, 0, 0, "100.64.7.20", "100.64.0.1" },
	};
	const struct row way = { 9, 0, 600, RT_TABLE_MAIN, RTN_UNICAST, NULL, NULL };
	unsigned int i, total;

	for (i = 0; i < 5; i++) {
		reset();
		list[1][0] = defaults[i];
		assert(run(dhcp) == 1 && !questions);
	}
	reset();
	list[1][1] = defaults[0];		/* a second default route */
	assert(run(dhcp) == 1);
	list[1][1].table = 100;			/* of another table, so no matter */
	assert(!run(dhcp));
	rows[1] = 0;
	assert(run(dhcp) == 1);
	for (torn = 1; torn < 4; torn++) {
		rows[1] = 2;
		assert(run(dhcp) == (torn == 3) && dumps == (torn < 3 ? torn + 1 : 3));
	}
	reset();
	for (damage = ERROR_END; damage <= TRAILING; damage++) {
		assert(run(dhcp) == 1 && !questions);
		assert(run(lan) == 1 && !questions);
	}

	reset();
	ppp = 1, index_now = 9, list[1][0] = way;
	assert(!run(session) && questions == 4 && bindings == 1);
	total = calls;
	for (broken = 1; broken <= total; broken++) {
		int result = run(session);

		/* A socket for a list is closed after its answer. */
		assert(result == 1 || calls == total);
	}
	broken = 0;
	for (i = 0; i < 4; i++) {
		list[0][1] = addresses[i];
		assert(run(session) == 1);
	}
	list[0][1] = (struct row){ 9, 32, 0, 0, 0, "100.64.7.20", "100.64.0.1" };
	list[0][2] = addresses[1];
	rows[0] = 3;
	assert(run(session) == 1);
	rows[0] = 2;
	for (changed = 1; changed <= 4; changed++) {
		change = (struct answer){ 9, "100.64.7.20", "100.64.0.1" };
		assert(run(session) == 1);
		change = (struct answer){ 2, "192.168.58.1", NULL };
		assert(run(session) == 1);
	}

	reset();
	assert(!run(lan));
	list[0][1] = (struct row){ 3, 24, 0, 0, 0, "10.58.58.1", "10.58.58.1" };
	assert(run(lan) == 1);
	list[0][1].index = 4;
	assert(!run(lan));
	list[0][0].length = 25;
	assert(run(lan) == 1);
	printf("Lease lists: 31 wrong or disturbed lists refused\n");
}

/* The permission of the LAN sharing, and the process that waits for its end. */
static void permission(void)
{
	static const char *const allow_it[] = { "uf-lease", "allow", "9", "7", NULL }, *const wait_it[] = { "uf-lease", "live", "9", NULL };
	static const char *const bad[][5] = {
		{ "uf-lease", "allow", "ppp-wan", "7" }, { "uf-lease", "allow", "0", "7" }, { "uf-lease", "allow", "9", "0" },
		{ "uf-lease", "allow", "9", "11" }, { "uf-lease", "allow", "9", "7s" }, { "uf-lease", "allow", "9" },
		{ "uf-lease", "live", "ppp-wan" }, { "uf-lease", "live", "0" }, { "uf-lease", "live" },
	};
	unsigned int total;

	reset();
	live_index = 0;
	assert(!run(allow_it) && live_index == 9 && live_ms == 7000 && answers == 2);
	total = calls;
	for (broken = 1; broken < total; broken++)
		assert(run(allow_it) == 1);
	broken = 0;
	for (wrong_answer = 1; wrong_answer <= 4; wrong_answer++)
		assert(run(allow_it) == 1);
	reset();
	live_for = 3;
	assert(!run(wait_it) && live_index == 9 && slept == 8);
	/* If the answer cannot be read, the fast path closes. */
	for (broken = 2; broken < 5; broken++) {
		live_for = 3;
		assert(!run(wait_it) && slept == 5);
	}
	broken = 1;
	assert(run(wait_it) == 2 && !slept);
	reset();
	parents = 1;
	assert(run(wait_it) == 2 && !slept);
	reset();
	for (unsigned int i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		assert(run(bad[i]) == 2 && !calls);
	printf("Lease permission: %u failed calls and 4 refusals gave none\n", total - 1);
}

static void arguments(void)
{
	static const char *const bad[][2] = {	/* position, value */
		{ "1", "" }, { "1", "br-lan" }, { "1", "pon0." }, { "1", "pon0.0" }, { "1", "pon0.4084" }, { "1", "pon0.0600" },
		{ "1", "pon0.600 " }, { "1", "pon0.-1" }, { "1", "pon0.600.1" }, { "1", "pon0.6000000000000000000000" },
		{ "1", "pon0.600\n" }, { "1", "pon1" }, { "2", "" }, { "2", "0" }, { "2", "-8" }, { "2", "+8" }, { "2", " 8" },
		{ "2", "8x" }, { "2", "2147483648" }, { "2", "99999999999999999999" }, { "3", "" }, { "3", "198.51.100.20" },
		{ "3", "/24" }, { "3", "198.51.100.20/" }, { "3", "198.51.100.20/0" }, { "3", "198.51.100.20/33" },
		{ "3", "198.51.100.20/24/8" }, { "3", "198.51.100.20/24 " }, { "3", "0.0.0.0/24" }, { "3", "198.51.100/24" },
		{ "3", "198.51.100.020/24" }, { "3", "198.51.100.1/24" }, { "4", "" }, { "4", "0.0.0.0" },
		{ "4", "198.51.100.20" }, { "4", "$(reboot)" }, { "4", "::1" }, { "5", "" }, { "5", "198.51.100.20" },
		{ "5", "0.0.0.0" }, { "5", "203.0.113.53;reboot" }, { "6", "" }, { "6", "203.0.113.256" }, { "6", "203.0.113.54 1.1.1.1" },
	};
	unsigned int i;

	reset();
	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		const char *list[] = { "uf-lease", GOOD, NULL };

		list[bad[i][0][0] - '0'] = bad[i][1];
		assert(run(list) == 2 && !calls);
	}
	for (int count = 1; count < 9; count++) {
		const char *list[] = { "uf-lease", GOOD, "203.0.113.55", NULL };

		list[count] = NULL;
		if (count != 6 && count != 7)
			assert(run(list) == 2 && !calls);
	}
	printf("Lease arguments: %u hostile values refused before any system call\n", i);
}

static void status(void)
{
	static const char *const list[] = { "uf-lease", "status", NULL };
	static const char *const bad[] = { "", "no end of line", "two\nlines\n", "\n\n" };
	static char huge[4096];
	unsigned int total;
	size_t size;

	reset();
	size = strlen(records[0]) + strlen(records[1]) + strlen(records[2]);
	assert(!run(list) && written == size);
	total = calls;
	for (broken = 1; broken <= total; broken++) {
		assert(run(list) == 1);
		assert(!written || broken == total);
	}
	reset();
	busy = 9;
	assert(!run(list) && written == size);
	busy = 10;
	assert(run(list) == 1 && !written);
	reset();
	changed = 2;
	assert(run(list) == 1 && !written);
	memset(huge, 'x', sizeof(huge) - 2);
	huge[sizeof(huge) - 2] = '\n';
	for (int record = 0; record < 3; record++) {
		for (unsigned int i = 0; i < 5; i++) {
			reset();
			records[record] = i < 4 ? bad[i] : huge;
			assert(run(list) == 1 && !written);
		}
	}
	printf("Lease status: %u failed calls, a change and 15 bad records gave no output\n", total);
}

int main(void)
{
	paths();
	outside();
	lists();
	permission();
	arguments();
	status();
	return 0;
}
