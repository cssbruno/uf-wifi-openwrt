/* SPDX-License-Identifier: GPL-2.0-only */
/* Separate hardware and LAN shadow. No indirect access while holding
 * the GMAC lock, and no PON updates while the stream is published. */
static struct {
	u32 rows[4096], lan[4096];
	unsigned int calls, fail, writes;
	int port_fault;
	bool lost, drop, after_publish;
} vsw;

static int guest_vlan_read(void *ctx, u16 vid, u32 *word, u32 *lan)
{
	ASSERT_RTNL();
	if (vid >= ARRAY_SIZE(vsw.rows) || (lan && vid >= 4084))
		return -ERANGE;
	if (++vsw.calls == vsw.fail)
		return -EIO;
	if (lan && vid == 600) {
		switch (gated_fault()) {
		case 20: *word = vsw.rows[vid] ^ BIT(5); *lan = vsw.lan[vid]; return 0;
		case 21: *lan = vsw.lan[vid]; return 0;
		case 22: *word = vsw.rows[vid]; return 0;
		case 23: return 1;
		}
	}
	*word = vsw.rows[vid];
	if (hw.published && vsw.after_publish && vid == 600)
		*word ^= BIT(5);
	if (lan)
		*lan = vid ? vsw.lan[vid] : *word & ~BIT(5);
	return 0;
}

static int guest_vlan_write(void *ctx, u16 vid, u32 word)
{
	ASSERT_RTNL();
	if (WARN_ON(hw.published || vid >= 4084))
		return -EPERM;
	vsw.writes++;
	if (!vsw.drop)
		vsw.rows[vid] = word;
	if (++vsw.calls == vsw.fail || vsw.lost) {
		vsw.lost = false;
		return -EIO;
	}
	return 0;
}

static bool guest_vlan_clear(void)
{
	return !memcmp(vsw.rows, vsw.lan, sizeof(vsw.lan));
}

static int guest_vlan_test(struct uf_controller *c)
{
	struct uf_pon_service s = { .generation = 1,
		.vlans = { .native = 1, .count = 3, .vid = { 303, 600, 4083 } } };
	struct uf_vlan_bank *b = &c->net.bank;
	unsigned int i, end, writes;

	memset(&vsw, 0, sizeof(vsw));
	*b = (struct uf_vlan_bank) { .map = table_map, .read = guest_vlan_read,
				    .write = guest_vlan_write };
	/* Native CPU + LAN0, transparent LAN, an empty VID and an untagged
	 * LAN member. The driver must leave each LAN policy unchanged. */
	vsw.lan[0] = 0x201 | (0x201 << 11);
	vsw.lan[303] = BIT(25) | 0x20f;
	vsw.lan[600] = BIT(25) | 0x202 | BIT(12);
	vsw.lan[4084] = 0x20c | BIT(22);
	memcpy(vsw.rows, vsw.lan, sizeof(vsw.rows));
	for (i = 1; i <= 5; i++) {
		vsw.port_fault = i;
		if (uf_vlan_preflight(b) != -EACCES || vsw.writes)
			return -EPROTO;
	}
	vsw.port_fault = 0;
	vsw.rows[4095] = BIT(5);
	if (uf_vlan_preflight(b) != -EACCES || vsw.writes)
		return -EPROTO;
	vsw.rows[4095] = 0;
	vsw.rows[600] ^= BIT(11);
	if (uf_vlan_install(b, &s) != -ESTALE || vsw.writes)
		return -EPROTO;
	vsw.rows[600] ^= BIT(11);
	if (uf_vlan_preflight(b))
		return -EPROTO;
	vsw.calls = 0;
	if (uf_vlan_install(b, &s) || vsw.writes != 4 ||
	    vsw.rows[0] != (vsw.lan[0] | BIT(5)) ||
	    vsw.rows[303] != (BIT(25) | 0x22f) ||
	    vsw.rows[600] != (BIT(25) | 0x222 | BIT(12)) ||
	    vsw.rows[4083] != (BIT(25) | 0x220) ||
	    vsw.rows[4084] != vsw.lan[4084])
		return -EPROTO;
	end = vsw.calls;
	s.generation++;
	if (uf_vlan_remove(b, &s) != -ESTALE || uf_vlan_verify(b, &s) != -ESTALE ||
	    uf_vlan_install(b, &s) != -EBUSY)
		return -EPROTO;
	s.generation--;
	/* Simulate a copper bridge changing while PON is in service. */
	vsw.lan[303] = uf_vlan_lan_word(4, 4);
	vsw.rows[303] = uf_vlan_lan_word(4 | (uf_vlan_claimed(c, 303) ? BIT(5) : 0), 4);
	if (uf_vlan_verify(b, &s) || uf_vlan_claimed(c, 301))
		return -EPROTO;
	vsw.rows[4095] = BIT(16);
	for (i = 0; i < 127; i++)
		if (uf_vlan_audit(b))
			return -EPROTO;
	if (uf_vlan_audit(b) != -EACCES || b->cursor != 4095)
		return -EPROTO;
	vsw.rows[4095] = 0;
	if (uf_vlan_audit(b) || b->cursor != 31 || uf_vlan_remove(b, &s) ||
	    !guest_vlan_clear() || b->blocked)
		return -EPROTO;
	/* Fail every access through the final readback. A failed write has
	 * already reached the table. All earlier rows must be retired. */
	for (i = 1; i <= end; i++) {
		vsw.calls = 0;
		vsw.fail = i;
		if (uf_vlan_install(b, &s) != -EIO || b->generation ||
		    b->blocked || !guest_vlan_clear())
			return -EPROTO;
	}
	vsw.fail = 0;
	vsw.drop = true;
	if (uf_vlan_install(b, &s) != -EIO || b->generation || !guest_vlan_clear())
		return -EPROTO;
	vsw.drop = false;
	if (uf_vlan_install(b, &s))
		return -EPROTO;
	vsw.lost = true;
	if (uf_vlan_remove(b, &s) || b->blocked || !guest_vlan_clear())
		return -EPROTO;
	if (uf_vlan_install(b, &s))
		return -EPROTO;
	vsw.rows[600] ^= BIT(22);
	writes = vsw.writes;
	if (uf_vlan_verify(b, &s) != -ESTALE || uf_vlan_remove(b, &s) != -ESTALE ||
	    vsw.writes != writes + 3 || !b->blocked || uf_vlan_install(b, &s) != -EBUSY ||
	    vsw.rows[600] != (vsw.lan[600] | BIT(5) | BIT(22)))
		return -EPROTO;
	/* Only this synthetic owner can reset the whole test fixture. */
	vsw.rows[600] = vsw.lan[600];
	b->blocked = false;
	return guest_vlan_clear() && end == 20 ? 0 : -EPROTO;
}
