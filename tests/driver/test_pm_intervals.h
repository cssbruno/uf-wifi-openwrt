/* SPDX-License-Identifier: GPL-2.0-only */
/* Compare the interval on the wire and the driver's next deadline with the
 * offline model, including a rollover while no monitor is installed. */
static int pm_clock_inventory(void)
{
	static struct lab l;
	struct pm_fixture meter = { .error = -EAGAIN };
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned int offset, delay;

	source.supported = UF_PM_FEC;
	p.counters = &source;
	while (scanf("%u %u %u", &l.ext, &offset, &delay) == 3) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned int minutes = 15 * (offset % 4) + offset / 60;
		unsigned int data = l.ext ? 7 : 3;

		assert(l.ext <= 1 && offset < 900);
		lab_open(&l, &p);
		assert(!LAB(&l, 0x58, 256, 0, W(0), 0, 0, 23, minutes, offset % 60));
		assert(!l.r[1] && !pm->interval);
		printf("%llu", (pm->boundary - l.b.end) / 1000000ULL);
		l.b.end += (900 - offset) * 1000000000ULL - 1000000ULL;
		assert(!LAB(&l, CREATE, 312, 1, W(0)));
		assert(!LAB(&l, GET, 312, 1, W(0x8000)) && uf_be16(l.r + 1) == 0x8000);
		printf(" %u %llu", l.r[data], (pm->boundary - l.b.end) / 1000000ULL);
		l.b.end += 1000000ULL;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x8000)));
		printf(" %u %llu", l.r[data], (pm->boundary - l.b.end) / 1000000ULL);
		assert(!lab_send(&l, 0x4f, 2, 0, lab_empty, 0));
		l.b.end += delay * 1000000ULL;
		assert(!LAB(&l, CREATE, 312, 1, W(0)));
		/* Without a sample the interval is still available, but the
		 * history counter must be listed in the failed attribute mask. */
		assert(LAB(&l, GET, 312, 1, W(0xa000)) == 9 && uf_be16(l.r + 1) == 0x8000);
		assert(uf_be16(l.r + (l.ext ? 5 : 30)) == 0x2000);
		printf(" %u %llu\n", l.r[data], (pm->boundary - l.b.end) / 1000000ULL);
	}
	return !feof(stdin);
}

/* A limit can change during a failed read. Recovering the same cached
 * measurement must report the crossing without counting the delta twice. */
static void test_pm_threshold_recovery(unsigned int entity)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	struct uf_pm_notice notice;
	struct uf_omci_frame out;
	struct lab l;

	source.supported = entity == 321 ? UF_PM_DOWN : UF_PM_UP;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int recreate = 0; recreate <= 1; recreate++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int data = l.ext ? 7 : 3;
			unsigned char limits[28] = { 0, 0, 0, 15 };

			lab_open(&l, &p);
			assert(!lab_bridge(&l, 1) && !lab_port(&l, 3, 1, 1, 1, LAB_UNI));
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = entity, .id = 3, .count = 14 };
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			assert(!LAB(&l, CREATE, entity, 3, W(7)));
			s->stamp_ns = ++l.b.end;
			s->total[0] = 12;
			assert(!LAB(&l, 0x5c, entity, 3, W(0x2000)) && uf_be32(l.r + data) == 12);
			meter.error = -EAGAIN;
			assert(LAB(&l, 0x5c, entity, 3, W(0x2000)) == 9);
			if (recreate) {
				assert(!LAB(&l, DELETE, 273, 7, 0));
				limits[3] = 10;
				assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			} else {
				assert(!LAB(&l, SET, 273, 7, W(0x8000), W(0), W(10)));
			}
			assert(!uf_pm_prepare(pm, l.ext, &out, &notice));
			meter.error = 0;
			l.b.end += 300000000ULL;
			assert(!LAB(&l, 0x5c, entity, 3, W(0x2000)) && uf_be32(l.r + data) == 12);
			assert(uf_pm_prepare(pm, l.ext, &out, &notice) && out.bytes[l.ext ? 10 : 8] == 0x80);
			uf_pm_submitted(pm, &notice, 1);
			uf_pm_confirm(pm, 1);
			assert(!LAB(&l, 0x5c, entity, 3, W(0x2000)) && uf_be32(l.r + data) == 12);
			assert(!uf_pm_prepare(pm, l.ext, &out, &notice));
			assert(!LAB(&l, 0x4b, 2, 0, 0) && uf_be16(l.r) == 1);
			assert(!LAB(&l, 0x4c, 2, 0, W(0)));
			assert(uf_be16(l.r) == entity && uf_be16(l.r + 2) == 3 && l.r[4] == 0x80);
		}
}

/* Drive the same provider through time, route and counter discontinuities. */
static void test_pm_revision(void)
{
	struct uf_ani_source power = { .max_age_ns = 2000000000ULL,
		.supported = UF_ANI_RX, .valid = UF_ANI_RX, .rx_mdbm = -20000 };
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 12 };
	struct lab l;

	test_pm_threshold_recovery(321);
	test_pm_threshold_recovery(322);
	p.ani = &power;
	source.supported = UF_PM_FEC;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++) {
		struct uf_pm *pm = &l.b.ch.mib.pm;
		unsigned int data = l.ext ? 7 : 3;
		struct uf_pm_bin *b = &pm->bin[1];

		lab_open(&l, &p);
		*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
			.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
		assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
		assert(!LAB(&l, CREATE, 312, 1, W(7)));
		s->stamp_ns = ++l.b.end;
		s->total[0] = 8;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 8);
		assert(b->usable && !b->alarms);
		power.stamp_ns = l.b.end;
		assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 1) && pm->ani.timing);
		l.b.end += 10;
		assert(!LAB(&l, SET, 262, 0x8001, W(0x8000), W(0x100)));
		assert(s->revision != l.b.ch.revision);
		assert(!pm->ani.timing && pm->ani.seen);
		/* Lowering a threshold must wait for the new measurement. */
		assert(!LAB(&l, SET, 273, 7, W(0x8000), W(0), W(6)));
		assert(!b->alarms && !b->usable);
		s->revision = l.b.ch.revision;
		s->stamp_ns = l.b.end - 1;
		s->total[0] = 100;
		assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
		s->stamp_ns = ++l.b.end;
		s->total[0] = 200;
		assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9 && !b->alarms);
		s->stamp_ns = ++l.b.end;
		s->total[0] += 3;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 11);
		assert(b->alarms == 0x80);
		/* A no-op Set leaves the current source intact. */
		assert(!LAB(&l, SET, 262, 0x8001, W(0x8000), W(0x100)));
		assert(b->usable && s->revision == l.b.ch.revision);
		/* A path change exactly at rollover must close the previous
		 * bin before it clears the counter baseline for the new one. */
		s->stamp_ns = l.b.end = pm->boundary - 1;
		s->total[0]++;
		assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 12);
		l.b.end++;
		assert(!LAB(&l, CREATE, 268, 7, W(0x555), W(0x8001), 3, W(0x8002), 0, 0, W(1), 0, 0, 0));
		assert(s->revision != l.b.ch.revision && b->history && !b->usable);
		assert(!LAB(&l, GET, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 12);
		assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
	}
}

/* A continuous FEC source keeps ARC time across quarter hours. A
 * request arriving before the periodic poll must see a new crossing. */
static void test_pm_arc_poll(void)
{
	static const unsigned int minutes[] = { 14, 15, 16, 254, 255 };
	const unsigned long long sec = 1000000000ULL;
	struct uf_ani_source power = { .max_age_ns = 2 * sec,
		.supported = UF_ANI_RX, .valid = UF_ANI_RX, .rx_mdbm = -20000 };
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source src = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 10 };
	struct lab l;

	p.ani = &power;
	src.supported = UF_PM_FEC;
	p.counters = &src;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 10; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int duration = kind < 5 ? minutes[kind] : kind < 8 ? 16 : 1;
			unsigned int data = l.ext ? 7 : 3;
			unsigned long long start;

			lab_open(&l, &p);
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			start = l.b.end;
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = start, .entity = 312, .id = 1, .count = 5 };
			assert(!LAB(&l, CREATE, 312, 1, W(7)));
			/* The 16-minute case also exercises a fresh sample just
			 * after, rather than exactly on, the boundary. */
			if (kind == 2)
				start += sec / 2;
			power.stamp_ns = s->stamp_ns = l.b.end = start + sec;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, duration) && pm->ani.settings.arc);
			for (unsigned int t = 2; t <= duration * 60 + 1; t++) {
				power.stamp_ns = s->stamp_ns = l.b.end = start + t * sec;
				meter.error = kind == 5 && t == 900 ? -EIO : 0;
				if (kind == 6 && t == 900)
					s->series++;
				if (kind == 7 && t == 900)
					s->total[0] = 10;
				if (kind >= 8 && t == 61) {
					unsigned int reads = meter.reads;

					s->total[0] = 10;
					if (kind == 8)
						assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data]);
					else
						assert(!LAB(&l, SET, 263, 1, W(0x0100), 1));
					assert(meter.reads == reads + 1 && pm->bin[1].alarms == 0x80);
				}
				uf_pm_tick(pm, l.b.end, &src);
				uf_channel_pm_collect(&l.b.ch, l.b.end, 0, 0, 0);
				uf_pm_watch_ani(pm, &p, l.b.end);
				if (kind <= 3 && t == 900) {
					assert(pm->ani.timing && pm->bin[1].history);
					assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
				}
				if (t <= duration * 60)
					assert(pm->ani.settings.arc && !pm->ani.avc);
			}
			assert(pm->ani.settings.arc == (kind >= 4));
			assert(pm->ani.avc == (kind < 4));
		}
}

/* A FEC fault or a missing measurement interrupts the ARC quiet period
 * even if the OLT removes the monitor before the next optical read. */
static void test_pm_arc(void)
{
	const unsigned long long sec = 1000000000ULL;
	struct uf_ani_source power = { .max_age_ns = 120 * sec,
		.supported = UF_ANI_RX, .valid = UF_ANI_RX, .rx_mdbm = -20000 };
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	struct lab l;

	test_pm_arc_poll();
	p.ani = &power;
	source.max_age_ns = 120 * sec;
	source.supported = UF_PM_FEC;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 3; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int data = l.ext ? 7 : 3;
			unsigned char limits[28] = { 0, 0, 0, kind == 1 ? 0 : 12 };

			lab_open(&l, &p);
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			if (kind == 2)
				l.b.end = pm->boundary - 59 * sec - 1;
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!LAB(&l, CREATE, 312, 1, W(7)));
			power.stamp_ns = s->stamp_ns = ++l.b.end;
			s->total[0] = 8;
			if (kind != 1)
				assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			assert(!LAB(&l, SET, 263, 1, W(0x0180), 1, 1) && pm->ani.timing);
			l.b.end += 59 * sec;
			if (kind != 2) {
				assert(!LAB(&l, SET, 273, 7, W(0x8000), W(0), W(6)));
				assert(pm->bin[1].alarms == (kind ? 0 : 0x80));
			}
			assert(!LAB(&l, DELETE, 312, 1, 0));
			l.b.end += sec;
			power.stamp_ns = l.b.end;
			assert(!LAB(&l, GET, 263, 1, W(0x0100)) && l.r[data] == 1);
			assert(pm->ani.timing && pm->ani.clear_ns == l.b.end);
			l.b.end += 60 * sec;
			power.stamp_ns = l.b.end;
			assert(!LAB(&l, GET, 263, 1, W(0x0100)) && !l.r[data] && pm->ani.avc);
		}
}

/* A reset first observed at close retires the old series. A fresh
 * duplicate can restore an interrupted measurement, but not a baseline. */
static void test_pm_gem_close(void)
{
	enum { RESET_SERIES, RECOVER, EXPIRED, MIXED, BASELINE };
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	struct lab l;

	source.supported = UF_PM_GEM;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = RESET_SERIES; kind <= BASELINE; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int data = l.ext ? 7 : 3;
			unsigned long long age = kind == EXPIRED ? source.max_age_ns : 1000000000ULL;

			lab_open(&l, &p);
			lab_gem(&l, 1, 1);
			if (kind == BASELINE)
				l.b.end = pm->boundary - age;
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 341, .id = 7, .gem = l.b.ch.path.gem, .count = 4 };
			assert(!LAB(&l, CREATE, 341, 7, W(0)));
			if (kind != BASELINE) {
				s->stamp_ns = l.b.end = pm->boundary - age;
				s->total[0] = 12;
				assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + data) == 12);
			}
			if (kind == RESET_SERIES) {
				s->stamp_ns = pm->boundary - 100000000ULL;
				s->series++;
				s->total[0] = 1;
			} else {
				l.b.end = pm->boundary - 500000000ULL;
				meter.error = -EAGAIN;
				assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
				meter.error = 0;
				if (kind == MIXED)
					s->total[1]++; /* Same timestamp, different snapshot. */
			}
			l.b.end = pm->boundary;
			if (kind != RESET_SERIES && kind != RECOVER) {
				assert(LAB(&l, GET, 341, 7, W(0x2000)) == 9);
				continue;
			}
			assert(!LAB(&l, GET, 341, 7, W(0x2000)) && uf_be32(l.r + data) == 12);
			if (kind == RESET_SERIES) {
				s->series = 1;
				for (unsigned int i = 0; i < 2; i++) {
					s->stamp_ns = ++l.b.end;
					s->total[0] = 14 + 3 * i;
					assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
				}
				s->series = 2;
				s->stamp_ns = ++l.b.end;
				s->total[0] = 0; /* Below the new series watermark. */
				assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
			}
			/* Both cases need two observations inside the new interval. */
			s->stamp_ns = ++l.b.end;
			s->total[0] = 20;
			assert(LAB(&l, 0x5c, 341, 7, W(0x2000)) == 9);
			s->stamp_ns = ++l.b.end;
			s->total[0] += 2;
			assert(!LAB(&l, 0x5c, 341, 7, W(0x2000)) && uf_be32(l.r + data) == 2);
			assert(!LAB(&l, GET, 341, 7, W(0x2000)) && uf_be32(l.r + data) == 12);
		}
}

/* A fresh cached reading may lag the closing poll. Its difference belongs
 * entirely to the old bin, whether or not the OLT polled just before it. */
static void test_pm_cached_close(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 15 };
	struct uf_pm_notice notice;
	struct uf_omci_frame out;
	struct lab l;

	test_pm_gem_close();
	source.supported = UF_PM_FEC;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int poll = 0; poll < 3; poll++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int data = l.ext ? 7 : 3;

			lab_open(&l, &p);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			assert(!LAB(&l, CREATE, 312, 1, W(7)));
			s->stamp_ns = l.b.end = pm->boundary - 1100000000ULL;
			s->total[0] = poll == 2 ? 10 : 9;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == s->total[0]);
			l.b.end = pm->boundary - 500000000ULL;
			if (poll == 2) {
				/* Recover the same cached reading only at close. */
				meter.error = -EAGAIN;
				assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
			}
			assert(!LAB(&l, SET, 273, 7, W(0x8000), W(0), W(10)));
			assert(!uf_pm_prepare(pm, l.ext, &out, &notice));
			meter.error = 0;
			if (poll != 2)
				s->stamp_ns = pm->boundary - 100000000ULL;
			s->total[0] = 10;
			if (poll == 1) {
				l.b.end = pm->boundary - 50000000ULL;
				assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			}
			l.b.end = pm->boundary;
			assert(!LAB(&l, GET, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 10);
			assert(uf_pm_prepare(pm, l.ext, &out, &notice) && out.bytes[l.ext ? 10 : 8] == 0x80);
			/* A difference spanning the boundary is never counted. */
			s->stamp_ns = ++l.b.end;
			s->total[0] = 13;
			assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
			s->stamp_ns = ++l.b.end;
			s->total[0]++;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 1);
		}
}

/* Delay TX across a second boundary. A later crossing, even of the same
 * limit, needs its own notification after the first clear. */
static void test_pm_alert_backlog(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source src = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 10, 0, 0, 0, 3 };
	struct uf_pm_notice n;
	struct uf_omci_frame out;
	struct lab l;

	src.supported = UF_PM_FEC;
	p.counters = &src;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 7; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int pos = l.ext ? 10 : 8;
			unsigned int later = !kind ? 0 : kind == 1 ? 0x40 : 0x80;

			lab_open(&l, &p);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			assert(!LAB(&l, CREATE, 312, 1, W(7)));
			s->stamp_ns = l.b.end = pm->boundary;
			s->total[0] = 10;
			assert(!LAB(&l, GET, 312, 1, W(0x2000)));
			assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == 0x80);
			if (kind == 3)
				uf_pm_submitted(pm, &n, 20);
			s->stamp_ns = l.b.end = pm->boundary;
			if (later == 0x80)
				s->total[0] += 10;
			else if (later == 0x40)
				s->total[1] += 3;
			assert(!LAB(&l, GET, 312, 1, W(0x2000)));
			if (kind == 6) {
				/* A full queue combines additional bits only at the
				 * tail. The original closing and all clears survive. */
				for (unsigned int j = 2; j <= UF_PM_CLOSINGS; j++) {
					s->stamp_ns = l.b.end = pm->boundary;
					if (j == UF_PM_CLOSINGS)
						s->total[1] += 3;
					else
						s->total[0] += 10;
					assert(!LAB(&l, GET, 312, 1, W(0x2000)));
				}
				for (unsigned int j = 0; j < UF_PM_CLOSINGS * 2; j++) {
					unsigned int bits = j & 1 ? 0 : j == UF_PM_CLOSINGS * 2 - 2 ? 0xc0 : 0x80;

					assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == bits);
					uf_pm_submitted(pm, &n, 20 + j);
					uf_pm_confirm(pm, 20 + j);
				}
				assert(!uf_pm_prepare(pm, l.ext, &out, &n));
				continue;
			}
			if (kind >= 4) {
				if (kind == 4)
					assert(!LAB(&l, 0x4b, 2, 0, 0) && !uf_be16(l.r));
				else
					assert(!lab_send(&l, 0x58, 256, 0, lab_empty, 0));
				assert(!uf_pm_prepare(pm, l.ext, &out, &n) && !pm->bin[1].depth);
				continue;
			}
			if (kind != 3) {
				assert(!pm->sequence && uf_pm_prepare(pm, l.ext, &out, &n));
				assert(out.bytes[pos] == 0x80);
				uf_pm_submitted(pm, &n, 20);
			}
			uf_pm_confirm(pm, 20);
			for (unsigned int j = 0; j < (later ? 3U : 1U); j++) {
				assert(uf_pm_prepare(pm, l.ext, &out, &n));
				assert(out.bytes[pos] == (j == 1 ? later : 0));
				uf_pm_submitted(pm, &n, 21 + j);
				uf_pm_confirm(pm, 21 + j);
			}
			assert(!uf_pm_prepare(pm, l.ext, &out, &n));
		}
}

/* A crossing on the last sample must be reported and cleared, even if
 * the new interval reaches the same threshold while TX is busy. */
static void test_pm_final_alert(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	unsigned char limits[28] = { 0, 0, 0, 9, 0, 0, 0, 3 };
	struct uf_pm_notice n;
	struct uf_omci_frame out;
	struct lab l;

	test_pm_alert_backlog();
	source.supported = UF_PM_FEC;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 6; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int pos = l.ext ? 10 : 8;
			unsigned int bits = kind == 1 ? 0xc0 : 0x80;

			lab_open(&l, &p);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 1,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!lab_send(&l, CREATE, 273, 7, limits, sizeof(limits)));
			assert(!LAB(&l, CREATE, 312, 1, W(7)));
			s->stamp_ns = l.b.end = pm->boundary - 1;
			s->total[0] = kind == 2 ? 9 : 8;
			s->total[1] = kind == 1 ? 3 : 0;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			if (kind == 1) {
				assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == 0x40);
				uf_pm_submitted(pm, &n, 12);
			}
			if (kind == 3)
				pm->ani.settings.arc = 1;
			s->stamp_ns = ++l.b.end;
			s->total[0] = 9;
			assert(!LAB(&l, GET, 312, 1, W(0x2000)));
			assert(uf_be32(l.r + (l.ext ? 7 : 3)) == 9 && !pm->bin[1].alarms);
			if (kind == 1) {
				assert(!uf_pm_prepare(pm, l.ext, &out, &n));
				uf_pm_confirm(pm, 12);
			}
			if (kind >= 3) {
				if (kind == 3)
					pm->ani.settings.arc = 0; /* no replay after ARC */
				if (kind == 4)
					assert(!LAB(&l, 0x4b, 2, 0, 0) && !uf_be16(l.r));
				if (kind == 5)
					assert(!lab_send(&l, 0x58, 256, 0, lab_empty, 0));
				assert(!uf_pm_prepare(pm, l.ext, &out, &n));
				continue;
			}
			assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == bits);
			uf_pm_submitted(pm, &n, 0); /* failed, keep the crossing */
			assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == bits);
			uf_pm_submitted(pm, &n, 13);
			s->stamp_ns = ++l.b.end;
			s->total[0] += 9;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			uf_pm_confirm(pm, 13);
			assert(uf_pm_prepare(pm, l.ext, &out, &n) && !out.bytes[pos]);
			uf_pm_submitted(pm, &n, 14);
			uf_pm_confirm(pm, 14);
			assert(uf_pm_prepare(pm, l.ext, &out, &n) && out.bytes[pos] == 0x80);
			uf_pm_submitted(pm, &n, 15);
			uf_pm_confirm(pm, 15);
			assert(!uf_pm_prepare(pm, l.ext, &out, &n));
		}
}

static void test_pm_series(void)
{
	struct pm_fixture meter = { 0 };
	struct uf_pm_sample *s = &meter.sample;
	struct uf_pm_source source = test_meter(&meter);
	struct uf_mib_profile p = lab_profile;
	struct lab l;

	source.supported = UF_PM_FEC;
	p.counters = &source;
	for (l.ext = 0; l.ext <= 1; l.ext++)
		for (unsigned int kind = 0; kind < 3; kind++) {
			struct uf_pm *pm = &l.b.ch.mib.pm;
			unsigned int data = l.ext ? 7 : 3;

			lab_open(&l, &p);
			*s = (struct uf_pm_sample){ .epoch = 11, .revision = l.b.ch.revision, .series = 2,
				.stamp_ns = l.b.end, .entity = 312, .id = 1, .count = 5 };
			assert(!LAB(&l, CREATE, 312, 1, W(0)));
			l.b.end = kind ? l.b.end + 50 : pm->boundary - 1;
			s->stamp_ns = l.b.end;
			s->total[0] = 8;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)) && uf_be32(l.r + data) == 8);
			l.b.end++;
			if (kind == 1)
				assert(!lab_send(&l, 0x58, 256, 0, lab_empty, 0));
			else if (kind == 2)
				uf_pm_resume(pm, l.b.end);
			/* A fresh timestamp cannot make a retired series current. */
			s->series = 1;
			for (unsigned int i = 0; i < 2; i++) {
				s->stamp_ns = l.b.end;
				s->total[0] = 100 + i;
				assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
				l.b.end++;
			}
			s->series = 2;
			/* A lower total in the same series is still invalid after
			 * discarding the reference. It must not inflate the next delta. */
			s->stamp_ns = l.b.end++;
			s->total[0] = 1;
			assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
			assert(!pm->bin[0].last.count && pm->bin[0].last.total[0] == 8);
			s->stamp_ns = l.b.end;
			s->total[0] = 200;
			assert(LAB(&l, 0x5c, 312, 1, W(0x2000)) == 9);
			s->stamp_ns = ++l.b.end;
			s->total[0] += 3;
			assert(!LAB(&l, 0x5c, 312, 1, W(0x2000)));
			assert(uf_be32(l.r + data) == (kind == 2 ? 11U : 3U));
		}
}
