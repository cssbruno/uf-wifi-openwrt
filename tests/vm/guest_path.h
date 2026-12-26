/* SPDX-License-Identifier: GPL-2.0-only */
/* Only included by the diskless guest's IP test. Compare the independently
 * reported GMAC counters around the whole transaction, including DNS. */
#include "uf_tcp_stats.h"

/* Let delayed ACKs settle outside the measured application times.
 * Keep the same two descriptors across both loads and all three reads. */
static unsigned long long tcp_boundary(int client, int peer, struct tcp_info pair[2])
{
	unsigned long long limit = clock_ns() + 1000000000ULL;
	int a, b;

	do {
		a = uf_tcp_observe(client, &pair[0]);
		b = uf_tcp_observe(peer, &pair[1]);
		CHECK((!a || a == -EAGAIN) && (!b || b == -EAGAIN));
		if (!a && !b) {
			/* The final ACK can leave the client between these
			 * two reads. Bracket the peer sample with unchanged
			 * segment counters before accepting this boundary. */
			struct tcp_info again;
			int rc = uf_tcp_observe(client, &again);
			unsigned long long end = clock_ns();

			CHECK(!rc || rc == -EAGAIN);
			if (!rc && pair[0].tcpi_segs_out == again.tcpi_segs_out &&
			    pair[0].tcpi_segs_in == again.tcpi_segs_in) {
				CHECK(end < limit);
				return end;
			}
		}
		usleep(2000);
	} while (clock_ns() < limit);
	CHECK(0);
	return 0;
}

static void tcp_account(const char *name, const struct tcp_info reads[3][2],
			const unsigned long long times[3])
{
	struct uf_tcp_counts phases[2][2];
	unsigned int i, j;

	for (i = 0; i < 2; i++) {
		int rc = uf_tcp_measure(reads[i], reads[i + 1], i ? 131072 : 32768, phases[i]);

		if (rc) {
			for (j = 0; j < 2; j++) {
				const struct tcp_info *a = &reads[i][j], *b = &reads[i + 1][j];

				fprintf(stderr, "TCP %s phase=%u end=%u out=%u..%u in=%u..%u retrans=%u..%u\n",
					name, i, j, a->tcpi_segs_out, b->tcpi_segs_out, a->tcpi_segs_in,
					b->tcpi_segs_in, a->tcpi_total_retrans, b->tcpi_total_retrans);
			}
			errno = -rc;
			CHECK(!rc);
		}
	}
	printf("tcpacct=v1 %s index=%u begin=%llu split=%llu end=%llu",
	       name, if_nametoindex(name), times[0], times[1], times[2]);
	for (i = 0; i < 2; i++) {
		for (j = 0; j < 2; j++) {
			const struct uf_tcp_counts *p = &phases[i][j];

			printf(" %s_%s=%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u",
			       i ? "duplex" : "seq", j ? "down" : "up",
			       (unsigned long long)p->sent, (unsigned long long)p->received,
			       (unsigned long long)p->acked, (unsigned long long)p->repeated,
			       p->retrans, p->data_out, p->data_in, p->out, p->in);
		}
	}
	putchar('\n');
}

/* Read the two base interfaces. A VLAN moves to the independent peer
 * namespace by itself, whereas an untagged run moves ufwan0 there.
 * /proc/self/net/dev follows the calling task's current namespace. */
struct endpoint_sample {
	char fields[256];
	unsigned long long ns;
};

static void endpoint_stats(const char *name, struct endpoint_sample *sample)
{
	unsigned long long rx, tx, re, te, rd, td;
	char line[512], dev[IFNAMSIZ];
	int size;
	unsigned int found = 0, index = if_nametoindex(name);
	FILE *stream = fopen("/proc/self/net/dev", "r");

	CHECK(index && stream);
	while (fgets(line, sizeof(line), stream)) {
		if (sscanf(line, " %15[^:]:", dev) != 1 || strcmp(dev, name))
			continue;
		CHECK(sscanf(line, " %*15[^:]: %*s %llu %llu %llu %*s %*s %*s %*s "
			     "%*s %llu %llu %llu", &rx, &re, &rd, &tx, &te, &td) == 6);
		found++;
	}
	CHECK(found == 1 && !ferror(stream));
	CHECK(!fclose(stream));
	sample->ns = clock_ns();
	size = snprintf(sample->fields, sizeof(sample->fields),
			"%s index=%u rx=%llu tx=%llu rx_errors=%llu tx_errors=%llu "
			"rx_dropped=%llu tx_dropped=%llu", name, index, rx, tx, re, te, rd, td);
	CHECK(size > 0 && (size_t)size < sizeof(sample->fields));
}

static void endpoints(int base, int remote, const char *path, struct endpoint_sample pair[2])
{
	int moved = !strcmp(path, "pon0");

	endpoint_stats("pon0", &pair[0]);
	if (moved)
		CHECK(!setns(remote, CLONE_NEWNET));
	endpoint_stats("ufwan0", &pair[1]);
	if (moved)
		CHECK(!setns(base, CLONE_NEWNET));
}

static void path_snapshot(int base, int remote, const char *path, const char *phase)
{
	char binding[512], check[512], data[160], ingress[160];
	struct endpoint_sample first[2], last[2];
	int before = !strcmp(phase, "before");

	read_attribute("/sys/class/net/pon0/onu_binding", binding, sizeof(binding));
	/* The peer can already send before the first application packet.
	 * Bracket DMA with two stable endpoint pairs, without restarting the
	 * traffic or changing the generation. Never publish a partial pair. */
	for (int attempt = 0; ; attempt++) {
		endpoints(base, remote, path, first);
		usleep(2000);
		read_attribute("/sys/class/net/pon0/onu_data", data, sizeof(data));
		read_attribute("/sys/class/net/pon0/onu_ingress", ingress, sizeof(ingress));
		endpoints(base, remote, path, last);
		read_attribute("/sys/class/net/pon0/onu_binding", check, sizeof(check));
		CHECK(!strcmp(binding, check) && !strncmp(binding, "binding=v1 ", 11));
		if (!strcmp(first[0].fields, last[0].fields) &&
		    !strcmp(first[1].fields, last[1].fields) && strstr(data, " pending=0 "))
			break;
		CHECK(attempt < 9);
	}
	if (before)
		printf("Path %s %sPath %s %sPath %s %s", phase, binding, phase, data, phase, ingress);
	for (int i = 0; i < 2; i++)
		printf("endpoint=v1 %s %s %s ns=%llu\n", phase, path, last[i].fields, last[i].ns);
	if (!before)
		printf("Path %s %sPath %s %sPath %s %s", phase, binding, phase, data, phase, ingress);
}

/* Queue a window in BOTH directions before either socket is drained.
 * Alternate the first sender. Mark every block with the run, sequence
 * and direction, and compare the complete payload at its destination. */
static void duplex(int client, int peer, int tcp, unsigned long long marker)
{
	int fd[2] = {client, peer}, yes = 1;
	struct timeval timeout = { .tv_sec = 4 };
	struct pollfd ready[2] = { { .fd = client, .events = POLLIN }, { .fd = peer, .events = POLLIN } };
	const unsigned int sizes[] = { 64, 512, 1280, 1472 };
	unsigned char tx[2][8][8192], received[8192];
	unsigned int window = tcp ? 1 : 8, blocks = tcp ? 16 : 4, total = 0;
	unsigned long long start, duration;

	if (tcp) {
		for (unsigned int i = 0; i < 2; i++) {
			CHECK(!setsockopt(fd[i], IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes)));
			CHECK(!setsockopt(fd[i], SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout)));
			CHECK(!setsockopt(fd[i], SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof(timeout)));
		}
	}
	start = clock_ns();
	for (unsigned int n = 0; n < blocks; n++) {
		unsigned int len = tcp ? 8192 : sizes[n];

		for (unsigned int i = 0; i < window; i++) {
			for (unsigned int j = 0; j < 2; j++) {
				unsigned int src = (i + j + n) % 2;
				unsigned char *buf = tx[src][i];

				memset(buf, 1 + n + 32 * i + 16 * src, len);
				memcpy(buf, &marker, sizeof(marker));
				buf[8] = src;
				buf[9] = n;
				buf[10] = i;
				for (unsigned int sent = 0; sent < len;) {
					ssize_t written = send(fd[src], buf + sent, len - sent, MSG_NOSIGNAL);

					if (written < 0 && errno == EINTR)
						continue;
					CHECK(written > 0 && (tcp || (unsigned int)written == len));
					sent += written;
				}
			}
		}
		for (unsigned int i = 0; i < window; i++) {
			for (unsigned int src = 0; src < 2; src++) {
				CHECK(recv(fd[1 - src], received, len, tcp ? MSG_WAITALL : MSG_TRUNC) == len);
				CHECK(!memcmp(received, tx[src][i], len));
			}
		}
		total += window * len;
	}
	duration = clock_ns() - start;
	CHECK(duration && !poll(ready, 2, 0));
	printf("Path duplex %s blocks=%u bytes_each=%u ns=%llu\n",
	       tcp ? "tcp" : "udp", blocks * window, total, duration);
}

/* A successful send alone does not tell us which interface received a
 * reply. Verify the kernel's pktinfo on the unbound resolver client. */
static void dns_reply(int fd, unsigned char *buf, size_t length, const char *name,
		      struct in_addr expected)
{
	union { struct cmsghdr align; unsigned char data[CMSG_SPACE(sizeof(struct in_pktinfo))]; } control;
	struct iovec iov = { .iov_base = buf, .iov_len = length };
	struct msghdr msg = {
		.msg_iov = &iov, .msg_iovlen = 1, .msg_control = control.data,
		.msg_controllen = sizeof(control.data),
	};
	struct in_pktinfo info;
	struct cmsghdr *cmsg;

	CHECK(recvmsg(fd, &msg, MSG_TRUNC) == (ssize_t)length);
	CHECK(!(msg.msg_flags & (MSG_TRUNC | MSG_CTRUNC)));
	cmsg = CMSG_FIRSTHDR(&msg);
	CHECK(cmsg && cmsg->cmsg_level == IPPROTO_IP && cmsg->cmsg_type == IP_PKTINFO &&
	      cmsg->cmsg_len == CMSG_LEN(sizeof(info)));
	memcpy(&info, CMSG_DATA(cmsg), sizeof(info));
	CHECK(info.ipi_ifindex > 0 && (unsigned int)info.ipi_ifindex == if_nametoindex(name));
	CHECK(info.ipi_addr.s_addr == expected.s_addr);
}
