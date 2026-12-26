// SPDX-License-Identifier: GPL-2.0-only
/* Short frames of a call, a game or a name lookup beside uploads that fill
 * the line. Every upload is the TCP sender of test_pon_slow.c. */
#define UF_SLOW_PARTS
#include "test_pon_slow.c"
#undef main

#define LONG 1526U
#define SHORT 100U
enum { PROBE = -1, BLAST = -2 };

struct upload {
	struct news acks[FLIGHT / 8], losses[FLIGHT / 8];
	u32 ack_in, ack_out, loss_in, loss_out, flight;
	double window, threshold, top, k;
	u64 cut;
};
static struct upload uploads[10];
static struct { u64 at; int who; u32 len; } queued[FLIGHT];

static void answers(struct upload *f)
{
	while (f->ack_out != f->ack_in && f->acks[f->ack_out % (FLIGHT / 8)].at <= clock_ns) {
		double t = (clock_ns - f->cut) / 1e9 - f->k, goal = 0.4 * t * t * t + f->top;

		f->ack_out++;
		f->flight--;
		if (f->window < f->threshold)
			f->window++;
		else if (goal > f->window)
			f->window += (goal - f->window) / f->window;
		else
			f->window += 0.01 / f->window;
	}
	while (f->loss_out != f->loss_in && f->losses[f->loss_out % (FLIGHT / 8)].at <= clock_ns) {
		f->flight--;
		if (f->losses[f->loss_out++ % (FLIGHT / 8)].sent < f->cut)
			continue;
		f->top = f->window;
		f->window = f->threshold = f->window * 0.7 > 2 ? f->window * 0.7 : 2;
		for (f->k = 0; 0.4 * f->k * f->k * f->k < f->top - f->window; f->k += 0.001)
			;
		f->cut = clock_ns;
	}
}

/* No upload stands for one sender without congestion control, 20% too fast. */
static void line(u32 rate, u32 count)
{
	const u64 rtt = 30 * NSEC_PER_MSEC, bit = 8000000ULL;
	u64 probe, blast, warm, end, done = 0, last = 0, used = 0, worst = 0;
	u32 in = 0, out = 0, sent = 0, lost = 0;

	start();
	memset(uploads, 0, sizeof(uploads));
	for (u32 i = 0; i < count; i++)
		uploads[i] = (struct upload){ .window = 10, .threshold = 1e9 };
	probe = blast = clock_ns;
	warm = clock_ns + 10000 * NSEC_PER_MSEC;
	end = clock_ns + 70000 * NSEC_PER_MSEC;
#define QUEUED(when, source, size) do { queued[in % FLIGHT].at = (when); queued[in % FLIGHT].who = (source); \
	queued[in++ % FLIGHT].len = (size); } while (0)
	while (clock_ns < end) {
		u32 first = count ? pick(count) : 0;

		for (u32 i = 0; i < count; i++) {
			u32 who = (first + i) % count;
			struct upload *f = &uploads[who];

			answers(f);
			for (u32 n = 0; n < 16 && f->flight < f->window; n++) {
				int rc = offer(LONG);

				f->flight++;
				if (rc)
					f->losses[f->loss_in++ % (FLIGHT / 8)] = (struct news){
						clock_ns + rtt + ring.data_pending * LONG * bit / rate, clock_ns, true };
				else
					QUEUED(clock_ns, who, LONG);
			}
		}
		for (; !count && blast <= clock_ns; blast += LONG * bit / rate * 10 / 12)
			if (!offer(LONG))
				QUEUED(blast, BLAST, LONG);
		/* At irregular times, 20 ms on average. */
		for (; probe <= clock_ns; probe += (1 + pick(39)) * NSEC_PER_MSEC + pick(1000) * 1000) {
			int rc = offer(SHORT);

			if (!rc)
				QUEUED(probe, PROBE, SHORT);
			sent += clock_ns > warm;
			lost += clock_ns > warm && rc;
		}
		clock_ns += 40000;
		if (out == in) {
			done = 0;
			continue;
		}
		if (!done)
			done = clock_ns + queued[out % FLIGHT].len * bit / rate;
		if (clock_ns < done)
			continue;
		done = in - out > 1 ? done + queued[(out + 1) % FLIGHT].len * bit / rate : 0;
		give_back(1, true);
		assert(open_service());
		if (clock_ns > warm)
			used += queued[out % FLIGHT].len;
		if (queued[out % FLIGHT].who >= 0) {
			struct upload *f = &uploads[queued[out % FLIGHT].who];
			u64 at = clock_ns + rtt + pick(3000) * 1000;

			last = at > last ? at : last;
			f->acks[f->ack_in++ % (FLIGHT / 8)] = (struct news){ last, 0, false };
		} else if (queued[out % FLIGHT].who == PROBE && clock_ns > warm) {
			u64 wait = clock_ns - queued[out % FLIGHT].at;

			worst = wait > worst ? wait : worst;
		}
		out++;
	}
	printf("line %u uploads %u used %llu sent %u lost %u worst %llu\n", rate, count,
	       (unsigned long long)(used * 8 / (rate * 60ULL)), sent, lost,
	       (unsigned long long)(worst / NSEC_PER_MSEC));
}

int main(void)
{
	static const u32 rates[] = { 5000, 20000, 50000, 100000 }, counts[] = { 1, 4, 10, 0 };

	(void)slow_main;
	port = (struct uf_gmac_tx_port){ .ndev = &lower, .ring = &ring, .kick = bell };
	for (u32 i = 0; i < 4; i++)
		for (u32 j = 0; j < 4; j++)
			line(rates[i], counts[j]);
	return 0;
}
