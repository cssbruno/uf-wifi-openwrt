/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. The words of the packet buffer, the scheduler and
 * port 5, which hold noise until the driver sets them. The other models own
 * the same addresses with the values that the driver checks later. */
#include "rtl9607c_ponip.h"

static struct {
	u32 reg[1024], word[1024];
	unsigned int used, starts, joins, busy;
	struct regmap *map;
	struct uf_ponip owner;
} pbo_lab;

static void up_bad(unsigned int line_no);

static u32 *pbo_cell(unsigned int reg)
{
	unsigned int i;

	for (i = 0; i < pbo_lab.used; i++)
		if (pbo_lab.reg[i] == reg)
			return pbo_lab.word + i;
	if (WARN_ON(i == ARRAY_SIZE(pbo_lab.reg)))
		return pbo_lab.word;
	pbo_lab.reg[pbo_lab.used++] = reg;
	pbo_lab.word[i] = 0x5a5a5a5b;
	/* The command that empties a queue is over long before a start. */
	if (reg == UF_PON_DRAIN)
		pbo_lab.word[i] &= ~UF_PON_DRAIN_BUSY;
	return pbo_lab.word + i;
}

static bool pbo_on(void)
{
	return (*pbo_cell(UF_PONIP_UP) | *pbo_cell(UF_PONIP_DOWN)) & 1;
}

static int pbo_read(void *ctx, unsigned int reg, unsigned int *value)
{
	if (reg >= 0x27000 && reg <= 0x27028) {
		*value = isolation[(reg - 0x27000) / 4];
		return 0;
	}
	*value = *pbo_cell(reg);
	if (reg == UF_PON_DRAIN && pbo_lab.busy && !--pbo_lab.busy)
		*pbo_cell(reg) &= ~UF_PON_DRAIN_BUSY;
	return 0;
}

static int pbo_write(void *ctx, unsigned int reg, unsigned int value)
{
	bool stream = reg >= UF_PONIP_VALID && reg < UF_PONIP_VALID + 16;
	bool member = reg >= UF_PONIP_MEMBER && reg < UF_PONIP_MEMBER + 128;
	bool port = reg == UF_PONIP_LINK || reg == UF_PONIP_FORCE;
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(uf_ponip_port); i++)
		port |= reg == uf_ponip_port[i].reg;
	/* The scheduler's set-up has three words among the switch's. */
	for (i = 0; i < ARRAY_SIZE(uf_ponip_scheduler); i++)
		port |= reg == uf_ponip_scheduler[i].reg;

	/* Dark, and no stream valid. Only the link may change under light. */
	if ((stream && value) || (reg != UF_PONIP_LINK && !line.held) ||
	    ((reg == UF_PONIP_UP_DMA || reg == UF_PONIP_DOWN_DMA) && pbo_on()) ||
	    (member && value && !pbo_on()) ||
	    (!port && reg < 0xf00000))
		up_bad(__LINE__);
	if (reg == UF_PON_DRAIN) {
		pbo_lab.busy = 3;
		pbo_lab.joins++;
	}
	if (reg == UF_PONIP_DOWN && (value & 1) && !(*pbo_cell(reg) & 1))
		pbo_lab.starts++;
	*pbo_cell(reg) = value;
	return 0;
}

/* What a running line needs: both engines, the link, and three queues. */
static bool pbo_ready(void)
{
	unsigned int i;

	for (i = 0; i < 4; i++)
		if (*pbo_cell(UF_PONIP_VALID + 4 * i))
			return false;
	return pbo_lab.owner.running && *pbo_cell(UF_PONIP_UP) & 1 && *pbo_cell(UF_PONIP_DOWN) & 1 &&
	       (*pbo_cell(UF_PONIP_LINK) & 0x1ff) == 0x16 && (*pbo_cell(UF_PONIP_FORCE) & 0xffff) == 0xbfff &&
	       *pbo_cell(UF_PONIP_TCONT) == (BIT(31) | BIT(25) | BIT(17)) &&
	       *pbo_cell(UF_PONIP_MEMBER + 4 * 31) == BIT(24) &&
	       *pbo_cell(UF_PONIP_MEMBER + 4 * 25) == BIT(9) &&
	       *pbo_cell(UF_PONIP_MEMBER + 4 * 17) == BIT(11);
}

static bool pbo_resting(void)
{
	return !pbo_lab.owner.running && !pbo_on() && !(*pbo_cell(UF_PONIP_LINK) & UF_PONIP_LINK_UP);
}

static int pbo_open(void)
{
	static const struct regmap_config words = {
		.name = "packet-buffer", .reg_bits = 32, .val_bits = 32, .reg_stride = 4,
		.reg_read = pbo_read, .reg_write = pbo_write,
	};

	pbo_lab.map = regmap_init(root, NULL, NULL, &words);
	if (IS_ERR(pbo_lab.map))
		return PTR_ERR(pbo_lab.map);
	/* The addresses only pass through the words. Nothing uses them. */
	pbo_lab.owner = (struct uf_ponip){
		.dev = root, .map = pbo_lab.map, .up = &pbo_lab, .down = &pbo_lab,
		.up_dma = 0x04200000, .down_dma = 0x04400000,
	};
	return 0;
}
