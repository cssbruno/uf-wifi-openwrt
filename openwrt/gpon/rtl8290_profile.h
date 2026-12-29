/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_RTL8290_PROFILE_H
#define UF_RTL8290_PROFILE_H

/* Factory layout for the rev A UF-WIFI. These are inputs to the RTL8290
 * routines, NOT an I2C register image, power measurements or a TX permit.
 * No raw bytes are exported. Only accept the two known JFFS2 partitions.
 */
#ifdef __KERNEL__
#include <linux/crc32.h>
#include <linux/i2c.h>
#ifdef CONFIG_MIPS
#include <linux/of.h>
#endif
#include <linux/slab.h>
#include <linux/unaligned.h>
#include <linux/zlib.h>
#else
#include <errno.h>
#include <string.h>
#include <zlib.h>
#endif

#define UF_EU_BLOCK 4096U
#define UF_EU_SIZE 1600U
#define UF_EU_APC 1346U
/* RTL8290 STATUS_2 at 0x55:0x83. */
#define UF_EU_TX_DIS 0x08U
#define UF_EU_RX_LOS 0x04U

struct uf_europa {
	unsigned char a0[256], a2[256], a4[125];
	unsigned char p0, p1, pavg;
	/* Inputs of the start-up in rtl8290_start.h, never loaded as they are.
	 * Bias and modulation, then receiver bias, one entry per kelvin. */
	unsigned char laser[302], apd[151];
	unsigned char dac, crossing, step, rx[2];
};

/* Logical inputs, never raw register writes. The board owner must hold an
 * independent TX inhibit throughout, validate revision and electrical limits
 * before staging, and discard partial state on failure. No release operation.
 */
enum uf_eu_part { UF_EU_A0, UF_EU_A2, UF_EU_A4, UF_EU_POWER, UF_EU_PARTS };
struct uf_eu_target {
	void *ctx;
	int (*validate)(void *, const struct uf_europa *);
	int (*inhibited)(void *);
	/* Both transfers must return the exact logical byte count or errno. */
	int (*stage)(void *, enum uf_eu_part, const unsigned char *, unsigned int);
	int (*readback)(void *, enum uf_eu_part, unsigned char *, unsigned int);
	void (*abort_stage)(void *);
#ifdef __KERNEL__
	/* Supplied by the board owner. No probing or client creation here. */
	struct i2c_client *status_client;
	/* Controller-owned reference, never accepted from the board owner. */
	struct i2c_adapter *status_bus;
#else
	int (*read_status)(void *, unsigned char);
#endif
	/* Installed by the controller on its private copy. Check the
	 * startup deadline and independent supply before each operation. */
	void *power_ctx;
	int (*power_ok)(void *);
};

static inline int uf_eu_guard(const struct uf_eu_target *t)
{
	int err = t->inhibited(t->ctx);

	return err ? err : t->power_ok(t->power_ctx);
}

#ifdef __KERNEL__
/* The owner serializes device removal against attach through detach.
 * Device references keep memory alive, they do not prevent unbinding. */
static inline int uf_eu_route(const struct uf_eu_target *t)
{
	struct i2c_client *client = t->status_client;
	struct i2c_adapter *bus = t->status_bus;
#ifdef CONFIG_MIPS
	struct device_node *master, *channel;
	u32 n;
#endif

	if (!bus || !client || client->adapter != bus || client->dev.parent != &bus->dev ||
	    !device_is_registered(&bus->dev) || !device_is_registered(&client->dev) ||
	    !bus->dev.parent || !device_is_registered(bus->dev.parent) ||
	    client->addr != 0x55 || client->flags ||
	    !i2c_check_functionality(bus, I2C_FUNC_SMBUS_READ_BYTE_DATA))
		return -ENODEV;
#ifdef CONFIG_MIPS
	master = bus->dev.parent->of_node;
	channel = bus->dev.of_node;
	if (!master || !channel || channel->parent != master ||
	    !of_device_is_available(master) || !of_device_is_available(channel) ||
	    !of_machine_is_compatible("ubnt,uf-wifi") ||
	    !of_device_is_compatible(master, "realtek,rtl9607c-i2c") ||
	    !of_device_is_compatible(master->parent, "realtek,rtl9607c-switch") ||
	    of_property_read_u32(master, "reg", &n) || n != 0xb4 ||
	    of_property_read_u32(master, "realtek,scl", &n) || n ||
	    of_property_read_u32(channel, "reg", &n) || n)
		return -ENODEV;
	if (client->dev.of_node && (client->dev.of_node->parent != channel ||
	    !of_device_is_available(client->dev.of_node) ||
	    of_property_read_u32(client->dev.of_node, "reg", &n) || n != 0x55))
		return -ENODEV;
#endif
	return 0;
}

static inline void uf_eu_unpin(struct uf_eu_target *t)
{
	if (t->status_bus) {
		put_device(&t->status_client->dev);
		i2c_put_adapter(t->status_bus);
		t->status_bus = NULL;
		t->status_client = NULL;
	}
}

/* Check availability before requesting power. Do not hold a segment lock
 * over board operations, and never wait for another user under RTNL. */
static inline int uf_eu_pin(struct uf_eu_target *t)
{
	struct i2c_client *client = t->status_client;
	int err;

	if (t->status_bus || IS_ERR_OR_NULL(client) ||
	    i2c_verify_client(&client->dev) != client || !client->adapter ||
	    !device_is_registered(&client->dev))
		return -ENODEV;
	get_device(&client->dev);
	t->status_bus = i2c_get_adapter(client->adapter->nr);
	if (!t->status_bus) {
		put_device(&client->dev);
		return -ENODEV;
	}
	err = uf_eu_route(t);
	if (!err) {
		if (!i2c_trylock_bus(t->status_bus, I2C_LOCK_SEGMENT))
			err = -EBUSY;
		else
			i2c_unlock_bus(t->status_bus, I2C_LOCK_SEGMENT);
	}
	if (err)
		uf_eu_unpin(t);
	return err;
}
#endif

/* Read two readiness bytes and confirm in reverse order under the same
 * segment lock. Inhibit and supply feedback must be independent of I2C.
 * The owner bounds each transfer, including adapter arbitration retries. */
static inline int uf_eu_power_on(const struct uf_eu_target *t)
{
	static const unsigned char regs[] = { 0x83, 0x01, 0x01, 0x83 };
	unsigned char first[2];
	unsigned int i;
	int value, rc;
#ifdef __KERNEL__
	struct i2c_adapter *bus = t->status_bus;

	rc = uf_eu_route(t);
	if (rc)
		return rc;
	if (!i2c_trylock_bus(bus, I2C_LOCK_SEGMENT))
		return -EBUSY;
#else
	if (!t->read_status)
		return -EOPNOTSUPP;
#endif
	for (i = 0; i < sizeof(regs); i++) {
#ifdef __KERNEL__
		union i2c_smbus_data data = {};
#endif

		rc = uf_eu_guard(t);
		if (rc)
			goto out;
#ifdef __KERNEL__
		rc = __i2c_smbus_xfer(bus, 0x55, 0, I2C_SMBUS_READ, regs[i],
				      I2C_SMBUS_BYTE_DATA, &data);
		if (rc) {
			if (rc > 0)
				rc = -EIO;
			goto out;
		}
		value = data.byte;
#else
		value = t->read_status(t->ctx, regs[i]);
		if (value < 0 || value > 255)
			return value < 0 ? value : -EIO;
#endif
		if (i < 2)
			first[i] = value;
		else if (value != first[3-i]) {
			/* RX loss is a live input, separate from chip readiness.
			 * Only STATUS_2 may change, only in RX_LOS, and only
			 * with TX_DIS asserted in both samples. The receiver
			 * still has to qualify the line before registration. */
			if (i == 3 && (value & UF_EU_TX_DIS) &&
			    (value ^ first[0]) == UF_EU_RX_LOS)
				continue;
			rc = -EAGAIN;
			goto out;
		}
	}
	rc = (first[0] & 0xe0) == 0xc0 && (first[1] & 0x80) ? 0 : -EAGAIN;
out:
#ifdef __KERNEL__
	i2c_unlock_bus(bus, I2C_LOCK_SEGMENT);
#endif
	return rc;
}

/* Only attach may stage. Start rechecks the same inputs without a write
 * or a retry. In both cases readback must be independent of the source.
 */
static inline int uf_eu_transfer(const struct uf_europa *p, const struct uf_eu_target *t,
				 int stage)
{
	unsigned char power[3], buf[256];
	const unsigned char *data[UF_EU_PARTS];
	const unsigned int len[] = { sizeof(p->a0), sizeof(p->a2), sizeof(p->a4), 3 };
	unsigned int i;
	int rc;

	if (!t || !t->inhibited || !t->power_ok || !t->readback ||
	    (stage && (!t->validate || !t->stage || !t->abort_stage)))
		return -EOPNOTSUPP;
	if (!p)
		return -ENODATA;
	data[UF_EU_A0] = p->a0;
	data[UF_EU_A2] = p->a2;
	data[UF_EU_A4] = p->a4;
	data[UF_EU_POWER] = power;
	power[0] = p->p0;
	power[1] = p->p1;
	power[2] = p->pavg;
	rc = uf_eu_guard(t);
	if (!rc && stage)
		rc = t->validate(t->ctx, p);
	if (!rc)
		rc = uf_eu_power_on(t);
	for (i = 0; stage && !rc && i < UF_EU_PARTS; i++) {
		rc = uf_eu_guard(t);
		if (rc)
			break;
		rc = t->stage(t->ctx, i, data[i], len[i]);
		if (rc >= 0)
			rc = (unsigned int)rc == len[i] ? 0 : -EIO;
	}
	/* Revisit the earliest bank last to catch changes during the scan.
	 * The owner must provide independent, non-destructive reads. */
	for (i = 0; !rc && i < 2 * UF_EU_PARTS; i++) {
		unsigned int bank = i < UF_EU_PARTS ? i : 2 * UF_EU_PARTS - 1 - i;

		rc = uf_eu_guard(t);
		if (rc)
			break;
		/* Never let an unwritten byte match stale data from the last bank,
		 * even if a faulty backend reports the entire requested length.
		 */
		for (unsigned int j = 0; j < len[bank]; j++)
			buf[j] = ~data[bank][j];
		rc = t->readback(t->ctx, bank, buf, len[bank]);
		if (rc >= 0)
			rc = (unsigned int)rc == len[bank] && !memcmp(buf, data[bank], len[bank])
				? 0 : -EIO;
	}
	if (!rc)
		rc = uf_eu_power_on(t);
	if (!rc)
		rc = uf_eu_guard(t);
	if (rc && stage)
		t->abort_stage(t->ctx);
#ifdef __KERNEL__
	memzero_explicit(buf, sizeof(buf));
	memzero_explicit(power, sizeof(power));
#endif
	return rc > 0 ? -EIO : rc;
}

static inline int uf_eu_apply(const struct uf_europa *p, const struct uf_eu_target *t)
{
	return uf_eu_transfer(p, t, 1);
}

static inline int uf_eu_recheck(const struct uf_europa *p, const struct uf_eu_target *t)
{
	return uf_eu_transfer(p, t, 0);
}

struct uf_eu_work {
	/* Reuse the same bounded snapshot for each partition. The kernel
	 * allocates this workspace with kvzalloc, never on the stack. */
	unsigned char snapshot[0x3c000];
	unsigned char block[UF_EU_BLOCK];
	unsigned char file[2][UF_EU_SIZE + 1];
};

struct uf_eu_entry {
	unsigned int version, ino, type;
};

typedef int (*uf_eu_read_fn)(void *, unsigned int, unsigned char *);

static inline unsigned int uf_eu_word(const unsigned char *p)
{
#ifdef __KERNEL__
	return get_unaligned_be32(p);
#else
	return (unsigned int)p[0] << 24 | (unsigned int)p[1] << 16 |
	       (unsigned int)p[2] << 8 | p[3];
#endif
}

static inline unsigned int uf_eu_crc(const unsigned char *p, unsigned int n)
{
#ifdef __KERNEL__
	return crc32_le(0, p, n);
#else
	return crc32(0xffffffffU, p, n) ^ 0xffffffffU;
#endif
}

static inline int uf_eu_unpack(unsigned char *input, unsigned int n, unsigned char *out)
{
	z_stream z = { 0 };
	int rc;

	z.next_in = input;
	z.avail_in = n;
	z.next_out = out;
	/* One spare byte distinguishes a long stream from an exact fit. */
	z.avail_out = UF_EU_SIZE + 1;
#ifdef __KERNEL__
	z.workspace = kvzalloc(zlib_inflate_workspacesize(), GFP_KERNEL);
	if (!z.workspace)
		return -ENOMEM;
	rc = zlib_inflateInit(&z);
	if (rc == Z_OK) {
		rc = zlib_inflate(&z, Z_FINISH);
		zlib_inflateEnd(&z);
	}
	kvfree_sensitive(z.workspace, zlib_inflate_workspacesize());
#else
	rc = inflateInit(&z);
	if (rc == Z_OK) {
		rc = inflate(&z, Z_FINISH);
		inflateEnd(&z);
	}
#endif
	return rc == Z_STREAM_END && !z.avail_in && z.total_out == UF_EU_SIZE ?
		0 : -EBADMSG;
}

static inline int uf_eu_dirent(const unsigned char *p, unsigned int n,
			       struct uf_eu_entry *entries)
{
	struct uf_eu_entry *e;
	unsigned int v, ino;

	if (n < 40 || n != 40U + p[28] || uf_eu_word(p + 32) != uf_eu_crc(p, 32))
		return -EBADMSG;
	if (uf_eu_word(p + 12) != 1)
		return 0;
	if (uf_eu_word(p + 36) != uf_eu_crc(p + 40, p[28]))
		return -EBADMSG;
	if (p[28] == 11 && !memcmp(p + 40, "europa.data", 11))
		e = entries;
	else if (p[28] == 13 && !memcmp(p + 40, "rtl8290b.data", 13))
		e = entries + 1;
	else
		return 0;
	v = uf_eu_word(p + 16);
	ino = uf_eu_word(p + 20);
	if (!v || (v == e->version && (ino != e->ino || p[29] != e->type)))
		return -EBADMSG;
	if (v > e->version)
		*e = (struct uf_eu_entry){ v, ino, p[29] };
	return 0;
}

/* Single, regular, nonempty zlib fragment only. Fail on a second live
 * fragment even when its contents and versions look plausible. */
static inline int uf_eu_inode(unsigned char *p, unsigned int n, unsigned char *out)
{
	unsigned int len = n - 68;
	unsigned int flags = (p[58] << 8) | p[59];

	if (!uf_eu_word(p + 16) || (uf_eu_word(p + 20) & 0170000) != 0100000 ||
	    uf_eu_word(p + 28) != UF_EU_SIZE || uf_eu_word(p + 44) || !len ||
	    uf_eu_word(p + 52) != UF_EU_SIZE || p[56] != 6 || p[57] ||
	    (flags && flags != 0xffff) || uf_eu_word(p + 60) != uf_eu_crc(p + 68, len))
		return -EBADMSG;
	return uf_eu_unpack(p + 68, len, out);
}

/* Resolve the latest root dirent first, then select its inode. JFFS2
 * permits the inode to occur earlier on the medium than its name.
 */
static inline int uf_eu_file(void *ctx, uf_eu_read_fn read_block, unsigned int base,
			     unsigned int size, struct uf_eu_work *work, unsigned char *out)
{
	unsigned char *block = work->block;
	struct uf_eu_entry entries[2] = { { 0 } };
	unsigned int pass, off, pos, n, type, found = 0;
	int rc;

	if (!size || size > sizeof(work->snapshot) || size % UF_EU_BLOCK)
		return -ERANGE;
	for (pass = 0; pass < 2; pass++) {
		for (off = 0; off < size; off += UF_EU_BLOCK) {
			rc = read_block(ctx, base + off, block);
			if (rc)
				return rc;
			/* A pair of matching immediate reads cannot detect a
			 * replacement between directory and inode resolution. */
			if (!pass)
				memcpy(work->snapshot + off, block, UF_EU_BLOCK);
			else if (memcmp(work->snapshot + off, block, UF_EU_BLOCK))
				return -EAGAIN;
			for (pos = 0; pos + 12 <= UF_EU_BLOCK; pos += (n + 3) & ~3U) {
				unsigned char *p = block + pos;
				unsigned char hdr[8];

				if (uf_eu_word(p) == 0xffffffffU) {
					for (; pos < UF_EU_BLOCK; pos++)
						if (block[pos] != 0xff)
							return -EBADMSG;
					break;
				}
				memcpy(hdr, p, 8);
				/* Obsolete nodes had the accurate bit cleared after CRC. */
				hdr[2] |= 0x20;
				type = uf_eu_word(hdr);
				n = uf_eu_word(p + 4);
				if (n < 12 || n > UF_EU_BLOCK - pos ||
				    (type != 0x1985e001 && type != 0x1985e002 &&
				     type != 0x19852003 && type != 0x19852004) ||
				    (!pass && uf_eu_word(p + 8) != uf_eu_crc(hdr, 8)))
					return -EBADMSG;
				if (!(p[2] & 0x20))
					continue;
				if (type == 0x1985e001 && !pass) {
					rc = uf_eu_dirent(p, n, entries);
					if (rc)
						return rc;
				}
				if (type != 0x1985e002)
					continue;
				/* Pass two is byte-identical to the checked snapshot. */
				if (n < 68 || uf_eu_word(p + 48) != n - 68 ||
				    (!pass && uf_eu_word(p + 64) != uf_eu_crc(p, 60)))
					return -EBADMSG;
				if (!pass || uf_eu_word(p + 12) != entries[0].ino)
					continue;
				if (found++)
					return -EBADMSG;
				rc = uf_eu_inode(p, n, out);
				if (rc)
					return rc;
			}
		}
		if (entries[1].ino)
			return -EOPNOTSUPP;
		if (!entries[0].ino || entries[0].type != 8)
			return -ENOENT;
	}
	return found ? 0 : -EBADMSG;
}

static inline int uf_europa_load(void *ctx, uf_eu_read_fn read_block,
				  struct uf_eu_work *work, struct uf_europa *out)
{
	const unsigned char *p = work->file[0];
	int rc;

	memset(out, 0, sizeof(*out));
	rc = uf_eu_file(ctx, read_block, 0x44000, 0x3c000, work, work->file[0]);
	if (rc)
		return rc;
	rc = uf_eu_file(ctx, read_block, 0x1fe0000, 0x10000, work, work->file[1]);
	if (rc)
		return rc;
	if (memcmp(p, work->file[1], UF_EU_SIZE))
		return -EUCLEAN;
	if (p[512] != sizeof(out->a4))
		return -EOPNOTSUPP;
	memcpy(out->a0, p, sizeof(out->a0));
	memcpy(out->a2, p + 256, sizeof(out->a2));
	memcpy(out->a4, p + 513, sizeof(out->a4));
	out->p0 = p[UF_EU_APC];
	out->p1 = p[UF_EU_APC + 1];
	out->pavg = p[UF_EU_APC + 2];
	memcpy(out->laser, p + 1024, sizeof(out->laser));
	memcpy(out->apd, p + 768, sizeof(out->apd));
	out->dac = p[1349];
	out->crossing = p[1370];
	out->step = p[1385];
	out->rx[0] = p[1386];
	out->rx[1] = p[1387];
	return 0;
}
#endif
