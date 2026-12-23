// SPDX-License-Identifier: GPL-2.0-only
/* Run the driver's RX publication, readback and retirement routines with
 * in-memory descriptors. Barriers are observation points, not a DMA model. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "rtl9607c_data.h"

typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef uintptr_t dma_addr_t;
#define U32_MAX UINT32_MAX
#define lower_32_bits(x) ((u32)(x))
#define BIT(n) (1U << (n))
#define IS_ALIGNED(x, n) (((x) & ((n) - 1)) == 0)
#define is_power_of_2(x) ((x) && !((x) & ((x) - 1)))
#define IS_ERR_OR_NULL(x) (!(x))
#define ASSERT_RTNL() ((void)0)
#define READ_ONCE(x) (x)
#define WRITE_ONCE(x, value) ((x) = (value))
#define memzero_explicit(buf, n) memset(buf, 0, n)
#include "omcc_rx_types.h"

struct uf_omcc_poller {
	struct uf_controller *owner;
	bool enabled, lock, armed, interrupt;
};
#define lockdep_assert_held(ptr) assert(*(ptr))
#define spin_lock_irqsave(ptr, flags) do { assert(!*(ptr)); *(ptr) = true; (flags) = 1; } while (0)
#define spin_unlock_irqrestore(ptr, flags) do { assert(*(ptr) && (flags)); *(ptr) = false; } while (0)
struct uf_omcc {
	struct uf_gmac_omcc_rx *rx;
	struct uf_rx_storage storage;
	struct uf_omcc_poller *poller;
	struct { u64 epoch; u32 gem; } service;
	struct {
		int (*rx_fenced)(struct uf_controller *);
		int (*rx_publish)(struct uf_controller *, const struct uf_rx_layout *);
		int (*rx_readback)(struct uf_controller *, struct uf_rx_layout *);
		int (*rx_state)(struct uf_controller *, struct uf_rx_state *);
		int (*rx_pending)(struct uf_controller *);
		void *tx_dev;
	} ops;
	bool active;
};
struct uf_controller {
	struct { bool running; } io;
	struct { bool accepting; } queues;
	struct { u64 epoch; } gtc;
	struct { void *conduit; } net;
	struct uf_omcc omcc;
};
static struct uf_gmac_tx_port {
	struct uf_omcc_poller poller;
	struct uf_gmac_omcc_rx *rx;
	void *ndev;
} port;
static unsigned int prepare_at, phase_checks, issue;
static int device;

static struct uf_gmac_tx_port *rtl9607c_gmac_data_port(void *dev)
{
	return dev == &device ? &port : NULL;
}

/* The actual shared register reader is covered by test_shared.c. */
static int uf_gmac_check_shared(struct uf_gmac_tx_port *p)
{
	assert(p == &port && !p->poller.lock);
	phase_checks++;
	return phase_checks == prepare_at && issue == 1 ? -ENETDOWN : 0;
}

static int pending(struct uf_controller *c)
{
	assert(c->omcc.poller->lock);
	if (prepare_at && phase_checks == prepare_at) {
		switch (issue) {
		case 2: return -ENXIO;
		case 3: return 1;
		case 4: return 2;
		case 5: c->io.running = false; break;
		case 6: c->queues.accepting = true; break;
		case 7: c->omcc.active = true; break;
		case 8: c->omcc.service.epoch ^= 1ULL << 32; break;
		case 9: c->omcc.rx->head++; break;
		case 10: c->omcc.rx->held_revision++; break;
		case 11: port.rx = NULL; break;
		case 12: c->omcc.rx->desc[c->omcc.rx->count - 1].opts1 &= ~BIT(31); break;
		}
	}
	return 0;
}

static unsigned int writes, reads, late_at;
static struct uf_gmac_rx_desc desc[UF_OMCC_MAX_RX];
static u8 payload[2048 * UF_OMCC_MAX_RX];

static void read_barrier(void)
{
	/* Simulate a completion arriving between the two OWN samples. */
	if (++reads == late_at)
		desc[late_at - 1].opts1 &= ~BIT(31);
}
#define dma_rmb() read_barrier()
#define dma_wmb() (++writes)
#include "omcc_rx_code.h"

struct uf_rx2 {
	struct uf_gmac_tx_port *port;
	struct uf_rx_storage storage;
};

static const void *memchr_inv(const void *block, int value, size_t size)
{
	const u8 *bytes = block;

	assert(!port.poller.lock);
	for (size_t i = 0; i < size; i++)
		if (bytes[i] != value)
			return bytes + i;
	return NULL;
}

#include "rx2_clean_body.h"

static void check_handoff(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_rx2 b = { .port = &port, .storage = uf_rx_storage_of(r) };
	unsigned int changes = 0;

	assert(!uf_rx2_clean(&b));
	for (unsigned int area = 0; area < 2; area++) {
		u8 *bytes = area ? r->data : (u8 *)r->desc;
		size_t len = r->count * (area ? r->stride : sizeof(*r->desc));

		/* Every individual byte in the smallest supported layout.
		 * Never read past either end or repair the inconsistency. */
		bytes[len] = 0xa5;
		assert(!uf_rx2_clean(&b));
		for (size_t i = 0; i < len; i++) {
			u8 value = 1U << (i % 8);

			bytes[i] = value;
			assert(uf_rx2_clean(&b) == -EBUSY && bytes[i] == value);
			bytes[i] = 0;
			changes++;
		}
		assert(bytes[len] == 0xa5);
		bytes[len] = 0;
	}
	assert(changes == 512);
	reads = 0;
	for (unsigned int i = 0; i < 13; i++) {
		struct uf_rx2 altered = b;
		struct uf_gmac_omcc_rx copy = *r;

		switch (i) {
		case 0: r->owner = c; break;
		case 1: r->epoch = 1ULL << 32; break;
		case 2: r->head = 1; break;
		case 3: r->held_revision = 1; break;
		case 4: r->gem = 1; break;
		case 5: altered.storage.ring = &copy; break;
		case 6: altered.storage.desc++; break;
		case 7: altered.storage.data++; break;
		case 8: altered.storage.buffers += 4; break;
		case 9: altered.storage.layout.base += 4; break;
		case 10: altered.storage.layout.count *= 2; break;
		case 11: altered.storage.layout.stride += 4; break;
		case 12: altered.storage.layout.shift++; break;
		}
		assert(uf_rx2_clean(&altered) == (i < 5 ? -EBUSY : -ESTALE));
		assert(!reads && !writes);
		*r = copy;
	}
	assert(!uf_rx2_clean(&b));
	printf("RX2 handoff: %u residual bytes, 5 occupied fields and 8 stale bindings rejected.\n",
	       changes);
}

static struct uf_rx_layout regs;
static unsigned int fences, publications, confirmations, omit;
static unsigned int inject_at, flip_field, flip_bit;
static bool change_on_fence, change_on_read;
static int stop_error, publish_error, read_error;
static struct uf_rx_state observed = { 0, 1, 1 };
static unsigned int samples;
static int sample_error;

static int observe(struct uf_controller *c, struct uf_rx_state *out)
{
	assert(c->omcc.poller->lock);
	samples++;
	/* Values 0 and 1 are valid. Report 2 verbatim and omit 3. */
	if (observed.gate_open != 3)
		out->gate_open = observed.gate_open;
	if (observed.irq_masked != 3)
		out->irq_masked = observed.irq_masked;
	if (observed.idle != 3)
		out->idle = observed.idle;
	if (prepare_at && phase_checks == prepare_at) {
		if (issue == 13)
			out->gate_open = 1;
		if (issue == 14)
			out->irq_masked = 0;
		if (issue == 15)
			out->idle = 0;
	}
	return sample_error;
}

static void check_observations(struct uf_controller *c)
{
	unsigned int n = 0;

	c->omcc.poller->lock = true;
	for (unsigned int phase = UF_RX_CLOSED; phase <= UF_RX_STOPPING; phase++)
		for (u32 bits = 0; bits < 128; bits++) {
			u32 gate = bits & 3, mask = (bits >> 2) & 3, idle = (bits >> 4) & 3;
			bool masked = bits & 64;
			bool valid = gate <= 1 && idle <= 1 && mask == masked;

			if (phase == UF_RX_CLOSED)
				valid = valid && !gate && idle;
			else if (phase == UF_RX_OPEN)
				valid = valid && gate;
			observed = (struct uf_rx_state){ gate, mask, idle };
			assert((uf_rx_observe_locked(c, phase, masked) == 0) == valid);
			n++;
		}
	c->omcc.poller->lock = false;
	assert(n == 384 && samples == n);
	observed = (struct uf_rx_state){ 0, 1, 1 };
}

static int fenced(struct uf_controller *c)
{
	assert(!c->omcc.poller->owner && !c->omcc.poller->lock);
	fences++;
	if (change_on_fence)
		c->omcc.rx->buffers += 4;
	return stop_error;
}

static int publish(struct uf_controller *c, const struct uf_rx_layout *layout)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;

	assert(fences && r->owner == c && r->epoch == c->gtc.epoch);
	assert(writes == r->count + 1 && !uf_gmac_omcc_rx_pristine(r));
	assert(layout->base == r->base && layout->count == r->count);
	assert(layout->stride == r->stride && layout->shift == r->shift);
	regs = *layout;
	publications++;
	return publish_error;
}

static int readback(struct uf_controller *c, struct uf_rx_layout *out)
{
	u32 *fields[] = { &out->base, &out->count, &out->stride, &out->shift };

	assert(c->omcc.rx->owner == c && publications);
	confirmations++;
	if (inject_at && confirmations != inject_at) {
		*out = regs;
		return 0;
	}
	if (omit != 1)
		out->base = regs.base;
	if (omit != 2)
		out->count = regs.count;
	if (omit != 3)
		out->stride = regs.stride;
	if (omit != 4)
		out->shift = regs.shift;
	if (flip_field)
		*fields[flip_field - 1] ^= BIT(flip_bit);
	if (change_on_read)
		c->omcc.rx->base += 4;
	return read_error;
}

static void check_layout(struct uf_controller *c)
{
	for (unsigned int pass = 1; pass <= 2; pass++) {
		for (omit = 1; omit <= 4; omit++) {
			inject_at = confirmations + pass;
			assert(uf_omcc_confirm_rx(c) == -EIO && confirmations == inject_at);
		}
		omit = 0;
		for (flip_field = 1; flip_field <= 4; flip_field++) {
			for (flip_bit = 0; flip_bit < 32; flip_bit++) {
				inject_at = confirmations + pass;
				assert(uf_omcc_confirm_rx(c) == -EIO && confirmations == inject_at);
			}
		}
		flip_field = 0;
		for (unsigned int i = 0; i < 2; i++) {
			inject_at = confirmations + pass;
			read_error = i ? 1 : -ETIMEDOUT;
			assert(uf_omcc_confirm_rx(c) == (i ? -EIO : -ETIMEDOUT));
			assert(confirmations == inject_at);
		}
		read_error = 0;
		inject_at = confirmations + pass;
		change_on_read = true;
		assert(uf_omcc_confirm_rx(c) == -ESTALE && confirmations == inject_at);
		change_on_read = false;
		c->omcc.rx->base -= 4;
	}
	inject_at = 0;
	unsigned int before = confirmations;
	assert(!uf_omcc_confirm_rx(c) && confirmations == before + 2);
}

static void check_storage(struct uf_controller *c, bool owned)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx, saved = *r, other = *r;
	unsigned int before = fences, checks = confirmations, arms = writes;

	/* Every replacement still passes the standalone dimensions test. */
	for (unsigned int i = 0; i < 8; i++) {
		switch (i) {
		case 0: c->omcc.rx = &other; break;
		case 1: r->desc++; break;
		case 2: r->data += 4; break;
		case 3: r->base += 4; break;
		case 4: r->buffers -= 4; break;
		case 5: r->count /= 2; break;
		case 6: r->stride -= 4; break;
		case 7: r->shift++; break;
		}
		assert(uf_gmac_omcc_rx_valid(c->omcc.rx) && !uf_omcc_rx_bound(c));
		assert(uf_omcc_arm_rx(c) == -ENOLINK && uf_omcc_confirm_rx(c) == -ESTALE);
		assert(uf_omcc_retire_rx(c) == -ESTALE && fences == before);
		assert(confirmations == checks && writes == arms);
		c->omcc.rx = r;
		*r = saved;
	}
	/* A sleeping fence may return success after a mapping change. */
	change_on_fence = true;
	assert((owned ? uf_omcc_retire_rx(c) : uf_omcc_arm_rx(c)) == -ESTALE);
	change_on_fence = false;
	assert(r->owner == saved.owner && r->epoch == saved.epoch && writes == arms);
	assert(fences == before + 1 && confirmations == checks);
	*r = saved;
	assert(uf_omcc_rx_bound(c));
}

static void retained(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_gmac_rx_desc saved[UF_OMCC_DEPTH];
	u8 data[UF_OMCC_DEPTH * 48];
	unsigned int before = fences;

	assert(r->count == UF_OMCC_DEPTH && r->stride == 48);
	r->head = 3;
	r->held_revision = 9;
	desc[3].opts1 = BIT(28) | BIT(29) | 48;
	memset(r->data, 0xa5, sizeof(data));
	memcpy(data, r->data, sizeof(data));
	memcpy(saved, desc, sizeof(saved));
	for (int i = 0; i < 3; i++) {
		struct uf_controller other = {};
		int expected = i == 0 ? -ESTALE : i == 1 ? -EBUSY : -ETIMEDOUT;

		r->owner = i ? c : &other;
		c->omcc.poller->owner = i == 1 ? c : NULL;
		stop_error = -ETIMEDOUT;
		assert(uf_omcc_retire_rx(c) == expected);
		assert(r->owner == (i ? c : &other) && r->epoch == c->gtc.epoch);
		assert(r->gem == c->omcc.service.gem && r->head == 3 && r->held_revision == 9);
		assert(!memcmp(data, r->data, sizeof(data)) && !memcmp(saved, desc, sizeof(saved)));
		assert(uf_omcc_arm_rx(c) == -EBUSY && fences == before + (i == 2));
		r->owner = c;
	}
	stop_error = 0;
	/* A positive fence result alone cannot authorize reuse. */
	for (unsigned int i = 0; i < 8; i++) {
		observed = (struct uf_rx_state){
			.gate_open = i == 0 ? 1 : i == 3 ? 3 : 0,
			.irq_masked = i == 1 ? 0 : i == 4 ? 3 : 1,
			.idle = i == 2 ? 0 : i == 5 ? 3 : 1,
		};
		sample_error = i == 6 ? -ENXIO : i == 7;
		assert(uf_omcc_retire_rx(c) < 0 && fences == before + 2 + i);
		assert(!c->omcc.poller->lock && r->owner == c && r->epoch == c->gtc.epoch);
		assert(r->gem == c->omcc.service.gem && r->head == 3 && r->held_revision == 9);
		assert(!memcmp(data, r->data, sizeof(data)) && !memcmp(saved, desc, sizeof(saved)));
	}
	sample_error = 0;
	assert(!uf_omcc_retire_rx(c) && fences == before + 10);
	assert(!r->owner && !r->epoch && !r->gem && !r->head && !r->held_revision);
	memset(data, 0, sizeof(data));
	memset(saved, 0, sizeof(saved));
	assert(!memcmp(data, r->data, sizeof(data)) && !memcmp(saved, desc, sizeof(saved)));
	assert(!uf_omcc_retire_rx(c) && fences == before + 10);
}

static void preparation_faults(struct uf_controller *c)
{
	struct uf_gmac_omcc_rx *r = c->omcc.rx;
	struct uf_omcc_poller other = {};
	unsigned int count = 0;

	for (unsigned int i = 0; i < 6; i++) {
		unsigned int published = publications;

		writes = 0;
		switch (i) {
		case 0: c->omcc.ops.tx_dev = NULL; break;
		case 1: c->net.conduit = NULL; break;
		case 2: port.rx = NULL; break;
		case 3: c->omcc.poller = &other; break;
		case 4: port.poller.interrupt = true; break;
		case 5: port.poller.armed = true; break;
		}
		assert(uf_omcc_arm_rx(c) == (i < 4 ? -ENODEV : -EBUSY));
		assert(!r->owner && !writes && published == publications);
		c->net.conduit = c->omcc.ops.tx_dev = &device;
		port.rx = r;
		c->omcc.poller = &port.poller;
		port.poller.interrupt = port.poller.armed = false;
		count++;
	}
	for (unsigned int step = 1; step <= 3; step++) {
		for (issue = 1; issue <= 15; issue++) {
			unsigned int published = publications, checked = confirmations;
			int expected = issue == 1 ? -ENETDOWN : issue == 2 ? -ENXIO :
				       issue == 3 || issue == 13 || issue == 15 ? -EBUSY :
				       issue == 4 || issue == 14 ? -EIO : -ESTALE;

			if (step == 1 && issue == 12)
				continue;
			prepare_at = step;
			writes = phase_checks = 0;
			r->data[0] = 0xa5;
			assert(uf_omcc_arm_rx(c) == expected);
			assert(phase_checks == step && !port.poller.lock);
			assert(publications == published + (step == 3));
			assert(confirmations == checked + (step == 3 ? 2 : 0));
			assert(r->data[0] == 0xa5 && writes == (step == 1 ? 0 : r->count + 1));
			assert(r->owner == (step == 1 ? NULL : c));
			prepare_at = 0;
			c->io.running = true;
			c->omcc.active = c->queues.accepting = false;
			c->omcc.service.epoch = c->gtc.epoch;
			r->head = r->held_revision = 0;
			port.rx = r;
			if (step != 1) {
				assert(uf_omcc_arm_rx(c) == -EBUSY);
				stop_error = -ETIMEDOUT;
				assert(uf_omcc_retire_rx(c) == -ETIMEDOUT && r->owner == c);
				assert(r->data[0] == 0xa5 && (desc[0].opts1 & BIT(31)));
				stop_error = 0;
				assert(!uf_omcc_retire_rx(c) && !r->owner && !r->data[0]);
			}
			count++;
		}
	}
	assert(count == 50);
	printf("OMCC preparation: %u refusals, no early publication or release\n", count);
}

int main(void)
{
	struct uf_gmac_omcc_rx r = {
		.desc = desc, .data = payload, .buffers = 0x20000,
		.stride = 48, .count = UF_OMCC_DEPTH,
	};
	struct uf_controller c = {
		.io.running = true, .gtc.epoch = 0x100000003ULL,
		.net.conduit = &device,
		.omcc = { .rx = &r, .poller = &port.poller,
			  .service = { .epoch = 0x100000003ULL, .gem = 42 },
			  .ops = { fenced, publish, readback, observe, pending, &device } },
	};
	unsigned int transitions = 0;

	port.ndev = &device;
	port.rx = &r;
	c.omcc.storage = uf_rx_storage_of(&r);
	check_handoff(&c);
	check_observations(&c);
	port.poller.enabled = true;
	assert(uf_omcc_arm_rx(&c) == -EBUSY && !fences && !r.owner && !writes);
	port.poller.enabled = false;
	observed.idle = 0;
	assert(uf_omcc_arm_rx(&c) == -EBUSY && !r.owner && !publications && !writes);
	observed.idle = 1;
	stop_error = -ETIMEDOUT;
	assert(uf_omcc_arm_rx(&c) == -ETIMEDOUT && !r.owner && !publications && !writes);
	stop_error = 0;
	publish_error = -EIO;
	assert(uf_omcc_arm_rx(&c) == -EIO && publications == 1 && !confirmations);
	retained(&c);
	publish_error = 0;
	read_error = -ENXIO;
	writes = 0;
	assert(uf_omcc_arm_rx(&c) == -ENXIO && publications == 2 && confirmations == 1);
	retained(&c);
	read_error = 0;
	writes = 0;
	assert(!uf_omcc_arm_rx(&c));
	/* Include zero base and zero shift, both valid in this model. */
	check_layout(&c);
	r.epoch ^= 1ULL << 32;
	assert(uf_omcc_confirm_rx(&c) == -ESTALE);
	r.epoch = c.gtc.epoch;
	r.gem++;
	assert(uf_omcc_confirm_rx(&c) == -ESTALE);
	r.gem--;
	assert(!uf_omcc_confirm_rx(&c));
	retained(&c);

	preparation_faults(&c);
	r.stride = 2048;
	r.shift = 2;
	for (r.count = UF_OMCC_DEPTH; r.count <= UF_OMCC_MAX_RX; r.count *= 2) {
		/* Last buffer ends exactly at the 32-bit address limit. */
		r.buffers = UINT32_MAX - r.count * r.stride + 1;
		assert(uf_gmac_omcc_rx_valid(&r));
		c.omcc.storage = uf_rx_storage_of(&r);
		writes = 0;
		if (r.count == 16)
			check_storage(&c, false);
		assert(!uf_omcc_arm_rx(&c));
		if (r.count == 16)
			check_storage(&c, true);
		for (u32 i = 0; i < r.count; i++) {
			reads = 0;
			late_at = i + 1;
			assert(uf_gmac_omcc_rx_pristine(&r) == -EIO && reads == late_at);
			late_at = 0;
			desc[i].opts1 |= BIT(31);
			transitions++;
		}
		assert(!uf_gmac_omcc_rx_pristine(&r));
		assert(!uf_omcc_retire_rx(&c));
		r.buffers += 4;
		assert(uf_omcc_arm_rx(&c) == -ENOLINK && !r.owner);
	}
	printf("OMCC RX: 384 observations, 2 x 128 layout bits, 8 omissions, 18 storage changes, "
	       "33 protected retirements, %u late completions.\n",
	       transitions);
	return 0;
}
