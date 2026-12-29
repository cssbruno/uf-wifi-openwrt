// SPDX-License-Identifier: GPL-2.0-only
/* The laser switch: which texts are orders, and what it does with the owner
 * of the line. panel_code.h is rtl9607c_panel.c without its headers. */
#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#define memzero_explicit(p, n) memset(p, 0, n)
#include "rtl9607c_panel.h"
#include "test_panel_model.h"
#define HEX "00ff3031323334353637"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#include "panel_code.h"

/* One owner of the line, driven only through the three calls. */
static struct { int reads, read_error, opens, ons, offs, closes, open_error, order_error, close_error; bool stage_left, expect_password; } owner;
static struct net_device lan = { 9 };
static struct dsa_port cpu = { &lan };
static struct dsa_switch ds = { &cpu };
static struct uf_controller ctl = { { 1 } };
static struct rtl960x_dsa sw = { &ds, &sw, &ctl, NULL };
/* The packet buffer: two resets and one reservation, from probe to the end. */
static struct { struct reset_control block, clock; int missing, error, held; bool running; } pbo;

struct reset_control *reset_control_get_shared(struct device *dev, const char *name)
{
	struct reset_control *r = !strcmp(name, "ponpbo") ? &pbo.block : &pbo.clock;

	assert(dev == &sw && (r == &pbo.block || !strcmp(name, "ponpbo2")) && !owner.opens);
	if (pbo.missing == 1 + (r == &pbo.clock))
		return (void *)(intptr_t)-ENOENT;
	r->gets++;
	return r;
}

void reset_control_put(struct reset_control *r) { r->puts++; }

int uf_ponip_reserve(struct uf_ponip *p, struct device *dev, struct regmap *map)
{
	assert(dev == &sw && map == sw.map && p->block == &pbo.block && p->clock == &pbo.clock && !p->up);
	if (pbo.error)
		return pbo.error;
	pbo.held++;
	p->up = &pbo;
	return 0;
}

int uf_ponip_release(struct uf_ponip *p)
{
	if (pbo.running)
		return -EBUSY;
	pbo.held -= !!p->up;
	p->up = NULL;
	return 0;
}

int uf_fiber_open(struct uf_fiber *f, struct uf_controller *c, const struct uf_fiber_board *board,
		  const struct uf_fiber_service *service)
{
	assert(!sim.rtnl && sim.mutex && c == &ctl && board->dev == &sw && board->lower == &lan);
	assert(!board->lane && !board->channel && !f->line.stage);
	assert(board->packet && board->packet->up == &pbo);
	assert(service->vid == 600 && service->priority == (owner.expect_password ? 5U : 0U));
	assert(!!service->password == owner.expect_password);
	if (owner.expect_password)
		assert(!memcmp(service->password, "\0\xff" "01234567", UF_FIBER_PASSWORD));
	/* The copy read at probe, never a new read of the flash. */
	assert(board->reference && board->reference->read == 1 && owner.reads == 1);
	owner.opens++;
	f->line.stage = !owner.open_error ? UF_UP_OPEN : owner.stage_left ? UF_UP_PINS : UF_UP_CLOSED;
	return owner.open_error;
}

int uf_fiber_order(struct uf_fiber *f, bool up)
{
	assert(sim.rtnl && sim.mutex);
	if (f->line.stage != UF_UP_OPEN)
		return -ENODEV;
	up ? owner.ons++ : owner.offs++;
	if (up && !owner.order_error)
		f->line.session.phase = UF_S_ATTACHED;
	return up ? owner.order_error : 0;
}

int uf_fiber_close(struct uf_fiber *f)
{
	assert(!sim.rtnl && sim.mutex && f->line.stage);
	owner.closes++;
	if (!owner.close_error)
		memset(f, 0, sizeof(*f));
	return owner.close_error;
}

int uf_ctl_profile(struct uf_europa *out)
{
	assert(!sim.mutex && !sim.rtnl && !out->read);
	owner.reads++;
	out->read = 1;
	return owner.read_error;
}

static void setup_with(int read_error)
{
	memset(&owner, 0, sizeof(owner));
	owner.read_error = read_error;
	sim.allowed = true;
	cpu.conduit = &lan;
	rtl9607c_panel_debugfs(&sw, &sw);
	assert(sim.panel && sim.remove && !sim.freed && !owner.opens && owner.reads == 1);
}

static void setup(void)
{
	setup_with(0);
}

static void teardown(bool freed)
{
	sim.remove(sim.panel);
	assert(!sim.reboot && !sim.file && !sim.mutex && !sim.rtnl && sim.freed == freed);
	if (!freed)
		free(sim.panel);
	/* Everything is given back, or nothing. */
	assert(!freed || (!pbo.held && pbo.block.gets == pbo.block.puts && pbo.clock.gets == pbo.clock.puts));
	assert(freed || pbo.held);
	memset(&sim, 0, sizeof(sim));
	memset(&pbo, 0, sizeof(pbo));
}

static int order(const char *text)
{
	struct seq_file seq = { sim.panel, "" };
	struct file file = { &seq };
	loff_t pos = 0;
	ssize_t n = uf_panel_write(&file, text, strlen(text), &pos);

	assert(!sim.mutex && !sim.rtnl && (n < 0 || n == (ssize_t)strlen(text)));
	return n < 0 ? n : 0;
}

static bool shows(const char *text)
{
	struct seq_file seq = { sim.panel, "" };

	assert(!uf_panel_show(&seq, NULL) && !sim.mutex && !sim.rtnl);
	return !strncmp(text, "fiber=", 6) ? !strcmp(seq.text, text) : !!strstr(seq.text, text);
}

/* The page asks while the session powers the line up or down under RTNL. */
static void check_reading(void)
{
	static const char * const state[] = {
		[UF_S_IDLE] = "state=ended ", [UF_S_WAIT] = "state=waiting ",
		[UF_S_ATTACHED] = "state=receiving ", [UF_S_RUN] = "state=running ",
	};
	struct uf_panel *p;
	struct seq_file seq;
	int phase, cause;

	setup();
	seq.private = p = sim.panel;
	sim.starting = true;
	assert(shows("fiber=v1 state=off error=0 ended=0 restarts=0 releases=0 registration=1 last=none\n"));
	sim.starting = false;
	assert(!order("laser-on vlan=600\n"));
	sim.starting = true;
	for (phase = UF_S_IDLE; phase <= UF_S_RUN; phase++) {
		p->fiber.line.session.phase = phase;
		assert(shows(state[phase]));
	}
	for (cause = 0; cause <= UF_TRIP_DISABLED; cause++) {
		p->fiber.line.session.cause = cause;
		assert(shows("last=") && shows(" last=none\n") == !cause);
	}
	p->fiber.line.session.phase = UF_S_WAIT;
	p->fiber.line.session.last = -67;
	p->fiber.line.session.attempts = 3;
	p->fiber.line.session.cause = UF_TRIP_SIGNAL;
	p->fiber.line.lifted = 2;
	assert(shows("fiber=v1 state=waiting error=0 ended=-67 restarts=3 releases=2 registration=1 last=signal\n"));
	/* Only another order can keep the answer back. */
	sim.ordering = true;
	assert(uf_panel_show(&seq, NULL) == -EBUSY && !sim.mutex);
	sim.ordering = sim.starting = false;
	teardown(true);
}

static void check_shutdown(void)
{
	static const char on[] = "laser-on vlan=600\n";
	const unsigned long events[] = { SYS_RESTART, SYS_HALT, SYS_POWER_OFF };
	struct uf_panel *p;
	unsigned int i;

	memset(&owner, 0, sizeof(owner));
	sim.no_notifier = true;
	rtl9607c_panel_debugfs(&sw, &sw);
	assert(!sim.reboot && !sim.file && !sim.remove && !pbo.held);
	assert(pbo.block.gets == pbo.block.puts && pbo.clock.gets == pbo.clock.puts);
	memset(&sim, 0, sizeof(sim));
	setup();
	assert(sim.reboot->notifier_call(sim.reboot, SYS_RESTART, NULL) == NOTIFY_DONE);
	assert(order(on) == -ENODEV && !owner.opens && !owner.offs && !owner.closes);
	teardown(true);
	for (i = 0; i < sizeof(events) / sizeof(*events); i++) {
		setup();
		p = sim.panel;
		assert(sim.reboot->notifier_call(sim.reboot, 99, NULL) == NOTIFY_DONE);
		assert(!order(on));
		p->fiber.line.session.phase = UF_S_RUN;
		assert(sim.reboot->notifier_call(sim.reboot, events[i], NULL) == NOTIFY_DONE);
		assert(!p->open && p->gone && pbo.held && !sim.freed);
		assert(order(on) == -ENODEV && owner.opens == 1);
		assert(sim.reboot->notifier_call(sim.reboot, events[i], NULL) == NOTIFY_DONE);
		teardown(true);
		assert(owner.offs == 1 && owner.closes == 1);
	}
	/* A failed close must retain the claim, even through device removal. */
	setup();
	p = sim.panel;
	assert(!order(on));
	owner.close_error = -ETIMEDOUT;
	assert(sim.reboot->notifier_call(sim.reboot, SYS_RESTART, NULL) == NOTIFY_DONE);
	assert(p->gone && p->open && pbo.held && !sim.freed && owner.closes == 1);
	assert(order(on) == -ENODEV);
	teardown(false);
	setup();
	owner.stage_left = true;
	owner.open_error = -EIO;
	assert(order(on) == -EIO);
	assert(sim.reboot->notifier_call(sim.reboot, SYS_RESTART, NULL) == NOTIFY_DONE);
	assert(!owner.ons && !owner.offs && owner.closes == 1);
	teardown(true);
}

static void check_switch(void)
{
	static const char on[] = "laser-on vlan=600\n", off[] = "laser-off\n";
	struct seq_file seq;
	struct file file = { &seq };
	char number[24];
	loff_t pos = 0;
	int i;

	/* Failed publication releases both resets and the packet buffer. */
	sim.no_file = true;
	rtl9607c_panel_debugfs(&sw, &sw);
	assert(sim.freed && !sim.reboot && !sim.remove && !sim.file && !pbo.held);
	assert(pbo.block.gets == pbo.block.puts && pbo.clock.gets == pbo.clock.puts);
	memset(&sim, 0, sizeof(sim));
	/* Reading and stopping never open anything. */
	setup();
	seq.private = sim.panel;
	assert(shows("state=off error=0") && !order(off) && !owner.opens && !owner.closes);
	sim.allowed = false;
	assert(order(on) == -EPERM && !owner.opens);
	sim.allowed = true;
	assert(uf_panel_write(&file, "laser-off\n\0x", 12, &pos) == -EINVAL);
	assert(uf_panel_write(&file, off, strlen(off), &pos) == (ssize_t)strlen(off));
	assert(pos == (loff_t)strlen(off));
	assert(uf_panel_write(&file, on, strlen(on), &pos) == -EINVAL && !owner.opens);
	cpu.conduit = NULL;
	assert(order(on) == -ENODEV && !owner.opens && shows("state=off error=-19"));
	cpu.conduit = &lan;
	/* On, a second time, off, and on again with a password. */
	assert(!order(on) && owner.opens == 1 && owner.ons == 1 && shows("state=receiving error=0"));
	assert(order(on) == -EBUSY && owner.opens == 1 && shows("state=receiving error=-16"));
	assert(!order(off) && owner.offs == 1 && owner.closes == 1 && shows("state=off error=0"));
	owner.expect_password = true;
	assert(!order("laser-on vlan=600 priority=5 password=" HEX "\n") && owner.opens == 2);
	teardown(true);
	assert(owner.offs == 2 && owner.closes == 2);

	/* Without the unit's data the line never opens. */
	setup_with(-EIO);
	assert(order(on) == -ENODATA && !owner.opens && shows("state=off error=-61") && !order(off));
	teardown(true);

	/* Nor without the packet buffer, whichever part is missing. */
	for (i = 0; i < 3; i++) {
		pbo.missing = i;
		pbo.error = i ? 0 : -ENOMEM;
		setup();
		assert(order(on) == -ENODATA && !owner.opens && !pbo.held && !order(off));
		teardown(true);
	}
	/* An engine that may still write keeps its memory. */
	setup();
	assert(!order(on));
	pbo.running = true;
	teardown(false);

	/* Refused before the pins, and with the pins still held. */
	setup();
	snprintf(number, sizeof(number), "error=%d ", -ETIMEDOUT);	/* 145 on MIPS */
	owner.open_error = -ENODATA;
	assert(order(on) == -ENODATA && !owner.ons && !owner.closes && shows("state=off error=-61"));
	owner.stage_left = true;
	assert(order(on) == -ENODATA && !owner.ons && shows("state=stuck error=-61") && order(on) == -EBUSY);
	assert(!order(off) && owner.closes == 1 && shows("state=off"));
	/* Refused order: closed at once. */
	owner.open_error = 0;
	owner.stage_left = false;
	owner.order_error = -EIO;
	assert(order(on) == -EIO && owner.closes == 2 && shows("state=off error=-5"));
	/* A stop without proof keeps the memory, even when the device goes. */
	owner.order_error = 0;
	owner.close_error = -ETIMEDOUT;
	assert(!order(on) && order(off) == -ETIMEDOUT && shows(number) && !shows("state=off"));
	assert(order(on) == -EBUSY);
	teardown(false);
	puts("Laser switch: no order opens twice, and no unproven stop is forgotten");
}

static int parse(const char *line, struct uf_panel_order *out)
{
	memset(out, 0xa5, sizeof(*out));
	return uf_panel_parse(line, out);
}

int main(void)
{
	static const char good[] = "laser-on vlan=600 password=" HEX "\n";
	static const char * const bad[] = {
		"", "\n", "laser-off", "laser-off \n", " laser-off\n", "laser-off\n\n", "LASER-OFF\n",
		"laser-on\n", "laser-on \n", "laser-on vlan=\n", "laser-on vlan=600", "laser-on vlan=600 \n",
		"laser-on vlan=0600\n", "laser-on vlan=00\n", "laser-on vlan=-1\n", "laser-on vlan=+1\n",
		"laser-on vlan=0x10\n", "laser-on vlan= 1\n", "laser-on vlan=1\n\n", "laser-on  vlan=1\n",
		"laser-on vlan=1 password=\n", "laser-on vlan=1 password=" HEX, "laser-on vlan=1 password=" HEX "0\n",
		"laser-on vlan=1 password=" HEX "00\n", "laser-on vlan=1 password=00FF3031323334353637\n",
		"laser-on password=" HEX " vlan=1\n", "laser-on vlan=1password=" HEX "\n",
		"laser-on vlan=1 priority=0\n", "laser-on vlan=1 priority=8\n", "laser-on vlan=1 priority=\n",
		"laser-on vlan=1 priority=5", "laser-on vlan=1 priority=05\n", "laser-on vlan=1 priority=5 \n",
		"laser-on vlan=1 priority=15\n", "laser-on vlan=1 priority=1 priority=1\n",
		"laser-on priority=1 vlan=1\n", "laser-on vlan=1 password=" HEX " priority=1\n",
	};
	static const unsigned char bytes[] = { 0, 0xff, '0', '1', '2', '3', '4', '5', '6', '7' };
	struct uf_panel_order o, before;
	unsigned int i, v, passed = 0;
	char line[UF_PANEL_LINE + 1];

	assert(!parse("laser-off\n", &o) && !o.up && !o.secret && !o.vid && !o.priority);
	assert(!parse(good, &o) && !o.priority && o.up && o.secret && o.vid == 600 && !memcmp(o.password, bytes, sizeof(bytes)));
	for (i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		int err = parse(bad[i], &o);

		memset(&before, 0xa5, sizeof(before));
		assert(err == -EINVAL && !memcmp(&o, &before, sizeof(o)));
	}
	for (v = 0; v < 70000; v++) {
		snprintf(line, sizeof(line), "laser-on vlan=%u\n", v);
		assert(parse(line, &o) == (v > UF_PANEL_LAST_VID ? -ERANGE : 0));
		assert(v > UF_PANEL_LAST_VID || (o.up && !o.secret && o.vid == v));
	}
	assert(parse("laser-on vlan=99999999999999999999\n", &o) == -ERANGE);
	for (v = 1; v < 8; v++) {
		snprintf(line, sizeof(line), "laser-on vlan=4083 priority=%u password=" HEX "\n", v);
		assert(strlen(line) < UF_PANEL_LINE && !parse(line, &o) && o.up && o.secret && o.vid == 4083);
		assert(o.priority == v && !memcmp(o.password, bytes, sizeof(bytes)));
		snprintf(line, sizeof(line), "laser-on vlan=0 priority=%u\n", v);
		assert(!parse(line, &o) && !o.secret && !o.vid && o.priority == v);
	}
	/* Every single changed or missing character. */
	for (i = 0; good[i]; i++) {
		memcpy(line, good, sizeof(good));
		for (v = 1; v < 256; v++) {
			bool digit = (v >= '0' && v <= '9') || (i >= 27 && v >= 'a' && v <= 'f');

			if (v == (unsigned char)good[i])
				continue;
			line[i] = v;
			if (parse(line, &o))
				continue;
			passed++;
			assert(digit && ((i >= 14 && i < 17 && !(i == 14 && v == '0')) || (i >= 27 && i < 47)));
		}
		memcpy(line, good, i);
		strcpy(line + i, good + i + 1);
		assert(parse(line, &o) || (i >= 14 && i < 17));
	}
	assert(passed == 8 + 9 + 9 + 20 * 15);
	check_switch();
	check_shutdown();
	check_reading();
	printf("Laser switch: 2 orders, %u other texts refused\n", (unsigned int)(sizeof(bad) / sizeof(*bad)));
	return 0;
}
