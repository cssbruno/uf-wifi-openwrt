// SPDX-License-Identifier: GPL-2.0-only
/* Fixed MMIO model for the board-sized shared rings. No real DMA. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "rtl9607c_data.h"

typedef uint32_t u32;
typedef uintptr_t dma_addr_t;
typedef uint8_t u8;
typedef uint64_t u64;
#define BIT(n) (1U << (n))
#define GENMASK(n, m) ((UINT32_MAX >> (31 - (n))) & (UINT32_MAX << (m)))
#define U32_MAX UINT32_MAX
#define IS_ALIGNED(x, n) (((x) & ((n) - 1)) == 0)
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
#define lower_32_bits(x) ((uint32_t)(x))
#define is_power_of_2(x) ((x) && !((x) & ((x) - 1)))
#define IS_ERR_OR_NULL(x) (!(x))
#define ERR_PTR(n) ((struct uf_gmac_omcc_rx *)(intptr_t)(n))
#define IS_ERR(p) ((uintptr_t)(p) >= (uintptr_t)-4095)
#define ASSERT_RTNL() ((void)0)
#define READ_ONCE(x) (x)
#define container_of(ptr, T, f) ((T *)((char *)(ptr) - offsetof(T, f)))

struct delayed_work { int unused; };
#include "shared_types.h"

struct net_device { bool up; int reg_state; };
#define NETREG_REGISTERED 1
#define capable(x) true
#define rtnl_trylock() true
#define rtnl_unlock() ((void)0)
#define sysfs_emit sprintf
static bool netif_running(struct net_device *p) { return p->up; }
#define netif_carrier_ok netif_running
#define netif_device_present netif_running

struct device { int id; };
struct uf_gmac_tx_ring {
	struct device *dev;
	struct uf_gmac_tx_desc *desc;
	void *slot;
	dma_addr_t base;
	u32 count;
};
struct uf_gmac_ingress {
	struct uf_gmac_rx_desc *desc;
	dma_addr_t base;
	u32 count;
};
struct uf_gmac_tx_port {
	struct net_device *ndev;
	struct uf_gmac_tx_ring *ring;
	struct uf_gmac_ingress ingress;
	struct uf_gmac_omcc_rx *rx;
	bool dedicated_pon;
	enum uf_rx1_mode rx1;
	bool extended;
	int (*read_ring)(struct uf_gmac_tx_port *, enum uf_gmac_field, u32 *);
};
struct rtl960x_gmac {
	u32 map32[0x2000 / 4];
	struct uf_gmac_tx_port management;
};

static int regmap_read(u32 *map, u32 off, u32 *out)
{
	assert(off < 0x2000 && off % 4 == 0);
	*out = map[off / 4];
	return 0;
}

/* Only the allocator is synthetic. Run the production geometry, reuse
 * and ownership checks before returning a pointer to a caller. */
static struct uf_gmac_omcc_rx allocation;
static unsigned int attempts;
static struct uf_gmac_omcc_rx *
uf_gmac_omcc_rx_alloc(struct device *dev, u32 count, u32 stride, u32 shift)
{
	static struct uf_gmac_rx_desc entries[8];
	static u8 payload[8 * 2048];

	assert(dev->id == 1 && count == 8 && stride == 2048 && shift == 2);
	if (!attempts++)
		return ERR_PTR(-ENOMEM);
	allocation = (struct uf_gmac_omcc_rx){
		.desc = entries, .data = payload, .base = 0x200000, .buffers = 0x400000,
		.count = count, .stride = stride, .shift = shift,
	};
	return &allocation;
}

#define UF_GMAC_SHARED_BODY
#include "shared_code.h"
#include "rtl9607c_gmac_rx.h"

/* Model the UF-WIFI reading, but only on the second pass. A third read
 * would already match again and would conceal the failed sample. */
static unsigned int io1_reads;
static int late_mismatch(struct uf_gmac_tx_port *port, enum uf_gmac_field field, u32 *value)
{
	int err = rtl960x_gmac_read_ring(port, field, value);

	if (!err && field == UF_GMAC_IO1 && ++io1_reads == 2)
		*value &= ~BIT(16);
	return err;
}

static void check_allocation(void)
{
	struct device dma = { 1 }, other = { 2 };
	struct uf_gmac_tx_ring tx = { .dev = &dma };
	struct uf_gmac_tx_port p = { .ring = &tx, .extended = true };
	struct uf_gmac_rx_owner record = { 0 }, clone;
	struct uf_gmac_omcc_rx saved;
	unsigned int i;

	assert(!uf_gmac_rx_owned(&record, &p));
	p.rx = &allocation;
	assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == ERR_PTR(-ESTALE));
	p.rx = NULL;
	assert(uf_gmac_rx_prepare(&record, &p, 7, 2048, 2, true) == ERR_PTR(-EINVAL));
	assert(uf_gmac_rx_prepare(&record, &p, 8, 64, 2, true) == ERR_PTR(-EMSGSIZE));
	for (i = 1; i <= 4; i++) {
		assert(uf_gmac_rx_prepare(&record, &p, 8, 52, i, false) == ERR_PTR(-EMSGSIZE));
		assert(uf_gmac_rx_prepare(&record, &p, 8, 1984, i, true) == ERR_PTR(-EMSGSIZE));
	}
	assert(uf_gmac_omci_fits(52, 0, false) && uf_gmac_omci_fits(1984, 0, true));
	assert(uf_gmac_omci_fits(1988, 4, true) && !uf_gmac_omci_fits(1988, U32_MAX, true));
	assert(!attempts && !record.self && !p.rx);
	assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == ERR_PTR(-ENOMEM));
	assert(!record.self && !p.rx && attempts == 1);
	assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == &allocation);
	assert(uf_gmac_rx_owned(&record, &p) && attempts == 2);
	saved = allocation;
	clone = record;
	assert(!uf_gmac_rx_owned(&clone, &p));
	for (i = 0; i < 10; i++) {
		switch (i) {
		case 0: p.rx = NULL; break;
		case 1: p.rx = &saved; break;
		case 2: allocation.desc++; break;
		case 3: allocation.data++; break;
		case 4: allocation.base += 4; break;
		case 5: allocation.buffers += 4; break;
		case 6: allocation.count *= 2; break;
		case 7: allocation.stride -= 4; break;
		case 8: allocation.shift++; break;
		case 9: tx.dev = &other; break;
		}
		assert(!uf_gmac_rx_owned(&record, &p));
		assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == ERR_PTR(-ESTALE));
		tx.dev = &dma;
		p.rx = &allocation;
		allocation = saved;
		assert(uf_gmac_rx_owned(&record, &p));
	}
	for (i = 0; i < 4096; i++) {
		allocation.epoch = i + 1;
		assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == ERR_PTR(-EBUSY));
		allocation.epoch = 0;
		assert(uf_gmac_rx_prepare(&record, &p, 8, 2048, 2, true) == &allocation);
		assert(uf_gmac_rx_owned(&record, &p) && attempts == 2);
	}
	puts("GMAC RX allocation: 10 replacements, 4096 busy retries, one successful allocation.");
}

int main(void)
{
	struct rtl960x_gmac gm = {0};
	struct net_device dev = { .up = true, .reg_state = NETREG_REGISTERED };
	static struct uf_gmac_tx_desc t[2048];
	static struct uf_gmac_rx_desc r[1024];
	struct uf_gmac_tx_ring tx = {
		.desc = t, .slot = t, .count = TX_RING_SIZE, .base = 0xffff6000,
	};
	struct uf_gmac_tx_port *p = &gm.management;
	unsigned int i, bit, checked = 0, ignored = 0;
	char report[128], expected[128];
	static const char * const fields[] = {
		"io_cmd", "io_cmd1", "cmd", "cputagcr", "rx_base", "rx_size", "rx_num", "tx_base",
	};

	/* Last TX descriptor ends at 0xffffffff. RX uses both count fields.
	 * Offsets and expected masks are independent of the driver macros. */
	static const struct { u32 offset, word, mask; } cases[] = {
		{ 0x1434, 0x40000031, 0x40000030 }, { 0x1438, 0x30010000, 0x70010000 },
		{ 0x38, 0xa, 4 }, { 0x48, 0, 0x80000000 },
		{ 0x13f0, 0x100000, 0xffffffff }, { 0x13f4, 0x1020ff03, 0xff0f },
		{ 0x1430, 0xff103030, 0xff0000f0 }, { 0x1300, 0xffff6000, 0xffffffff },
	};

	assert(RX_RING_SIZE == ARRAY_SIZE(r) && TX_RING_SIZE == ARRAY_SIZE(t));
	check_allocation();
	*p = (struct uf_gmac_tx_port){
		.ndev = &dev, .ring = &tx, .ingress = { r, 0x100000, RX_RING_SIZE },
		.dedicated_pon = true, .read_ring = rtl960x_gmac_read_ring,
	};
	for (i = 0; i < ARRAY_SIZE(cases); i++)
		gm.map32[cases[i].offset / 4] = cases[i].word;
	assert(!uf_gmac_check_shared(p));
	assert(uf_gmac_ring_report(p, report) > 0 && !strcmp(report, "gmac=v1 shared=matched\n"));
	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		u32 *word = gm.map32 + cases[i].offset / 4;

		for (bit = 0; bit < 32; bit++) {
			int rc;

			*word ^= BIT(bit);
			rc = uf_gmac_check_shared(p);
			assert(uf_gmac_ring_report(p, report) > 0);
			if (cases[i].mask & BIT(bit)) {
				assert(rc == -ESTALE);
				if (cases[i].mask == UINT32_MAX)
					sprintf(expected, "gmac=v1 shared=mismatch field=%s\n", fields[i]);
				else
					sprintf(expected, "gmac=v1 shared=mismatch field=%s seen=%08x expected=%08x\n",
						fields[i], *word & cases[i].mask, cases[i].word & cases[i].mask);
				assert(!strcmp(report, expected));
				checked++;
			} else {
				assert(!rc);
				assert(!strcmp(report, "gmac=v1 shared=matched\n"));
				ignored++;
			}
			*word ^= BIT(bit);
		}
	}
	/* IO_CMD1 was written with multi-ring mode set on the board. */
	gm.map32[0x1438 / 4] = 0x32010000;
	p->read_ring = late_mismatch;
	assert(uf_gmac_check_shared(p) == -ESTALE && io1_reads == 2);
	io1_reads = 0;
	assert(uf_gmac_ring_report(p, report) > 0 && io1_reads == 2);
	assert(!strcmp(report, "gmac=v1 shared=mismatch field=io_cmd1 seen=30000000 expected=30010000\n"));
	p->read_ring = rtl960x_gmac_read_ring;
	/* The measured board startup must still get the other seven fields
	 * right. No automatic switch to a different mode on a late fault. */
	assert(uf_rx1_start(0x32010000, 0x32010000) == UF_RX1_NORMAL);
	assert(uf_rx1_start(0x32000000, 0x32000000) == UF_RX1_FAULT);
	assert(uf_rx1_start(0x32010000, 0x30000000) == UF_RX1_FAULT);
	assert(uf_rx1_start(0x32010000, 0x32020000) == UF_RX1_FAULT);
	gm.map32[0x1438 / 4] = 0x32000000;
	assert(uf_gmac_check_shared(p) == -ESTALE);
	p->rx1 = uf_rx1_start(0x32010000, 0x32000000);
	assert(p->rx1 == UF_RX1_WAIT_FRAME && uf_gmac_check_shared(p) == -EAGAIN);
	assert(uf_gmac_ring_report(p, report) > 0 && !strcmp(report, "gmac=v1 shared=waiting_rx\n"));
	p->rx1 = UF_RX1_CONFIRMED;
	assert(!uf_gmac_check_shared(p));
	for (i = 0; i < ARRAY_SIZE(cases); i++) {
		u32 *word = gm.map32 + cases[i].offset / 4;
		u32 mask = i == UF_GMAC_IO1 ? 0x723d0000 : cases[i].mask;

		for (bit = 0; bit < 32; bit++) {
			*word ^= BIT(bit);
			assert(uf_gmac_check_shared(p) == ((mask & BIT(bit)) ? -ESTALE : 0));
			*word ^= BIT(bit);
		}
	}
	p->rx1 = UF_RX1_FAULT;
	assert(uf_gmac_check_shared(p) == -EIO);
	p->rx1 = UF_RX1_NORMAL;
	gm.map32[0x1438 / 4] = 0x32010000;
	tx.base += 4;
	assert(uf_gmac_check_shared(p) == -ERANGE);
	tx.base -= 4;
	assert(!uf_gmac_check_shared(p));
	printf("%zu-bit: %u RX, %u TX, %u changed bits rejected, %u outside masks, 4 GiB boundary OK\n",
	       sizeof(dma_addr_t) * 8, p->ingress.count, tx.count, checked, ignored);
	return 0;
}
