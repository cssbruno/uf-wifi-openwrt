/* SPDX-License-Identifier: GPL-2.0-only */
/* Test-only register bus for two independent CAMs. Invalid accesses and
 * writes to live entries are errors. No platform device or MMIO mapping.
 */
#include <linux/regmap.h>

struct guest_cam {
	unsigned int status, input, output, armed;
	unsigned int values[128];
	bool present[128];
};

static struct {
	struct guest_cam alloc, port;
	unsigned int rx[128], tx[128];
	unsigned int calls, fail, reserved, published, installs, removals;
	bool stall, stale, corrupt, managing;
} hw;
static struct regmap *table_map;

static int bus_access(unsigned int reg, unsigned int *value, bool write)
{
	struct guest_cam *c;
	unsigned int *word, base, cmd, slot, op;

	if ((!hw.reserved && !hw.managing) || hw.published || (reg & 3) || ++hw.calls == hw.fail)
		return -EIO;
	if (reg >= 0x701400 && reg < 0x701600)
		word = &hw.rx[(reg - 0x701400) / 4];
	else if (reg >= 0x706400 && reg < 0x706600)
		word = &hw.tx[(reg - 0x706400) / 4];
	else {
		base = reg & ~15U;
		if (base != 0x7010c0 && base != 0x701100)
			return -ERANGE;
		c = base == 0x7010c0 ? &hw.alloc : &hw.port;
		if (reg == base + 4)
			word = &c->input;
		else if (reg == base + 12 && !write)
			word = &c->output;
		else if (reg != base)
			return -EIO;
		else if (!write) {
			*value = hw.stale ? ~0U : c->status;
			return 0;
		} else {
			cmd = *value & ~0x8000U;
			slot = cmd & 127;
			op = cmd >> 8;
			if (!op || op > 3 || (cmd & 128) || (c == &hw.alloc && slot >= 32))
				return -EINVAL;
			if (*value == cmd) {
				c->armed = cmd;
				c->status = cmd;
				return 0;
			}
			if (cmd != c->armed)
				return -EPROTO;
			c->armed = 0;
			c->status = cmd | (hw.stall ? 0 : 0x4000);
			if (op == 1) {
				if (c->present[slot])
					return -EEXIST;
				c->values[slot] = c->input & 4095;
				c->present[slot] = true;
			} else if (op == 2 && c->present[slot]) {
				c->status |= 0x2000;
				c->output = c->values[slot] ^ hw.corrupt;
			} else if (op == 3) {
				if (!c->present[slot])
					return -ENOENT;
				c->present[slot] = false;
			}
			return 0;
		}
	}
	if (write)
		*word = *value;
	else
		*value = *word;
	return 0;
}

static int bus_read(void *ctx, unsigned int reg, unsigned int *value)
{
	if (reg == 0xf021a0)
		return fake_read(ctx, reg, value);
	if (!hw.managing && (reg == 0x701400 + 4 * 64 || reg == 0x706400 + 4 * 64)) {
		*value = reg < 0x706400 ? hw.rx[64] : hw.tx[64];
		return 0;
	}
	if (reg < 0x7010c0 || (reg >= 0x701600 && reg < 0x706400))
		return fake_read(ctx, reg, value);
	return bus_access(reg, value, false);
}

static int bus_write(void *ctx, unsigned int reg, unsigned int value)
{
	if (reg == 0x1d00c || reg == 0x1d010 || reg == 0x700040 || reg == 0x701004 || reg == 0x705004 ||
	    reg == UF_UPSTREAM_ID || reg == UF_STATE)
		return irq_write(reg, value);
	if (reg == UF_RX_HEAD)
		return fake_strobe(value);
	if (reg == 0x7050c0 || (reg >= 0x7050e0 && reg < 0x705100))
		return ack_write(reg, value);
	return bus_access(reg, &value, true);
}

static const struct regmap_config bus_config = {
	.reg_bits = 32, .val_bits = 32, .reg_stride = 4, .max_register = 0xf021a0,
	.reg_read = bus_read, .reg_write = bus_write, .cache_type = REGCACHE_NONE,
};

static int reserve_entries(void *ctx, const struct uf_pon_service *s, struct uf_table_lease *l)
{
	if (hw.reserved || hw.published || s->gem != 0x6bc || s->alloc != 0x5ab)
		return -EBUSY;
	hw.reserved = s->generation;
	*l = (struct uf_table_lease){ .map = table_map, .tcont_slot = 17, .traffic = 2 };
	return 0;
}

static int start_entries(void *ctx, const struct uf_pon_service *s)
{
	if (hw.reserved != s->generation || hw.published ||
	    !hw.alloc.present[17] || hw.alloc.values[17] != 0x5ab ||
	    !hw.port.present[s->rx_sid] || hw.port.values[s->rx_sid] != 0x6bc ||
	    hw.rx[s->rx_sid] != 2 || hw.tx[s->tx_sid] != 0x6bc)
		return -EINVAL;
	hw.installs++;
	WRITE_ONCE(hw.published, s->generation);
	return 0;
}

static int stop_entries(void *ctx, const struct uf_pon_service *s)
{
	WRITE_ONCE(hw.published, 0);
	return hw.reserved == s->generation ? 0 : -ESTALE;
}

static void release_entries(void *ctx, const struct uf_pon_service *s, bool quarantine)
{
	WARN_ON(quarantine || hw.published || hw.reserved != s->generation ||
		hw.alloc.present[17] || hw.port.present[s->rx_sid]);
	hw.reserved = 0;
	hw.removals++;
}

static int test_tables(struct device *dev)
{
	struct uf_pon_service s = { .onu_id = 42, .epoch = 1, .revision = 4, .generation = 1,
		.rx_sid = 127, .tx_sid = 103, .alloc = 4095, .gem = 0x789 };
	struct uf_table_lease l = { .tcont_slot = 31, .traffic = 0x13 };
	unsigned int i, count;
	int err;

	table_map = devm_regmap_init(dev, NULL, &hw, &bus_config);
	if (IS_ERR(table_map))
		return PTR_ERR(table_map);
	l.map = table_map;
	hw.reserved = 1;
	hw.rx[127] = 0x80000000;
	hw.tx[103] = 0x40000000;
	if (uf_tables_install(&l, &s) || hw.rx[127] != 0x80000013 ||
	    hw.tx[103] != 0x40000789 || uf_tables_remove(&l, &s))
		return -EIO;
	count = hw.calls;
	for (i = 1; i <= count; i++) {
		memset(&hw, 0, sizeof(hw));
		hw.reserved = 1;
		hw.fail = i;
		err = uf_tables_install(&l, &s);
		if (!err)
			err = uf_tables_remove(&l, &s);
		if (err != -EIO || hw.calls != i)
			return -EPROTO;
	}
	memset(&hw, 0, sizeof(hw));
	hw.reserved = 1;
	hw.stale = true;
	if (uf_tables_install(&l, &s) != -EIO)
		return -EIO;
	hw.stale = false;
	hw.stall = true;
	if (uf_tables_install(&l, &s) != -ETIMEDOUT)
		return -EIO;
	hw.stall = false;
	hw.alloc.present[31] = true;
	hw.alloc.values[31] = 42;
	if (uf_tables_install(&l, &s) != -EBUSY)
		return -EIO;
	s.alloc = 42;
	if (uf_tables_install(&l, &s) || uf_tables_remove(&l, &s) ||
	    !hw.alloc.present[31] || hw.alloc.values[31] != 42)
		return -EIO;
	hw.corrupt = true;
	if (uf_tables_install(&l, &s) != -ESTALE)
		return -EIO;
	hw.corrupt = false;
	l.tcont_slot = 32;
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	l.tcont_slot = 31;
	l.traffic = 0x17; /* Mixed OMCI and Ethernet decoders. */
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	l.traffic = 4;
	if (uf_tables_install(&l, &s) != -EINVAL)
		return -EIO;
	s.tx_sid = s.rx_sid;
	hw.rx[127] = 0x80000000;
	if (uf_tables_install(&l, &s) || hw.rx[127] != 0x80000004 ||
	    uf_tables_remove(&l, &s) || !hw.alloc.present[31])
		return -EIO;
	/* A valid CAM entry elsewhere cannot replace the reserved SID.
	 * Both direct fields must match, including during Ethernet use.
	 */
	hw.rx[64] = 4;
	hw.tx[64] = 0x1ab;
	hw.published = 1;
	if (uf_tables_management(table_map, 64, 0x1ab) ||
	    uf_tables_management(table_map, 127, s.gem) != -ESTALE ||
	    uf_tables_management(table_map, 64, 0x1ac) != -ESTALE ||
	    uf_tables_management(table_map, 128, 0x1ab) != -EINVAL)
		return -EIO;
	hw.rx[64] = 2;
	if (uf_tables_management(table_map, 64, 0x1ab) != -ESTALE)
		return -EIO;
	memset(&hw, 0, sizeof(hw));
	return 0;
}
