// SPDX-License-Identifier: GPL-2.0-only
#undef NDEBUG
#include <assert.h>
#include <stdio.h>
#include "rtl9607c_channel.h"
#include "rtl9607c_offers.h"

struct bench {
	struct uf_channel ch;
	struct uf_activation a;
	struct uf_grant_window window;
	const unsigned int *message;
	unsigned int reads, fail, change, mask, reg, seen, second;
	unsigned int rx, tx, reject, clock_reads, automatic;
	unsigned int low, prepared, fail_low, fail_prepare;
	unsigned int acks, maps, fail_configure, expected_gem;
	unsigned int loads, batches, reg_fault;
	unsigned int pulse, flap, asked, crowded;
	unsigned long long end;
};

static int read_word(void *ctx, unsigned int reg, unsigned int *v)
{
	static const unsigned int setup[] = { 0xff01, 0x2008, 0x08aa, 0xb6ab, 0x3120, 7 };
	struct bench *b = ctx;

	if (++b->reads == b->fail)
		return -EIO;
	switch (reg) {
	case UF_MODEL: *v = UF_9607C_A; break;
	case UF_VERSION: *v = UF_GTC_V1; break;
	case UF_SDS0: *v = UF_MODE_GPON; break;
	case UF_RESET: *v = UF_RST_DONE; break;
	case UF_STATE: *v = (b->a.id << 8) | b->a.phase; break;
	case UF_UPSTREAM_ID: *v = b->a.id << 8; break;
	case UF_DIG02: case UF_DIG03: case UF_LOS: *v = 0; break;
	case UF_DS_CONFIG: *v = b->automatic ? 0x600 : 0x200; break;
	case UF_DS_PLOAM: *v = b->automatic ? 0x700 : 0x400; break;
	case UF_US_PLOAM: *v = b->automatic ? 3 : 2; break;
	case UF_RX_DATA(6): assert(b->automatic); *v = 0; break;
	case UF_US_STATUS: *v = 0xa0; break;
	case UF_SUPERFRAME: *v = 3; break;
	case UF_US_PROC: case UF_DIG1D:
	case UF_US_CONFIG: case UF_DIG00: case UF_DIG18: case UF_FORCE_BEN:
	case UF_DS_STATUS: case UF_RX_HEAD: *v = 0; break;
	default:
		assert(reg >= UF_RX_DATA(0) && reg <= UF_RX_DATA(5) && !(reg % 4));
		*v = (b->message ? b->message : setup)[(reg - UF_RX_DATA(0)) / 4];
	}
	if (b->change == b->reads)
		*v = ~0U;
	if (reg == b->reg) {
		b->seen++;
		if (b->pulse ? b->seen == b->pulse : b->flap ? b->seen % 2 : b->seen > b->second)
			*v ^= b->mask;
	}
	return 0;
}

static unsigned long long now(void *ctx)
{
	struct bench *b = ctx;

	return b->clock_reads++ ? b->end : 1000;
}

static int dequeue(void *ctx, unsigned long long epoch, unsigned int level)
{
	struct bench *b = ctx;

	assert(epoch == 11 && level == b->low);
	b->low = !level;
	if (!level)
		return b->fail_low ? -EIO : 0;
	b->rx++;
	return b->reject ? -EIO : 0;
}

static int prepare(void *ctx, unsigned long long epoch, const struct uf_auto_sn *sn)
{
	static const unsigned int expected[] = { 0xff01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 6 };
	struct bench *b = ctx;

	assert(epoch == 11 && !b->low && b->rx && !b->prepared);
	assert(b->ch.expires);
	assert(!memcmp(expected, sn->payload.data, sizeof(expected)));
	b->prepared++;
	return b->fail_prepare ? -EIO : 0;
}

static int submit(void *ctx, const struct uf_grant_window *w,
		  const struct uf_ploam_words *msg, unsigned int start, unsigned int delay)
{
	static const unsigned int expected[] = { 0xff01, 0x4c61, 0x6253, 0x01ab, 0x00ff, 0x0e96 };
	struct bench *b = ctx;

	assert(w->frame == 3 && w->epoch == 11 && w->ticket == 2);
	assert(start == 32 && delay == 240 && !memcmp(expected, msg->data, sizeof(expected)));
	assert(b->ch.last_ticket == 2 && !b->a.requested && b->prepared == 1);
	b->tx++;
	return b->reject ? -EIO : 0;
}

static void init(struct bench *b, int serial)
{
	static const struct uf_onu_serial sn = { { 'L','a','b','S',1,0xab,0,255 }, 1 };

	memset(b, 0, sizeof(*b));
	b->ch = (struct uf_channel){ .ctx = b, .read = read_word, .now = now,
		.dequeue = dequeue, .prepare = prepare, .submit = submit };
	b->window = (struct uf_grant_window){ 11, 2, 900, 2000, 3,
		{ 15,0xe4,0,0,32,0,44,0x7b } };
	b->end = 1999;
	b->a.phase = UF_STANDBY;
	b->a.id = UF_UNASSIGNED;
	assert(!uf_channel_begin(&b->ch, &b->a, &sn, 11));
	assert(uf_channel_begin(&b->ch, &b->a, &sn, 11) == -ESTALE);
	b->reads = 0;
	if (serial) {
		assert(!uf_channel_rx(&b->ch, &b->a));
		assert(b->rx == 1 && b->a.phase == UF_SERIAL);
		b->rx = b->reads = b->clock_reads = 0;
	}
}

static int attempt(struct bench *b, int tx)
{
	return tx ? uf_channel_grant(&b->ch, &b->a, &b->window, 233) :
		    uf_channel_rx(&b->ch, &b->a);
}

static void refuse(struct bench *b, int tx)
{
	struct uf_activation original;

	memcpy(&original, &b->a, sizeof(original));
	assert(attempt(b, tx) < 0);
	assert(!b->tx && !b->rx && !b->low && !b->ch.last_ticket);
	assert(!memcmp(&b->a, &original, sizeof(original)));
}

static void test_reads(int tx)
{
	struct bench b;
	unsigned int i, n;

	init(&b, tx);
	assert(!attempt(&b, tx));
	n = b.reads;
	for (i = 1; i <= n; i++) {
		init(&b, tx);
		b.fail = i;
		refuse(&b, tx);
		init(&b, tx);
		b.change = i;
		refuse(&b, tx);
	}
	init(&b, tx);
	b.reject = 1;
	assert(attempt(&b, tx) == -EIO && b.ch.fault && !b.a.requested);
	assert(attempt(&b, tx) == -ENOLINK && b.tx + b.rx == 1);
	assert(b.a.phase == (tx ? UF_SERIAL : UF_STANDBY));
	printf("%s tested %u register reads and uncertain completion\n", tx ? "TX" : "RX", n);
}

static void test_auto_filters(void)
{
	static const unsigned int veto[][2] = {
		{ UF_DS_CONFIG, 0x200 }, { UF_DS_CONFIG, 0x400 },
		{ UF_DS_PLOAM, 0x100 }, { UF_DS_PLOAM, 0x200 }, { UF_DS_PLOAM, 0x400 },
		{ UF_US_PLOAM, 1 }, { UF_US_PLOAM, 2 }, { UF_US_PLOAM, 16 },
		{ UF_DIG00, 4 }, { UF_FORCE_BEN, 1 }, { UF_DIG18, 8 },
		{ UF_DS_STATUS, 1 }, { UF_US_PROC, 2 }
	};
	struct uf_channel_sample s;
	struct bench b;
	unsigned int i, j;

	init(&b, 0);
	b.ch.automatic = b.automatic = 1;
	assert(!uf_channel_sample(&b, read_word, &s) && s.auto_ready && !s.tx_ready);
	assert(attempt(&b, 1) == -ENOLINK && !b.tx && !b.ch.last_ticket);
	b.ch.submit = NULL;
	assert(!attempt(&b, 0) && b.prepared == 1 && b.rx == 1);
	for (i = 0; i < sizeof(veto)/sizeof(veto[0]); i++) {
		/* Stable fault, mid-sample change, or loss after reading the FIFO. */
		for (j = 0; j <= 2; j++) {
			init(&b, 0);
			b.ch.automatic = b.automatic = 1;
			b.ch.submit = NULL;
			b.reg = veto[i][0];
			b.mask = veto[i][1];
			b.second = j;
			refuse(&b, 0);
			assert(!b.prepared);
		}
	}
	puts("Automatic MAC filters rejected 39 unsafe receive conditions");
}

static void test_start_check(void)
{
	static const struct uf_onu_serial sn = { { 'L','a','b','S',1,0xab,0,255 }, 1 };
	static const struct {
		unsigned int reg, mask;
		const char *step;
	} faults[] = {
		{ UF_SDS0, 1, "mode" }, { UF_RESET, UF_SOFT_RST, "reset" },
		{ UF_RESET, UF_RST_DONE, "reset" }, { UF_DIG00, 1, "clock" },
		{ UF_DIG00, UF_CLOCK_FORCED, "controls" }, { UF_FORCE_BEN, 1, "controls" },
		{ UF_DIG18, UF_OPT_FORCED, "controls" }, { UF_DIG1D, 0x2000, "controls" },
		{ UF_DS_STATUS, 0xb, "controls" }, { UF_DS_CONFIG, 0xef1, "controls" },
		{ UF_DS_PLOAM, 0x700, "controls" }, { UF_US_CONFIG, 0xca01, "controls" },
		{ UF_US_PLOAM, 0x13, "controls" }, { UF_US_PROC, 2, "controls" },
		{ UF_STATE, 0x100, "controls" }, { UF_STATE, 3, "controls" }
	};
	struct bench b;
	struct uf_start_check *s = &b.ch.startup;
	struct uf_channel_sample snapshot;
	unsigned int i, reads;

	init(&b, 0);
	b.ch.automatic = b.automatic = 1;
	b.ch.submit = NULL;
	for (i = 0; i < sizeof(faults)/sizeof(faults[0]); i++) {
		b.reg = faults[i].reg;
		b.mask = faults[i].mask;
		b.reads = 0;
		uf_channel_stable(&b, read_word, &snapshot);
		reads = b.reads;
		b.reads = 0;
		assert(uf_channel_begin(&b.ch, &b.a, &sn, 12) == -ENOLINK);
		assert(b.reads == reads && b.ch.epoch == 11 && !b.prepared && !b.tx && !b.rx);
		assert(s->step && !strcmp(s->step, faults[i].step));
		if (strcmp(s->step, "controls")) {
			assert(!s->state && !s->unassigned && !s->alarms);
			continue;
		}
		assert(s->state == (b.reg == UF_STATE && b.mask == 3 ? 1 : 2));
		assert(s->unassigned == !(b.reg == UF_STATE && b.mask == 0x100));
		assert(s->alarms == (b.reg == UF_DS_STATUS ? b.mask : 0));
		assert(s->clock == (b.reg == UF_DIG00 ? b.mask : 0));
		assert(s->burst == (b.reg == UF_FORCE_BEN));
		assert(s->optical == (b.reg == UF_DIG18 ? b.mask : 0));
		assert(s->iface == (b.reg == UF_DIG1D));
		assert(s->ds_config == (b.reg == UF_DS_CONFIG ? b.mask : 0));
		assert(s->ds_ploam == (b.reg == UF_DS_PLOAM ? b.mask : 0));
		assert(s->us_config == (b.reg == UF_US_CONFIG ? b.mask : 0));
		assert(s->us_ploam == (b.reg == UF_US_PLOAM ? b.mask : 0));
		assert(s->proc == (b.reg == UF_US_PROC ? b.mask : 0));
	}
	/* A changing value yields no diagnosis from the previous stable sample. */
	b.flap = 1;
	assert(uf_channel_begin(&b.ch, &b.a, &sn, 12) == -EAGAIN);
	assert(!strcmp(s->step, "sample") && !s->state && !s->unassigned);
	b.flap = 0;
	b.reg = UF_DS_STATUS;
	b.mask = UF_DS_LOM;
	assert(!uf_channel_begin(&b.ch, &b.a, &sn, 12) && !s->step);
}

static void test_controls(void)
{
	static const unsigned int veto[][2] = {
		{ UF_SDS0, 0x17 }, { UF_RESET, UF_SOFT_RST }, { UF_RESET, UF_RST_DONE },
		{ UF_DIG00, 1 }, { UF_DIG00, 0x10 }, { UF_FORCE_BEN, 1 },
		{ UF_DIG00, 4 }, { UF_DIG00, 0x40 }, { UF_DIG1D, 0x2000 },
		{ UF_DIG18, 8 }, { UF_DIG18, 16 }, { UF_DIG18, 0x40 }, { UF_DIG18, 0x80 },
		{ UF_US_STATUS, 4 }, { UF_US_PROC, 2 },
		{ UF_DIG18, 0x4000 }, { UF_DS_STATUS, 1 }, { UF_DS_STATUS, 2 },
		{ UF_STATE, 1 }, { UF_STATE, 0x100 },
		{ UF_DS_CONFIG, 0x200 }, { UF_DS_CONFIG, 0x800 }, { UF_DS_CONFIG, 0x40 },
		{ UF_DS_CONFIG, 0x10 }, { UF_DS_CONFIG, 0x20 }, { UF_US_PLOAM, 1 },
		{ UF_DS_CONFIG, 1 }, { UF_DS_PLOAM, 0x400 }, { UF_US_PLOAM, 2 },
		{ UF_US_PLOAM, 16 }, { UF_US_CONFIG, 0x8000 }, { UF_US_CONFIG, 0x4000 },
		{ UF_US_CONFIG, 0x800 }, { UF_US_CONFIG, 0x200 }, { UF_US_CONFIG, 1 },
		{ UF_SUPERFRAME, 1 }
	};
	struct bench b;
	unsigned int i, j;

	for (i = 0; i < sizeof(veto)/sizeof(veto[0]); i++)
		for (j = 0; j < 2; j++) {
			init(&b, 1);
			b.reg = veto[i][0];
			b.mask = veto[i][1];
			b.second = j;
			refuse(&b, 1);
		}
	init(&b, 0);
	b.reg = UF_RX_HEAD;
	b.mask = 0x20;
	refuse(&b, 0);
	init(&b, 0);
	b.reg = UF_RX_HEAD;
	b.mask = 1;
	b.second = 1;
	refuse(&b, 0);
	init(&b, 0);
	b.reg = UF_RX_DATA(2);
	b.mask = 0x10000;
	refuse(&b, 0);
	init(&b, 0);
	b.reg = UF_DS_STATUS;
	b.mask = 1;
	b.second = 2;
	refuse(&b, 0);
}

static void test_fifo(void)
{
	struct uf_channel_sample s;
	struct uf_auto_sn sn, empty = { 0 };
	struct bench b;
	unsigned int i;

	init(&b, 0);
	b.fail_low = 1;
	assert(attempt(&b, 0) == -EIO && b.low && !b.rx && !b.prepared && b.ch.fault);
	assert(attempt(&b, 0) == -ENOLINK && b.low && !b.rx);
	init(&b, 0);
	b.fail_prepare = 1;
	assert(attempt(&b, 0) == -EIO && b.rx == 1 && b.prepared == 1 && b.ch.fault);
	assert(b.a.phase == UF_STANDBY && attempt(&b, 1) == -ENOLINK && !b.tx);
	init(&b, 0);
	b.reg = UF_RX_HEAD;
	b.mask = 1;
	assert(!attempt(&b, 0) && b.rx == 1 && b.prepared == 1 && !b.low);
	for (i = 0; i <= 2; i++) {
		b.a.power = i;
		assert(!uf_rtl_auto_sn(&b.a, &sn));
		assert(sn.payload.data[0] == 0xff01 && sn.payload.data[5] == 4 + i);
	}
	b.a.requested = 1;
	assert(uf_rtl_auto_sn(&b.a, &sn) == -EPROTO && !memcmp(&sn, &empty, sizeof(sn)));
	init(&b, 1);
	b.reg = UF_US_STATUS;
	b.mask = 0x80;
	assert(!uf_channel_sample(&b, read_word, &s) && !s.normal_empty && s.urgent_empty);
	b.reg = UF_US_PROC;
	b.mask = 2;
	assert(!uf_channel_sample(&b, read_word, &s) && !s.suppression && !s.tx_ready);
	/* A lost frame counter alone is no loss of the line. */
	init(&b, 1);
	b.reg = UF_DS_STATUS;
	b.mask = UF_DS_LOM;
	assert(!uf_channel_sample(&b, read_word, &s) && s.lom && !s.alarms && s.tx_ready);
}

static void test_sequence(void)
{
	static const unsigned int assign[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const unsigned int other[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab01, 0xff00 };
	static const unsigned int ranging[] = { 0x2a04, 0, 0x123, 0x4500, 0, 0 };
	static const unsigned int stop[] = { 0x2a05, 0, 0, 0, 0, 0 };
	struct bench b;
	unsigned long long expires;

	init(&b, 0);
	assert(attempt(&b, 1) == -EAGAIN && !b.ch.fault);
	init(&b, 1);
	expires = b.ch.expires;
	b.message = assign;
	/* Unsolicited: consumed, without effect, and no reason to stop. */
	assert(attempt(&b, 0) == -EAGAIN && b.rx == 1 && b.a.phase == UF_SERIAL && !b.ch.fault);
	assert(!attempt(&b, 1));
	b.message = other;
	assert(attempt(&b, 0) == -ENOENT && b.rx == 2 && b.a.phase == UF_SERIAL);
	b.message = assign;
	assert(!attempt(&b, 0) && b.a.phase == UF_RANGING && b.ch.expires == expires);
	b.message = ranging;
	assert(attempt(&b, 0) == -EAGAIN && b.a.phase == UF_RANGING && !b.ch.operational &&
	       !b.ch.fault);
	/* The guest independently tests the actual ranging submission. */
	b.ch.granted = UF_RANGING;
	assert(!attempt(&b, 0) && b.ch.operational && !b.ch.expires);
	b.message = stop;
	assert(!attempt(&b, 0) && !b.ch.operational && b.a.phase == UF_STANDBY);
}

static void test_activation_timeout(void)
{
	static const unsigned int assign[] = { 0xff03, 0x2a4c, 0x6162, 0x5301, 0xab00, 0xff00 };
	static const unsigned int range[] = { 0x2a04, 0, 0x123, 0x4500, 0, 0 };
	const unsigned long long end = 1000 + 1000ULL * UF_TO1_US;
	struct bench b;

	init(&b, 0);
	b.end = end;
	assert(attempt(&b, 0) == -ETIMEDOUT && !b.prepared && b.rx == 1 && b.ch.fault);
	init(&b, 0);
	b.clock_reads = 1;
	b.end = ~0ULL - 1;
	assert(attempt(&b, 0) == -ETIMEDOUT && !b.prepared && b.ch.fault);
	init(&b, 0);
	b.ch.automatic = b.automatic = 1;
	b.ch.submit = NULL;
	assert(!attempt(&b, 0) && b.ch.expires == end);
	b.ch.granted = UF_SERIAL;
	b.message = assign;
	assert(!attempt(&b, 0) && b.ch.expires == end && b.a.phase == UF_RANGING);
	b.end = end - 1;
	b.ch.granted = UF_RANGING;
	b.message = range;
	assert(!attempt(&b, 0) && !b.ch.operational && b.a.phase == UF_OPERATION);
	assert(b.ch.expires == end);
	b.end = end;
	assert(attempt(&b, 0) == -ETIMEDOUT && b.ch.fault && !b.ch.operational);
	puts("TO1 covers staging, O3, O4 and the unconfirmed automatic O5 transition");
}

static int configure(void *ctx, unsigned long long epoch, const struct uf_change *c)
{
	struct bench *b = ctx;

	assert(epoch == 11 && !b->low && b->rx && c->ack.data[0] == 0x2a09);
	assert(c->ack.data[1] == ((c->type << 8) | 42));
	/* Only the Alloc-ID of another service leaves the own one running. */
	if (c->changed && !(b->ch.profile.tconts && c->type == UF_ASSIGN_ALLOC && c->enable))
		assert(!b->ch.operational);
	b->acks++;
	return b->fail_configure ? -EIO : 0;
}

static int map_path(void *ctx, unsigned long long epoch, unsigned int revision,
		    const struct uf_path *path)
{
	struct bench *b = ctx;

	assert(epoch == 11 && revision == b->ch.revision && !b->ch.operational);
	assert(!path->created || path->gem == b->expected_gem);
	b->maps++;
	return b->fail_configure ? -EIO : 0;
}

static void operational(struct bench *b)
{
	init(b, 0);
	b->ch.configure = configure;
	b->ch.map_path = map_path;
	b->expected_gem = 0x555;
	b->ch.tcont = 0x8001;
	b->ch.operational = 1;
	b->a.phase = UF_OPERATION;
	b->a.id = 42;
}

static int load_lab(void *ctx, unsigned long long epoch, unsigned int id, unsigned char out[10])
{
	struct bench *b = ctx;
	unsigned int i;

	assert(epoch == 11 && id == 42 && b->rx == 1 && !b->low);
	b->loads++;
	for (i = 0; i < 10; i++)
		out[i] = i;
	if (b->reg_fault == 1)
		return 9;
	if (b->reg_fault == 11)
		return -ENOKEY;
	if (b->reg_fault == 2)
		b->ch.epoch++;
	if (b->reg_fault == 3)
		b->fail = b->reads + 1;
	return 10;
}

static int queue_lab(void *ctx, unsigned long long epoch,
		     const struct uf_ploam_words *r, unsigned int copies)
{
	static const unsigned int expected[] = { 0x2a02, 0x0001, 0x0203, 0x0405, 0x0607, 0x0809 };
	struct bench *b = ctx;

	assert(epoch == 11 && copies == 3 && b->loads == 1);
	assert(!memcmp(r->data, expected, sizeof(expected)));
	b->batches++;
	return b->reg_fault == 4 ? -EIO : b->reg_fault == 10 ? -ENOSPC : 0;
}

static void test_registration(void)
{
	struct bench b;
	unsigned int req[] = { 0x2a09, 0, 0, 0, 0, 0 };
	unsigned int fault;

	operational(&b);
	b.message = req;
	assert(attempt(&b, 0) == -EOPNOTSUPP && b.rx == 1 && !b.ch.fault);
	for (fault = 0; fault < 10; fault++) {
		operational(&b);
		b.ch.registration = (struct uf_registration_ops){ load_lab, queue_lab };
		b.message = req;
		req[0] = fault == 5 ? 0xff09 : fault == 6 ? 0x2b09 : 0x2a09;
		b.reg_fault = fault;
		b.fail_low = fault == 7;
		b.reject = fault == 8;
		if (fault == 9)
			b.ch.operational = 0;
		if (!fault) {
			assert(!attempt(&b, 0) && b.loads == 1 && b.batches == 1);
			assert(!b.acks && !b.ch.revision && b.ch.operational);
		} else if (fault == 5 || fault == 6) {
			assert(attempt(&b, 0) == -ENOENT && !b.loads && !b.ch.fault);
		} else {
			assert(attempt(&b, 0) < 0 && b.ch.fault);
			assert(attempt(&b, 0) == -ENOLINK && b.batches == (fault == 4));
			assert(b.loads == (fault <= 4));
		}
	}
	/* No room for the three replies, or no password. The request is gone
	 * and gets no answer, but the session continues. */
	for (fault = 10; fault < 12; fault++) {
		operational(&b);
		b.ch.registration = (struct uf_registration_ops){ load_lab, queue_lab };
		b.message = req;
		req[0] = 0x2a09;
		b.reg_fault = fault;
		assert(attempt(&b, 0) == (fault == 10 ? -EAGAIN : -EOPNOTSUPP));
		assert(b.rx == 1 && !b.ch.fault && b.ch.operational && !b.ch.revision);
	}
	puts("O5 registration request, inactive and foreign IDs, provider failure and no retries passed");
}

static void test_o5_report(void)
{
	static const unsigned int request[6] = { 0x2a09 }, config[6] = { 0x2a0e, 0x0112, 0x3000 };
	static const unsigned int foreign[6] = { 0x2b05, 1 };
	unsigned int stop[6] = { 0xff05 };
	struct bench b;
	struct uf_o5_report *r = &b.ch.report;
	unsigned int i;

	for (i = 0; i < 3; i++) {
		operational(&b);
		b.ch.automatic = b.automatic = 1;
		b.ch.submit = NULL;
		b.ch.registration = (struct uf_registration_ops){ load_lab, queue_lab };
		b.message = request;
		b.reg_fault = i ? 11 : 0;
		b.reject = i == 2;
		if (b.reject) {
			assert(attempt(&b, 0) == -EIO && !r->asked && !r->answered);
			continue;
		}
		assert(attempt(&b, 0) == (i ? -EOPNOTSUPP : 0));
		assert(r->asked == 1 && r->answered == !i);
		b.message = config;
		b.end = 4000000;
		assert(!attempt(&b, 0));
		b.end += 1000000;
		assert(!attempt(&b, 0) && r->configs == 2 && r->first_config == 4000000);
		b.message = foreign;
		assert(attempt(&b, 0) == -ENOENT && !r->stopped && !r->reason);
		b.message = stop;
		stop[1] = i ? 0xabcd : 7;
		b.reg = UF_US_STATUS;
		b.mask = 0x20;
		b.end += 1200000000;
		assert(!attempt(&b, 0) && b.a.phase == UF_STANDBY);
		assert(r->broadcast && r->pending && r->stopped == b.end && r->configs == 2);
		assert(r->reason == (i ? 17U : 7U));
		b.reg = 0;
		assert(!uf_channel_begin(&b.ch, &b.a, &b.a.serial, 12));
		assert(!r->stopped && !r->asked && !r->answered && !r->configs && !r->pending && !r->reason);
	}
	puts("O5 report: only consumed messages, first port time, stop and reset passed");
}

static void test_allocations(void)
{
	struct bench b;
	struct uf_ploam_words request = { { 0x2a0a, 0, 0x01ac, 0xdefa, 0xbb00, 0 } };
	const unsigned int ack[] = { 0x2a09, 0x0a2a, 0x0aff, 0xf001, 0xacde, 0xfabb };
	struct uf_change c;
	struct uf_assignments *set = &b.ch.assignments;
	unsigned int id;

	operational(&b);
	for (id = 0; id < UF_PORT_LIMIT; id++) {
		assert(uf_allocated(set, 42, id) == (id == 42));
		request.data[1] = id << 4;
		if (id < 256) {
			/* Only the default allocation, and it never changes. */
			assert(uf_o5_decode(&b.a, set, &request, &c) == (id == 42 ? 0 : -EINVAL));
			assert(id != 42 || (c.id == 42 && c.enable && !c.changed &&
					    c.ack.data[2] == 0x0a02 && c.ack.data[3] == 0xa001));
			request.data[2] = 0xff00;
			assert(uf_o5_decode(&b.a, set, &request, &c) == (id == 42 ? 0 : -EINVAL));
			assert(id != 42 || (c.enable && !c.changed));
			request.data[2] = 0x01ac;
			continue;
		}
		assert(!uf_o5_decode(&b.a, set, &request, &c) && c.id == id && c.changed);
		uf_o5_commit(set, &c);
		assert(uf_allocated(set, 42, id));
		assert(!uf_o5_decode(&b.a, set, &request, &c) && !c.changed);
	}
	assert(!memcmp(c.ack.data, ack, sizeof(ack)));
	assert(!uf_allocated(set, 42, 4096) && !uf_allocated(set, 254, 4095));
	request.data[2] = 0xff00;
	for (id = 256; id < UF_PORT_LIMIT; id++) {
		request.data[1] = id << 4;
		assert(uf_allocated(set, 42, id));
		assert(!uf_o5_decode(&b.a, set, &request, &c) && !c.enable && c.changed);
		uf_o5_commit(set, &c);
		assert(!uf_allocated(set, 42, id));
	}
}

static int omci(struct bench *b, const unsigned char *m)
{
	return uf_channel_omci(&b->ch, &b->a, 11, b->ch.revision, 0x123, m, 40);
}

static void test_provision(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int other[] = { 0x2b0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int bad[] = { 0x2a0e, 0x0112, 0x3100, 0, 0, 0 };
	static const unsigned int replace[] = { 0x2a0e, 0x01ff, 0xf000, 0, 0, 0 };
	static const unsigned int stale[] = { 0x2a0e, 0x0012, 0x3000, 0, 0, 0 };
	static const unsigned int disable[] = { 0x2a0e, 0x00ff, 0xf000, 0, 0, 0 };
	static const unsigned int reserved[] = { 0x2a0a, 0x1000, 0x0200, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	static const unsigned int withdraw[] = { 0x2a0a, 0x1000, 0xff00, 0, 0, 0 };
	static const unsigned int stop[] = { 0x2a05, 0, 0, 0, 0, 0 };
	unsigned char set[40] = { 0, 1, 0x48, 10, 1, 6, 0x80, 1, 0x80, 0, 1, 0 };
	unsigned char create[40] = { 0, 2, 0x44, 10, 1, 12, 0, 7, 5, 0x55, 0x80, 1, 3 };
	unsigned char del[40] = { 0, 3, 0x46, 10, 1, 12, 0, 7 };
	struct bench b;
	struct uf_channel *ch = &b.ch;
	unsigned int i;

	/* An automatic session remains operational after each validated
	 * provisioning revision. A failed update cannot reopen the path.
	 */
	operational(&b);
	ch->automatic = b.automatic = 1;
	ch->submit = NULL;
	b.message = config;
	assert(!attempt(&b, 0) && ch->operational && ch->revision == 1);
	b.message = alloc;
	assert(!attempt(&b, 0) && ch->operational && ch->revision == 2);
	assert(!omci(&b, set) && ch->operational && ch->revision == 3);
	b.message = withdraw;
	b.fail_configure = 1;
	assert(attempt(&b, 0) == -EIO && ch->fault && !ch->operational);

	operational(&b);
	assert(omci(&b, set) == -ENOLINK);
	b.message = other;
	assert(attempt(&b, 0) == -ENOENT);
	b.message = bad;
	assert(attempt(&b, 0) == -EINVAL);
	b.message = reserved;
	assert(attempt(&b, 0) == -EOPNOTSUPP && !b.acks);
	b.message = config;
	assert(!attempt(&b, 0) && !attempt(&b, 0) && b.acks == 2 && ch->revision == 1);
	assert(ch->assignments.configured && ch->assignments.omcc == 0x123);
	assert(omci(&b, set) == -EACCES && !b.maps);
	b.message = alloc;
	assert(!attempt(&b, 0) && !attempt(&b, 0) && b.acks == 4 && ch->revision == 2);
	assert(uf_channel_omci(ch, &b.a, 10, 2, 0x123, set, 40) == -ESTALE);
	assert(uf_channel_omci(ch, &b.a, 11, 2, 0x124, set, 40) == -ESTALE);
	assert(uf_channel_omci(ch, &b.a, 11, 1, 0x123, set, 40) == -ESTALE);
	for (i = 0; i < 49; i++)
		if (i != 40)
			assert(uf_channel_omci(ch, &b.a, 11, 2, 0x123, set, i) == -EMSGSIZE);
	set[8] = 0xc0;
	assert(omci(&b, set) == -EOPNOTSUPP);
	set[8] = 0x80;
	assert(!omci(&b, set) && !omci(&b, set) && b.maps == 1);
	assert(!uf_path_ready(&ch->assignments, 42, &ch->path));
	create[11] = 2;
	assert(omci(&b, create) == -ENOENT);
	create[11] = 1;
	create[12] = 1;
	assert(omci(&b, create) == -EOPNOTSUPP);
	create[12] = 3;
	create[8] = 1;
	create[9] = 0x23;
	assert(omci(&b, create) == -EINVAL);
	create[8] = 5;
	create[9] = 0x55;
	assert(!omci(&b, create) && uf_path_ready(&ch->assignments, 42, &ch->path));
	assert(omci(&b, create) == -EEXIST && b.maps == 2);
	assert(!omci(&b, del) && !ch->path.created && ch->path.assigned);
	assert(omci(&b, del) == -ENOENT && !omci(&b, create));
	b.message = withdraw;
	assert(!attempt(&b, 0) && !ch->path.created && !ch->path.assigned);
	b.message = alloc;
	assert(!attempt(&b, 0) && !uf_path_ready(&ch->assignments, 42, &ch->path));
	assert(!omci(&b, create) && !omci(&b, set));
	set[10] = set[11] = 0xff;
	assert(!omci(&b, set) && !uf_path_ready(&ch->assignments, 42, &ch->path));
	b.message = replace;
	assert(!attempt(&b, 0) && ch->assignments.omcc == 4095 && !ch->path.created);
	b.message = stale;
	assert(!attempt(&b, 0) && ch->assignments.configured);
	b.message = disable;
	assert(!attempt(&b, 0) && !ch->assignments.configured);
	b.message = stop;
	assert(!attempt(&b, 0) && !ch->operational && !uf_allocated(&ch->assignments, 42, 256));
	operational(&b);
	b.message = config;
	b.fail_configure = 1;
	assert(attempt(&b, 0) == -EIO && ch->fault && !ch->assignments.configured);
	operational(&b);
	b.message = config;
	assert(!attempt(&b, 0));
	b.fail_configure = 1;
	assert(omci(&b, create) == -EIO && ch->fault && !ch->path.created);
	operational(&b);
	b.message = config;
	b.reject = 1;
	assert(attempt(&b, 0) == -EIO && ch->fault && !b.acks);
	operational(&b);
	b.message = config;
	ch->revision = ~0U;
	assert(attempt(&b, 0) == -EOVERFLOW && ch->fault && !b.acks);
}

static int room(void *ctx, unsigned long long epoch)
{
	struct bench *b = ctx;

	assert(epoch == 11 && b->rx && !b->low);
	b->asked++;
	return b->crowded == 2 ? -EIO : b->crowded ? -ENOSPC : 0;
}

/* A reply queue that is full for a moment costs one copy of the message. */
static void test_room(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int replace[] = { 0x2a0e, 0x01ff, 0xf000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	static const unsigned int withdraw[] = { 0x2a0a, 0x1000, 0xff00, 0, 0, 0 };
	const unsigned int *const steps[] = { config, alloc };
	struct bench b;
	unsigned int i, before;

	operational(&b);
	b.ch.room = room;
	for (i = 0; i < 2; i++) {
		struct uf_assignments was = b.ch.assignments;

		before = b.ch.revision;
		b.message = steps[i];
		b.crowded = 1;
		assert(attempt(&b, 0) == -EAGAIN && !b.ch.fault && b.ch.revision == before);
		assert(!memcmp(&was, &b.ch.assignments, sizeof(was)) && b.acks == 2 * i);
		b.crowded = 0;
		b.ch.operational = 1;
		assert(!attempt(&b, 0) && b.ch.revision == before + 1 && b.acks == 2 * i + 1);
		b.ch.operational = 1;
		b.crowded = 1; /* A repeated copy needs a reply as well. */
		assert(attempt(&b, 0) == -EAGAIN && !b.ch.fault && b.ch.operational);
		b.crowded = 0;
		assert(!attempt(&b, 0) && b.acks == 2 * i + 2 && b.ch.revision == before + 1);
	}
	/* A withdrawal, or another port in place of a live one, never waits. */
	b.crowded = 1;
	before = b.asked;
	b.message = withdraw;
	assert(!attempt(&b, 0) && b.asked == before && !uf_allocated(&b.ch.assignments, 42, 256));
	b.message = replace;
	assert(!attempt(&b, 0) && b.asked == before && b.ch.assignments.omcc == 4095);
	b.message = config;
	b.fail_configure = 1;
	assert(attempt(&b, 0) == -EIO && b.asked == before && b.ch.fault);
	operational(&b);
	b.ch.room = room;
	b.message = config;
	b.crowded = 2;
	assert(attempt(&b, 0) == -EIO && b.ch.fault && !b.acks);
	puts("Full reply queue: assignment, repeat, withdrawal, replacement and bus fault passed");
}

/* One harmless edge at every possible read, then an edge on every other
 * read. Neither may end the session, and only the first may delay it. */
static void test_races(void)
{
	static const unsigned int regs[][2] = { { UF_DS_STATUS, 4 }, { UF_US_STATUS, 4 }, { UF_RX_HEAD, 0x10 } };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	static const unsigned int reg[] = { 0x2a09, 0, 0, 0, 0, 0 };
	struct bench b;
	unsigned int r, n, mode, total = 0, late = 0;

	for (r = 0; r < 3; r++) {
		for (mode = 0; mode < 3; mode++) {
			for (n = 1; n < 40; n++) {
				int err;

				if (mode)
					operational(&b);
				else
					init(&b, 0);
				b.ch.registration = (struct uf_registration_ops){ load_lab, queue_lab };
				b.message = mode == 1 ? alloc : mode == 2 ? reg : NULL;
				b.reg = regs[r][0];
				b.mask = regs[r][1];
				b.pulse = n;
				err = attempt(&b, 0);
				total++;
				assert(!b.ch.fault && (err == -EAGAIN ? !b.rx : !err && b.rx == 1));
				if (err) {
					late++;
					b.reads = b.clock_reads = 0;
					assert(!attempt(&b, 0) && b.rx == 1 && !b.ch.fault);
				}
			}
		}
	}
	assert(late);
	for (r = 0; r < 2; r++) {
		init(&b, 0);
		b.reg = regs[r][0];
		b.mask = regs[r][1];
		b.flap = 1;
		assert(attempt(&b, 0) == -EAGAIN && !b.rx && !b.ch.fault);
	}
	/* A real loss is no edge. */
	init(&b, 0);
	b.reg = UF_DS_STATUS;
	b.mask = 1;
	assert(attempt(&b, 0) == -ENOLINK && b.ch.fault && !b.rx);
	printf("Harmless edges: %u positions, %u repeated reads, no session lost\n", total, late);
}

static int frame(struct bench *b, const unsigned char *m, struct uf_omci_frame *r)
{
	return uf_channel_frame(&b->ch, &b->a, 11, b->ch.revision, 0x123, m, 48, r);
}

static void test_frames(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	static const unsigned int disable[] = { 0x2a0e, 0x0012, 0x3000, 0, 0, 0 };
	static const unsigned char set[48] = { 0, 1, 0x48, 10, 1, 6, 0x80, 1, 0x80, 0, 1,
		[43] = 40, 0x18, 0xe4, 6, 0xc1 };
	static const unsigned char create[48] = { 0x80, 2, 0x44, 10, 1, 12, 0, 7,
		5, 0x55, 0x80, 1, 3, [43] = 40, 3, 0x63, 0xa9, 0xcc };
	static const unsigned char del[48] = { 0, 3, 0x46, 10, 1, 12, 0, 7,
		[43] = 40, 0x65, 0xe7, 0x1d, 0xdd };
	static const unsigned char set_ok[48] = { 0, 1, 0x28, 10, 1, 6, 0x80, 1,
		[43] = 40, 0x4c, 0x74, 0x65, 9 };
	static const unsigned char create_ok[48] = { 0x80, 2, 0x24, 10, 1, 12, 0, 7,
		[43] = 40, 0xb7, 0x75, 0x45, 0xbf };
	static const unsigned char del_ok[48] = { 0, 3, 0x26, 10, 1, 12, 0, 7,
		[43] = 40, 2, 0x8f, 0xf3, 0xd3 };
	static const unsigned char zero[48];
	struct uf_omci_frame r;
	struct bench b;
	unsigned char m[48];
	unsigned int i;

	operational(&b);
	assert(frame(&b, set, &r) == -ENOLINK);
	b.message = config;
	assert(!attempt(&b, 0));
	b.message = alloc;
	assert(!attempt(&b, 0));
	assert(frame(&b, NULL, &r) == -EMSGSIZE && frame(&b, set, NULL) == -EINVAL);
	for (i = 0; i <= 49; i++)
		if (i != 48)
			assert(uf_channel_frame(&b.ch, &b.a, 11, 2, 0x123, set, i, &r) == -EMSGSIZE);
	for (i = 0; i < 48 * 8; i++) {
		memcpy(m, set, 48);
		m[i / 8] ^= 1 << (i % 8);
		assert(frame(&b, m, &r) < 0 && !memcmp(r.bytes, zero, 48));
	}
	assert(!b.maps && !b.ch.retry[0].valid && !b.ch.retry[1].valid && !b.ch.fault);
	assert(!frame(&b, set, &r) && !memcmp(r.bytes, set_ok, 48));
	assert(uf_channel_frame(&b.ch, &b.a, 10, 3, 0x123, set, 48, &r) == -ESTALE);
	assert(uf_channel_frame(&b.ch, &b.a, 11, 2, 0x123, set, 48, &r) == -ESTALE);
	assert(uf_channel_frame(&b.ch, &b.a, 11, 3, 0x124, set, 48, &r) == -ESTALE);
	assert(!memcmp(r.bytes, zero, 48));
	assert(!frame(&b, create, &r) && !memcmp(r.bytes, create_ok, 48));
	assert(!frame(&b, set, &r) && !memcmp(r.bytes, set_ok, 48));
	memcpy(m, create, 48);
	m[7]++;
	assert(frame(&b, m, &r) == -EBADMSG && !r.len);
	uf_omci_finish(m);
	assert(!frame(&b, m, &r) && !memcmp(r.bytes, create_ok, 48));
	/* Same TCI with another operation must not withdraw the new path. */
	memcpy(m, del, 48);
	memcpy(m, create, 2);
	uf_omci_finish(m);
	assert(!frame(&b, m, &r) && !memcmp(r.bytes, create_ok, 48));
	assert(b.ch.path.created && b.ch.mib.sync == 2);
	m[2] = 0x26;
	uf_omci_finish(m);
	assert(frame(&b, m, &r) == -EOPNOTSUPP && !r.len);
	assert(!frame(&b, create, &r) && !memcmp(r.bytes, create_ok, 48));
	assert(b.maps == 2 && b.ch.revision == 4);
	/* Delete with in-place response, then replay both priorities. */
	memcpy(r.bytes, del, 48);
	assert(!frame(&b, r.bytes, &r) && !memcmp(r.bytes, del_ok, 48));
	assert(!frame(&b, del, &r) && !memcmp(r.bytes, del_ok, 48));
	assert(!frame(&b, create, &r) && !memcmp(r.bytes, create_ok, 48));
	assert(!b.ch.path.created && b.maps == 3);
	memcpy(m, del, 48);
	m[1]++;
	uf_omci_finish(m);
	assert(!frame(&b, m, &r) && r.bytes[8] == 5 && b.maps == 3);
	assert(!frame(&b, m, &r) && r.bytes[8] == 5 && b.maps == 3);
	memcpy(m, create, 48);
	m[1]++;
	m[12] = 1;
	uf_omci_finish(m);
	assert(!frame(&b, m, &r) && r.bytes[8] == 3 && r.bytes[9] == 0x20);
	memcpy(m, set, 48);
	m[10] = 0;
	m[11] = 255;
	uf_omci_finish(m);
	assert(!frame(&b, m, &r) && !r.bytes[8] && !b.ch.path.assigned);
	b.message = disable;
	assert(!attempt(&b, 0) && !b.ch.retry[0].valid && !b.ch.retry[1].valid);
	b.message = config;
	assert(!attempt(&b, 0) && !frame(&b, set, &r) && b.ch.path.assigned);
	b.fail_configure = 1;
	assert(frame(&b, create, &r) == -EIO && b.ch.fault && !memcmp(r.bytes, zero, 48));
	assert(frame(&b, set, &r) == -ENOLINK);
	operational(&b);
	b.message = config;
	assert(!attempt(&b, 0));
	b.message = alloc;
	assert(!attempt(&b, 0) && !frame(&b, set, &r));
	/* The upstream ID changes after a valid duplicate was recognized. */
	b.reg = UF_UPSTREAM_ID;
	b.mask = 0x100;
	b.seen = 0;
	b.second = 2;
	assert(frame(&b, set, &r) == -ENOLINK && b.ch.fault && !memcmp(r.bytes, zero, 48));
	assert(b.maps == 1);
	puts("OMCI baseline replies, 384 single-bit faults and two priority retries passed");
}

static void test_discovery_vectors(void)
{
	/* Independent CRCs from bit-reversed zlib, including trailer. */
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned char vectors[][2][48] = {
		{ { 0,1,0x49,10,0,2,0,0,0x80, [43]=40,0x86,0xd7,0xd0,0xd6 },
		  { 0,1,0x29,10,0,2,0,0,0,0x80, [43]=40,0x5b,0x7c,0x49,0x82 } },
		{ { 0,2,0x4d,10,0,2, [43]=40,0x22,0xb3,0xbe,0xb2 },
		  { 0,2,0x2d,10,0,2,0,0,0,4, [43]=40,0x2c,0xca,0x7f,0x45 } },
		{ { 0,3,0x4e,10,0,2,0,0,0,3, [43]=40,0xb0,0x7b,0x4a,0x7c },
		  { 0,3,0x2e,10,0,2,0,0,1,6,0x80,1,0xe0,0,255,255,1,0,
		    [43]=40,0x1c,0xda,0x1c,0x1c } },
		{ { 0,4,0x4f,10,0,2, [43]=40,0x53,0x1e,0x88,0xd2 },
		  { 0,4,0x2f,10,0,2, [43]=40,0x34,0x76,0x66,0xdc } }
	};
	struct uf_omci_frame reply;
	struct bench b;
	unsigned int i;

	operational(&b);
	b.message = config;
	assert(!attempt(&b, 0));
	for (i = 0; i < sizeof(vectors) / sizeof(vectors[0]); i++) {
		assert(!frame(&b, vectors[i][0], &reply));
		assert(!memcmp(reply.bytes, vectors[i][1], 48));
	}
	assert(b.ch.revision == 1 && !b.maps && !b.ch.mib.count);
}

static void test_common_profile(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int replace[] = { 0x2a0e, 0x01ff, 0xf000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0xfff0, 0x0100, 0, 0, 0 };
	static const unsigned char empty[32];
	static const unsigned char service[] = {
		5,0x55,0,0x19,3,0x81,2,0,0x14,0,0x23,0,0x57
	};
	unsigned char get[48] = { 0,0,0x49,10,0,2,0,0,0x80 };
	unsigned char set[48] = { 0,0,0x48,10,1,6,0,0x19,0x80,0,0xf,0xff };
	unsigned char create[48] = { 0x80,0,0x44,10,1,12,0xfe,0x13 };
	unsigned char sync[48] = { 0,0,0x48,10,0,2,0,0,0x80,0,254 };
	unsigned char upload[48] = { 0,0,0x4d,10,0,2 };
	unsigned char next[48] = { 0,0,0x4e,10,0,2 };
	unsigned char reset[48] = { 0,0,0x4f,10,0,2 };
	struct uf_omci_frame reply;
	unsigned char *r = reply.bytes;
	struct bench b;
	unsigned int tci = 0;

#define SEND(m) do { \
	(m)[1] = ++tci; \
	uf_omci_finish(m); \
	assert(!frame(&b, m, &reply)); \
	assert(uf_be16(r) == uf_be16(m) && r[2] == (m)[2] - 0x20); \
} while (0)
	operational(&b);
	b.ch.tcont = 0x19;
	b.message = alloc;
	assert(!attempt(&b, 0));
	b.message = config;
	assert(!attempt(&b, 0));
	SEND(next);
	assert(!memcmp(r + 8, empty, 32));
	SEND(get);
	assert(!r[8] && !r[11]);
	uf_put16(get + 4, 256);
	uf_put16(get + 8, 0xa001);
	SEND(get);
	assert(r[8] == 9 && uf_be16(r + 9) == 0xa000 && uf_be16(r + 36) == 1 &&
	       !memcmp(r + 11, "LabS", 4) && !memcmp(r + 15, b.a.serial.bytes, 8));
	uf_put16(get + 8, 0x2000);
	SEND(get);
	assert(!r[8] && !memcmp(r + 11, b.a.serial.bytes, 8) && !r[19]);
	uf_put16(get + 4, 257);
	uf_put16(get + 8, 0xc000);
	SEND(get);
	assert(!r[8] && !memcmp(r + 11, "UF-WIFI rev. A", 14) && r[31] == 0xa4);
	uf_put16(get + 4, 0xff00);
	SEND(get);
	assert(r[8] == 4);
	uf_put16(get + 4, 268);
	uf_put16(get + 6, 0xfe13);
	SEND(get);
	assert(r[8] == 5);
	SEND(sync);
	assert(!r[8] && b.ch.mib.sync == 255);
	memcpy(create + 8, service, sizeof(service));
	SEND(create);
	assert(!r[8] && b.ch.mib.sync == 1 && uf_path_ready(&b.ch.assignments, 42, &b.ch.path));
	assert(b.ch.path.alloc == 4095 && !b.ch.path.chosen);
	SEND(upload);
	assert(uf_be16(r + 8) == 5);
	SEND(set);
	assert(!r[8] && b.ch.mib.sync == 2 && uf_path_ready(&b.ch.assignments, 42, &b.ch.path));
	assert(b.ch.path.chosen);
	assert(!frame(&b, set, &reply) && b.ch.mib.sync == 2 && b.maps == 2);
	assert(b.ch.path_format == 10);
	SEND(next);
	assert(uf_be16(r + 8) == 2 && r[14] == 1);
	next[9] = 3;
	SEND(next);
	assert(uf_be16(r + 8) == 262 && uf_be16(r + 10) == 0x19 && uf_be16(r + 14) == 0x0fff);
	next[9] = 4;
	SEND(next);
	assert(uf_be16(r + 8) == 268 && uf_be16(r + 10) == 0xfe13 &&
	       uf_be16(r + 12) == 0xfa80 && !memcmp(r + 14, service, sizeof(service)));
	uf_put16(get + 8, 0x0280);
	SEND(get);
	assert(!r[8] && uf_be16(r + 11) == 0x23 && uf_be16(r + 13) == 0x57);
	next[9] = 5;
	SEND(next);
	assert(!memcmp(r + 8, empty, 32));
	next[9] = 0;
	b.end += 60000000000ULL;
	SEND(next);
	assert(!memcmp(r + 8, empty, 32) && !b.ch.mib.count);
	set[8] = 0x20;
	SEND(set);
	assert(r[8] == 3 && b.ch.mib.sync == 2 && b.maps == 2);
	SEND(reset);
	assert(!r[8] && !b.ch.mib.sync && !b.ch.path.created && !b.ch.path.chosen && b.maps == 3);
	assert(!frame(&b, reset, &reply) && !frame(&b, create, &reply) && b.maps == 3);
	assert(!b.ch.path.created && uf_allocated(&b.ch.assignments, 42, 4095));
	set[8] = 0x80;
	SEND(set);
	assert(!r[8] && b.ch.mib.sync == 1);
	SEND(upload);
	b.message = replace;
	assert(!attempt(&b, 0) && !b.ch.mib.count && !b.ch.mib.sync && !b.ch.path.chosen);
	b.message = config;
	assert(!attempt(&b, 0));
	SEND(set);
	b.fail_configure = 1;
	reset[1] = ++tci;
	uf_omci_finish(reset);
	assert(frame(&b, reset, &reply) == -EIO && b.ch.fault && b.ch.mib.sync == 1);
	assert(!memcmp(r, empty, sizeof(empty)));
#undef SEND
	puts("Common OMCI profile: discovery, snapshot, sync, reset and alternate ordering passed");
}

static int extended(struct bench *b, unsigned char *m, unsigned int size,
		    struct uf_omci_frame *reply)
{
	unsigned int crc;
	int err;

	m[3] = 11;
	uf_put16(m + 8, size);
	crc = uf_omci_crc_n(m, size + 10);
	uf_put16(m + size + 10, crc >> 16);
	uf_put16(m + size + 12, crc);
	err = uf_channel_frame(&b->ch, &b->a, 11, b->ch.revision, 0x123, m, size + 14, reply);
	if (!err) {
		unsigned int n = reply->len;
		unsigned char *r = reply->bytes;

		assert(n >= 14 && n <= sizeof(reply->bytes) && uf_be16(r + 8) == n - 14);
		assert(r[3] == 11 && r[2] == m[2] - 0x20 && uf_be16(r) == uf_be16(m));
		assert(!memcmp(r + 4, m + 4, 4));
		crc = uf_omci_crc_n(r, n - 4);
		assert(uf_be16(r + n - 4) == crc >> 16 && uf_be16(r + n - 2) == (crc & 65535));
	} else {
		assert(!reply->len);
	}
	return err;
}

/* G.988 attribute widths in mask order, including gaps for optional fields.
 * Shared by the exhaustive Get checks and the wire-level MIB audit. */
static const struct {
	unsigned int entity, instance;
	unsigned char width[16];
} inventory_layout[] = {
	{ 2, 0, { 1 } },
	{ 5, 0x100, { 1, 1 } },
	{ 7, 1, { 14, 1, 1, 1 } },
	{ 256, 0, { 4, 14, 8, 1, 0, 1, 1 } },
	{ 257, 0, { 20, 1, 0, 1, 1, 2, 1, 1 } },
	{ 262, 0x8001, { 2, 1, 1 } },
	{ 263, 1, { 1, 2, 2, 1, 1, 1, 1 } },
	{ 266, 8, { 2, 1, 2, 2, 0, 0, 2, 1 } },
	{ 268, 7, { 2, 2, 1, 2, 2, 0, 2, 0, 2 } },
	{ 272, 9, { 2 } },
};

/* Check every possible Get mask independently of the encoder's masks. */
static void test_inventory_masks(const struct uf_mib_profile *profile, const struct uf_onu_serial *sn)
{
	struct uf_path path = { .created = 1, .ctp = 7, .iw_present = 1, .iw = 8,
				.gal_present = 1, .gal = 9 };
	unsigned char m[40] = { 0, 1, 0x49, 10 };
	unsigned int i, mask;

	for (i = 0; i < sizeof(inventory_layout) / sizeof(inventory_layout[0]); i++) {
		unsigned int me = inventory_layout[i].entity;

		uf_put16(m + 4, me);
		uf_put16(m + 6, inventory_layout[i].instance);
		for (mask = 0; mask <= 0xffff; mask++) {
			unsigned char basic[32] = { 0 }, ext[36] = { 0 };
			unsigned int j, bytes = 0, known = 0, status;

			for (j = 0; j < 16; j++) {
				unsigned int bit = 0x8000U >> j;

				if ((mask & bit) && inventory_layout[i].width[j]) {
					known |= bit;
					bytes += inventory_layout[i].width[j];
				}
			}
			uf_put16(m + 8, mask);
			status = !mask ? 3 : mask != known ? 9 : 0;
			assert(uf_mib_get(profile, sn, 0x8001, &path, 5, m, ext, 1) == 7 + bytes);
			assert(ext[0] == status && uf_be16(ext + 1) == known &&
			       uf_be16(ext + 3) == (mask ^ known) && !uf_be16(ext + 5));
			uf_mib_get(profile, sn, 0x8001, &path, 5, m, basic, 0);
			if (bytes > 25)
				assert(basic[0] == 3 && !uf_be16(basic + 1));
			else
				assert(!memcmp(basic, ext, 3) && !memcmp(basic + 3, ext + 7, bytes) &&
				       !memcmp(basic + 28, ext + 3, 4));
			if (me == 266 || me == 268)
				assert(uf_gem_set_size(me, mask) == bytes);
		}
	}
}

static void test_extended_inventory(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	/* CRCs computed independently with bit-reversed zlib. */
	static const unsigned char get[] = {
		0xfe,0xdc,0x49,11,1,1,0,0,0,2,0x40,0,0xac,0xb1,0x19,0x76 };
	static const unsigned char response[] = {
		0xfe,0xdc,0x29,11,1,1,0,0,0,8,0,0x40,0,0,0,0,0,0xb4,0x32,0x70,0x18,0xe4 };
	struct uf_mib_profile profile = {
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "TEST", .image = { { "LAB-A", 1, 1, 1 }, { "LAB-B", 0, 0, 1 } },
	};
	struct uf_omci_frame reply;
	unsigned char m[UF_OMCI_MAX + 1] = { 0 }, *r = reply.bytes;
	unsigned int i, tci = 0, before;
	struct bench b;

	operational(&b);
	b.message = config;
	assert(!attempt(&b, 0));
	b.message = alloc;
	assert(!attempt(&b, 0));
#define WIRE(n) uf_channel_frame(&b.ch, &b.a, 11, b.ch.revision, 0x123, m, (n), &reply)
	memcpy(m, get, sizeof(get));
	assert(WIRE(sizeof(get)) == -EOPNOTSUPP);
	assert(uf_inventory_valid(&profile));
	profile.image[1].active = 1;
	assert(!uf_inventory_valid(&profile));
	profile.image[1].active = 0;
	b.ch.profile = profile;
	test_inventory_masks(&profile, &b.a.serial);
	{
		static const unsigned int ids[] = { 2, 256, 257, 262, 5, 7, 7, 263, 256, 257 };
		static const unsigned int masks[] = { 0x8000, 0xa000, 0xc000, 0xe000, 0xc000,
						      0xf000, 0xf000, 0xfe00, 0x5600, 0x1f00 };
		unsigned char upload[48] = { 0, 1, 0x4d, 10, 0, 2 };

		uf_omci_finish(upload);
		assert(!frame(&b, upload, &reply) && uf_be16(r + 8) == 10);
		upload[2] = 0x4e;
		for (i = 0; i < 10; i++) {
			upload[1]++;
			upload[9] = i;
			uf_omci_finish(upload);
			assert(!frame(&b, upload, &reply) && reply.len == 48);
			assert(uf_be16(r + 8) == ids[i] && uf_be16(r + 12) == masks[i]);
			if (i == 2)
				assert(r[34] == 0xb4);
			if (i == 8)
				assert(!memcmp(r + 14, "TEST", 4));
			if (i == 9)
				assert(uf_be16(r + 16) == 8 && r[19] == 1);
		}
	}
	for (i = 0; i < sizeof(get); i++)
		assert(WIRE(i) < 0 && !reply.len);
	for (i = 0; i < sizeof(get) * 8; i++) {
		m[i / 8] ^= 1U << (i % 8);
		assert(WIRE(sizeof(get)) < 0 && !reply.len);
		m[i / 8] ^= 1U << (i % 8);
	}
	assert(!WIRE(sizeof(get)) && reply.len == sizeof(response) && !memcmp(r, response, sizeof(response)));
	memset(&reply, 0, sizeof(reply));
	assert(!WIRE(sizeof(get)) && reply.len == sizeof(response) && !memcmp(r, response, sizeof(response)));
	m[1]--;
	assert(!extended(&b, m, 1966, &reply));
	{
		struct uf_omci_frame saved = reply;

		m[1975] ^= 1;
		assert(WIRE(1980) == -EBADMSG && !reply.len);
		assert(!extended(&b, m, 1966, &reply) && !memcmp(&reply, &saved, sizeof(reply)));
		assert(WIRE(1981) == -EMSGSIZE && !reply.len);
		assert(extended(&b, m, 1, &reply) == -EMSGSIZE);
		m[10] = 0x80;
		assert(!extended(&b, m, 2, &reply) && !memcmp(&reply, &saved, sizeof(reply)));
	}
#undef WIRE
#define EXT(mt, me, id, ...) do { \
	const unsigned char v[] = { 0, __VA_ARGS__ }; \
	memset(m, 0, sizeof(m)); uf_put16(m, ++tci); m[2] = mt; \
	uf_put16(m + 4, me); uf_put16(m + 6, id); memcpy(m + 10, v + 1, sizeof(v) - 1); \
	assert(!extended(&b, m, sizeof(v) - 1, &reply)); \
} while (0)
	EXT(0x49, 256, 0, 0xf6, 1);
	assert(reply.len == 50 && r[10] == 9 && uf_be16(r+13) == 1 && !memcmp(r+21,"TEST",4));
	EXT(0x49, 5, 0x100, 0xc0, 0);
	assert(!r[10] && r[17] == 255 && !r[18]);
	EXT(0x49, 7, 1, 0xf0, 0);
	assert(!r[10] && !memcmp(r+17, "LAB-B", 5) && !r[31] && !r[32] && r[33]);
	EXT(0x49, 7, 2, 0xf0, 0);
	assert(r[10] == 5);
	EXT(0x48, 7, 0, 0x40, 0, 0);
	assert(r[10] == 2 && reply.len == 15 && !b.maps);
	EXT(0x48, 256, 0, 2, 1, 1, 1);
	assert(r[10] == 9 && reply.len == 19 && uf_be16(r + 11) == 1 &&
	       uf_be16(r + 13) == 0x0200 && !b.ch.path.admin && !b.maps);
	EXT(0x49, 263, 1, 0xfe, 0);
	assert(!r[10] && uf_be16(r+18) == 1 && uf_be16(r+20) == 48 && r[24] == 5 && r[25] == 9);
	EXT(0x48, 263, 1, 6, 0, 7, 6);
	assert(r[10] == 3 && reply.len == 15 && !b.maps);
	EXT(0x48, 263, 1, 6, 0, 6, 8);
	assert(!r[10] && reply.len == 15 && b.ch.path.sf == 6 && b.ch.path.sd == 8);
	EXT(0x48, 262, 0x8001, 0x80, 0, 1, 0);
	assert(!r[10] && b.ch.path.assigned);
	EXT(0x44, 268, 7, 5, 0x55, 0x80, 1, 3, 0, 0, 0, 0, 0, 0);
	assert(!r[10] && reply.len == 15 && b.ch.path.created && b.ch.path_format == 11);
	EXT(0x44, 266, 8, 0, 7, 1, 0, 3, 0, 0, 0, 9);
	assert(r[10] == 3 && reply.len == 17 && uf_be16(r + 11) == 0x0200 &&
	       !b.ch.path.iw_present);
	EXT(0x44, 272, 9, 0, 48);
	assert(!r[10] && b.ch.path.payload == 48);
	EXT(0x44, 266, 8, 0, 7, 1, 0, 3, 0, 0, 0, 9);
	assert(!r[10] && b.ch.path.iw_present && b.ch.path.bridge == 3);
	before = b.maps;
	assert(!extended(&b, m, 9, &reply) && b.maps == before);
	EXT(0x48, 266, 8, 0x22, 0, 0, 4, 0, 10);
	assert(r[10] == 3 && b.ch.path.bridge == 3 && b.maps == before);
	EXT(0x48, 268, 7, 0xc0, 0, 5, 0x56, 0, 1);
	assert(r[10] == 3 && b.ch.path.gem == 0x555 && b.maps == before);
	EXT(0x48, 266, 8, 0xf3, 0, 0, 7, 1, 0, 4, 0, 0, 0, 9, 0);
	assert(!r[10] && b.ch.path.bridge == 4);
	b.expected_gem = 0x556;
	EXT(0x48, 268, 7, 0xfa, 0x80, 5, 0x56, 0x80, 1, 3, 0, 4, 0, 5, 0, 6, 0, 7);
	assert(!r[10] && b.ch.path.gem == 0x556 && b.ch.path.upstream == 4 &&
	       b.ch.path.us_descriptor == 5 && b.ch.path.downstream == 6 &&
	       b.ch.path.ds_descriptor == 7 && b.maps == before + 2);
	before = b.maps;
	m[1] = ++tci;
	assert(extended(&b, m, 14, &reply) == -EMSGSIZE && b.maps == before);
	EXT(0x46, 272, 9, );
	assert(r[10] == 6 && b.maps == before);
	EXT(0x46, 268, 7, );
	assert(r[10] == 6 && b.maps == before);
	EXT(0x48, 256, 0, 2, 0, 1);
	assert(!r[10] && !uf_path_ready(&b.ch.assignments,42,&b.ch.path));
	EXT(0x4d, 2, 0, );
	assert(uf_be16(r+10) == 11);
	EXT(0x48, 256, 0, 2, 0, 0);
	assert(!r[10] && uf_path_ready(&b.ch.assignments,42,&b.ch.path));
	for (i = 0; i < 11; i++) {
		EXT(0x4e, 2, 0, 0, i);
		assert(reply.len == 22U + uf_be16(r+10) && uf_be16(r+16));
		if (i == 1)
			assert(uf_be16(r+12) == 256 && r[46] == 1);
		if (i == 10)
			assert(uf_be16(r+12) == 266 && uf_be16(r+14) == 8 && uf_be16(r+18) == 7);
	}
	EXT(0x4e, 2, 0, 0, 11);
	assert(reply.len == 14);
	EXT(0x46, 266, 8, );
	assert(!r[10] && !b.ch.path.iw_present);
	EXT(0x46, 272, 9, );
	assert(!r[10] && !b.ch.path.gal_present);
	EXT(0x4f, 2, 0, );
	assert(!r[10] && !b.ch.mib.sync && !b.ch.path.created && !b.ch.path.chosen);
	assert(!b.ch.path_format);
#undef EXT
	puts("OMCI extended integrity, inventory, ANI, GAL, interworking, lock and reset passed");
}

#include "test_omci_sequence.h"
#include "test_omci_bridge.h"
#include "test_omci_links.h"

/* G.988 A.2.11, A.2.33-34 and A.3.33-34. Synchronize Time may omit the
 * date, or the entire timestamp. The alarm sequence is always two bytes. */
static void test_omci_time_and_alarms(void)
{
	static const unsigned char stamp[] = { W(2026), 12, 31, 23, 59, 59, 1 };
	struct lab l;
	unsigned int ext, i;

	for (ext = 0; ext < 2; ext++) {
		l.ext = ext;
		lab_open(&l, &lab_profile);
		assert(!lab_send(&l, 0x58, 256, 0, lab_empty, 0) && !l.r[1]);
		assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 23, 59, 59));
		assert(!LAB(&l, 0x58, 256, 0, W(2026), 1, 1, 0, 0, 0));
		assert(!lab_send(&l, 0x58, 256, 0, stamp, ext ? 8 : 7) && !l.r[1]);
		assert(!ext || l.reply.len == 16);
		assert(LAB(&l, 0x58, 256, 0, W(2026), 0, 1, 0, 0, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(2026), 13, 1, 0, 0, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(2026), 1, 0, 0, 0, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(2026), 1, 32, 0, 0, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(0), 0, 0, 24, 0, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(0), 0, 0, 0, 60, 0) == 3);
		assert(LAB(&l, 0x58, 256, 0, W(0), 0, 0, 0, 0, 60) == 3);
		assert(!ext || l.reply.len == 15);
		if (ext)
			assert(lab_send(&l, 0x4b, 2, 0, lab_empty, 0) == -EMSGSIZE);
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r));
		if (ext)
			assert(!LAB(&l, 0x4b, 2, 0, 0, 0) && !uf_be16(l.r));
		if (ext) {
			for (i = 1; i < 7; i++)
				assert(lab_send(&l, 0x58, 256, 0, stamp, i) == 3);
			assert(lab_send(&l, 0x4c, 2, 0, lab_empty, 0) == -EMSGSIZE);
			assert(LAB(&l, 0x4c, 2, 0, 0) == -EMSGSIZE);
		}
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && (ext ? l.reply.len == 14 : !uf_be32(l.r)));
		assert(!l.b.ch.mib.sync && !l.b.maps);
	}
}

/* G.988 A.1.2, A.2.18, A.2.38 and A.2.41. Even a negative response
 * carries the fields for that operation. lab_send repeats each TCI. */
static void test_omci_error_replies(void)
{
	struct lab l;
	unsigned int ext, i, sync;

	for (ext = 0; ext < 2; ext++) {
		l.ext = ext;
		lab_open(&l, &lab_profile);
		assert(!lab_bridge(&l, 1) && !lab_port(&l, 2, 1, 2, 5, 8));
		sync = l.b.ch.mib.sync;
		/* An invalid reset still gets a reply. Do not reset the bridge,
		 * the upload snapshot or the sync counter on a refusal. */
		assert(!LAB(&l, 0x4d, 2, 0, 0) && l.b.ch.mib.count);
		assert(LAB(&l, 0x4f, 2, 1, 0) == 5);
		assert(!ext || l.reply.len == 15);
		assert(LAB(&l, 0x4f, 65535, 0, 0) == 4);
		assert(LAB(&l, 0x4f, 256, 0, 0) == 2);
		assert(LAB(&l, 0x4f, 47, 2, 0) == 2);
		assert(l.b.ch.mib.sync == sync && l.b.ch.mib.count);
		assert(!LAB(&l, GET, 47, 2, W(0x8000)));
		assert(LAB(&l, NEXT, 256, 0, W(0x8000), W(0)) == 3);
		assert(!uf_be16(l.r + 1) && (!ext || l.reply.len == 17));
		assert(LAB(&l, NEXT, 256, 1, W(0x8000), W(0)) == 5);
		assert(LAB(&l, NEXT, 65535, 1, W(0x8000), W(0)) == 4);
		assert(!uf_be16(l.r + 1) && (!ext || l.reply.len == 17));
		assert(LAB(&l, 0x5c, 65535, 0, W(0x8000)) == 4);
		assert(!ext || l.reply.len == 21);
		assert(LAB(&l, 0x5c, 256, 0, W(0x8000)) == 2);
		assert(!ext || l.reply.len == 21);
		for (i = 1; i < 7; i++)
			assert(!l.r[i]);
		if (ext) {
			assert(LAB(&l, 0x5c, 256, 0, 0) == -EMSGSIZE);
			assert(LAB(&l, NEXT, 256, 0, W(0x8000), 0) == -EMSGSIZE);
		}
		assert(l.b.ch.mib.sync == sync);
		/* A.1.1 and I.1.2.2. Retrying only the failed attributes, or
		 * repeating the partial Set with a new TCI, changes no value. */
		for (i = 0; i < 2; i++) {
			assert(LAB(&l, SET, 47, 2, W(0x0e0c), W(5), W(6), 1, 1, W(8)) == 9);
			assert(uf_be16(l.r + 1) == 0x000c && !uf_be16(l.r + 3));
			assert(l.b.ch.mib.sync == uf_mib_increment(sync));
		}
		assert(LAB(&l, SET, 47, 2, W(0x000c), 1, W(8)) == 9);
		assert(l.b.ch.mib.sync == uf_mib_increment(sync));
		/* ANI-G ARC is optional (9.2.1). The atomic Set of GEM block
		 * length and ARC must identify unsupported and unexecuted
		 * attributes separately in both formats (A.2.6 and A.3.6). */
		sync = l.b.ch.mib.sync;
		assert(LAB(&l, SET, 263, 1, W(0x2100), W(64), 1) == 9);
		assert(uf_be16(l.r + 1) == 0x0100 && uf_be16(l.r + 3) == 0x2000);
		assert(!ext || l.reply.len == 19);
		assert(!LAB(&l, GET, 263, 1, W(0x2000)));
		assert(uf_be16(l.r + (ext ? 7 : 3)) == 48);
		assert(LAB(&l, SET, 263, 2, W(0x2100), W(64), 1) == 5);
		assert(LAB(&l, SET, 263, 1, W(0x0100), 1) == 9);
		assert(uf_be16(l.r + 1) == 0x0100 && !uf_be16(l.r + 3));
		assert(l.b.ch.mib.sync == sync);
	}
}

int main(int argc, char **argv)
{
	struct bench b;

	if (argc == 2 && !strcmp(argv[1], "--sequence"))
		return replay_sequence();
	assert(argc == 1);
	test_reads(0);
	test_reads(1);
	test_controls();
	test_auto_filters();
	test_start_check();
	test_fifo();
	test_sequence();
	test_activation_timeout();
	test_registration();
	test_o5_report();
	test_allocations();
	test_provision();
	test_room();
	test_races();
	test_frames();
	test_discovery_vectors();
	test_common_profile();
	test_extended_inventory();
	test_omci_time_and_alarms();
	test_omci_error_replies();
	test_tci_slots();
	test_mib_timing();
	test_mib_contents();
	test_bridge_model();
	test_many_model();
	init(&b, 1);
	assert(!attempt(&b, 1) && b.tx == 1 && b.a.requested);
	assert(attempt(&b, 1) == -ESTALE && b.tx == 1);
	b.window.ticket++;
	assert(attempt(&b, 1) == -ESTALE && b.tx == 1);
	init(&b, 1);
	b.ch.expires = b.end;
	refuse(&b, 1);
	assert(b.ch.fault);
	init(&b, 1);
	b.ch.expires = 1000;
	refuse(&b, 0);
	assert(b.ch.fault);
	init(&b, 1);
	b.window.epoch++;
	refuse(&b, 1);
	init(&b, 1);
	b.window.opened = 1001;
	refuse(&b, 1);
	init(&b, 1);
	b.window.deadline = b.window.opened + UF_FRAME_NS + 1;
	refuse(&b, 1);
	init(&b, 1);
	b.end = b.window.deadline;
	refuse(&b, 1);
	init(&b, 1);
	b.end = 999;
	refuse(&b, 1);
	init(&b, 1);
	b.a.remaining_us = 1;
	refuse(&b, 1);
	init(&b, 1);
	b.window.bytes[7] ^= 1;
	refuse(&b, 1);
	init(&b, 1);
	b.ch.submit = NULL;
	refuse(&b, 1);
	init(&b, 0);
	b.ch.dequeue = NULL;
	refuse(&b, 0);
	init(&b, 0);
	b.ch.prepare = NULL;
	refuse(&b, 0);
	puts("GTC channel tests passed");
	return 0;
}
