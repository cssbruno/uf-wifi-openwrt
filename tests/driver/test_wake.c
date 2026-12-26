// SPDX-License-Identifier: GPL-2.0-only
/* Host-only register model for the MAC wake test. No device access. */
#include <stdio.h>
#include "rtl9607c_wake.h"

#define CHECK(x) do { if (!(x)) { printf("line %d: %s\n", __LINE__, #x); return 1; } } while (0)

struct model {
	unsigned int lane, reset, dig00, force, dig02, dig03, dig18, mask, state;
	unsigned int reads, writes, sleeps, settles, done_at, limit;
	unsigned int fail_read, bad_read, fail_write, lost_write, violation;
	unsigned int drift_at, drift_reg, drift_mask;
	unsigned int self_clear, stuck_lane, drifted;
};

/* RST_DONE after the lane change: 0 absent, 1 cleared by the request, 2 held. */
static unsigned int early;

/* The idle values recorded on the bench. */
static struct model bench(void)
{
	return (struct model){ .lane = 0x1f, .dig00 = 0xf30, .force = 1, .dig02 = 0xd00,
		.dig03 = 0x40, .state = 0xff01, .done_at = 3, .limit = 20 };
}

static int model_read(void *ctx, unsigned int reg, unsigned int *v)
{
	struct model *m = ctx;

	m->reads++;
	if (m->reads == m->fail_read)
		return -EIO;
	if (m->reads == m->bad_read)
		return 0; /* Success without a word */
	if (reg == UF_MODEL) *v = UF_9607C_A;
	else if (reg == UF_VERSION) *v = UF_GTC_V1;
	else if (reg == UF_SDS0) *v = m->lane;
	else if (reg == UF_RESET) *v = m->reset;
	else if (reg == UF_DIG00) *v = m->dig00;
	else if (reg == UF_FORCE_BEN) *v = m->force;
	else if (reg == UF_DIG02) *v = m->dig02;
	else if (reg == UF_DIG03) *v = m->dig03;
	else if (reg == UF_DIG18) *v = m->dig18;
	else if (reg == UF_WAKE_IRQ_MASK) *v = m->mask;
	else if (reg == UF_WAKE_LANE_FLAG) *v = 0x1000;
	else if (reg == UF_ACTIVE || reg == UF_FORCE(0) || (reg >= UF_PORT(0) && reg <= UF_FORCE(5)))
		*v = reg == UF_PORT(3) ? 0x10 : 0;
	else {
		/* GTC words are only valid after a completed reset. */
		if ((m->reset & (UF_RST_DONE | UF_SOFT_RST)) != UF_RST_DONE)
			m->violation = 1;
		if (reg == UF_WAKE_BIST) *v = 7;
		else if (reg == UF_STATE) *v = m->state;
		else if (reg == UF_LOS) *v = 0x100;
		else if (reg == UF_SUPERFRAME) *v = 0;
		else m->violation = 1;
	}
	if (m->drift_at && m->reads >= m->drift_at && reg == m->drift_reg) {
		*v ^= m->drift_mask;
		m->drifted = 1;
	}
	return 0;
}

static int model_update(void *ctx, unsigned int reg, unsigned int mask, unsigned int value)
{
	struct model *m = ctx;
	int lane = reg == UF_SDS0 && mask == UF_MODE_MASK &&
		   (value == UF_MODE_GPON || value == UF_MODE_OFF);
	int reset = reg == UF_RESET && mask == UF_SOFT_RST && value <= 1;

	m->writes++;
	if (!lane && !reset)
		m->violation = 1;
	/* Never assert a reset with the lane off or the burst gate open. */
	if (reset && value && (m->lane != UF_MODE_GPON || m->force != 1))
		m->violation = 1;
	if (m->writes == m->fail_write)
		return -EIO;
	if (lane && !(m->stuck_lane && value == UF_MODE_OFF)) {
		m->lane = value;
		if (value == UF_MODE_OFF)
			m->reset &= ~UF_RST_DONE;
		else if (early)
			m->reset |= UF_RST_DONE;
	}
	if (reset)
		m->reset = (m->self_clear ? 0 : value) | (early == 2 ? m->reset & UF_RST_DONE : 0);
	return m->writes == m->lost_write ? -EIO : 0;
}

static void model_settle(void *ctx)
{
	((struct model *)ctx)->settles++;
}

static int model_wait(void *ctx)
{
	struct model *m = ctx;

	if (++m->sleeps > m->limit)
		return -ETIMEDOUT;
	if (m->sleeps == m->done_at)
		m->reset |= UF_RST_DONE;
	return 0;
}

static const struct uf_wake_ops ops = { model_read, model_update, model_settle, model_wait };

static int refused(struct model m, int expected)
{
	struct uf_wake_report r;

	CHECK(uf_wake_run(&m, &ops, &r) == expected);
	CHECK(!m.writes && !m.settles && !r.touched && r.step == UF_WAKE_CHECK && !m.violation);
	return 0;
}

static int test_success(void)
{
	struct model m = bench();
	struct uf_wake_report r;

	CHECK(!uf_wake_run(&m, &ops, &r));
	CHECK(r.step == UF_WAKE_COMPLETE && r.done && r.assert_seen && r.polls == (early == 2 ? 1 : 4));
	CHECK(r.lane_reset == (early ? UF_RST_DONE : 0) && r.early_state == (early ? 0xff01 : 0));
	CHECK(r.gtc.valid && r.gtc.state == 1 && r.bist == 7 && r.state_word == 0xff01);
	CHECK(r.link_before == 8 && r.link_after == 8 && !r.restore_error);
	CHECK(m.writes == 4 && m.settles == 2 && m.lane == UF_MODE_OFF && !m.violation);
	m = bench();
	m.self_clear = 1;
	CHECK(!uf_wake_run(&m, &ops, &r) && !r.assert_seen && r.done);
	return 0;
}

static int test_refusals(void)
{
	struct model m;
	unsigned int i;

	for (i = 0; i < 4; i++) {
		if (i == 1)
			continue;
		m = bench(); m.force = i; CHECK(!refused(m, -EPERM));
	}
	m = bench(); m.dig18 = 1U << 11; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig18 = 1U << 12; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig02 = 0x900; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig03 = 0x20; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig00 = 0xf31; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig00 = 0xf20; CHECK(!refused(m, -EPERM));
	m = bench(); m.dig00 = 0xf10; CHECK(!refused(m, -EPERM));
	m = bench(); m.lane = 8; CHECK(!refused(m, -EPROTO));
	m = bench(); m.lane = 12; CHECK(!refused(m, -EPROTO));
	m = bench(); m.reset = UF_RST_DONE; CHECK(!refused(m, -EALREADY));
	m = bench(); m.reset = UF_SOFT_RST; CHECK(!refused(m, -EALREADY));
	m = bench(); m.mask = 1U << 10; CHECK(!refused(m, -EBUSY));
	return 0;
}

static int test_failures(unsigned int *cases)
{
	const unsigned int regs[] = { UF_FORCE_BEN, UF_DIG02, UF_DIG18, UF_DIG00, UF_WAKE_IRQ_MASK };
	const unsigned int bits[] = { 1, 0x400, 0x1000, 0x10, 0x400 };
	struct uf_wake_report r;
	struct model m = bench();
	unsigned int total, n, k;

	CHECK(!uf_wake_run(&m, &ops, &r));
	total = m.reads;
	for (n = 1; n <= total; n++)
		for (k = 0; k < 2; k++, (*cases)++) {
			m = bench();
			if (k) m.bad_read = n; else m.fail_read = n;
			CHECK(uf_wake_run(&m, &ops, &r) && !m.violation);
			CHECK(m.lane == UF_MODE_OFF && !(m.reset & UF_SOFT_RST) && m.writes <= 4);
		}
	/* A failed write, or one that landed without an acknowledgement. */
	for (n = 1; n <= 4; n++)
		for (k = 0; k < 2; k++, (*cases)++) {
			m = bench();
			if (k) m.lost_write = n; else m.fail_write = n;
			CHECK(uf_wake_run(&m, &ops, &r) == -EIO && !m.violation && r.touched);
			CHECK(m.writes <= 4 && m.lane == (n == 4 && !k ? UF_MODE_GPON : UF_MODE_OFF));
			CHECK(n < 4 || r.restore_error == -EIO);
			if (n == 2)
				CHECK(!(m.reset & UF_SOFT_RST));
		}
	/* Persistent drift from any read onward always stops the test. */
	for (k = 0; k < 5; k++)
		for (n = 1; n <= total; n++, (*cases)++) {
			m = bench();
			m.drift_at = n; m.drift_reg = regs[k]; m.drift_mask = bits[k];
			int rc = uf_wake_run(&m, &ops, &r);
			CHECK(rc == (r.error ? r.error : r.restore_error));
			CHECK(m.drifted == (r.error || r.restore_error) && !m.violation);
			CHECK(m.lane == UF_MODE_OFF && !(m.reset & UF_SOFT_RST));
		}
	if (early == 2)
		goto silent;
	m = bench(); m.done_at = 0;
	CHECK(uf_wake_run(&m, &ops, &r) == -ETIMEDOUT && r.step == UF_WAKE_POLL);
	CHECK(!r.done && !r.gtc.valid && m.lane == UF_MODE_OFF && !m.violation && !r.restore_error);
silent:
	m = bench(); m.state = UF_WAKE_SILENT;
	CHECK(uf_wake_run(&m, &ops, &r) == -ENXIO && r.done && m.lane == UF_MODE_OFF);
	m = bench(); m.stuck_lane = 1;
	CHECK(uf_wake_run(&m, &ops, &r) == -EPROTO && !r.error && r.restore_error == -EPROTO);
	*cases += early == 2 ? 2 : 3;
	return 0;
}

int main(void)
{
	unsigned int cases = 0;

	for (early = 0; early < 3; early++)
		if (test_success() || test_refusals() || test_failures(&cases))
			return 1;
	printf("UF WAKE SIM ONLY: writes=4 refusals=15 faults=%u OK\n", cases);
	return 0;
}
