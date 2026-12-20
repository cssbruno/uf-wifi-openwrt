// SPDX-License-Identifier: GPL-2.0-only
/* RAM-only synthetic input. This executable takes no arguments or paths. */
#include <errno.h>
#include <stdio.h>
#include "reset_flow.h"

#define CHECK(x) do { if (!(x)) return 1; } while (0)

static const struct uf_conditions simulated = { UF_9607C_A, UF_GTC_V1, 1, 1, 1 };
static const enum uf_event steps[] = {
	UF_START, UF_MODE_OK, UF_LANE_SAMPLE, UF_ASSERT_ACK, UF_RELEASE_ACK, UF_SAMPLE
};

static int advance(struct uf_flow *f, unsigned int n)
{
	unsigned int i;
	unsigned int words[] = { 0, 0, 1, UF_SOFT_RST, 0, UF_RST_DONE };

	*f = (struct uf_flow){ 0 };
	for (i = 0; i < n; i++)
		CHECK(!uf_step(f, &simulated, steps[i], words[i]));
	return 0;
}

int main(void)
{
	struct uf_flow f;
	unsigned int i, j;
	struct uf_conditions c;
	volatile unsigned int stalled = 0;

	/* Verify all five guards and all out-of-order events at each stage. */
	for (i = 0; i <= 6; i++) {
		for (j = 0; j < 5; j++) {
			c = simulated;
			if (j == 0) c.model ^= 1;
			if (j == 1) c.version ^= 1;
			if (j == 2) c.isolated = 0;
			if (j == 3) c.tx_inhibited = 0;
			if (j == 4) c.clock_verified = 0;
			CHECK(!advance(&f, i));
			CHECK(uf_step(&f, &c, UF_SAMPLE, UF_RST_DONE) ==
			      (j < 2 ? -ENODEV : -EPERM));
			CHECK(f.phase == UF_STOPPED);
			CHECK(uf_step(&f, &simulated, UF_START, 0) < 0);
		}
		for (j = 0; j < 6; j++) {
			if (j == (i < 6 ? i : 5))
				continue;
			CHECK(!advance(&f, i));
			CHECK(uf_step(&f, &simulated, steps[j], UF_RST_DONE) == -EPROTO);
		}
		CHECK(!advance(&f, i));
		CHECK(uf_step(&f, &simulated, UF_DEADLINE, 0) == -ETIMEDOUT);
		CHECK(!advance(&f, i));
		CHECK(uf_step(&f, &simulated, UF_BUS_ERROR, 0) == -EIO);
	}
	CHECK(!advance(&f, 2));
	CHECK(uf_step(&f, &simulated, UF_LANE_SAMPLE, 2) == -EIO);
	for (j = 0; j < 3; j++) {
		CHECK(!advance(&f, 2));
		for (i = 1; i < UF_LANE_POLLS - 1; i++)
			CHECK(!uf_step(&f, &simulated, UF_LANE_SAMPLE, stalled));
		CHECK(f.phase == UF_WAIT_LANE && f.lane_attempts == 998);
		CHECK(!uf_step(&f, &simulated, UF_LANE_SAMPLE, j == 2));
		if (j == 2) {
			CHECK(f.phase == UF_WAIT_ASSERT && f.lane_attempts == 999);
			continue;
		}
		CHECK(uf_step(&f, &simulated, UF_LANE_SAMPLE, j) == -ETIMEDOUT);
		CHECK(f.phase == UF_STOPPED && f.lane_attempts == UF_LANE_POLLS);
		CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, UF_SOFT_RST) == -ETIMEDOUT);
	}
	CHECK(!advance(&f, 3));
	CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, UF_SOFT_RST | UF_RST_DONE) == -EAGAIN);
	CHECK(!advance(&f, 3));
	CHECK(uf_step(&f, &simulated, UF_ASSERT_ACK, 0) == -EAGAIN);
	CHECK(!advance(&f, 5));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, ~0U) == -EIO);
	CHECK(!advance(&f, 5));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, UF_SOFT_RST) == -EAGAIN);
	CHECK(!advance(&f, 6));
	CHECK(f.phase == UF_MAC_CONFIRMED && f.attempts == 1);
	CHECK(!uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE));
	CHECK(uf_step(&f, &simulated, UF_SAMPLE, 0) == -EAGAIN);

	for (j = 0; j < 2; j++) {
		CHECK(!advance(&f, 5));
		for (i = 1; i < UF_MAX_POLLS; i++)
			CHECK(!uf_step(&f, &simulated, UF_SAMPLE, stalled));
		CHECK(f.phase == UF_WAIT_DONE && f.attempts == UF_MAX_POLLS-1);
		if (j == 0) {
			CHECK(uf_step(&f, &simulated, UF_SAMPLE, 0) == -ETIMEDOUT);
			CHECK(uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE) == -ETIMEDOUT);
		} else {
			CHECK(!uf_step(&f, &simulated, UF_SAMPLE, UF_RST_DONE));
			CHECK(f.phase == UF_MAC_CONFIRMED);
		}
		CHECK(f.attempts == UF_MAX_POLLS);
	}
	puts("UF SIM ONLY: guards=35 order=35 lane-limit=1000 poll-limit=65535 OK");
	return 0;
}
