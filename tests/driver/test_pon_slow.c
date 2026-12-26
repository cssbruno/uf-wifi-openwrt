// SPDX-License-Identifier: GPL-2.0-only
/* An upload that never ends, on a line that takes the ring's frames at a
 * fixed rate. test_pon_slow.py builds this with and without two patches. */
#define main ring_main
#define UF_PATCHED
#define min(a, b) ((a) < (b) ? (a) : (b))
#define clamp(v, low, high) ((v) < (low) ? (low) : (v) > (high) ? (high) : (v))
#define dma_unmap_single_attrs(dev, dma, len, dir, how) dma_unmap_single(dev, dma, len, dir)
#include "test_pon_tx.c"
#undef main
#ifdef UF_SLOW_PARTS
#define main slow_main
#endif

static bool open_service(void)
{
	return !uf_gmac_data_failed(&ring, clock_ns) && !ring.data.failed;
}

static int offer(u32 len)
{
	struct sk_buff *skb = calloc(1, sizeof(*skb));

	skb->data = calloc(1, len + 32);
	skb->dev = &lower;
	skb->len = len;
	uf_tag_tx(skb->data + 12, 3);
	skb->data[20] = 0x81, skb->data[21] = 0, skb->data[22] = 600 >> 8, skb->data[23] = 600 & 0xff;
	skb->data[24] = 8;
	return uf_gmac_data_send(&port, &pon, 2, skb, false);
}

static void start(void)
{
	free(ring.slot);
	free(ring.desc);
	memset(&ring, 0, sizeof(ring));
	assert(!uf_gmac_tx_alloc(&ring, &device, 2048));
	ring.data_limit = 512;
	maps = unmaps = 0;	/* Both only make addresses. */
	ring.data = (struct uf_gmac_data_binding){
		.pon = &pon, .live = pon_live, .receive = pon_receive, .timeout_ns = 1000 * NSEC_PER_MSEC,
		.generation = 2, .sid = 3, .vlans = { .count = 1, .vid = { 600 } },
	};
#ifdef UF_GMAC_DATA_FEW
	ring.data.room = UF_GMAC_DATA_START;
#endif
	clock_ns = 3600ULL * 1000 * NSEC_PER_MSEC;
}

/* One TCP upload as Linux sends it: CUBIC, a window that a loss cuts to 70%,
 * at most once per round trip. The ring's answer is the only loss. */
#define FLIGHT 65536U
struct news { u64 at, sent; bool lost; };
static void flow(u32 rate, u32 rtt_ms)
{
	const u32 len = 1526;
	const u64 step = len * 8ULL * 1000000 / rate, rtt = rtt_ms * NSEC_PER_MSEC;
	static struct news acks[FLIGHT], losses[FLIGHT];
	static u64 queued[FLIGHT];
	u32 ack_in = 0, ack_out = 0, loss_in = 0, loss_out = 0, in = 0, out = 0, flight = 0;
	double window = 10, threshold = 1e9, top = 0, k = 0;
	u64 cut = 0, start_ns, warm, end, served = 0, slots = 0, waited = 0, worst = 0;

	start();
	start_ns = clock_ns;
	warm = clock_ns + 5000 * NSEC_PER_MSEC;
	end = clock_ns + 35000 * NSEC_PER_MSEC;
	for (; clock_ns < end; clock_ns += step) {
		while (ack_out != ack_in && acks[ack_out % FLIGHT].at <= clock_ns) {
			double t = (clock_ns - cut) / 1e9 - k, goal = 0.4 * t * t * t + top;

			ack_out++;
			flight--;
			if (window < threshold)
				window++;
			else if (goal > window)
				window += (goal - window) / window;
			else
				window += 0.01 / window;
		}
		while (loss_out != loss_in && losses[loss_out % FLIGHT].at <= clock_ns) {
			flight--;
			if (losses[loss_out++ % FLIGHT].sent < cut)
				continue;
			top = window;
			window = threshold = window * 0.7 > 2 ? window * 0.7 : 2;
			for (k = 0; 0.4 * k * k * k < top - window; k += 0.001)
				;
			cut = clock_ns;
		}
		/* At most a few at once, as the LAN delivers them. */
		for (int n = 0; n < 16 && flight < window; n++) {
			int rc = offer(len);

			assert(!rc || rc == -EBUSY);
			flight++;
			if (rc)
				losses[loss_in++ % FLIGHT] = (struct news){ clock_ns + rtt + ring.data_pending * step, clock_ns, true };
			else
				queued[in++ % FLIGHT] = clock_ns;
		}
		if (clock_ns >= warm)
			slots++;
		if (!ring.data_pending)
			continue;
		give_back(1, true);
		assert(open_service());
		acks[ack_in++ % FLIGHT] = (struct news){ clock_ns + rtt, 0, false };
		if (clock_ns >= warm) {
			u64 wait = clock_ns - queued[out % FLIGHT];

			served++;
			waited += wait;
			worst = wait > worst ? wait : worst;
		}
		out++;
	}
	assert(served && clock_ns > start_ns);
	printf("flow %u rtt %u used %llu wait %llu worst %llu\n", rate, rtt_ms, (unsigned long long)(served * 1000 / slots),
	       (unsigned long long)(waited / served / NSEC_PER_MSEC), (unsigned long long)(worst / NSEC_PER_MSEC));
}

int main(void)
{
	static const u32 rates[] = { 300, 1000, 3000, 6000, 10000, 20000, 50000, 100000, 300000 };
	const u32 len = 1526;

	(void)ring_main;
	port = (struct uf_gmac_tx_port){ .ndev = &lower, .ring = &ring, .kick = bell };
#ifdef UF_GMAC_DATA_FEW
	/* Test both the original and shortened delay budgets in real nanoseconds. */
	start();
	ring.data_pending = 96;
	u64 deadline = clock_ns + ring.data.timeout_ns;
	u64 target = UF_GMAC_DATA_WAIT * NSEC_PER_MSEC;
	uf_gmac_data_pace(&ring, deadline, clock_ns + target - 1);
	assert(ring.data.room == UF_GMAC_DATA_START);
	uf_gmac_data_pace(&ring, deadline, clock_ns + target);
	assert(ring.data.room == 96);
	ring.data.refused = true;
	uf_gmac_data_pace(&ring, deadline, clock_ns + target / 2);
	assert(ring.data.room == 96);
	uf_gmac_data_pace(&ring, deadline, clock_ns + target / 2 - 1);
	assert(ring.data.room == 97);
	/* Wait beyond the 32-bit nanosecond boundary, with both delay budgets. */
	ring.data_pending = ring.data.room = 512;
	uf_gmac_data_pace(&ring, deadline, clock_ns + 4300000000ULL);
	assert(ring.data.room == (UF_GMAC_DATA_WAIT == 400 ? 47 : UF_GMAC_DATA_FEW));
#endif
	for (u32 i = 0; i < sizeof(rates) / sizeof(*rates); i++) {
		u64 step = len * 8ULL * 1000000 / rates[i], worst = 0, end, stopped;
		u32 returned = 0, idle = 0;

		start();
		end = clock_ns + 5000 * NSEC_PER_MSEC;
		while (clock_ns < end && open_service()) {
			u64 wait;

			/* The sender always has more than the line takes. */
			for (int n = 0; n < 40; n++)
				offer(len);
			if (!open_service())
				break;
			wait = clock_ns - (ring.slot[ring.oldest_data].deadline_ns - ring.data.timeout_ns);
			if (wait > worst)
				worst = wait;
			idle += !ring.data_pending;
			clock_ns += step;
			give_back(1, true);
			returned++;
		}
		stopped = clock_ns;
		printf("rate %u open %d wait %llu ms frames %u idle %u", rates[i], open_service(),
		       (unsigned long long)(worst / NSEC_PER_MSEC), returned, idle);
		/* Now the line takes nothing more. The service has to close in time. */
		while (open_service() && clock_ns < stopped + 5000 * NSEC_PER_MSEC)
			clock_ns += NSEC_PER_MSEC;
		assert(!open_service());
		printf(" closed %llu ms\n", (unsigned long long)((clock_ns - stopped) / NSEC_PER_MSEC));
	}
#ifdef UF_GMAC_DATA_FEW
	{
		static const u32 lines[] = { 3000, 10000, 20000, 50000, 100000, 300000 }, trips[] = { 10, 30, 100, 200 };

		for (u32 i = 0; i < 6; i++)
			for (u32 j = 0; j < 4; j++)
				flow(lines[i], trips[j]);
	}
#endif
	return 0;
}
