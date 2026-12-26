/* SPDX-License-Identifier: GPL-2.0-only */
/* What guest.c and port.c say to each other through /proc/uf-bench. */
#include <linux/types.h>

#define UF_BENCH_FRAME 1536

struct uf_bench_request {
	__u32 count;	/* frames in one receive poll, up to 32 */
	__u32 ip;	/* offset of the IPv4 header */
	__u8 frame[UF_BENCH_FRAME];
};

struct uf_bench_result {
	__u64 ns;
	__u32 frames, bytes;	/* sent by this port */
	__u32 written;	/* of "last", what a driver writes back from the cache */
	__u8 last[UF_BENCH_FRAME];	/* only after a request for one frame */
};
