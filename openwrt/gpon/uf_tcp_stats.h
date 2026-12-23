/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_TCP_STATS_H
#define UF_TCP_STATS_H

/* Userspace only. Observe both ends of a test connection owned by the
 * caller. A valid interval excludes the handshake, FIN and outstanding
 * data. These segment comparisons require a path without aggregation. */
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <linux/tcp.h>

struct uf_tcp_counts {
	uint64_t sent, received, acked, repeated;
	uint32_t retrans, data_out, data_in, out, in;
};

static inline int uf_tcp_observe(int fd, struct tcp_info *out)
{
	struct tcp_info info = { 0 };
	socklen_t size = sizeof(info);

	if (!out)
		return -EINVAL;
	if (getsockopt(fd, IPPROTO_TCP, TCP_INFO, &info, &size))
		return -errno;
	if (size < offsetof(struct tcp_info, tcpi_bytes_retrans) + sizeof(info.tcpi_bytes_retrans))
		return -ENODATA;
	/* Linux TCP_ESTABLISHED. The UAPI tcp.h omits the state enum. */
	if (info.tcpi_state != 1)
		return -ENOTCONN;
	if (info.tcpi_unacked || info.tcpi_notsent_bytes)
		return -EAGAIN;
	*out = info;
	return 0;
}

/* Baseline and final readings use the same socket order. Compare each
 * sender to its peer. Never publish half a pair on short or stale data. */
static inline int uf_tcp_measure(const struct tcp_info before[2], const struct tcp_info after[2],
				 uint64_t expected, struct uf_tcp_counts out[2])
{
	struct uf_tcp_counts pair[2];
	unsigned int i;

	if (!before || !after || !out || !expected)
		return -EINVAL;
	for (i = 0; i < 2; i++) {
		const struct tcp_info *a = &before[i], *b = &after[i];
		const struct tcp_info *r = &before[1-i], *s = &after[1-i];
		struct uf_tcp_counts *p = &pair[i];

		if (a->tcpi_state != 1 || b->tcpi_state != 1 || a->tcpi_unacked || b->tcpi_unacked ||
		    a->tcpi_notsent_bytes || b->tcpi_notsent_bytes)
			return -EBUSY;
		if (b->tcpi_bytes_sent < a->tcpi_bytes_sent || b->tcpi_bytes_acked < a->tcpi_bytes_acked ||
		    b->tcpi_bytes_retrans < a->tcpi_bytes_retrans || b->tcpi_total_retrans < a->tcpi_total_retrans ||
		    b->tcpi_segs_out < a->tcpi_segs_out || b->tcpi_data_segs_out < a->tcpi_data_segs_out ||
		    s->tcpi_bytes_received < r->tcpi_bytes_received || s->tcpi_data_segs_in < r->tcpi_data_segs_in ||
		    s->tcpi_segs_in < r->tcpi_segs_in)
			return -ERANGE;
		*p = (struct uf_tcp_counts){
			.sent = b->tcpi_bytes_sent - a->tcpi_bytes_sent,
			.received = s->tcpi_bytes_received - r->tcpi_bytes_received,
			.acked = b->tcpi_bytes_acked - a->tcpi_bytes_acked,
			.repeated = b->tcpi_bytes_retrans - a->tcpi_bytes_retrans,
			.retrans = b->tcpi_total_retrans - a->tcpi_total_retrans,
			.data_out = b->tcpi_data_segs_out - a->tcpi_data_segs_out,
			.data_in = s->tcpi_data_segs_in - r->tcpi_data_segs_in,
			.out = b->tcpi_segs_out - a->tcpi_segs_out,
			.in = s->tcpi_segs_in - r->tcpi_segs_in,
		};
		if (p->sent < p->repeated || p->sent - p->repeated != expected ||
		    p->received != expected || p->acked != expected ||
		    !!p->repeated != !!p->retrans || p->retrans > p->repeated ||
		    p->retrans >= p->data_out || p->data_out - p->retrans > expected ||
		    p->data_out > p->out ||
		    p->data_out != p->data_in || p->out != p->in)
			return -EIO;
	}
	memcpy(out, pair, sizeof(pair));
	return 0;
}

#endif
