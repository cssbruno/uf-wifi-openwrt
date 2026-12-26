// SPDX-License-Identifier: GPL-2.0-only
/* The cache instructions for a DMA buffer, before and after cache-lines.patch.
 * test_cache_lines.py takes both versions from the kernel. Here an instruction
 * only writes down what it is and which line it touches. */
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#undef __always_inline
#define __always_inline inline __attribute__((always_inline))
#define unlikely(x) (x)
#define likely(x) (x)
#define WARN_ON(x) ({ assert(!(x)); false; })
#define preempt_disable() ((void)0)
#define preempt_enable() ((void)0)
#define __sync() note(0, 0)
#define CPU_BMIPS5000 1
#define CPU_LOONGSON64 2
#define current_cpu_type() 0
#define cpu_has_inclusive_pcaches 0
#define R4K_INDEX 1
#define r4k_op_needs_ipi(type) needs_ipi
#define R4600_HIT_CACHEOP_WAR_IMPL ((void)0)
#define r4k_blast_dcache() note(99, 0)
#define r4k_blast_scache() assert(0)
#define r4k_blast_scache_node(n) assert(0)
#define prefetch_cache_inv(a, n) assert(0)
#define bc_wback_inv mips_sc_wback_inv
#define bc_inv mips_sc_inv
#define scache_size 262144
#define dcache_size 32768
enum { Hit_Invalidate_D = 0x11, Hit_Writeback_Inv_D = 0x15, Hit_Invalidate_SD = 0x13, Hit_Writeback_Inv_SD = 0x17 };

static unsigned int line[2];
static bool needs_ipi;
#define cpu_dcache_line_size() (line[0] + 0UL)
#define cpu_scache_line_size() (line[1] + 0UL)

static struct { unsigned int op; unsigned long addr; } log_[2][4096];
static unsigned int logged[2], now;
static void note(unsigned int op, unsigned long addr)
{
	/* The address only selects a line. */
	unsigned int size = op & 2 ? line[1] : line[0];

	assert(logged[now] < 4096);
	log_[now][logged[now]].op = op;
	log_[now][logged[now]++].addr = addr & ~(size - 1UL);
}
#define cache_op(op, addr) note(op, addr)
#define cache_unroll(times, insn, op, addr, size) \
	do { for (int i_ = 0; i_ < (times); i_++) note(op, (addr) + i_ * (size)); } while (0)

#define mips_sc_wback_inv old_sc_wback_inv
#define mips_sc_inv old_sc_inv
#define r4k_dma_cache_wback_inv old_wback_inv
#define r4k_dma_cache_inv old_inv
#include "old.inc"
#undef mips_sc_wback_inv
#undef mips_sc_inv
#undef r4k_dma_cache_wback_inv
#undef r4k_dma_cache_inv
#define mips_sc_wback_inv new_sc_wback_inv
#define mips_sc_inv new_sc_inv
#include "new.inc"

int main(void)
{
	static const unsigned int sizes[] = { 16, 32, 64 };
	unsigned int cases = 0, l1, l2, way, offset, size;

	for (l1 = 0; l1 < 3; l1++)
		for (l2 = 0; l2 < 3; l2++)
			for (offset = 0; offset < 70; offset++)
				for (size = 1; size < 1700; size += offset % 32 ? 7 : 1)
					for (way = 0; way < 2; way++) {
						unsigned long start = 0x80400000UL + offset;

						line[0] = sizes[l1];
						line[1] = sizes[l2];
						logged[0] = logged[1] = 0;
						now = 0;
						(way ? old_inv : old_wback_inv)(start, size);
						now = 1;
						(way ? r4k_dma_cache_inv : r4k_dma_cache_wback_inv)(start, size);
						assert(logged[0] && logged[0] == logged[1]);
						assert(!memcmp(log_[0], log_[1], logged[0] * sizeof(log_[0][0])));
						cases++;
					}
	/* A buffer as large as the cache still takes the short way, where it may. */
	for (way = 0; way < 2; way++) {
		needs_ipi = false;
		logged[1] = 0;
		(way ? r4k_dma_cache_inv : r4k_dma_cache_wback_inv)(0x80400000UL, dcache_size);
		assert(logged[1] && log_[1][0].op == 99);
	}
	printf("Cache lines: %u ranges, the same instructions in the same order\n", cases);
	return 0;
}
