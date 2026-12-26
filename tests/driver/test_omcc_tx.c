// SPDX-License-Identifier: GPL-2.0-only
/* Exercise the driver's CPU-side TX audit and the returned descriptor
 * format without a DMA engine or device registers. */
#undef NDEBUG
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
typedef bool spinlock_t;
struct delayed_work { int unused; };
struct sk_buff { u32 len; };
#define U32_MAX UINT32_MAX
#define READ_ONCE(x) (x)
#define DECLARE_BITMAP(name, size) unsigned long name[(size) / 32]
#define lockdep_assert_held(lock) assert(*(lock))
#include "omcc_tx_types.h"
#include "omcc_tx_code.h"

static struct uf_gmac_tx_slot slots[2048];
static struct sk_buff buffers[UF_OMCC_DEPTH];
static struct uf_omcc_queues q;
static struct uf_gmac_tx_ring r;
static u32 rejected;

#define CHANGE(field, replacement) do { \
	__typeof__(field) saved = (field); \
	(field) = (replacement); \
	assert(uf_omcc_tx_pending(&r, &q) == -ESTALE); \
	(field) = saved; \
	rejected++; \
} while (0)

static void exercise(u32 count, u32 tail, u32 pending)
{
	u32 i, used = pending ? 2 * pending - 1 : 0;

	/* Interleave the responses with data and cross both wrap points.
	 * Rotate the queue head independently of the controller cookie. */
	q = (struct uf_omcc_queues){
		.lock = true, .tx_head = tail % 8, .tx_count = pending,
		.last_cookie = tail & 1 ? UINT64_MAX : pending,
	};
	r = (struct uf_gmac_tx_ring){
		.count = count, .tail = tail, .head = (tail + used) % count, .slot = slots,
		.pending = pending, .data_pending = used - pending,
		.omcc = { .last_cookie = q.last_cookie, .sid = 64, .gem = 427, .epoch = 91 },
	};
	for (i = 0; i < used; i++) {
		u32 index = (tail + i) % count;
		u64 cookie = q.last_cookie - (pending - 1) + i / 2;
		struct uf_omcc_packet *pkt = &q.tx[(q.tx_head + i / 2) % 8];

		if (i & 1) {
			slots[index] = (struct uf_gmac_tx_slot){ .generation = 5 };
			continue;
		}
		r.omcc_index[cookie % 8] = index;
		*pkt = (struct uf_omcc_packet){ .epoch = 91, .sid = 64, .gem = 427, .cookie = cookie };
		buffers[i / 2].len = pkt->frame.len = (i & 2) ? 51 : 48;
		slots[index] = (struct uf_gmac_tx_slot){ .skb = &buffers[i / 2], .cookie = cookie };
	}
	assert(!uf_omcc_tx_pending(&r, &q));
	CHANGE(r.head, count);
	CHANGE(r.tail, count);
	CHANGE(q.tx_head, 8);
	CHANGE(q.tx_count, pending + 1);
	CHANGE(r.data_pending, used + 1);
	if (!pending)
		return;
	CHANGE(q.last_cookie, pending - 1);
	CHANGE(r.head, r.tail);
	for (i = 0; i < pending; i++) {
		struct uf_omcc_packet *pkt = &q.tx[(q.tx_head + i) % 8];
		u32 *index = &r.omcc_index[pkt->cookie % 8];
		struct uf_gmac_tx_slot *s = &slots[*index];

		CHANGE(*index, *index + count);
		CHANGE(*index, r.head);
		CHANGE(*index, (*index + 1) % count);
		CHANGE(pkt->cookie, pkt->cookie ^ 1);
		CHANGE(pkt->epoch, 92);
		CHANGE(pkt->sid, 65);
		CHANGE(pkt->gem, 428);
		CHANGE(pkt->frame.len, 47);
		CHANGE(s->skb, NULL);
		CHANGE(s->cookie, s->cookie ^ 1);
		CHANGE(s->generation, 5);
	}
	if (pending > 1) {
		u32 *a = &r.omcc_index[q.last_cookie % 8];
		u32 *b = &r.omcc_index[(q.last_cookie - 1) % 8];
		struct uf_gmac_tx_slot tmp = slots[*a];
		u32 first = *a;

		/* Both indices and their cookies still agree. Only the
		 * relative order of the two slots has changed. */
		slots[*a] = slots[*b];
		slots[*b] = tmp;
		*a = *b;
		*b = first;
		assert(uf_omcc_tx_pending(&r, &q) == -ESTALE);
		rejected++;
	}
}

static void formats(void)
{
	static const u32 lengths[] = { 14, 48, 51, 1980 };
	unsigned int sid, end, i, n, bit;
	struct uf_gmac_tx_desc d;
	u32 *words[] = { &d.opts1, &d.opts2, &d.opts3, &d.opts4 };

	for (sid = 0; sid <= 128; sid++)
		for (end = 0; end < 2; end++)
			for (i = 0; i < (sid == 128 ? 1 : 4); i++) {
				bool mgmt = sid < 128;
				u32 length = mgmt ? lengths[i] : 68;

				d = (struct uf_gmac_tx_desc){
					.opts1 = 0x30800000 | (end << 30) | length,
					.opts2 = mgmt ? 0x80200000 : 0,
					.opts3 = mgmt ? 0xb00000 | sid : 0,
				};
				assert(uf_gmac_pon_tx_returned(&d, d.opts1, length, end, mgmt, sid));
				for (n = 0; n < 4; n++)
					for (bit = 0; bit < 32; bit++) {
						*words[n] ^= 1U << bit;
						assert(!uf_gmac_pon_tx_returned(&d, d.opts1, length, end, mgmt, sid));
						*words[n] ^= 1U << bit;
					}
			}
	assert(!uf_gmac_pon_tx_returned(&d, d.opts1, 68, true, true, 128));
}

int main(void)
{
	u32 count, tail, pending, ok = 0;

	formats();
	for (count = 16; count <= 2048; count *= 2)
		for (tail = 0; tail < count; tail++)
			for (pending = 0; pending <= 8; pending++) {
				exercise(count, tail, pending);
				ok++;
			}
	printf("GMAC TX: %u queue layouts, %u rejected changes, 1026 formats x 128 bits\n",
	       ok, rejected);
	return 0;
}
