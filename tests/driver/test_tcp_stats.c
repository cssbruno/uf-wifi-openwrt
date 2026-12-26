// SPDX-License-Identifier: GPL-2.0-only
/* Synthetic snapshots. No socket or network namespace required. */
#include <stdio.h>
#undef NDEBUG
#include <assert.h>
#include "uf_tcp_stats.h"

static struct tcp_info start[2], finish[2];
static unsigned int rejected;

static void prepare(void)
{
	unsigned int i;

	for (i = 0; i < 2; i++) {
		start[i] = (struct tcp_info){
			.tcpi_state = 1, .tcpi_bytes_sent = UINT64_MAX - 8192,
			.tcpi_bytes_received = 8 + i, .tcpi_bytes_acked = 5 + i,
			.tcpi_bytes_retrans = 7 + i, .tcpi_total_retrans = 3 + i,
			.tcpi_data_segs_in = 11, .tcpi_data_segs_out = 12,
			.tcpi_segs_in = 15, .tcpi_segs_out = UINT32_MAX - 20,
		};
		finish[i] = start[i];
		finish[i].tcpi_bytes_sent += 4096 + 100 * i;
		finish[i].tcpi_bytes_received += 4096;
		finish[i].tcpi_bytes_acked += 4096;
		finish[i].tcpi_bytes_retrans += 100 * i;
		finish[i].tcpi_total_retrans += i;
		finish[i].tcpi_data_segs_out += 4 + i;
		finish[i].tcpi_data_segs_in += 5 - i;
		finish[i].tcpi_segs_out += 7 + i;
		finish[i].tcpi_segs_in += 8 - i;
	}
}

static void refuse(int expected)
{
	struct uf_tcp_counts out[2], saved[2];

	memset(saved, 0xa5, sizeof(saved));
	memcpy(out, saved, sizeof(out));
	assert(uf_tcp_measure(start, finish, 4096, out) == expected);
	assert(!memcmp(out, saved, sizeof(out)));
	rejected++;
	prepare();
}

int main(void)
{
	struct uf_tcp_counts out[2];
	unsigned int i;

	prepare();
	assert(!uf_tcp_measure(start, finish, 4096, out));
	assert(out[0].sent == 4096 && out[1].sent == 4196 && out[1].repeated == 100);
	for (i = 0; i < 2; i++) {
		assert(out[i].received == 4096 && out[i].acked == 4096 && out[i].retrans == i);
		assert(out[i].data_out == 4+i && out[i].out - out[i].data_out == 3);
		start[i].tcpi_state = 0;
		refuse(-EBUSY);
		finish[i].tcpi_state = 7;
		refuse(-EBUSY);
		start[i].tcpi_unacked = 1;
		refuse(-EBUSY);
		finish[i].tcpi_unacked = 1;
		refuse(-EBUSY);
		start[i].tcpi_notsent_bytes = 1;
		refuse(-EBUSY);
		finish[i].tcpi_notsent_bytes = 1;
		refuse(-EBUSY);
#define REGRESSED(field) do { finish[i].field = start[i].field - 1; refuse(-ERANGE); } while (0)
		REGRESSED(tcpi_bytes_sent);
		REGRESSED(tcpi_bytes_received);
		REGRESSED(tcpi_bytes_acked);
		REGRESSED(tcpi_bytes_retrans);
		REGRESSED(tcpi_total_retrans);
		REGRESSED(tcpi_data_segs_in);
		REGRESSED(tcpi_data_segs_out);
		REGRESSED(tcpi_segs_in);
		REGRESSED(tcpi_segs_out);
#undef REGRESSED
		finish[i].tcpi_bytes_sent++;
		refuse(-EIO);
		finish[i].tcpi_bytes_received--;
		refuse(-EIO);
		finish[i].tcpi_bytes_acked--;
		refuse(-EIO);
		finish[i].tcpi_bytes_retrans++;
		refuse(-EIO);
		finish[i].tcpi_total_retrans += 5;
		refuse(-EIO);
		finish[i].tcpi_data_segs_out++;
		refuse(-EIO);
		finish[i].tcpi_data_segs_in++;
		refuse(-EIO);
		finish[i].tcpi_segs_out++;
		refuse(-EIO);
		finish[i].tcpi_segs_in++;
		refuse(-EIO);
	}
	assert(rejected == 48);
	assert(uf_tcp_measure(NULL, finish, 4096, out) == -EINVAL);
	assert(uf_tcp_measure(start, NULL, 4096, out) == -EINVAL);
	assert(uf_tcp_measure(start, finish, 4096, NULL) == -EINVAL);
	assert(uf_tcp_measure(start, finish, 0, out) == -EINVAL);
	puts("TCP accounting: two directions, 48 refused snapshots, four invalid inputs, no partial publication.");
	return 0;
}
