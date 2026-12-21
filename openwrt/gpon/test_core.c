// SPDX-License-Identifier: GPL-2.0-only
/* Userspace tests execute the same on-demand reads as the built-in driver. */
#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include "onu_identity.h"
#include "rtl9607c_data.h"
#include "rtl9607c_gpon.h"

struct step {
	unsigned int reg;
	unsigned int value;
};
struct trace {
	const struct step *steps;
	unsigned int count, cursor, fail;
};

static int feed(void *data, unsigned int reg, unsigned int *value)
{
	struct trace *t = data;
	unsigned int step = t->cursor++;

	assert(step < t->count);
	assert(t->steps[step].reg == reg);
	if (step + 1 == t->fail)
		return -EIO;
	*value = t->steps[step].value;
	return 0;
}

#define LEN(a) (sizeof(a) / sizeof((a)[0]))

/* Only masked, non-identifying fields from the stock console, no fiber. */
static const struct step stock[] = {
	{0x10000, 0x96071800}, {0x700010, 0x11110320}, {0x70000c, 0x100},
	{0x701010, 1}, {0x701040, 0x103}, {0x701048, 0},
	{0x701040, 0x103}, {0x701010, 1}, {0x70000c, 0x100}
};

static int replay(struct step *a, unsigned int count, unsigned int fail, struct uf_gtc *s)
{
	struct trace t = {a, count, 0, fail};
	int rc = uf_read_gtc(&t, feed, s);

	assert(t.cursor == count);
	return rc;
}

static void test_gtc(void)
{
	struct step a[LEN(stock)];
	struct uf_gtc s = {0};
	struct uf_gtc saved;
	unsigned int i;

	memcpy(a, stock, sizeof(a));
	assert(replay(a, LEN(a), 0, &s) == 0);
	assert(s.ready && s.valid && s.version == UF_GTC_V1);
	assert(s.rst_done && !s.soft_rst);
	assert(s.state == 1 && s.optical == 7 && !s.cdr && !s.filter && !s.superframe);
	saved = s;
	for (i = 1; i <= LEN(a); i++) {
		assert(replay(a, i, i, &s) == -EIO);
		assert(!memcmp(&s, &saved, sizeof(s)));
		a[i-1].value = ~0U;
		assert(replay(a, i, 0, &s) == -EIO);
		assert(!memcmp(&s, &saved, sizeof(s)));
		a[i-1] = stock[i-1];
	}
	a[5].value = UF_FRAME_MASK;
	assert(!replay(a, LEN(a), 0, &s) && s.superframe == UF_FRAME_MASK);
	a[0].value ^= 1;
	assert(replay(a, 1, 0, &s) == -ENODEV);
	memcpy(a, stock, sizeof(a));
	a[1].value ^= 1;
	assert(!replay(a, 2, 0, &s) && !s.ready && !s.valid && !s.state);
	memcpy(a, stock, sizeof(a));
	a[2].value = 0;
	assert(!replay(a, 3, 0, &s) && !s.ready && !s.valid);
	assert(!s.rst_done && !s.soft_rst);
	a[2].value = 1;
	assert(!replay(a, 3, 0, &s) && !s.ready && !s.valid);
	assert(!s.rst_done && s.soft_rst);
	a[2].value = 0x101;
	assert(!replay(a, 3, 0, &s) && !s.ready && !s.valid);
	assert(s.rst_done && s.soft_rst);
	a[2].value = ~0U;
	assert(replay(a, 3, 0, &s) == -EIO);
	for (i = 0; i < 65536; i++) {
		assert(!uf_decode_reset(i, &s));
		assert(s.rst_done == ((i >> 8) & 1));
		assert(s.soft_rst == (i & 1));
		assert(s.ready == ((i & 0x101) == 0x100));
	}
	memcpy(a, stock, sizeof(a));
	a[6].value ^= 0x100;
	assert(replay(a, 7, 0, &s) == -EAGAIN);
	memcpy(a, stock, sizeof(a));
	a[7].value = 2;
	assert(replay(a, 8, 0, &s) == -EAGAIN);
	memcpy(a, stock, sizeof(a));
	a[8].value = 0;
	assert(replay(a, LEN(a), 0, &s) == -EAGAIN);
	memcpy(a, stock, sizeof(a));
	/* Synthetic ID, unused frame bits and all 16 state codes. */
	for (i = 0; i < 16; i++) {
		a[3].value = a[7].value = 0xd300 | i;
		a[5].value = 0xc0000012;
		assert(!replay(a, LEN(a), 0, &s));
		assert(s.state == i && s.superframe == 18);
	}
	for (i = 0; i < 2048; i++) {
		a[4].value = a[6].value = i;
		assert(!replay(a, LEN(a), 0, &s));
		assert(s.optical == (!!(i & 256) + 2 * (i & 3)));
		assert(s.cdr == (!!(i & 1024) + 2 * ((i & 12) / 4)));
		assert(s.filter == !!(i & 16));
	}
}

static void test_switch(void)
{
	/* Synthetic link on port 1, forced link flag on port 5. */
	struct step ports[] = {
		{0x10000, 0x96071800}, {0x27c, 0xffe00},
		{0x200, 0}, {0x238, 0}, {0x204, 0x17}, {0x23c, 0},
		{0x208, 0}, {0x240, 1}, {0x20c, 2}, {0x244, 4},
		{0x214, 0}, {0x24c, 0x10}
	};
	struct trace t = {ports, LEN(ports), 0, 0};
	struct uf_switch sw = {0};
	unsigned int i;

	assert(!uf_read_switch(&t, feed, &sw));
	assert(t.cursor == LEN(ports));
	assert(sw.active == 0x2f && sw.link == 2 && sw.forced == 0x20);
	for (i = 1; i <= LEN(ports); i++) {
		unsigned int saved = ports[i-1].value;

		t.cursor = 0;
		t.fail = i;
		assert(uf_read_switch(&t, feed, &sw) == -EIO);
		assert(t.cursor == i && sw.active == 0x2f && sw.link == 2 && sw.forced == 0x20);
		t.cursor = t.fail = 0;
		ports[i-1].value = ~0U;
		assert(uf_read_switch(&t, feed, &sw) == -EIO);
		assert(t.cursor == i && sw.active == 0x2f && sw.link == 2 && sw.forced == 0x20);
		ports[i-1].value = saved;
	}
}

/* Synthetic MAC transitions only. The test never issues a reset. Reading
 * any downstream field before the final sample would exhaust this trace.
 */
static void test_reset_sequence(void)
{
	struct step trace[LEN(stock)];
	struct uf_gtc s = { 0 };
	unsigned int i;
	const unsigned int simulated[] = { 0x100, 0x101, 0x001, 0, 0, 0x100 };

	memcpy(trace, stock, sizeof(trace));
	for (i = 0; i < LEN(simulated); i++) {
		int ready = simulated[i] == 0x100;

		trace[2].value = simulated[i];
		assert(!replay(trace, ready ? LEN(trace) : 3, 0, &s));
		assert(s.valid == (unsigned int)ready);
		if (ready) {
			assert(s.state == 1 && s.optical == 7);
		} else {
			/* Do not return stale fields after losing readiness. */
			assert(!s.state && !s.optical && !s.superframe);
		}
	}
	/* No completion over a long sequence never promotes the sample. */
	trace[2].value = 0;
	for (i = 0; i < 1000; i++) {
		assert(!replay(trace, 3, 0, &s));
		assert(!s.ready && !s.valid);
	}
}

static void test_startup(void)
{
	struct step seq[] = {
		{0x10000, 0x96071800}, {0x700010, 0x11110320}, {0x70000c, 0},
		{0x270, 0x48}, {0x270, 8}, {0x70000c, 0x80}
	};
	struct uf_startup out;
	struct trace t = {seq, LEN(seq), 0, 0};
	unsigned int i, value;

	for (i = 0; i < 32; ++i) {
		t.cursor = 0;
		seq[3].value = 0x40 | i;
		seq[4].value = i;
		seq[2].value = seq[5].value = (i & 1) | ((i & 2) << 7);
		assert(!uf_startup_read(&t, feed, &out) && t.cursor == LEN(seq));
		assert(out.mode == i && out.rst_done == ((i >> 1) & 1) && out.soft_rst == (i & 1));
	}
	for (i = 0; i < LEN(seq); ++i) {
		out = (struct uf_startup){77, 77, 77};
		value = seq[i].value;
		t.cursor = 0;
		t.fail = i+1;
		assert(uf_startup_read(&t, feed, &out) == -EIO && t.cursor == i+1);
		t.cursor = t.fail = 0;
		seq[i].value = ~0U;
		assert(uf_startup_read(&t, feed, &out) == -EIO && t.cursor == i+1);
		t.cursor = 0;
		seq[i].value = value ^ 1;
		assert(uf_startup_read(&t, feed, &out) == (i < 2 ? -ENODEV : -EAGAIN));
		assert(out.mode == 77 && out.rst_done == 77 && out.soft_rst == 77);
		seq[i].value = value;
	}
}

static void test_control_pages(void)
{
	const struct step start[] = {
		{0x10000, 0x96071800}, {0x700010, 0x11110320}, {0x70000c, 0},
		{0x270, 0x1f}, {0x270, 0x1f}, {0x70000c, 0}
	};
	const unsigned int regs[] = {0x38, 0x40030, 0x400e4};
	const unsigned int masks[] = {0x14, 0xdff, 3};
	struct step trace[20];
	struct trace t = {trace, 0, 0, 0};
	struct uf_control out;
	unsigned int p, i, n;

	assert(uf_control_read(&t, feed, 4, &out) == -EINVAL && !t.cursor);
	for (p = 0; p < LEN(regs); p++) {
		memcpy(trace, start, sizeof(start));
		n = LEN(start);
		trace[n++] = (struct step){regs[p], 0x7fffffff};
		if (p == UF_CLOCK) {
			trace[n++] = (struct step){0x400a4, 0x7fffffff};
			trace[n++] = (struct step){0x400a4, 0x1f020};
		} else if (p == UF_TX) {
			trace[n++] = (struct step){0x40038, 0x7fffffff};
			trace[n++] = (struct step){0x4003c, 0x7fffffff};
			trace[n++] = (struct step){0x40090, 0x7fffffff};
			trace[n++] = (struct step){0x40090, 0x7ffc};
			trace[n++] = (struct step){0x4003c, 0x70};
			trace[n++] = (struct step){0x40038, 0xf00};
		}
		trace[n++] = (struct step){regs[p], masks[p]};
		memcpy(trace + n, start, sizeof(start));
		t.count = n + LEN(start);
		t.cursor = t.fail = 0;
		assert(!uf_control_read(&t, feed, p, &out));
		assert(t.cursor == t.count && out.mode == 31);
		if (p == UF_TX) {
			assert(out.tx.force == 3 && out.tx.burst == 0xf00);
			assert(out.tx.delay == 0x70 && out.tx.output == 0x7ffc);
		} else {
			assert(out.bits == masks[p]);
		}
		assert(out.extra == (p == UF_CLOCK ? 0x1f020U : 0));
		for (i = 0; i < 32; i++) {
			unsigned int bit = 1U << i;

			if (masks[p] & bit) {
				trace[n-1].value ^= bit;
				t.cursor = 0;
				assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
				trace[n-1].value ^= bit;
			}
			if (p == UF_CLOCK && (0x1f020U & bit)) {
				trace[8].value ^= bit;
				t.cursor = 0;
				assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
				trace[8].value ^= bit;
			}
			if (p == UF_TX) {
				unsigned int k;

				for (k = 10; k <= 12; k++) {
					if (!(trace[k].value & bit))
						continue;
					trace[k].value ^= bit;
					t.cursor = 0;
					assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
					trace[k].value ^= bit;
				}
			}
		}
		for (i = 0; i < t.count; i++) {
			unsigned int saved = trace[i].value;

			t.cursor = 0;
			t.fail = i + 1;
			out = (struct uf_control){ .mode = 77, .bits = 77, .extra = 77, .tx.force = 77 };
			assert(uf_control_read(&t, feed, p, &out) == -EIO && t.cursor == i+1);
			t.fail = t.cursor = 0;
			trace[i].value = ~0U;
			assert(uf_control_read(&t, feed, p, &out) == -EIO && t.cursor == i+1);
			trace[i].value = saved;
			assert(out.mode == 77 && out.bits == 77 && out.extra == 77 && out.tx.force == 77);
		}
		trace[n-1].value = 0;
		t.cursor = 0;
		assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
		trace[n-1].value = masks[p];
		trace[n+3].value = trace[n+4].value = 8;
		t.cursor = 0;
		assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
		trace[3].value = trace[4].value = 12;
		t.cursor = 0;
		assert(uf_control_read(&t, feed, p, &out) == -EBUSY && t.cursor == 6);
		trace[3].value = trace[4].value = 8;
		trace[2].value = trace[5].value = 1;
		t.cursor = 0;
		assert(uf_control_read(&t, feed, p, &out) == -EBUSY && t.cursor == 6);
		trace[2].value = trace[5].value = 0;
		t.cursor = 0;
		assert(!uf_control_read(&t, feed, p, &out) && out.mode == 8);
		if (p == UF_CLOCK) {
			trace[8].value ^= 0x1000;
			t.cursor = 0;
			assert(uf_control_read(&t, feed, p, &out) == -EAGAIN);
		}
	}
}

static void test_preflight(void)
{
	const struct step startup[] = {
		{UF_MODEL, UF_9607C_A}, {UF_VERSION, UF_GTC_V1}, {UF_RESET, 0},
		{UF_SDS0, UF_MODE_OFF}, {UF_SDS0, UF_MODE_OFF}, {UF_RESET, 0}
	};
	const struct step controls[] = {
		{UF_DIG00, 0x830}, {UF_FORCE_BEN, 1}, {UF_DIG02, 0},
		{UF_DIG03, 0}, {UF_DIG18, 0}, {UF_DIG18, 0}, {UF_DIG03, 0},
		{UF_DIG02, 0}, {UF_FORCE_BEN, 1}, {UF_DIG00, 0x830}
	};
	struct step steps[LEN(startup)*2 + LEN(controls) + LEN(stock)];
	struct trace t = { steps, 0, 0, 0 };
	struct uf_preflight out;
	unsigned int i, n = LEN(startup) + LEN(controls);

	memcpy(steps, startup, sizeof(startup));
	memcpy(steps + LEN(startup), controls, sizeof(controls));
	memcpy(steps + n, startup, sizeof(startup));
	t.count = n + LEN(startup);
	assert(!uf_preflight_read(&t, feed, &out) && t.cursor == t.count);
	assert(out.digital && !out.stop && out.force125 && out.burst && !out.observed);
	/* Bit 11 is an analog reset field. Bit zero alone indicates clock stop. */
	steps[6].value = steps[n-1].value = 1;
	t.cursor = 0;
	assert(!uf_preflight_read(&t, feed, &out) && out.stop && !out.force125);
	steps[6].value = 0;
	t.cursor = 0;
	assert(uf_preflight_read(&t, feed, &out) == -EAGAIN);
	steps[n-1].value = 0;
	steps[n+3].value = steps[n+4].value = UF_MODE_GPON;
	t.cursor = 0;
	assert(uf_preflight_read(&t, feed, &out) == -EAGAIN);
	steps[3].value = steps[4].value = UF_MODE_GPON;
	t.cursor = 0;
	assert(!uf_preflight_read(&t, feed, &out) && !out.observed);
	steps[2].value = steps[5].value = UF_SOFT_RST;
	t.cursor = 0;
	assert(!uf_preflight_read(&t, feed, &out) && !out.digital && t.cursor == LEN(startup));
	steps[2].value = steps[5].value = UF_RST_DONE;
	steps[n+2].value = steps[n+5].value = UF_RST_DONE;
	steps[6].value = steps[n-1].value = 1;
	t.cursor = 0;
	assert(!uf_preflight_read(&t, feed, &out) && !out.observed && out.stop);
	steps[6].value = steps[n-1].value = 0;
	memcpy(steps + n, stock, sizeof(stock));
	memcpy(steps + n + LEN(stock), steps, sizeof(startup));
	t.cursor = 0;
	t.count = LEN(steps);
	assert(!uf_preflight_read(&t, feed, &out) && t.cursor == t.count);
	assert(out.observed && out.state == 1);
	for (i = 1; i <= LEN(steps); i++) {
		t.cursor = 0;
		t.fail = i;
		out = (struct uf_preflight){ .digital = 99, .state = 99 };
		assert(uf_preflight_read(&t, feed, &out) == -EIO && t.cursor == i);
		assert(out.digital == 99 && out.state == 99);
	}
}

static void test_assignment(void)
{
	struct step reads[] = {
		{UF_MODEL, UF_9607C_A}, {UF_VERSION, UF_GTC_V1}, {UF_RESET, UF_RST_DONE},
		{UF_SDS0, 8}, {UF_SDS0, 8}, {UF_RESET, UF_RST_DONE},
		{UF_DIG00, 0x800}, {UF_FORCE_BEN, 0}, {UF_DIG02, 0}, {UF_DIG03, 0},
		{UF_DIG18, 0}, {UF_DIG18, 0}, {UF_DIG03, 0}, {UF_DIG02, 0},
		{UF_FORCE_BEN, 0}, {UF_DIG00, 0x800},
		{UF_MODEL, UF_9607C_A}, {UF_VERSION, UF_GTC_V1}, {UF_RESET, UF_RST_DONE},
		{UF_STATE, 5}, {UF_LOS, 0}, {UF_SUPERFRAME, 1}, {UF_LOS, 0},
		{UF_STATE, 5}, {UF_RESET, UF_RST_DONE},
		{UF_MODEL, UF_9607C_A}, {UF_VERSION, UF_GTC_V1}, {UF_RESET, UF_RST_DONE},
		{UF_SDS0, 8}, {UF_SDS0, 8}, {UF_RESET, UF_RST_DONE},
		{UF_UPSTREAM_ID, 0}, {UF_STATE, 5}, {UF_UPSTREAM_ID, 0}, {UF_RESET, UF_RST_DONE}
	};
	struct trace t = { reads, LEN(reads), 0, 0 };
	unsigned int i, j;

	for (i = 0; i < 256; i++) {
		t.cursor = 0;
		reads[19].value = reads[23].value = reads[32].value = (i << 8) | 5;
		reads[31].value = reads[33].value = i << 8;
		if (i >= 254) {
			assert(uf_check_assignment(&t, feed, i) == -EINVAL && !t.cursor);
			continue;
		}
		assert(!uf_check_assignment(&t, feed, i) && t.cursor == t.count);
		for (j = 31; j <= 34; j++) {
			t.cursor = 0;
			reads[j].value ^= 0x100;
			assert(uf_check_assignment(&t, feed, i) == -ENOLINK);
			reads[j].value ^= 0x100;
		}
	}
	for (i = 0; i < t.count; i++) {
		t.cursor = 0;
		t.fail = i + 1;
		assert(uf_check_assignment(&t, feed, 42) == -EIO && t.cursor == t.fail);
	}
}

static void test_onu_identity(void)
{
	static const unsigned char initial[] = { 2, 0, 0, 0, 0, 1 };
	static const unsigned char mac[] = { 2, 0, 0, 0xca, 0xfe, 1 };
	static const char both[] = "both LabS01ab00ff 02:00:00:CA:FE:01\n";
	static const char *const bad[] = {
		"", "restore\n\n", "restore ", "serial LabS01ab00ffX",
		"serial La-S01ab00ff", "serial LabS01ab00fg",
		"mac 00:00:00:00:00:00", "mac 01:00:00:00:00:00",
		"mac 02:11:22:33:44-55", "mac 02:11:22:33:44:5z",
		"both LabS01ab00ff 03:00:00:00:00:01",
		"both LabS01ab00ff 02:00:00:00:00:01\nrestore"
	};
	static const unsigned char o3[] = {
		255, 1, 'L', 'a', 'b', 'S', 1, 0xab, 0, 255, 0xab, 0xc6
	};
	unsigned char assign[] = {
		255, 3, 253, 'L', 'a', 'b', 'S', 1, 0xab, 0, 255, 0
	};
	unsigned char response[12];
	struct uf_onu_edit edit = { 0 }, saved;
	struct uf_onu_serial *sn = &edit.serial;
	size_t i;

	assert(uf_sn_response(sn, 255, 0, 0, response) == -ENODATA);
	assert(uf_assigned_id(sn, assign, 12) == -ENOENT);
	assert(!uf_onu_parse(both, sizeof(both)-1, initial, &edit));
	assert(edit.change_mac && edit.change_serial && sn->present);
	assert(!memcmp(edit.mac, mac, 6));
	saved = edit;
	for (i = 0; i < LEN(bad); i++)
		assert(uf_onu_parse(bad[i], strlen(bad[i]), initial, &edit) < 0);
	for (i = 0; i < sizeof(both)-2; i++) {
		char broken[sizeof(both)];

		memcpy(broken, both, sizeof(both));
		broken[i] = 0;
		assert(uf_onu_parse(broken, sizeof(both)-1, initial, &edit) < 0);
		assert(uf_onu_parse(both, i, initial, &edit) < 0);
	}
	assert(!memcmp(&edit, &saved, sizeof(edit)));
	assert(!uf_sn_response(sn, 255, 0xabc, 2, response));
	assert(!memcmp(response, o3, sizeof(o3)));
	assert(!uf_sn_response(sn, 0, 4095, 0, response));
	assert(!response[0] && response[10] == 255 && response[11] == 0xf4);
	assert(uf_sn_response(sn, 254, 0, 0, response) == -EINVAL);
	assert(uf_sn_response(sn, 256, 0, 0, response) == -EINVAL);
	assert(uf_sn_response(sn, 1, 4096, 0, response) == -EINVAL);
	assert(uf_sn_response(sn, 1, 0, 3, response) == -EINVAL);
	assert(uf_assigned_id(sn, assign, 12) == 253);
	for (i = 3; i < 11; i++) {
		assign[i] ^= 1;
		assert(uf_assigned_id(sn, assign, 12) == -ENOENT);
		assign[i] ^= 1;
	}
	assert(uf_assigned_id(sn, assign, 11) == -EINVAL);
	for (i = 0; i < 3; i++) {
		assign[i] ^= 2;
		assert(uf_assigned_id(sn, assign, 12) == -EINVAL);
		assign[i] ^= 2;
	}
	assert(!uf_onu_parse("serial LabS01AB00FF", 19, initial, &edit));
	assert(edit.change_serial && !edit.change_mac && !memcmp(sn->bytes, o3+2, 8));
	assert(!uf_onu_parse("mac 02:00:00:ca:fe:01", 21, initial, &edit));
	assert(edit.change_mac && !edit.change_serial && !memcmp(edit.mac, mac, 6));
	assert(!uf_onu_parse("restore", 7, initial, &edit));
	assert(edit.change_mac && edit.change_serial && !sn->present);
	assert(!memcmp(edit.mac, initial, 6));
}

static void test_tags(void)
{
	unsigned char tag[UF_TAG_LEN];
	unsigned int sid, i;

	for (sid = 0; sid < 128; sid++) {
		assert(!uf_tag_tx(tag, sid));
		assert(!memcmp(tag, (unsigned char[]){0x88,0x99,4,0x20,0,0xb2,0,sid}, 8));
		tag[3] = 204;
		tag[7] = 1;
		tag[4] = 0xe0 | (sid >> 2);
		tag[5] = (sid << 6) | 0x35;
		for (i = 0; i < 128; i++)
			assert(uf_tag_rx(tag, i) == (sid == i ? 0 : -EACCES));
		tag[7] = 2;
		assert(uf_tag_rx(tag, sid) == -EACCES);
		tag[3] = 202;
		assert(!uf_tag_rx(tag, sid));
		tag[3] = 201;
		assert(uf_tag_rx(tag, sid) == -EACCES);
		tag[3] = 204;
		tag[7] = 1;
		for (i = 0; i < 16; i++) {
			tag[5] = (sid << 6) | i;
			assert(uf_tag_rx(tag, sid) == (i == 5 ? 0 : -ENOENT));
		}
	}
	assert(uf_tag_tx(tag, 128) == -ERANGE);
	tag[5] = 5;
	for (i = 0; i < 3; i++) {
		tag[i] ^= 1;
		assert(uf_tag_rx(tag, 0) == -ENOENT);
		tag[i] ^= 1;
	}
}

int main(void)
{
	test_tags();
	test_preflight();
	test_onu_identity();
	test_assignment();
	test_gtc();
	test_switch();
	test_reset_sequence();
	test_startup();
	test_control_pages();
	puts("OK: GTC, LOS, frame mask, model, reset, switch, SDS0, read errors and transitions");
	return 0;
}
