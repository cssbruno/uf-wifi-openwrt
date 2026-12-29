// SPDX-License-Identifier: GPL-2.0-only
/* Run the production queue check and service release with observable,
 * memory-only callbacks. No hardware, firmware or kernel interfaces. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include "rtl9607c_data.h"
#include "rtl9607c_channel.h"

typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
struct uf_activation;
struct uf_channel;
struct uf_grant_window;
struct uf_onu_serial;
#include "release_types.h"

#define ASSERT_RTNL() ((void)0)
struct uf_onu {
	void *ctx;
	struct uf_pon_provider *provider;
	struct uf_pon_service service;
	struct uf_table_lease lease;
	unsigned int retired_generation;
	unsigned int olt_config_generation;
	void *port;
};

enum fault {
	NONE, STOP_ERROR, MISSING, IO_ERROR, POSITIVE, SHORT_READ, OLD_EPOCH,
	OLD_REVISION, OLD_GRANT, OPEN_RX, OPEN_TX, BUSY_RX, BUSY_TX, SKIP_RX,
	SKIP_TX, INVALID_RX, INVALID_TX, WRONG_SLOT, WRONG_DOWNSTREAM, WRONG_TRAFFIC,
	UNBIND_ERROR, VLAN_ERROR, CAM_ERROR
};
static struct {
	enum fault fault;
	unsigned int retired, unbound, stopped, reads, vlan, cam, released;
	bool quarantine;
} trace;

static void retire(void *ctx, unsigned int generation)
{
	assert(ctx == &trace && generation == 90 && !trace.retired++);
}

static int uf_gmac_data_unbind(void *port, struct net_device *dev, unsigned int generation)
{
	assert(trace.retired == 1 && port == &trace && !dev && generation == 90 && !trace.unbound++);
	return trace.fault == UNBIND_ERROR ? -EIO : 0;
}

static int stop(void *ctx, const struct uf_pon_service *s)
{
	assert(ctx == &trace && trace.retired == 1 && s->generation == 90 && !trace.stopped++);
	return trace.fault == STOP_ERROR ? -EIO : 0;
}

static int sample(void *ctx, struct uf_queue_sample *out)
{
	assert(ctx == &trace && trace.stopped == 1 && !trace.reads++);
	out->epoch = 123;
	out->revision = 4;
	out->generation = 90;
	out->layout = (struct uf_queue_layout){ .tcont_slot = 6, .downstream = 35, .traffic = 2 };
	out->rx_enabled = 0;
	if (trace.fault != SHORT_READ)
		out->tx_enabled = 0;
	if (trace.fault != SKIP_RX)
		out->rx_idle = 1;
	if (trace.fault != SKIP_TX)
		out->tx_idle = 1;
	switch (trace.fault) {
	case IO_ERROR: return -EIO;
	case POSITIVE: return 1;
	case OLD_EPOCH: out->epoch--; break;
	case OLD_REVISION: out->revision--; break;
	case OLD_GRANT: out->generation--; break;
	case OPEN_RX: out->rx_enabled = 1; break;
	case OPEN_TX: out->tx_enabled = 1; break;
	case BUSY_RX: out->rx_idle = 0; break;
	case BUSY_TX: out->tx_idle = 0; break;
	case INVALID_RX: out->rx_idle = 2; break;
	case INVALID_TX: out->tx_idle = 2; break;
	case WRONG_SLOT: out->layout.tcont_slot++; break;
	case WRONG_DOWNSTREAM: out->layout.downstream++; break;
	case WRONG_TRAFFIC: out->layout.traffic++; break;
	default: break;
	}
	return 0;
}

static int uf_vlan_remove(struct uf_vlan_bank *b, const struct uf_pon_service *s)
{
	assert(trace.reads == 1 && b->generation == s->generation && !trace.vlan++);
	return trace.fault == VLAN_ERROR ? -EIO : 0;
}

static int uf_tables_remove(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	assert(trace.vlan == 1 && l->tcont_slot == s->queues.tcont_slot && !trace.cam++);
	return trace.fault == CAM_ERROR ? -EIO : 0;
}

static void release(void *ctx, const struct uf_pon_service *s, bool quarantine)
{
	assert(ctx == &trace && s->generation == 90 && trace.stopped == 1 && !trace.released++);
	trace.quarantine = quarantine;
}

static unsigned int rx_attr = 2, tx_gem;

static int uf_gmac_data_verify(void *port, struct net_device *dev, const struct uf_pon_service *s)
{
	assert(port == &trace && !dev && s->generation == 90);
	return 0;
}

static int uf_tables_data(const struct uf_table_lease *l, const struct uf_pon_service *s)
{
	return rx_attr == l->traffic && tx_gem == s->gem ? 0 : -ESTALE;
}

static int uf_vlan_verify(struct uf_vlan_bank *b, const struct uf_pon_service *s)
{
	return b->generation == s->generation ? 0 : -ESTALE;
}

#include "release_code.h"

/* Exhaust the four observations independently: 0, 1, an invalid value
 * or a successful read that leaves the field untouched. */
static bool current(void *ctx, unsigned int generation)
{
	assert(ctx && generation == 90);
	return true;
}

static int read_states(void *ctx, struct uf_queue_sample *out)
{
	u32 *states[] = { &out->rx_enabled, &out->tx_enabled, &out->rx_idle, &out->tx_idle };
	unsigned int mask = *(unsigned int *)ctx;

	out->epoch = 123;
	out->revision = 4;
	out->generation = 90;
	out->layout = (struct uf_queue_layout){ .tcont_slot = 6, .traffic = rx_attr };
	for (unsigned int i = 0; i < 4; i++, mask >>= 2)
		if ((mask & 3) != 3)
			*states[i] = mask & 3;
	return 0;
}

static void check_states(bool emit)
{
	unsigned int mask, accepted = 0;
	struct uf_pon_provider provider = { .live = current, .read_queues = read_states };
	struct uf_onu onu = {
		.ctx = &mask, .provider = &provider,
		.service = { .epoch = 123, .revision = 4, .generation = 90,
			.queues = { .tcont_slot = 6, .traffic = 2 } },
	};

	for (mask = 0; mask < 256; mask++) {
		/* Gate bits are in the low nibble. Both engines must be
		 * idle (0x50) when closed. All four binary states work live. */
		bool gated = mask == 0x50;
		bool live = (mask & 0xaf) == 0x05;
		int before = uf_service_queues(&onu, UF_QUEUE_GATED);
		int active = uf_service_queues(&onu, UF_QUEUE_LIVE);
		int after = uf_service_queues(&onu, UF_QUEUE_STOPPED);

		assert((before == 0) == gated);
		assert((active == 0) == live);
		assert((after == 0) == gated);
		if (emit)
			printf("%u %d %d %d\n", mask, before, active, after);
		accepted += 2 * gated + live;
	}
	assert(accepted == 6);
	if (!emit)
		puts("Queue states: 768 checks, one gated, four live and one stopped combination accepted");
}

static int missing_sample(void *ctx, struct uf_encryption_sample *v)
{
	assert(ctx && v);
	return -ENODATA;
}

static void check_olt_config(unsigned int active)
{
	struct uf_channel ch = {
		.automatic = 1, .operational = 1, .epoch = 123, .revision = 4,
		.assignments = { .configured = 1, .omcc = 427 },
		.path = { .created = 1, .gem = 1724 },
	};
	unsigned int mask = 5; /* both gates open */
	struct uf_pon_provider provider = {
		.live = current, .read_queues = read_states, .channel = &ch,
		.allow_olt_config = true, .bank = { .generation = 90 },
	};
	struct uf_onu onu = {
		.ctx = &mask, .provider = &provider, .port = &trace,
		.service = { .epoch = 123, .revision = 4, .generation = 90, .gem = 1724,
			.queues = { .tcont_slot = 6, .traffic = 2 } },
	};

	tx_gem = onu.service.gem;
	if (active)
		onu.service.queues.traffic |= UF_TRAFFIC_DECRYPT;
	rx_attr = onu.lease.traffic = onu.service.queues.traffic;
	uf_port_state(&ch.oam.ports, 427, active);
	assert(!uf_service_tables(&onu) && !onu.olt_config_generation);
	uf_port_state(&ch.oam.ports, tx_gem, !active);
	assert(!uf_service_tables(&onu) && !onu.olt_config_generation);
	uf_port_state(&ch.oam.ports, tx_gem, active);
	assert(!uf_service_tables(&onu) && onu.olt_config_generation == 90);
	assert(onu.service.encryption == UF_ENCRYPTION_UNKNOWN);
	rx_attr ^= UF_TRAFFIC_DECRYPT;
	assert(uf_service_tables(&onu) == -ESTALE && !onu.olt_config_generation);
	rx_attr ^= UF_TRAFFIC_DECRYPT;
	tx_gem++;
	assert(uf_service_tables(&onu) == -ESTALE && !onu.olt_config_generation);
	tx_gem--;
	ch.revision++;
	assert(!uf_service_tables(&onu) && !onu.olt_config_generation);
	ch.revision--;
	provider.allow_olt_config = false;
	assert(!uf_service_tables(&onu) && !onu.olt_config_generation);
	provider.allow_olt_config = true;
	provider.read_encryption = missing_sample;
	assert(uf_service_tables(&onu) == -ENODATA && !onu.olt_config_generation);
}

static void run(enum fault fault, enum uf_table_state state)
{
	struct uf_pon_provider provider = {
		.retire = retire, .quiesce = stop, .read_queues = fault == MISSING ? NULL : sample,
		.release = release, .bank = { .generation = state == UF_TABLES_OWNED ? 90 : 0 },
	};
	struct uf_onu onu = {
		.ctx = &trace, .provider = &provider, .lease = { .tcont_slot = 6 },
		.port = state == UF_TABLES_OWNED ? &trace : NULL,
		.service = { .epoch = 123, .revision = 4, .generation = 90,
			.queues = { .tcont_slot = 6, .downstream = 35, .traffic = 2 } },
	};
	bool unsafe = fault >= STOP_ERROR && fault <= WRONG_TRAFFIC;
	bool installed = state == UF_TABLES_OWNED;

	memset(&trace, 0, sizeof(trace));
	trace.fault = fault;
	onu.olt_config_generation = 90;
	uf_onu_release(&onu, state);
	assert(!onu.olt_config_generation);
	assert(trace.released == 1 && trace.unbound == installed);
	assert(trace.reads == (fault != STOP_ERROR && fault != MISSING));
	assert(trace.vlan == (installed && !unsafe && fault != UNBIND_ERROR));
	assert(trace.cam == (installed && (fault == NONE || fault == CAM_ERROR)));
	assert(provider.bank.blocked == (fault != NONE || state == UF_TABLES_UNCERTAIN));
	assert(trace.quarantine == (fault != NONE || state == UF_TABLES_UNCERTAIN));
	assert(onu.retired_generation == 90 && !onu.port && !onu.lease.tcont_slot);
}

int main(int argc, char **argv)
{
	if (argc == 2 && !strcmp(argv[1], "--states")) {
		check_states(true);
		return 0;
	}
	check_states(false);
	check_olt_config(0);
	check_olt_config(1);
	for (enum fault fault = NONE; fault <= CAM_ERROR; fault++)
		run(fault, UF_TABLES_OWNED);
	run(NONE, UF_TABLES_UNTOUCHED);
	run(OPEN_TX, UF_TABLES_UNTOUCHED);
	run(NONE, UF_TABLES_UNCERTAIN);
	printf("Service teardown: %d cases, no VLAN or CAM removal without confirmed queue shutdown\n", CAM_ERROR + 4);
	return 0;
}
