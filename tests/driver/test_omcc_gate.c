// SPDX-License-Identifier: GPL-2.0-only
/* A dedicated OMCC gate and independent DMA feedback, entirely in RAM. */
#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>

#define ASSERT_RTNL() ((void)0)
#include "rtl9607c_omcc_gate.h"

struct uf_controller {
	bool admitted, busy, dropped;
	unsigned int reads, enables, disables, flushes, read_at, mode;
	int enable_fault, disable_fault, flush_fault;
};

static int command(struct uf_controller *c, bool open)
{
	int fault = open ? c->enable_fault : c->disable_fault;

	if (open)
		c->enables++;
	else
		c->disables++;
	if (!c->dropped)
		c->admitted = open;
	return fault;
}

static int sample(struct uf_controller *c, unsigned int *open, unsigned int *idle)
{
	assert(*open == 2 && *idle == 2);
	if (++c->reads == c->read_at) {
		switch (c->mode) {
		case 0: return -ENXIO;
		case 1: return 1;
		case 2: *idle = 1; return 0;
		case 3: *open = c->admitted; return 0;
		case 4: *open = 3; *idle = 1; return 0;
		case 5: *open = c->admitted; *idle = 3; return 0;
		default: assert(0);
		}
	}
	*open = c->admitted;
	*idle = !c->busy;
	return 0;
}

static int flush(struct uf_controller *c)
{
	/* Only after the stream is closed, and never on an open one. */
	assert(!c->admitted);
	c->flushes++;
	if (!c->flush_fault)
		c->busy = false;
	return c->flush_fault;
}

static const struct uf_omcc_tx_gate initial = { .control = { command, sample } };
static const struct uf_omcc_tx_gate draining = { .control = { command, sample, flush } };

/* The stream stays closing until a flush succeeds. The close command is
 * never repeated, and nothing can open the stream in between. */
static void flush_errors(void)
{
	static const int faults[] = { -ETIMEDOUT, -EBUSY, -ENXIO, 1 };
	unsigned int i, n;

	for (i = 0; i < 4; i++) {
		struct uf_controller c = { 0 };
		struct uf_omcc_tx_gate t = draining;

		assert(!uf_omcc_tx_open(&t, &c) && !c.flushes);
		c.busy = true;
		c.flush_fault = faults[i];
		for (n = 1; n <= 3; n++) {
			assert(uf_omcc_tx_close(&t, &c) == (faults[i] < 0 ? faults[i] : -EIO));
			assert(t.open && t.closing && !c.admitted && c.flushes == n && c.disables == 1);
			assert(uf_omcc_tx_open(&t, &c) == -EBUSY && c.enables == 1);
		}
		c.flush_fault = 0;
		assert(!uf_omcc_tx_close(&t, &c) && !t.open && !t.closing);
		assert(c.flushes == 4 && c.disables == 1);
		assert(!uf_omcc_tx_open(&t, &c) && c.enables == 2);
		/* A lost close is never followed by a flush in the same call. */
		c.disable_fault = -ENXIO;
		assert(uf_omcc_tx_close(&t, &c) == -ENXIO && c.flushes == 4 && t.closing);
		assert(!uf_omcc_tx_close(&t, &c) && c.flushes == 5 && c.disables == 2);
	}
}

static void read_errors(void)
{
	unsigned int at, mode;

	for (at = 1; at <= 4; at++) {
		for (mode = 0; mode < 6; mode++) {
			struct uf_controller c = { .read_at = at, .mode = mode };
			struct uf_omcc_tx_gate t = initial;
			int rc = uf_omcc_tx_open(&t, &c);

			if (at > 2) {
				assert(!rc && t.open && c.admitted);
				rc = uf_omcc_tx_close(&t, &c);
				assert(t.closing && uf_omcc_tx_open(&t, &c) == -EBUSY);
				assert(!uf_omcc_tx_close(&t, &c));
			}
			assert(rc == (mode ? -EIO : -ENXIO));
			assert(!c.admitted && !t.open && !t.closing);
			assert(c.enables == (at != 1) && c.disables == c.enables);
		}
	}
}

static void write_errors(void)
{
	unsigned int close, positive, dropped;

	for (close = 0; close < 2; close++) {
		for (positive = 0; positive < 2; positive++) {
			for (dropped = 0; dropped < 2; dropped++) {
				struct uf_controller c = { 0 };
				struct uf_omcc_tx_gate t = initial;
				int fault = positive ? 1 : -ENXIO;
				int expected = positive ? -EIO : fault;

				if (close) {
					assert(!uf_omcc_tx_open(&t, &c));
					c.disable_fault = fault;
					c.dropped = dropped;
					assert(uf_omcc_tx_close(&t, &c) == expected);
					assert(t.closing && uf_omcc_tx_open(&t, &c) == -EBUSY);
					if (dropped) {
						assert(uf_omcc_tx_close(&t, &c) == -EBUSY);
						c.admitted = false; /* Independent stop. */
					}
					assert(!uf_omcc_tx_close(&t, &c));
				} else {
					c.enable_fault = fault;
					c.dropped = dropped;
					assert(uf_omcc_tx_open(&t, &c) == expected);
				}
				assert(!t.open && !t.closing && !c.admitted);
				assert(c.enables == 1 && c.disables == 1);
			}
		}
	}
}

int main(void)
{
	struct uf_controller c = { .busy = true };
	struct uf_omcc_tx_gate t = initial;

	read_errors();
	write_errors();
	flush_errors();
	assert(uf_omcc_tx_open(&t, &c) == -EBUSY && !c.enables);
	c.busy = false;
	c.admitted = true;
	assert(uf_omcc_tx_open(&t, &c) == -EBUSY && !c.enables);
	c.admitted = false;
	c.dropped = true;
	assert(uf_omcc_tx_open(&t, &c) == -ENOLINK && !t.open);
	c.dropped = false;
	assert(!uf_omcc_tx_open(&t, &c));
	assert(uf_omcc_tx_open(&t, &c) == -EBUSY);
	c.busy = true;
	assert(!uf_omcc_tx_sample(&t, &c, true));
	assert(uf_omcc_tx_close(&t, &c) == -EBUSY);
	assert(!c.admitted && t.closing && uf_omcc_tx_open(&t, &c) == -EBUSY);
	c.busy = false;
	assert(!uf_omcc_tx_close(&t, &c) && !t.open && !t.closing);
	assert(c.enables == 2 && c.disables == 2);
	c.enable_fault = -ENXIO;
	c.disable_fault = 1;
	assert(uf_omcc_tx_open(&t, &c) == -ENXIO && t.closing);
	assert(!uf_omcc_tx_close(&t, &c) && c.enables == 3 && c.disables == 3);
	puts("OMCC TX gate: 24 read faults, 8 write faults, 4 flush faults, delayed idle and failed rollback");
	return 0;
}
