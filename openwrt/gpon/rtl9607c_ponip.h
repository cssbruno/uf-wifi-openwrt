/* SPDX-License-Identifier: GPL-2.0-only */
/* Packet buffer, transmit scheduler and switch port of the PON side.
 *
 * The other files only check these blocks. Here they are set up, with the
 * values and in the order of the factory kernel for GPON and chip revision
 * 2. check_ponip.py runs that kernel's code on the PC and compares.
 *
 * Nothing here can allow light or traffic. Every stream stays invalid, the
 * port stays isolated, and the gates of the owner open them later. */
#ifndef UF_RTL9607C_PONIP_H
#define UF_RTL9607C_PONIP_H

#ifdef __KERNEL__
#include <linux/regmap.h>
#include <linux/reset.h>
#include <linux/types.h>
#endif
#include "rtl9607c_queues.h"

/* Two buffers in DRAM, for upstream and downstream. The factory reserves
 * one more page behind each of them. */
#define UF_PONIP_PAGE	128U
#define UF_PONIP_DRAM	0x100000U
#define UF_PONIP_BYTES	(UF_PONIP_DRAM + 0x1000U)

#define UF_PONIP_UP	0xf020e8U	/* bit 0: engine on */
#define UF_PONIP_DOWN	0xf0a0bcU
#define UF_PONIP_UP_DMA	0xf020f8U
#define UF_PONIP_DOWN_DMA 0xf0a0c8U
#define UF_PONIP_UP_IO	0xf05434U	/* bits 4 and 5: transfers to DRAM */
#define UF_PONIP_DOWN_IO 0xf0d434U
#define UF_PONIP_SELECT	0xf02108U	/* 7 bits per stream: physical queue */
#define UF_PONIP_VALID	0xf02188U	/* 1 bit per stream */
#define UF_PONIP_OMCI	0xf021a0U	/* the stream that carries OMCI */
#define UF_PONIP_CIR	0xf021e4U	/* one word per queue */
#define UF_PONIP_PIR	0xf023e4U
#define UF_PONIP_MEMBER	0xf025e4U	/* one word per T-CONT, one bit per queue */
#define UF_PONIP_TCONT	0xf02664U	/* 1 bit per T-CONT */
#define UF_PONIP_TYPE	0xf02668U	/* 1 bit per queue, zero: strict priority */
#define UF_PONIP_WEIGHT	0xf0267cU	/* 10 bits per queue */
#define UF_PONIP_LEVEL	0xf02730U	/* one word per stream */
#define UF_PONIP_DS	0xf0a0e4U	/* 2 bits per stream: downstream queue */
#define UF_PONIP_LINK	0x0001e0U	/* forced abilities of port 5 */
#define UF_PONIP_FORCE	0x00024cU
#define UF_PONIP_LINK_UP (1U << 4)
#define UF_PONIP_MAX_RATE 0x3ffffU

struct uf_ponip_word { unsigned int reg, mask, value; };

/* While both engines are off. 40 and 128 pages stay free as the factory
 * keeps them: 8192-40-128 and 8192-40-32 are the limits of the two sides. */
static const struct uf_ponip_word uf_ponip_sizes[] = {
	{ 0xf021a8, 0x1fff, 0x7f }, { 0xf0a0dc, 0x1fff, 0x1f },
	{ 0xf021a8, 0x1fff0000, 0x1fff0000 }, { 0xf0a0dc, 0x1fff0000, 0x1fff0000 },
	{ 0xf020f0, 0x1fff, 0x7e }, { 0xf0a0c4, 0x1fff, 0x1e },
	{ 0xf020f0, 0x1fff0000, 0x1f580000 }, { 0xf0a0c4, 0x1fff0000, 0x1fb80000 },
	{ 0xf02728, 0x1fff, 0x1f30 },
	{ 0xf0272c, 0x1fff0000, 0x1ee00000 }, { 0xf0272c, 0x1fff, 0x1e40 },
};
#define UF_PONIP_LEVELS	(150U << 16 | 130U)

static const struct uf_ponip_word uf_ponip_modes[] = {
	{ 0xf0a108, 0x1fff, 0x1fb6 }, { 0xf0a108, 0x1fff0000, 0x1f960000 },
	{ UF_PONIP_UP, 4, 0 }, { UF_PONIP_DOWN, 4, 0 }, { UF_PONIP_UP, 2, 2 },
	{ 0xf02100, 0x30, 0x10 }, { 0xf02100, 0xf, 3 },
	{ 0xf021a8, 0x6000, 0 }, { 0xf0a0dc, 0x6000, 0 },
	{ 0xf05438, 0x30, 0 }, { 0xf05438, 3, 0 }, { 0xf0d438, 0x30, 0 }, { 0xf0d438, 3, 0 },
};

/* After both engines are on. The transfers to DRAM come last. */
static const struct uf_ponip_word uf_ponip_transfers[] = {
	{ 0xf05400, 0x40, 0x40 }, { 0xf0d400, 0x40, 0x40 },	/* adds one bit of three */
	{ 0xf0404c, 1U << 26, 1U << 26 }, { 0xf0404c, 1U << 17, 1U << 17 },
	{ 0xf0404c, 1U << 16, 1U << 16 },
	{ 0xf0c04c, 1U << 26, 1U << 26 }, { 0xf0c04c, 1U << 17, 1U << 17 },
	{ 0xf0c04c, 1U << 16, 1U << 16 },
	{ 0xf04040, 0x1c00, 0xc00 }, { 0xf04040, 6, 2 }, { 0xf04040, 1, 1 }, { 0xf04044, 0x20, 0x20 },
	{ 0xf0c040, 0x1c00, 0xc00 }, { 0xf0c040, 6, 2 }, { 0xf0c040, 1, 1 }, { 0xf0c044, 0x20, 0x20 },
	{ UF_PONIP_UP_IO, 1U << 31, 1U << 31 }, { UF_PONIP_UP_IO, 1U << 29, 0 },
	{ UF_PONIP_UP_IO, 1U << 28, 1U << 28 }, { UF_PONIP_UP_IO, 0x180000, 0x80000 },
	{ UF_PONIP_UP_IO, 0x1800, 0x1000 }, { UF_PONIP_UP_IO, 0xc0, 0x40 },
	{ UF_PONIP_UP_IO, 0x20, 0x20 }, { UF_PONIP_UP_IO, 0x10, 0x10 },
	{ UF_PONIP_DOWN_IO, 1U << 31, 1U << 31 }, { UF_PONIP_DOWN_IO, 1U << 29, 0 },
	{ UF_PONIP_DOWN_IO, 1U << 28, 1U << 28 }, { UF_PONIP_DOWN_IO, 0x180000, 0x80000 },
	{ UF_PONIP_DOWN_IO, 0x1800, 0x1000 }, { UF_PONIP_DOWN_IO, 0xc0, 0x40 },
	{ UF_PONIP_DOWN_IO, 0x20, 0x20 }, { UF_PONIP_DOWN_IO, 0x10, 0x10 },
};

/* Before the queues: a bandwidth threshold in both halves, the limit on the
 * peak rate, and the priority of OMCI towards the CPU. */
static const struct uf_ponip_word uf_ponip_scheduler[] = {
	{ 0x0405c4, 1, 1 }, { 0xf0219c, 0x3fff0000, 0x50000 }, { 0xf0219c, 0x3fff, 5 },
	{ 0xf021e0, 1U << 18, 1U << 18 }, { 0x011144, 7, 7 }, { 0x00029c, 8, 8 },
};

/* Port 5 as the VLAN set-up of the factory leaves it, for the checks in
 * rtl9607c_tables.c: keep tags, no port VLAN, and filter what arrives. */
static const struct uf_ponip_word uf_ponip_port[] = {
	{ 0x013014, 0xfff000, 0 }, { 0x02a014, 0xffffffff, 1 }, { 0x013004, 0x20, 0x20 },
};

/* A T-CONT and one of the 32 queues of its group of eight. */
struct uf_ponip_queue { unsigned int tcont, local; };

static inline unsigned int uf_ponip_physical(const struct uf_ponip_queue *q)
{
	return 32 * (q->tcont / 8) + q->local;
}

#ifdef __KERNEL__
struct device;

/* The memory belongs to the engines from the first start on. It is reserved
 * once, while the board still has large free blocks, and given back only
 * after both engines were seen stopped. */
struct uf_ponip {
	struct device *dev;
	struct regmap *map;		/* the switch, uncached */
	struct reset_control *block, *clock;
	void *up, *down;
	dma_addr_t up_dma, down_dma;
	unsigned int odd;		/* settings that read back otherwise */
	bool running;			/* or a stop that was not confirmed */
	bool block_held, clock_held;	/* one shared reset reference per reservation */
	int reset_error;		/* never retry a failed deassert on the same handles */
};

/* Process context. The resets may be NULL only in a test. */
int uf_ponip_reserve(struct uf_ponip *p, struct device *dev, struct regmap *map);
/* -EBUSY while the engines may still use the memory. */
int uf_ponip_release(struct uf_ponip *p);
/* RTNL, laser blocked, port 5 isolated, nothing of the PON in the GMAC.
 * Always from the beginning, so it also discards what an earlier session
 * left behind. An error leaves every stream invalid. */
int uf_ponip_start(struct uf_ponip *p, const struct uf_ponip_queue *queue, unsigned int count);
/* RTNL. The link of port 5 to the switch, which has no PHY to report it. */
int uf_ponip_link(struct uf_ponip *p, bool up);
int uf_ponip_stop(struct uf_ponip *p);
#endif
#endif
