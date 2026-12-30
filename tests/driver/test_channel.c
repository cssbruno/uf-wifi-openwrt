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
			assert(uf_mib_get(profile, sn, 0x8001, &path, 5, m, ext, 1, 0, NULL) == 7 + bytes);
			assert(ext[0] == status && uf_be16(ext + 1) == known &&
			       uf_be16(ext + 3) == (mask ^ known) && !uf_be16(ext + 5));
			uf_mib_get(profile, sn, 0x8001, &path, 5, m, basic, 0, 0, NULL);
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
#include "test_pm_source.h"
#include "test_pm_intervals.h"

/* Export only class metadata and synthetic upload row headers for the
 * independent structural comparison in test_sequence.py. */
static int subscriber_inventory(void)
{
	static struct lab l;
	struct pm_fixture meter = { .error = -EAGAIN };
	struct uf_pm_source counters = test_meter(&meter);
	struct uf_ani_source sensor = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX | UF_ANI_TX,
		.rx_mdbm = -21000, .tx_mdbm = 2000,
	};
	static const unsigned char empty[32];
	unsigned int i, j, multi, count;

	for (i = 1; i < 400; i++) {
		const struct uf_me_class *c = uf_me_class(i);

		if (!c)
			continue;
		printf("class %u %u %u %u", i, c->known, c->create, c->write);
		for (j = 0; j < 16; j++)
			printf(" %u", c->size[j]);
		putchar('\n');
	}
	for (multi = 0; multi < 2; multi++) {
		for (l.ext = 0; l.ext < 2; l.ext++) {
			if (multi) {
				many_open(&l, MANY_VID(0), 2);
				many_base(&l);
				for (i = 0; i < 2; i++)
					for (j = 0; j < MANY_STEPS; j++)
						assert(!many_step(&l, i, j));
				if (many_answers()) {
					assert(!lab_send(&l, CREATE, 280, 4, empty, 20));
					assert(!lab_send(&l, CREATE, 309, 5, empty, 31));
					assert(!lab_send(&l, CREATE, 310, 5, empty, 10));
					assert(!lab_send(&l, CREATE, 311, 5, empty, 1));
				}
			} else {
				lab_open(&l, &lab_profile);
				lab_gem(&l, 1, 1);
				assert(!lab_bridge(&l, 1));
				assert(!lab_port(&l, 1, 1, 1, 1, LAB_UNI));
				assert(!lab_port(&l, 2, 1, 2, 5, 8));
				assert(!LAB(&l, CREATE, 171, 1, 2, W(LAB_UNI)));
			}
			l.b.ch.profile.counters = &counters;
			l.b.ch.profile.ani = &sensor;
			sensor.valid = sensor.supported;
			sensor.stamp_ns = l.b.end;
			assert(!lab_send(&l, CREATE, 273, 7, empty, 28));
			assert(!lab_send(&l, CREATE, 274, 7, empty, 28));
			assert(!LAB(&l, CREATE, 312, multi ? 32769 : 1, W(7)));
			assert(!LAB(&l, CREATE, 321, 1, W(7)));
			assert(!LAB(&l, CREATE, 322, 2, W(7)));
			assert(!LAB(&l, CREATE, 341, multi ? 32 : 7, W(0)));
			assert(!lab_send(&l, 0x4d, 2, 0, lab_empty, 0));
			count = uf_be16(l.r);
			printf("upload %u %u %u\n", multi, l.ext, count);
			sensor.valid = 0;
			assert(!many_drop(&l, 171, 1));
			assert(!many_drop(&l, 321, 1));
			for (i = 0; i < count; i++) {
				const unsigned char *row;

				assert(!LAB(&l, 0x4e, 2, 0, W(i)));
				row = l.r + (l.ext ? 2 : 0);
				printf("row %u %u %u\n", uf_be16(row), uf_be16(row + 2), uf_be16(row + 4));
			}
		}
	}
	return 0;
}

/* G.988 A.2.11, A.2.33-34 and A.3.33-34. Synchronize Time may omit the
 * date, or the entire timestamp. The alarm sequence is always two bytes. */
static void test_omci_time_and_alarms(const struct uf_mib_profile *profile)
{
	static const unsigned char stamp[] = { W(2026), 12, 31, 23, 59, 59, 1 };
	static const unsigned char unsupported[] = { 0x52, 0x53, 0x54, 0x55, 0x56, 0x57, 0x59, 0x5d };
	struct lab l;
	unsigned int ext, i;

	for (ext = 0; ext < 2; ext++) {
		l.ext = ext;
		lab_open(&l, profile);
		for (i = 0; i < sizeof(unsupported); i++) {
			assert(LAB(&l, unsupported[i], unsupported[i] <= 0x56 ? 7 : 256, 0, 0) == 2);
			assert(LAB(&l, unsupported[i], 65535, 0, 0) == 4);
			assert(!ext || l.reply.len == 15);
			assert(LAB(&l, unsupported[i] & 0x1f, 256, 0, 0) == -EOPNOTSUPP);
		}
		assert(!lab_send(&l, 0x58, 256, 0, lab_empty, 0) && !l.r[1]);
		assert(LAB(&l, 0x58, 256, 1, 0) == 5);
		assert(LAB(&l, 0x58, 257, 0, 0) == 2);
		assert(LAB(&l, 0x58, 65535, 0, 0) == 4);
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
		assert(LAB(&l, 0x4f, 287, 0, 0) == 2);
		assert(LAB(&l, 0x4f, 47, 2, 0) == 2);
		assert(l.b.ch.mib.sync == sync && l.b.ch.mib.count);
		assert(!LAB(&l, GET, 47, 2, W(0x8000)));
		assert(LAB(&l, NEXT, 256, 0, W(0x8000), W(0)) == 3);
		assert(!uf_be16(l.r + 1) && (!ext || l.reply.len == 17));
		assert(LAB(&l, NEXT, 256, 1, W(0x8000), W(0)) == 5);
		assert(LAB(&l, NEXT, 47, 2, W(0x8000), W(0)) == 3);
		assert(LAB(&l, NEXT, 47, 3, W(0x8000), W(0)) == 5);
		assert(LAB(&l, NEXT, 277, 0x8000, W(0x8000), W(0)) == 3);
		assert(LAB(&l, NEXT, 277, 0x8004, W(0x8000), W(0)) == 5);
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

struct image_fixture {
	unsigned char bytes[96], expected[40];
	unsigned int stored, committed, approved, busy;
};

static int store_image(void *ctx, unsigned long long epoch, unsigned int id, const unsigned char *p,
		       unsigned int size, unsigned char version[14])
{
	struct image_fixture *f = ctx;

	assert(epoch == 11 && id == 1 && p == f->bytes && size == sizeof(f->expected));
	assert(!memcmp(p, f->expected, size));
	if (f->busy)
		return 6;
	memcpy(version, "TEST-NEW", 8);
	f->stored++;
	return 0;
}

static int approve_image(void *ctx, unsigned long long epoch, unsigned int id, unsigned int flags)
{
	struct image_fixture *f = ctx;

	assert(epoch == 11 && id == 1);
	f->approved++;
	return flags ? 6 : 0;
}

static void no_restart(void *ctx, unsigned long long epoch, unsigned int op, unsigned int id)
{
	(void)ctx; (void)epoch; (void)op; (void)id;
	assert(0); /* Only TX completion can call this. */
}

static int commit_image(void *ctx, unsigned long long epoch, unsigned int id)
{
	struct image_fixture *f = ctx;

	assert(epoch == 11 && id == 1);
	f->committed++;
	return 0;
}

static void test_image_protocol(void)
{
	struct lab l;
	struct uf_mib_profile p = lab_profile;
	struct image_fixture f;
	const struct uf_omci_owner owner = {
		.ctx = &f, .staging = f.bytes, .capacity = sizeof(f.bytes), .window = 2,
		.store = store_image, .authorize_activate = approve_image, .confirmed = no_restart,
		.commit = commit_image,
	};
	unsigned char section[32] = { 0 }, wire[128], end[8] = { [7] = 40 };

	p.management = &owner;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		unsigned int n, crc;

		memset(&f, 0, sizeof(f));
		for (n = 0; n < 40; n++)
			f.expected[n] = n + 1;
		lab_open(&l, &p);
		assert(LAB(&l, 0x59, 256, 0, 0) == 2);
		assert(!LAB(&l, GET, 287, 0, W(0x4000)));
		n = uf_be32(l.r + (l.ext ? 7 : 3));
		assert(n <= 29 && !LAB(&l, NEXT, 287, 0, W(0x4000), W(0)));
		assert(memchr(l.r + 3, 22, n) && !memchr(l.r + 3, 25, n));
		assert(!LAB(&l, 0x4d, 2, 0, 0));
		assert(LAB(&l, 0x53, 7, 0, 1, 0, 0, 0, 40) == 3);
		assert(LAB(&l, 0x53, 7, 1, 1, 0, 0, 0, 97) == 3);
		assert(!LAB(&l, 0x53, 7, 1, 7, 0, 0, 0, 40) && l.r[1] == 1);
		assert(!l.b.ch.profile.image[1].valid);
		assert(LAB(&l, 0x53, 7, 1, 1, 0, 0, 0, 40) == 6);
		assert(LAB(&l, 0x54, 7, 1, 1, 0) == 1);
		assert(!l.b.ch.download.offset && !l.b.ch.download.next);
		/* A bad CRC aborts the transfer without calling the owner. */
		for (unsigned int attempt = 0; attempt < 2; attempt++) {
			if (attempt)
				assert(!LAB(&l, 0x53, 7, 1, 1, 0, 0, 0, 40));
			section[0] = 0;
			memcpy(section + 1, f.expected, 31);
			n = lab_wire(&l, 0x14, 7, 1, section, 32, wire);
			assert(!lab_wire_send(&l, wire, n) && !l.reply.len);
			assert(l.b.ch.download.offset == 31 && l.b.ch.download.next == 1);
			section[0] = 1;
			memcpy(section + 1, f.expected + 31, 9);
			assert(!lab_send(&l, 0x54, 7, 1, section, 10) && l.r[1] == 1);
			assert(LAB(&l, 0x54, 7, 1, 0, 0) == 1);
			if (!attempt) {
				assert(lab_send(&l, 0x55, 7, 1, end, 8) == 1 && !f.stored);
				assert(!l.b.ch.download.epoch && !f.bytes[0]);
			}
		}
		crc = uf_omci_crc_n(f.expected, sizeof(f.expected));
		uf_put16(end, crc >> 16);
		uf_put16(end + 2, crc);
		f.busy = 1;
		assert(lab_send(&l, 0x55, 7, 1, end, 8) == 6 && !f.stored);
		f.busy = 0;
		assert(!lab_send(&l, 0x55, 7, 1, end, 8) && f.stored == 1 && !f.bytes[39]);
		assert(l.b.ch.profile.image[1].valid && !l.b.ch.profile.image[1].active);
		assert(!LAB(&l, GET, 7, 1, W(0xf000)) && !memcmp(l.r + (l.ext ? 7 : 3), "TEST-NEW", 8));
		assert(!LAB(&l, 0x4e, 2, 0, W(6)));
		assert(uf_be16(l.r + 2 * l.ext) == 7 && uf_be16(l.r + 2 * l.ext + 2) == 1);
		assert(!memcmp(l.r + 2 * l.ext + 6, "LAB-B", 5));
		assert(LAB(&l, 0x56, 7, 1, 3) == 3 && LAB(&l, 0x56, 7, 1, 1) == 6);
		assert(!LAB(&l, 0x56, 7, 1, 0) && f.approved == 2 && !l.b.ch.effect.confirmed);
		assert(LAB(&l, 0x57, 7, 1, 0) == 3 && !f.committed);
		l.b.ch.profile.image[0].active = 0;
		l.b.ch.profile.image[1].active = 1;
		assert(!LAB(&l, 0x57, 7, 1, 0) && f.committed == 1);
		assert(!l.b.ch.profile.image[0].committed && l.b.ch.profile.image[1].committed);
		memset(end, 0, 4);
	}
}

static void test_ani_optics(void)
{
	/* -31 dBm = -1 dBuW, +2 dBm = 32 dBuW. The same sample must
	 * produce two different encodings in Get and Test Result. */
	static const unsigned char fields[] = {
		1, W(165), 3, W(65536 - 500), 5, W(16000), 9, W(2500), 12, W(65536 - 320),
	};
	struct uf_mib_profile p = lab_profile;
	struct uf_ani_source s = { 0 };
	struct lab l;

	p.ani = &s;
	assert(!uf_inventory_valid(&p));
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_omci_frame *notice = &l.b.ch.notification;
		unsigned char wire[48], code = 7, *row;
		unsigned int n, at = l.ext ? 10 : 8, data = l.ext ? 7 : 3;

		lab_open(&l, &lab_profile);
		assert(LAB(&l, 0x52, 263, 1, 7) == 2);
		s = (struct uf_ani_source){ .max_age_ns = 2000000000ULL, .supported = UF_ANI_ALL,
			.valid = UF_ANI_ALL, .voltage_mv = 3300, .rx_mdbm = -31000,
			.tx_mdbm = 2000, .bias_ua = 5000, .temperature_mc = -1250 };
		assert(uf_inventory_valid(&p));
		lab_open(&l, &p);
		s.stamp_ns = l.b.end;
		assert(LAB(&l, 0x52, 263, 2, 7) == 5 && !notice->len);
		assert(LAB(&l, 0x52, 263, 1, 0) == 2 && !notice->len);
		n = lab_wire(&l, 0x52, 263, 1, &code, 1, wire);
		assert(!lab_wire_send(&l, wire, n) && !l.reply.bytes[at]);
		assert(notice->len == (l.ext ? 29U : 48U) && !uf_omci_integrity(notice->bytes, notice->len));
		assert(notice->bytes[2] == 0x1b && !memcmp(notice->bytes, wire, 2));
		assert(!memcmp(notice->bytes + at, fields, sizeof(fields)));
		assert(!lab_wire_send(&l, wire, n) && !notice->len);
		assert(!LAB(&l, GET, 263, 1, W(0x0044)));
		assert(uf_be16(l.r + data) == 65536 - 15500 && uf_be16(l.r + data + 2) == 1000);
		assert(!LAB(&l, 0x4d, 2, 0, 0));
		s.valid = UF_ANI_RX;
		s.rx_mdbm = -20000;
		s.stamp_ns = ++l.b.end;
		assert(LAB(&l, GET, 263, 1, W(0x004c)) == 9);
		assert(uf_be16(l.r + 1) == 0x40 && uf_be16(l.r + data) == 65536 - 10000);
		assert(uf_be16(l.r + (l.ext ? 3 : 28)) == 8 && uf_be16(l.r + (l.ext ? 5 : 30)) == 4);
		l.b.end += s.max_age_ns;
		assert(LAB(&l, GET, 263, 1, W(0x0044)) == 9 && !uf_be16(l.r + 1));
		assert(LAB(&l, 0x52, 263, 1, 7) == 6 && !notice->len);
		assert(!LAB(&l, 0x4e, 2, 0, W(7)));
		row = l.r + 2 * l.ext;
		assert(uf_be16(row) == 263 && uf_be16(row + 4) == 0xfff7);
		assert(uf_be16(row + 17) == 65536 - 15500 && uf_be16(row + 21) == 1000);
		assert(!LAB(&l, 0x4d, 2, 0, 0) && !LAB(&l, 0x4e, 2, 0, W(7)));
		assert(uf_be16(l.r + 2 * l.ext + 4) == 0xffb3);
		s.stamp_ns = l.b.end + 1;
		assert(LAB(&l, 0x52, 263, 1, 7) == 6 && !notice->len);
		s.stamp_ns = l.b.end;
		s.valid = UF_ANI_ALL;
		s.voltage_mv = -655361;
		s.rx_mdbm = -2147483647;
		s.tx_mdbm = s.bias_ua = s.temperature_mc = 2147483647;
		assert(LAB(&l, 0x52, 263, 1, 7) == 6 && !notice->len);
		s.voltage_mv = -48000;
		s.temperature_mc = -128000;
		assert(LAB(&l, 0x52, 263, 1, 7) == 6 && !notice->len);
		s.stamp_ns = ++l.b.end;
		n = lab_wire(&l, 0x52, 263, 1, &code, 1, wire);
		assert(!lab_wire_send(&l, wire, n) && notice->len);
		assert(uf_be16(notice->bytes + at + 1) == 65536 - 2400);
		assert(!memcmp(notice->bytes + at + 3, (unsigned char[9]){ 0 }, 9));
		assert(uf_be16(notice->bytes + at + 13) == 0x8000);
		assert(!l.b.ch.mib.sync);
	}
}

/* Send a new Test 7 transaction. The normal lab helper retries every
 * command immediately, which intentionally consumes the Test Result. */
static const unsigned char *lab_ani_result(struct lab *l, unsigned int result)
{
	struct uf_omci_frame *notice = &l->b.ch.notification;
	unsigned char wire[48], code = 7;
	unsigned int n = lab_wire(l, 0x52, 263, 1, &code, 1, wire);
	unsigned int at = l->ext ? 10 : 8;

	assert(!lab_wire_send(l, wire, n) && l->reply.bytes[at] == result);
	if (result) {
		assert(!notice->len);
		return NULL;
	}
	assert(notice->len == (l->ext ? 29U : 48U) && !uf_omci_integrity(notice->bytes, notice->len));
	assert(notice->bytes[2] == 0x1b && !memcmp(notice->bytes, wire, 2));
	return notice->bytes + at;
}

static void test_ani_local_order(void)
{
	struct uf_ani_source power = { .max_age_ns = 2000000000ULL, .supported = UF_ANI_RX,
		.valid = UF_ANI_RX, .rx_mdbm = -20000 };
	struct uf_mib_profile p = lab_profile;
	struct lab l;

	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_ani_source s = { .max_age_ns = 2000000000ULL,
			.supported = UF_ANI_TEMPERATURE, .valid = UF_ANI_TEMPERATURE, .temperature_mc = 25000 };
		const unsigned char *v;

		p.ani = &s;
		lab_open(&l, &p);
		assert(l.b.end > s.stamp_ns);
		lab_ani_result(&l, 6); /* Cache predates the management port. */
		s.stamp_ns = ++l.b.end;
		v = lab_ani_result(&l, 0);
		assert(v[12] == 12 && uf_be16(v + 13) == 6400);
		l.b.end += 50000000ULL;
		uf_pm_resume(&l.b.ch.mib.pm, l.b.end);
		lab_ani_result(&l, 6);
		s.stamp_ns = l.b.end;
		s.temperature_mc = 26000;
		assert(uf_be16(lab_ani_result(&l, 0) + 13) == 6656);
		s.stamp_ns = ++l.b.end;
		s.temperature_mc = 27000;
		assert(uf_be16(lab_ani_result(&l, 0) + 13) == 6912);
		s.stamp_ns--;
		lab_ani_result(&l, 6);
		s.stamp_ns = l.b.end;
		s.temperature_mc = 28000;
		lab_ani_result(&l, 6);
		s.temperature_mc = 27000;
		lab_ani_result(&l, 6);
		s.stamp_ns = ++l.b.end;
		assert(uf_be16(lab_ani_result(&l, 0) + 13) == 6912);
		l.b.end++;
		assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0));
		lab_ani_result(&l, 6);
		s.stamp_ns = l.b.end + 1;
		lab_ani_result(&l, 6); /* A future timestamp cannot block a valid sample. */
		s.stamp_ns = l.b.end;
		assert(uf_be16(lab_ani_result(&l, 0) + 13) == 6912);
		/* A power reading can be newer than the local sample. A
		 * conflict on one field must not drop the other readings. */
		s.power = &power;
		s.supported = s.valid = UF_ANI_TEMPERATURE | UF_ANI_BIAS | UF_ANI_VOLTAGE;
		s.voltage_mv = 3300;
		s.bias_ua = 5000;
		lab_open(&l, &p);
		s.stamp_ns = ++l.b.end;
		power.stamp_ns = ++l.b.end;
		v = lab_ani_result(&l, 0);
		assert(v[0] == 1 && v[3] == 3 && v[9] == 9 && v[12] == 12);
		s.bias_ua++;
		v = lab_ani_result(&l, 0);
		assert(v[0] == 1 && v[3] == 3 && !v[9] && !uf_be16(v + 10) && v[12] == 12);
		s.valid &= ~UF_ANI_VOLTAGE;
		assert(!lab_ani_result(&l, 0)[0]);
		s.valid |= UF_ANI_VOLTAGE;
		v = lab_ani_result(&l, 0);
		assert(!v[0] && v[3] == 3 && !v[9] && v[12] == 12);
		s.stamp_ns = ++l.b.end;
		v = lab_ani_result(&l, 0);
		assert(v[0] == 1 && v[3] == 3 && v[9] == 9 && v[12] == 12);
		uf_pm_resume(&l.b.ch.mib.pm, ++l.b.end);
		power.stamp_ns = l.b.end;
		v = lab_ani_result(&l, 0);
		assert(!memcmp(v, (unsigned char[15]){ [3] = 3, [4] = 0x13, [5] = 0x88 }, 15));
		assert(!l.b.ch.mib.sync);
	}
}

/* The channel fixture delivers synchronously. The duplex fixture
 * covers delayed completions, queue flushes and rejected submissions. */
static int lab_notification(struct uf_pm *pm, int ext, struct uf_omci_frame *out)
{
	struct uf_pm_notice next;

	if (!uf_pm_prepare(pm, ext, out, &next))
		return 0;
	uf_pm_submitted(pm, &next, 1);
	uf_pm_confirm(pm, 1);
	return 1;
}

static void test_ani_alarms(void)
{
	static const unsigned char defaults[] = { 0, 0, 0xff, 0xff, 0x81, 0x81 };
	struct uf_mib_profile p = lab_profile;
	struct uf_ani_source s;
	struct uf_ani_source local = { .supported = UF_ANI_TEMPERATURE, .valid = UF_ANI_TEMPERATURE,
		.max_age_ns = 1000000000ULL, .temperature_mc = 25000, .power = &s };
	struct uf_omci_frame out;
	struct lab l;

	p.ani = &local;
	s = (struct uf_ani_source){ .supported = UF_ANI_RX };
	assert(!uf_inventory_valid(&p));
	s.max_age_ns = 2000000000ULL;
	s.power = &s;
	assert(!uf_inventory_valid(&p));
	s.power = NULL;
	s.supported |= UF_ANI_BIAS;
	assert(!uf_inventory_valid(&p));
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned int data = l.ext ? 7 : 3, maps, sync;
		unsigned char *row, readings[15];

		s = (struct uf_ani_source){ .max_age_ns = 2000000000ULL,
			.supported = UF_ANI_RX | UF_ANI_TX, .valid = UF_ANI_RX | UF_ANI_TX,
			.rx_mdbm = -30000, .tx_mdbm = -2000 };
		assert(uf_inventory_valid(&p));
		lab_open(&l, &p);
		maps = l.b.maps;
		s.stamp_ns = l.b.end;
		local.stamp_ns = l.b.end;
		assert(uf_ani_test(&local, NULL, l.b.end, readings) == 3);
		assert(readings[3] == 3 && readings[6] == 5 && readings[12] == 12);
		assert(uf_ani_test(&local, NULL, l.b.end + local.max_age_ns, readings) == 2 && !readings[12]);
		local.stamp_ns = l.b.end + s.max_age_ns;
		assert(uf_ani_test(&local, NULL, local.stamp_ns, readings) == 1 && readings[12] == 12);
		assert(!readings[3] && !readings[6]);
		assert(!LAB(&l, GET, 263, 1, W(0x01b3)) && !memcmp(l.r + data, defaults, 6));
		assert(!LAB(&l, GET, 287, 0, W(0x4000)));
		assert(!LAB(&l, NEXT, 287, 0, W(0x4000), W(0)));
		assert(memchr(l.r + 3, 16, 18) && memchr(l.r + 3, 17, 18));
		assert(LAB(&l, SET, 263, 1, W(0x0100), 2) == 3);
		assert(LAB(&l, SET, 263, 1, W(0x0030), 20, 60) == 3);
		assert(LAB(&l, SET, 263, 1, W(0x0003), 4, 0xfc) == 3);
		assert(LAB(&l, SET, 263, 1, W(0x0060), W(0), 70) == 3);
		if (l.ext)
			assert(LAB(&l, SET, 263, 1, W(0x01b3), 1, 0, 60, 20, 0xfc) == -EMSGSIZE);
		assert(!LAB(&l, SET, 263, 1, W(0x0033), 60, 20, 0xfc, 4));
		assert(!pm->ani.alarms && !lab_notification(pm, l.ext, &out));
		assert(l.b.maps == maps);
		assert(!LAB(&l, 0x4d, 2, 0, 0));
		/* Both halves of a mixed Set roll back on either error. */
		assert(LAB(&l, SET, 263, 1, W(0x0630), 6, 5, 64, 20) == 3);
		assert(LAB(&l, SET, 263, 1, W(0x0630), 6, 8, 12, 20) == 3);
		assert(!LAB(&l, GET, 263, 1, W(0x0630)));
		assert(!memcmp(l.r + data, (unsigned char[]){ 5, 9, 60, 20 }, 4));
		assert(!LAB(&l, SET, 263, 1, W(0x0630), 6, 8, 64, 20));
		assert(!LAB(&l, GET, 263, 1, W(0x0630)));
		assert(!memcmp(l.r + data, (unsigned char[]){ 6, 8, 64, 20 }, 4));
		assert(!LAB(&l, 0x4e, 2, 0, W(7)));
		row = l.r + 2 * l.ext;
		assert(uf_be16(row + 4) == 0xfff7 && !memcmp(row + 19, (unsigned char[]){ 60, 20 }, 2));
		assert(row[23] == 0xfc && row[24] == 4);

		/* Compare in millidecibels. Equality alone must not trip. */
		s.rx_mdbm = -32001;
		s.tx_mdbm = 2001;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, 0x4b, 2, 0, 1) && uf_be16(l.r) == 1);
		s.valid = 0;
		assert(LAB(&l, GET, 263, 1, W(0x0077)) == 9 && uf_be16(l.r + 1) == 0x0033);
		assert(pm->ani.alarms == 0x84 && !lab_notification(pm, l.ext, &out));
		s.valid = s.supported;
		s.rx_mdbm = -9999;
		s.tx_mdbm = -2001;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0044)));
		assert(lab_notification(pm, l.ext, &out) && out.bytes[l.ext ? 10 : 8] == 0x48);
		assert(!LAB(&l, 0x4c, 2, 0, W(0)));
		assert(uf_be16(l.r) == 263 && uf_be16(l.r + 2) == 1 && l.r[4] == 0x84);
		assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 255));
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r));
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && l.r[4] == 0x48);
		s.rx_mdbm = -10000;
		s.tx_mdbm = 2000;
		l.b.end += 300 * 60000000000ULL;
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data] == 1 && !pm->ani.alarms);
		assert(!lab_notification(pm, l.ext, &out));
		assert(!LAB(&l, SET, 263, 1, W(0x0100), 0));
		assert(lab_notification(pm, l.ext, &out) && out.bytes[2] == 0x10);
		assert(!out.bytes[l.ext ? 10 : 8] && !lab_notification(pm, l.ext, &out));

		/* Missing data, a sampling gap and a fault all restart the
		 * one-minute ARC timer. Only automatic release emits an AVC. */
		assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 1));
		sync = l.b.ch.mib.sync;
		l.b.end += s.max_age_ns;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data] && !pm->ani.timing);
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && pm->ani.timing);
		l.b.end += 60000000000ULL;
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data]);
		for (unsigned int i = 1; i <= 65; i++) {
			s.rx_mdbm = i == 4 ? -32001 : -32000;
			l.b.end += 1000000000ULL;
			s.stamp_ns = l.b.end;
			assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data] == (i < 65));
			assert(lab_notification(pm, l.ext, &out) == (i == 65));
		}
		assert(out.bytes[2] == 0x11 && !uf_omci_integrity(out.bytes, out.len));
		assert(!lab_notification(pm, l.ext, &out) && l.b.ch.mib.sync == sync);
		assert(!LAB(&l, 0x4f, 2, 0, 0));
		assert(!LAB(&l, GET, 263, 1, W(0x01b3)) && !memcmp(l.r + data, defaults, 6));
		s.supported = UF_ANI_RX;
		lab_open(&l, &p);
		assert(LAB(&l, SET, 263, 1, W(0x0033), 60, 20, 0xfc, 4) == 9);
		assert(uf_be16(l.r + 1) == 3 && uf_be16(l.r + 3) == 0x30);
		assert(!LAB(&l, GET, 263, 1, W(0x0030)) && uf_be16(l.r + data) == 0xffff);
	}
}

/* The signed Get field can overflow even when the provider has a
 * fresh reading. Alarm thresholds apply to the original sample. */
static void test_ani_alarm_range(void)
{
	struct uf_mib_profile p = lab_profile;
	struct uf_ani_source s;
	struct uf_omci_frame out;
	struct lab l;

	p.ani = &s;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		const unsigned char *result;

		s = (struct uf_ani_source){ .supported = UF_ANI_RX | UF_ANI_TX,
			.valid = UF_ANI_RX | UF_ANI_TX, .max_age_ns = 2000000000ULL, .rx_mdbm = -20000 };
		lab_open(&l, &p);
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, SET, 263, 1, W(0x0021), 60, 4) && !pm->ani.alarms);
		s.rx_mdbm = -65537;
		s.valid = UF_ANI_TX;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, 0x4b, 2, 0, 0) && !uf_be16(l.r));
		s.valid |= UF_ANI_RX;
		s.stamp_ns = ++l.b.end;
		result = lab_ani_result(&l, 0);
		assert(result[3] == 3 && uf_be16(result + 4) == 65536 - 17769);
		assert(LAB(&l, GET, 263, 1, W(0x0044)) == 9 && uf_be16(l.r + 1) == 4);
		assert(uf_be16(l.r + (l.ext ? 5 : 30)) == 0x40);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && uf_be16(l.r) == 263 && l.r[4] == 0x80);
		s.rx_mdbm = -65536;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0040)) && uf_be16(l.r + (l.ext ? 7 : 3)) == 0x8000);
		assert(pm->ani.alarms == 0x80);

		/* A TX crossing above the Get range also holds ARC. An expired
		 * or conflicting recovery cannot clear it. */
		s.rx_mdbm = -20000;
		s.tx_mdbm = 65535;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 0) && pm->ani.alarms == 4);
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r) && !lab_notification(pm, l.ext, &out));
		s.tx_mdbm = 0;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && pm->ani.alarms == 4);
		s.stamp_ns = ++l.b.end;
		l.b.end += s.max_age_ns;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && pm->ani.alarms == 4 && pm->ani.settings.arc);
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && !pm->ani.alarms && !pm->ani.settings.arc);
		assert(lab_notification(pm, l.ext, &out) && out.bytes[2] == 0x11);
	}
}

/* All live observations of the same power source must agree. MIB
 * Upload keeps a separate snapshot even across a later bad sample. */
static void test_ani_order(void)
{
	struct uf_ani_source power = { .max_age_ns = 2000000000ULL,
		.supported = UF_ANI_RX | UF_ANI_TX, .valid = UF_ANI_RX | UF_ANI_TX };
	struct uf_mib_profile p = lab_profile;
	struct lab l;

	p.ani = &power;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned int data = l.ext ? 7 : 3;

		lab_open(&l, &p);
		power.stamp_ns = l.b.end - 1;
		power.rx_mdbm = -31000;
		power.tx_mdbm = 1000;
		assert(!LAB(&l, SET, 263, 1, W(0x0020), 60));
		assert(!pm->ani.alarms);
		assert(LAB(&l, GET, 263, 1, W(0x0044)) == 9 && !uf_be16(l.r + 1));
		power.stamp_ns = ++l.b.end;
		assert(!LAB(&l, 0x4d, 2, 0, 0) && pm->ani.alarms == 0x80);
		power.stamp_ns--;
		power.rx_mdbm = -20000;
		assert(LAB(&l, GET, 263, 1, W(0x0044)) == 9 && !uf_be16(l.r + 1));
		assert(LAB(&l, 0x52, 263, 1, 7) == 6);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		assert(!LAB(&l, 0x4e, 2, 0, W(7)));
		assert(uf_be16(l.r + 2 * l.ext + 17) == 65536 - 15500);
		assert(!LAB(&l, 0x4d, 2, 0, 0) && !LAB(&l, 0x4e, 2, 0, W(7)));
		assert(uf_be16(l.r + 2 * l.ext + 4) == 0xffb3);
		power.stamp_ns++;
		assert(LAB(&l, GET, 263, 1, W(0x0044)) == 9 && uf_be16(l.r + 1) == 4);
		assert(uf_be16(l.r + data) == 500 && uf_be16(l.r + (l.ext ? 5 : 30)) == 0x40);
		assert(pm->ani.alarms == 0x80);
		power.stamp_ns = ++l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0044)) && !pm->ani.alarms);
		assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 1) && pm->ani.timing);
		/* A sub-second loss still breaks a one-minute quiet period. */
		l.b.end += 500000000ULL;
		uf_pm_resume(pm, l.b.end);
		assert(!pm->ani.timing && pm->ani.settings.arc && pm->ani.settings.rx_low == 60);
		assert(LAB(&l, GET, 263, 1, W(0x0040)) == 9 && !pm->ani.timing);
		power.stamp_ns = l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0040)) && pm->ani.clear_ns == l.b.end);
		power.stamp_ns = l.b.end + 1;
		assert(LAB(&l, GET, 263, 1, W(0x0040)) == 9 && !pm->ani.timing);
	}
}

static void test_ani_fec_arc(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_source src = test_meter(&meter);
	struct uf_ani_source s = { .supported = UF_ANI_RX, .valid = UF_ANI_RX,
		.max_age_ns = 2000000000ULL, .rx_mdbm = -30001 };
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 3 };
	struct uf_omci_frame out;
	struct lab l;

	src.supported = UF_PM_FEC;
	p.counters = &src;
	p.ani = &s;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;

		lab_open(&l, &p);
		s.rx_mdbm = -30001;
		s.stamp_ns = l.b.end;
		meter.sample = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision,
			.series = 1, .stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
		assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
		assert(!LAB(&l, CREATE, 312, 1, W(7)));
		assert(!LAB(&l, SET, 263, 1, W(0x01a0), 1, 0, 60));
		meter.sample.stamp_ns = ++l.b.end;
		meter.sample.total[0] = 3;
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r));
		assert(!lab_notification(pm, l.ext, &out));
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 2);
		s.rx_mdbm = -30000;
		s.stamp_ns = ++l.b.end;
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[l.ext ? 7 : 3]);
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && uf_be16(l.r) == 263 && l.r[4] == 0x80);
		assert(!LAB(&l, 0x4c, 2, 0, W(1)) && uf_be16(l.r) == 312 && l.r[4] == 0x80);
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r));
		assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 0, 0, 0));
		/* A zeroed bin is not evidence that the FEC monitor is
		 * trouble-free. Wait for two readings after synchronization. */
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[l.ext ? 7 : 3]);
		meter.sample.stamp_ns = ++l.b.end;
		assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[l.ext ? 7 : 3]);
		meter.sample.stamp_ns = ++l.b.end;
		meter.sample.total[0] += 2;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
		assert(!LAB(&l, GET, 263, 1, W(0x0100)) && !l.r[l.ext ? 7 : 3]);
		assert(lab_notification(pm, l.ext, &out) && out.bytes[2] == 0x11);
		assert(lab_notification(pm, l.ext, &out) && uf_be16(out.bytes + 4) == 263);
		assert(lab_notification(pm, l.ext, &out) && uf_be16(out.bytes + 4) == 312);
		assert(!lab_notification(pm, l.ext, &out));
		/* Lowering a limit must wait for a live sample. The next
		 * observation still counts the increment from the last one. */
		l.b.end += src.max_age_ns;
		s.stamp_ns = l.b.end;
		assert(!LAB(&l, SET, 273, 7, W(0x8000), W(0), W(2)));
		assert(!lab_notification(pm, l.ext, &out));
		meter.sample.stamp_ns = l.b.end;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
		assert(lab_notification(pm, l.ext, &out) && uf_be16(out.bytes + 4) == 312);
	}
}

static void test_self_check(void)
{
	struct lab l;
	unsigned char wire[48], code = 7;

	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_omci_frame *out = &l.b.ch.notification;
		unsigned int at = l.ext ? 11 : 9, n;

		lab_open(&l, &lab_profile);
		assert(LAB(&l, 0x52, 256, 1, 7) == 5 && !out->len);
		assert(LAB(&l, 0x52, 256, 0, 6) == 2 && !out->len);
		l.b.reg = UF_DS_STATUS;
		l.b.mask = UF_DS_LOM;
		n = lab_wire(&l, 0x52, 256, 0, &code, 1, wire);
		assert(!lab_wire_send(&l, wire, n) && out->len && out->bytes[at] == 2);
		assert(!lab_wire_send(&l, wire, n) && !out->len);
		l.b.mask = 0;
		l.b.ch.profile.image[0].valid = 0;
		n = lab_wire(&l, 0x52, 256, 0, &code, 1, wire);
		assert(!lab_wire_send(&l, wire, n) && out->len && !out->bytes[at]);
		if (many_answers()) {
			many_open(&l, 0, 0);
			assert(LAB(&l, 0x52, 6, 0, 7) == 5 && !out->len);
			n = lab_wire(&l, 0x52, 6, 0x180, &code, 1, wire);
			assert(!lab_wire_send(&l, wire, n) && out->len && out->bytes[at] == 1);
			assert(!uf_omci_integrity(out->bytes, out->len) && uf_be16(out->bytes + 4) == 6);
		}
	}
}

static void test_notification_format(void)
{
	struct lab l = { .ext = 1 };
	unsigned char wire[48];
	const unsigned char get[] = { W(0x8000) };
	unsigned int n;

	lab_open(&l, &lab_profile);
	n = lab_wire(&l, GET, 287, 0, get, sizeof(get), wire);
	wire[n - 1] ^= 1;
	assert(lab_wire_send(&l, wire, n) == -EBADMSG && !l.b.ch.extended_rx);
	wire[n - 1] ^= 1;
	assert(uf_channel_frame(&l.b.ch, &l.b.a, 10, l.b.ch.revision, 0x123, wire, n, &l.reply) == -ESTALE);
	assert(!l.b.ch.extended_rx);
	assert(!lab_wire_send(&l, wire, n) && l.b.ch.extended_rx);
	/* Baseline requests, including MIB Reset, keep the same activation. */
	l.ext = 0;
	assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0) && l.b.ch.extended_rx);
	assert(!LAB(&l, GET, 287, 0, W(0x4000)) && l.b.ch.extended_rx);
	uf_channel_clear_mib(&l.b.ch);
	assert(!l.b.ch.extended_rx && l.b.ch.profile.extended);
}

static void test_catalog(void)
{
	struct lab l;
	unsigned char table[96];
	unsigned int i, size, actions, offset, j;

	for (l.ext = 0; l.ext <= 1; l.ext++) {
		lab_open(&l, &lab_profile);
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(0)) == 3);
		assert(LAB(&l, GET, 287, 1, W(0x8000)) == 5);
		assert(!LAB(&l, GET, 287, 0, W(0xc000)));
		size = uf_be32(l.r + (l.ext ? 7 : 3));
		actions = uf_be32(l.r + (l.ext ? 11 : 7));
		assert(size > 29 && size <= sizeof(table) && !(size % 2) && actions <= 29);
		assert(!LAB(&l, NEXT, 287, 0, W(0x4000), W(0)));
		assert(memchr(l.r + 3, 29, actions) && !memchr(l.r + 3, 19, actions));
		assert(!memchr(l.r + 3, 28, actions) && !memchr(l.r + 3, 25, actions));
		for (i = offset = 0; offset < size; i++) {
			unsigned int n = size - offset;

			assert(!LAB(&l, NEXT, 287, 0, W(0x8000), W(i)));
			if (!l.ext && n > 29)
				n = 29;
			memcpy(table + offset, l.r + 3, n);
			offset += n;
		}
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(i)) == 3);
		for (i = j = 0; i < size; i += 2) {
			unsigned int entity = uf_be16(table + i);
			assert(!i || entity > uf_be16(table + i - 2));
			assert(entity != 312 && entity != 341 && entity != 280);
			j += entity == 287 || entity == 171 || entity == 256;
		}
		assert(j == 3);
		if (!l.ext) {
			l.ext = 1;
			assert(!LAB(&l, NEXT, 287, 0, W(0x8000), W(0)));
			assert(!memcmp(l.r + 3, table, size));
			assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(1)) == 3);
			l.ext = 0;
			assert(!LAB(&l, NEXT, 287, 0, W(0x8000), W(1)));
			assert(!memcmp(l.r + 3, table + 29, size - 29));
		}
		assert(LAB(&l, NEXT, 287, 0, W(0xc000), W(0)) == 3);
		assert(LAB(&l, NEXT, 287, 0, W(0x4000), W(1)) == 3);
		l.b.end += 30000000000ULL;
		assert(!LAB(&l, NEXT, 287, 0, W(0x4000), W(0)));
		l.b.end += 30000000000ULL;
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(0)) == 3);
		assert(!LAB(&l, NEXT, 287, 0, W(0x4000), W(0)));
		/* An expired table must not reappear on a backwards clock step. */
		l.b.end--;
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(0)) == 3);
		assert(LAB(&l, NEXT, 287, 0, W(0x4000), W(0)) == 3);
		l.b.end++;
		assert(LAB(&l, NEXT, 287, 0, W(0x4000), W(0)) == 3);
		assert(!LAB(&l, GET, 287, 0, W(0x8000)));
		assert(!LAB(&l, NEXT, 287, 0, W(0x8000), W(0)));
		assert(LAB(&l, NEXT, 287, 0, W(0x4000), W(0)) == 3);
		assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0));
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(0)) == 3);
		assert(!LAB(&l, GET, 287, 0, W(0x8000)));
		l.b.end += 60000000000ULL;
		assert(LAB(&l, NEXT, 287, 0, W(0x8000), W(0)) == 3);
	}
}

static int catalog_reboot(void *ctx, unsigned long long epoch, unsigned int flags)
{
	(void)ctx; (void)epoch; (void)flags;
	assert(0); /* Reading capabilities must never invoke the owner. */
	return 2;
}

/* Feed each profile from test_sequence.py through the actual OMCC. Emit one
 * hex field per Get Next, so the checker also sees split class identifiers. */
static int catalog_inventory(void)
{
	static struct lab l;
	struct pm_fixture meter = { .error = -EAGAIN };
	struct uf_pm_source counters = test_meter(&meter);
	struct uf_ani_source sensor = { .max_age_ns = 2000000000ULL };
	struct image_fixture f = { 0 };
	unsigned int ports, tconts, extended, flags, i, sizes[2];

	while (scanf("%u %u %u %u %u %u", &ports, &tconts, &extended, &l.ext,
		     &counters.supported, &flags) == 6) {
		struct uf_mib_profile p = lab_profile;
		struct uf_omci_owner owner = {
			.ctx = &f, .staging = f.bytes, .capacity = sizeof(f.bytes), .window = 2,
			.store = flags & 8 ? store_image : NULL,
			.authorize_activate = flags & 16 ? approve_image : NULL,
			.commit = flags & 32 ? commit_image : NULL,
			.authorize_reboot = flags & 64 ? catalog_reboot : NULL,
			.confirmed = flags & 128 ? NULL : no_restart,
		};

		p.extended = extended;
		p.tconts = tconts;
		p.queues = 4; /* Only upstream queues, valid for either UNI. */
		if (!ports)
			p.queue = NULL;
		if (!(ports & 1))
			p.ethernet = p.ethernet_type = 0;
		if (!(ports & 2))
			p.veip = 0;
		p.counters = counters.supported ? &counters : NULL;
		sensor.supported = (flags & 1 ? UF_ANI_TEMPERATURE : 0) | (flags & 2 ? UF_ANI_RX : 0) |
			(flags & 4 ? UF_ANI_TX : 0);
		p.ani = sensor.supported ? &sensor : NULL;
		p.management = &owner;
		assert(uf_inventory_valid(&p) && uf_subscriber_tcont(&p, 0x8001));
		lab_open(&l, &p);
		assert(!LAB(&l, GET, 287, 0, W(0xc000)) && uf_be16(l.r + 1) == 0xc000);
		sizes[0] = uf_be32(l.r + (l.ext ? 7 : 3));
		sizes[1] = uf_be32(l.r + (l.ext ? 11 : 7));
		printf("%u %u", sizes[0], sizes[1]);
		for (i = 0; i < 2; i++) {
			unsigned int mask = 0x8000U >> i, left = sizes[i], index = 0;

			assert(left && left <= 96);
			while (left) {
				unsigned int j, n = l.ext || left < 29 ? left : 29;

				assert(!LAB(&l, NEXT, 287, 0, W(mask), W(index)));
				assert(uf_be16(l.r + 1) == mask);
				if (l.ext)
					assert(uf_be16(l.r - 2) == 3 + n);
				putchar(' ');
				for (j = 0; j < n; j++)
					printf("%02x", l.r[3 + j]);
				for (; !l.ext && j < 29; j++)
					assert(!l.r[3 + j]);
				left -= n;
				index++;
			}
			assert(LAB(&l, NEXT, 287, 0, W(mask), W(index)) == 3);
		}
		putchar('\n');
	}
	return !feof(stdin);
}

static void test_pm(void)
{
	static const unsigned long long fec[] = { 4, 17, 42, 1024, 1 };
	static const unsigned long long large[] = { ~0ULL, 18, 42, 1024, ~0ULL };
	static const unsigned long long gem[] = { 3, 4, 0x100000002ULL, 0x300000004ULL };
	unsigned char thresholds[28] = { 0, 0, 0, 4, 0, 0, 0, 18, 0, 0, 0, 42 };
	struct uf_mib_profile profile = lab_profile;
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source counters = test_meter(&meter);
	struct lab l;

	profile.counters = &counters;
	counters.supported = 16;
	assert(!uf_inventory_valid(&profile));
	counters.supported = UF_PM_ALL;
	counters.read = NULL;
	assert(!uf_inventory_valid(&profile) && !uf_pm_sources(&profile));
	counters.read = read_meter;
	counters.max_age_ns = UF_PM_PERIOD;
	assert(!uf_inventory_valid(&profile));
	counters = test_meter(&meter);
	assert(uf_inventory_valid(&profile));
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned int n, start = l.ext ? 7 : 3;
		unsigned long long packets[14] = { 0 };

		/* G.988 clause 9 and I.4. Resolve a threshold ID by existence.
		 * The same number in the limit field can disable the TCA. */
		for (unsigned int i = 0; i < 2; i++) {
			unsigned int id = i ? 0xffff : 0;
			unsigned char limits[28] = { 0 };
			struct uf_omci_frame out;

			lab_open(&l, &profile);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision,
				.series = 1, .stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!LAB(&l, CREATE, 312, 1, W(id)));
			assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 12, 0, 0));
			assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
			s->stamp_ns = ++l.b.end;
			s->total[0] = 4;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x6000)));
			assert(uf_be16(l.r + start) == id && uf_be32(l.r + start + 2) == 4);
			assert(!lab_notification(pm, l.ext, &out)); /* Missing profile. */
			uf_put16(limits + 2, id);
			assert(!lab_send(&l, CREATE, 273, id, limits, sizeof(limits)));
			assert(!lab_send(&l, CREATE, 274, id, limits, sizeof(limits)));
			assert(!lab_notification(pm, l.ext, &out)); /* Disabled limit. */
			assert(!LAB(&l, SET, 273, id, W(0x8000), W(0), W(4)));
			assert(lab_notification(pm, l.ext, &out) && uf_be16(out.bytes + 4) == 312);
			assert(!lab_notification(pm, l.ext, &out));
			assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		}

		lab_open(&l, &profile);
		*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
					   .stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
		assert(!lab_send(&l, CREATE, 273, 7, thresholds, sizeof(thresholds)));
		assert(!LAB(&l, CREATE, 312, 1, W(7)));
		assert(LAB(&l, NEXT, 273, 7, W(0x8000), W(0)) == 3);
		assert(LAB(&l, NEXT, 273, 0, W(0x8000), W(0)) == 5);
		assert(LAB(&l, NEXT, 312, 1, W(0x8000), W(0)) == 3);
		assert(LAB(&l, NEXT, 312, 2, W(0x8000), W(0)) == 5);
		assert(!uf_be16(l.r + 1) && (!l.ext || l.reply.len == 17));
		assert(LAB(&l, CREATE, 312, 1, W(7)) == 7);
		assert(LAB(&l, CREATE, 312, 2, W(7)) == 3);
		assert(LAB(&l, CREATE, 341, 7, W(0)) == 3);
		assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 12, 14, 59));
		assert(pm->boundary == l.b.end + 1000000000ULL);
		assert(LAB(&l, 0x5c, 312, 1, W(0xfe00)) == 9 && uf_be16(l.r + 1) == 0xc000);
		assert(uf_be16(l.r + (l.ext ? 5 : 30)) == 0x3e00);
		s->stamp_ns = ++l.b.end;
		memcpy(s->total, fec, sizeof(fec));
		assert(LAB(&l, GET, 312, 1, W(0xfe00)) == 9 && uf_be16(l.r + 1) == 0xc000);
		assert(!LAB(&l, 0x5c, 312, 1, W(0xfe00)));
		assert(!l.r[start] && uf_be16(l.r + start + 1) == 7);
		assert(uf_be32(l.r + start + 3) == 4 && uf_be16(l.r + start + 19) == 1);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		s->stamp_ns = ++l.b.end;
		memcpy(s->total, large, sizeof(large));
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2200)));
		assert(uf_be32(l.r + start) == ~0U && uf_be16(l.r + start + 4) == 65535);
		l.b.end = pm->boundary;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)));
		assert(uf_be16(l.r) == 312 && uf_be16(l.r + 2) == 1 && l.r[4] == 0xa0);
		assert(!LAB(&l, 0x4b, 2, 0, 1) && !uf_be16(l.r));
		assert(!LAB(&l, GET, 312, 1, W(0xa000)) && l.r[start] == 1 &&
		       uf_be32(l.r + start + 1) == ~0U);
		assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9 && !uf_be16(l.r + 1));
		assert(!LAB(&l, 0x4d, 2, 0, 0));
		n = uf_be16(l.r);
		assert(!LAB(&l, SET, 312, 1, W(0x4000), W(0)));
		assert(!LAB(&l, 0x4e, 2, 0, W(n - 1)));
		assert(uf_be16(l.r + 2 * l.ext) == 312 && uf_be16(l.r + 6 + 2 * l.ext) == 7);
		l.b.end += 255 * UF_PM_PERIOD;
		assert(LAB(&l, GET, 312, 1, W(0xa000)) == 9 && !l.r[start] && uf_be16(l.r + 1) == 0x8000);
		lab_gem(&l, 1, 1);
		*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
			.stamp_ns = l.b.end, .entity = 341, .id = 7, .gem = l.b.ch.path.gem, .count = 4 };
		assert(!LAB(&l, CREATE, 341, 7, W(0)));
		assert(LAB(&l, DELETE, 268, 7, 0) == 6);
		s->stamp_ns = ++l.b.end;
		memcpy(s->total, gem, sizeof(gem));
		assert(!LAB(&l, 0x5c, 341, 7, W(0x0c00)));
		assert(uf_be32(l.r + start) == 1 && uf_be32(l.r + start + 12) == 4);
		assert(!lab_bridge(&l, 1) && !lab_port(&l, 3, 1, 1, 1, LAB_UNI));
		for (unsigned int cls = 321; cls <= 322; cls++) {
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = cls, .id = 3, .count = 14 };
			packets[13] = cls;
			assert(!LAB(&l, CREATE, cls, 3, W(7)));
			assert(LAB(&l, DELETE, 47, 3, 0) == 6);
			s->stamp_ns = ++l.b.end;
			memcpy(s->total, packets, sizeof(packets));
			assert(!LAB(&l, 0x5c, cls, 3, W(1)) && uf_be32(l.r + start) == cls);
			assert(LAB(&l, 0x5c, cls, 3, W(0xffff)) == (l.ext ? 0 : 3));
		}
		assert(!LAB(&l, DELETE, 312, 1, 0));
		assert(LAB(&l, 0x5c, 312, 1, W(0x8000)) == 5);
		assert(!LAB(&l, 0x4f, 2, 0, 0));
		assert(uf_pm_slot(pm, 341, 7) == UF_PM_SLOTS);
	}
}

/* The list used by Get All Alarms Next is independent of both live
 * notifications and MIB Upload, including their inactivity timers. */
static void test_alarm_audit(void)
{
	const unsigned long long minute = 60000000000ULL;
	struct uf_ani_source power = {
		.max_age_ns = 2000000000ULL, .supported = UF_ANI_RX, .valid = UF_ANI_RX,
	};
	struct uf_mib_profile profile = lab_profile;
	struct uf_omci_frame out;
	struct lab l;
	unsigned int i;

	profile.ani = &power;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned char wire[48], index[2] = { 0 };
		unsigned int n;

		lab_open(&l, &profile);
		power.stamp_ns = l.b.end;
		power.rx_mdbm = -31000;
		assert(!LAB(&l, SET, 263, 1, W(0x0020), 60));
		assert(lab_notification(pm, l.ext, &out) && pm->sequence == 1);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1 && !pm->sequence);
		assert(!lab_send(&l, 0x4d, 2, 0, lab_empty, 0) && uf_be16(l.r));
		power.stamp_ns = ++l.b.end;
		power.rx_mdbm = -20000;
		assert(!LAB(&l, GET, 263, 1, W(0x0040)));
		assert(lab_notification(pm, l.ext, &out) && pm->sequence == 1 && !pm->ani.reported);
		l.b.end += minute - 2;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && uf_be16(l.r) == 263 && uf_be16(l.r + 2) == 1);
		assert(l.r[4] == 0x80 && l.reply.len == (l.ext ? 46U : 48U));
		for (i = 5; i < 32; i++)
			assert(!l.r[i]);
		l.b.end++;
		assert(!LAB(&l, 0x4e, 2, 0, W(0)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		assert(!LAB(&l, 0x4c, 2, 0, W(65535)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		l.ext ^= 1;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		l.ext ^= 1;
		n = lab_wire(&l, 0x4c, 2, 0, index, sizeof(index), wire);
		assert(!lab_wire_send(&l, wire, n) && l.reply.bytes[l.ext ? 14 : 12] == 0x80);
		l.b.end += minute - 1;
		assert(!lab_wire_send(&l, wire, n) && l.reply.bytes[l.ext ? 14 : 12] == 0x80);
		/* A repeated TCI and out-of-range indices cannot renew a copy. */
		assert(!LAB(&l, 0x4c, 2, 0, W(1)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		l.b.end++;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && !pm->alarms && pm->sequence == 1);
		if (l.ext)
			assert(l.reply.len == 14);
		else
			for (i = 0; i < 32; i++)
				assert(!l.r[i]);
		power.stamp_ns = l.b.end;
		power.rx_mdbm = -31000;
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1 && !pm->sequence);
		l.b.end--;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && !pm->alarms);
		l.b.end++;
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
		assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0));
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
		assert(lab_notification(pm, l.ext, &out) && pm->sequence == 1 && !pm->ani.reported);
	}
}

static int alarm_meter(void *ctx, unsigned int entity, unsigned int id, struct uf_pm_sample *out)
{
	struct pm_fixture *meters = ctx;

	assert(entity == 312 || entity == 322 || entity == 321);
	return read_meter(&meters[entity == 312 ? 0 : entity == 322 ? 1 : 2], entity, id, out);
}

/* ARC applies to the ANI and its FEC monitor only. Remove the monitors
 * before Get All Alarms Next so the response must use the frozen list. */
static int alarm_inventory(void)
{
	static const unsigned int classes[] = { 312, 322, 321 };
	static struct lab l;
	struct pm_fixture meters[3] = { 0 };
	struct uf_pm_source src = test_meter(meters);
	struct uf_ani_source power = { .supported = UF_ANI_RX, .valid = UF_ANI_RX,
		.max_age_ns = 2000000000ULL, .rx_mdbm = -31000 };
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 3 };
	unsigned int next_ext, arc, mode, ethernet, index, delay;

	src.read = alarm_meter;
	p.counters = &src;
	p.ani = &power;
	while (scanf("%u %u %u %u %u %u %u", &l.ext, &next_ext, &arc, &mode, &ethernet, &index, &delay) == 7) {
		unsigned int count, n, monitors = ethernet ? 3 : 1;

		src.supported = UF_PM_FEC | (ethernet ? UF_PM_DOWN | UF_PM_UP : 0);
		lab_open(&l, &p);
		if (ethernet)
			assert(!lab_bridge(&l, 1) && !lab_port(&l, 3, 1, 1, 1, LAB_UNI));
		assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
		for (unsigned int i = 0; i < monitors; i++) {
			struct uf_pm_sample *s = &meters[i].sample;

			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision,
				.series = 1, .stamp_ns = l.b.end, .entity = classes[i], .id = i ? 3 : 1,
				.count = i ? 14 : 5 };
			assert(!LAB(&l, CREATE, s->entity, s->id, W(7)));
			s->stamp_ns = ++l.b.end;
			s->total[0] = 3;
		}
		power.stamp_ns = l.b.end;
		assert(!LAB(&l, SET, 263, 1, W(0x01a0), arc, 255, 60));
		assert(!LAB(&l, 0x4b, 2, 0, mode));
		count = uf_be16(l.r);
		for (unsigned int i = 0; i < monitors; i++)
			assert(!lab_send(&l, DELETE, classes[i], i ? 3 : 1, lab_empty, 0));
		assert(!LAB(&l, SET, 263, 1, W(0x0020), 0xff));
		l.b.end += delay * 1000000ULL;
		l.ext = next_ext;
		assert(!LAB(&l, 0x4c, 2, 0, W(index)));
		n = l.ext ? uf_be16(l.r - 2) : 32;
		assert(!n || n == 32);
		printf("%u %u %u %u %u\n", count, n, n ? uf_be16(l.r) : 0,
		       n ? uf_be16(l.r + 2) : 0, n ? l.r[4] : 0);
		for (unsigned int i = 5; i < n; i++)
			assert(!l.r[i]);
	}
	return !feof(stdin);
}

static void test_pm_reset(void)
{
	struct pm_fixture meter = { .error = -EAGAIN };
	struct uf_pm_source counters = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	struct uf_pm_notice event;
	struct uf_omci_frame out;
	struct lab l;

	p.counters = &counters;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned long long boundary;

		lab_open(&l, &p);
		assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 12, 14, 59));
		boundary = pm->boundary;
		l.b.end = boundary;
		assert(!LAB(&l, CREATE, 312, 1, W(0)));
		assert(pm->interval == 1 && pm->boundary == boundary + UF_PM_PERIOD);
		pm->bin[0].alarms = 0x80;
		pm->sequence = 254;
		assert(uf_pm_prepare(pm, l.ext, &out, &event));
		uf_pm_submitted(pm, &event, 14);
		assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0));
		assert(!l.b.ch.mib.sync && pm->sequence == 255 && pm->pending.slot == UF_PM_RETIRED_SLOT);
		assert(!LAB(&l, CREATE, 312, 1, W(0)));
		assert(!LAB(&l, GET, 312, 1, W(0x8000)) && l.r[l.ext ? 7 : 3] == 1);
		assert(pm->boundary == boundary + UF_PM_PERIOD && !pm->bin[0].alarms);
		uf_pm_confirm(pm, 14);
		assert(pm->sequence == 255 && !pm->bin[0].reported && !lab_notification(pm, l.ext, &out));
		pm->bin[0].alarms = 0x40;
		assert(lab_notification(pm, l.ext, &out) && pm->sequence == 1);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && !pm->sequence && uf_be16(l.r) == 1);
		assert(!lab_send(&l, DELETE, 312, 1, lab_empty, 0));
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && uf_be16(l.r) == 312 && l.r[4] == 0x40);
		assert(!LAB(&l, 0x4b, 2, 0, 0) && !uf_be16(l.r));
		assert(!LAB(&l, 0x4c, 2, 0, W(0)) && (l.ext ? l.reply.len == 14 : !uf_be32(l.r)));
	}
}

static void test_pm_pending(void)
{
	struct uf_pm pm = { 0 };
	struct uf_pm_notice event;
	struct uf_omci_frame out;
	unsigned char request[40] = { 0, 1, DELETE, 10, W(312), W(1) }, reply[32] = { 0 };

	pm.control[0] = (struct uf_pm_control){ .entity = 312, .id = 1 };
	pm.bin[0].alarms = 0x80;
	assert(uf_pm_prepare(&pm, 0, &out, &event));
	uf_pm_submitted(&pm, &event, 11);
	assert(!uf_pm_prepare(&pm, 0, &out, &event));
	uf_pm_confirm(&pm, 10);
	assert(pm.sequence == 1 && !pm.bin[0].reported);
	pm.boundary = UF_PM_PERIOD;
	uf_pm_tick(&pm, pm.boundary, &(struct uf_pm_source){ .max_age_ns = 1000000000ULL });
	pm.bin[0].alarms = 0x80;
	uf_pm_confirm(&pm, 11);
	assert(pm.bin[0].clearing && pm.sequence == 1);
	assert(lab_notification(&pm, 0, &out) && !out.bytes[8] && pm.sequence == 2);
	assert(lab_notification(&pm, 0, &out) && out.bytes[8] == 0x80 && pm.sequence == 3);
	uf_pm_sync(&pm, UF_PM_PERIOD, 0);
	assert(uf_pm_prepare(&pm, 1, &out, &event) && !out.bytes[10]);
	uf_pm_submitted(&pm, &event, 12);
	assert(uf_pm_request(&pm, 0xfe00, 1, request, 0, reply, 1) == 1 && !reply[0]);
	request[2] = CREATE;
	assert(uf_pm_request(&pm, 0xfe00, 1, request, 2, reply, 1) == 1 && !reply[0]);
	pm.bin[0].alarms = 0x40;
	uf_pm_confirm(&pm, 12);
	assert(pm.sequence == 4 && !pm.bin[0].reported);
	assert(uf_pm_prepare(&pm, 1, &out, &event) && out.bytes[10] == 0x40);
	uf_pm_submitted(&pm, &event, 13);
	request[2] = 0x4b;
	assert(uf_pm_alarms(&pm, UF_PM_PERIOD + 1, request, reply, 1) == 2);
	uf_pm_confirm(&pm, 13);
	assert(!pm.sequence && pm.bin[0].reported == 0x40 && !lab_notification(&pm, 1, &out));
	/* The acknowledgement of an old assertion cannot mark a newly
	 * created monitor with the same instance number as reported. */
	pm.bin[0].alarms = 0xc0;
	assert(uf_pm_prepare(&pm, 1, &out, &event));
	uf_pm_submitted(&pm, &event, 14);
	request[2] = DELETE;
	assert(uf_pm_request(&pm, 0xfe00, 1, request, 0, reply, 1) == 1 && !reply[0]);
	request[2] = CREATE;
	assert(uf_pm_request(&pm, 0xfe00, 1, request, 2, reply, 1) == 1 && !reply[0]);
	uf_pm_confirm(&pm, 14);
	assert(pm.sequence == 1 && !pm.bin[0].reported && !lab_notification(&pm, 1, &out));
}

/* A cumulative snapshot exactly on the 15-minute boundary closes one
 * interval and establishes the next reference without losing a delta. */
static void test_pm_boundary(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile profile = lab_profile;
	struct lab l;

	source.supported = UF_PM_FEC;
	profile.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 10; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int start = l.ext ? 7 : 3;

			lab_open(&l, &profile);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!LAB(&l, CREATE, 312, 1, W(0)));
			s->stamp_ns = l.b.end = pm->boundary - 1000000000ULL;
			s->total[0] = 899;
			s->total[1] = 1;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + start) == 899);
			s->stamp_ns = l.b.end = pm->boundary;
			s->total[0]++;
			switch (kind) {
			case 1: s->stamp_ns = ++l.b.end; break;
			case 2: s->series++; s->total[0] = 0; break;
			case 3: s->total[1]--; break;
			case 4: s->revision++; break;
			case 5: s->stamp_ns++; break;
			case 6: s->stamp_ns = ++l.b.end; s->total[1]--; break;
			case 7: l.b.end += source.max_age_ns; break;
			case 8: s->stamp_ns--; s->total[1]--; break;
			case 9: s->stamp_ns--; s->series++; break;
			}
			assert(!LAB(&l, GET, 312, 1, W(0x2000)));
			assert(uf_be32(l.r + start) == (kind ? 899U : 900U));
			s->stamp_ns = ++l.b.end;
			s->total[0]++;
			assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == (kind > 2 ? 9 : 0));
			if (kind <= 2)
				assert(uf_be32(l.r + start) == 1);
		}
}

static void test_pm_samples(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile profile = lab_profile;
	struct lab l;

	source.supported = UF_PM_GEM;
	profile.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		struct uf_pm_bin *b = &pm->bin[0];
		struct uf_pm_sample saved;
		unsigned int n, start = l.ext ? 7 : 3;

		lab_open(&l, &profile);
		lab_gem(&l, 1, 1);
		*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 2,
			.stamp_ns = l.b.end, .entity = 341, .id = 7, .gem = l.b.ch.path.gem, .count = 4,
			.total = { 100, 200, 300, 400 } };
		assert(!LAB(&l, CREATE, 341, 7, W(0)));
		n = meter.reads;
		assert(LAB(&l, 0x5c, 341, 7, W(0)) == 3 && meter.reads == n);
		assert(!LAB(&l, 0x5c, 341, 7, W(0xc000)) && meter.reads == n);
		assert(LAB(&l, 0x5c, 341, 7, W(0xfc00)) == (l.ext ? 9 : 3));
		assert(meter.reads == n + l.ext);
		assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
		s->stamp_ns = ++l.b.end;
		s->total[0] += 7;
		n = meter.reads;
		assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 7);
		assert(meter.reads == n + 1); /* Duplicate TCI replays the response. */
		assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 7);
		saved = *s;
		for (unsigned int i = 0; i < 13; i++) {
			*s = saved;
			s->stamp_ns = ++l.b.end;
			s->total[0] += 2;
			switch (i) {
			case 0: s->epoch++; break;
			case 1: s->revision++; break;
			case 2: s->entity++; break;
			case 3: s->id++; break;
			case 4: s->gem++; break;
			case 5: s->count--; break;
			case 6: s->series = 0; break;
			case 7: s->series--; break;
			case 8: s->stamp_ns++; break;
			case 9: s->stamp_ns = saved.stamp_ns - 1; break;
			case 10: s->stamp_ns = saved.stamp_ns; break;
			case 11: s->total[3]--; break;
			case 12: meter.error = -EIO; break;
			}
			assert(LAB(&l, 0x5c, 341, 7, W(0x6001)) == 9);
			assert(uf_be16(l.r + 1) == 0x4000 && !uf_be16(l.r + start));
			assert(uf_be16(l.r + (l.ext ? 3 : 28)) == 1);
			assert(uf_be16(l.r + (l.ext ? 5 : 30)) == 0x2000);
			assert(!b->usable && b->last.stamp_ns == saved.stamp_ns && b->accumulating[0] == 7);
		}
		meter.error = 0;
		l.b.end = s->stamp_ns + source.max_age_ns;
		assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9 && b->accumulating[0] == 7);
		s->stamp_ns = l.b.end;
		assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 9);
		s->series++;
		s->stamp_ns = ++l.b.end;
		s->total[0] = 1;
		assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
		s->stamp_ns = pm->boundary - 1;
		l.b.end = s->stamp_ns;
		s->total[0] += 3;
		assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 12);
		l.b.end++;
		assert(!LAB(&l, GET, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 12);
		/* Changing the GEM through Set retires old history even when
		 * the source still returns the previous port's sample. */
		assert(LAB(&l, SET, 268, 7, W(0x8000), W(0x123)) == 3);
		assert(!LAB(&l, GET, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 12);
		l.b.expected_gem = 0x556;
		assert(!LAB(&l, SET, 268, 7, W(0x8000), W(0x556)));
		assert(LAB(&l, GET, 341, 7, W(0x2000)) == 9 && !b->history);
		s->gem = 0x556;
		s->revision = l.b.ch.revision;
		s->stamp_ns = ++l.b.end;
		s->total[0] = 900;
		assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
		s->stamp_ns = l.b.end = pm->boundary - source.max_age_ns;
		s->total[0]++;
		assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + start) == 1);
		l.b.end = pm->boundary;
		assert(LAB(&l, GET, 341, 7, W(0x2000)) == 9);
		assert(!LAB(&l, DELETE, 341, 7, 0));
		n = meter.reads;
		assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 5 && meter.reads == n);

		many_open(&l, MANY_VID(0), 2);
		many_base(&l);
		for (unsigned int i = 0; i < 2; i++)
			for (unsigned int j = 0; j < MANY_STEPS; j++)
				assert(!many_step(&l, i, j));
		assert(l.b.ch.path.gem == MANY_GEM(0));
		l.b.ch.profile.counters = &source;
		*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
			.stamp_ns = l.b.end, .entity = 341, .id = MANY_CTP(1), .gem = MANY_GEM(1),
			.count = 4, .total = { 500 } };
		assert(!LAB(&l, CREATE, 341, s->id, W(0)));
		s->gem = MANY_GEM(0);
		s->stamp_ns = ++l.b.end;
		s->total[0] = 2000;
		assert(LAB(&l, 0x5c, 341, s->id, W(0x2000)) == 9);
		s->gem = MANY_GEM(1);
		s->stamp_ns = ++l.b.end;
		s->total[0] = 512;
		assert(!LAB(&l, 0x5c, 341, s->id, W(0x2000)) && uf_be32(l.r + start) == 12);
		assert(!LAB(&l, 0x4f, 2, 0, 0));
		n = meter.reads;
		assert(LAB(&l, 0x5c, 341, s->id, W(0x2000)) == 5 && meter.reads == n);
	}
}

int main(int argc, char **argv)
{
	struct bench b;

	if (argc == 2 && !strcmp(argv[1], "--sequence"))
		return replay_sequence();
	if (argc == 2 && !strcmp(argv[1], "--subscriber"))
		return subscriber_inventory();
	if (argc == 2 && !strcmp(argv[1], "--catalog"))
		return catalog_inventory();
	if (argc == 2 && !strcmp(argv[1], "--alarms"))
		return alarm_inventory();
	if (argc == 2 && !strcmp(argv[1], "--pm-clock"))
		return pm_clock_inventory();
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
	test_omci_time_and_alarms(&(struct uf_mib_profile){
		.present = 1, .extended = 1, .unit = 255, .security = 1,
		.image = { { "LAB-A", 1, 1, 1 }, { "LAB-B", 0, 0, 1 } }
	});
	test_omci_time_and_alarms(&lab_profile);
	test_set_table();
	test_pm();
	test_pm_samples();
	test_pm_boundary();
	test_pm_cached_close();
	test_pm_series();
	test_pm_revision();
	test_pm_arc();
	test_pm_final_alert();
	test_pm_pending();
	test_pm_reset();
	test_alarm_audit();
	test_notification_format();
	test_catalog();
	test_self_check();
	test_ani_optics();
	test_ani_local_order();
	test_ani_alarms();
	test_ani_alarm_range();
	test_ani_order();
	test_ani_fec_arc();
	test_image_protocol();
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
