/* SPDX-License-Identifier: GPL-2.0-only */
#include "vm/guest_mib_values.h"

/* Check the guest's byte strings against the compiled handler on both
 * architectures. Use the same masks for Upload Next and Get and verify
 * the split baseline rows separately from the complete extended rows. */
static void test_mib_contents(void)
{
	static const struct uf_mib_profile profile = {
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "VM-TEST", .image = { { "TEST-A", 1, 1, 1 }, { "TEST-B", 0, 0, 1 } },
	};
	static const struct uf_path provisioned = {
		.assigned = 1, .alloc = 0x5ab, .created = 1, .ctp = 0x145, .gem = 0x6bc,
		.upstream = 0x8002, .downstream = 0x23, .gal_present = 1, .gal = 1,
		.payload = 48, .iw_present = 1, .iw = 10, .bridge = 3,
	};
	static const struct uf_bridge_mib none;
	struct bench b;
	unsigned int ext, i, bytes = 0;
	unsigned char expected[32], request[40], output[48];

	operational(&b);
	for (ext = 0; ext < 2; ext++) {
		struct uf_path p = { .assigned = 1, .alloc = 0x5ab };
		struct uf_mib mib = { 0 };
		unsigned int revision = ext ? 6 : 2;
		unsigned char seen[11][6];

		if (ext) {
			p = provisioned;
			mib.sync = 4;
		}
		memset(request, 0, sizeof(request));
		request[2] = 0x4d;
		assert(uf_mib_upload(&mib, &profile, &b.a.serial, 0x8001, &p, &none, NULL, 1000,
				     request, output, ext) == 2);
		assert(uf_be16(output) == (ext ? 11U : 10U) && mib.count == uf_be16(output));
		for (i = 0; i < mib.count; i++) {
			unsigned char *row = output + (ext ? 2 : 0);
			unsigned int n, actual;

			request[2] = 0x4e;
			uf_put16(request + 8, i);
			actual = uf_mib_upload(&mib, &profile, &b.a.serial, 0x8001, &p, &none, NULL, 1001 + i,
					       request, output, ext);
			assert(actual >= 8);
			/* A class, instance and attribute mask may appear only once. */
			for (unsigned int j = 0; j < i; j++)
				assert(memcmp(seen[j], row, sizeof(seen[j])));
			memcpy(seen[i], row, sizeof(seen[i]));
			n = guest_mib_expected(b.a.serial.bytes, revision, uf_be16(row),
					       uf_be16(row + 2), uf_be16(row + 4), expected);
			assert(n && n + 8 == actual && !memcmp(expected, row + 6, n));
			assert(!ext || uf_be16(output) == n);
			request[2] = 0x49;
			memcpy(request + 4, row, 6);
			memset(output, 0, sizeof(output));
			actual = uf_mib_get(&profile, &b.a.serial, 0x8001, &p, mib.sync, request, output,
					    ext, 1001 + i, &mib.pm.ani);
			assert(!output[0] && n + 7 == actual && !memcmp(expected, output + (ext ? 7 : 3), n));
			bytes += n;
		}
	}
	printf("OMCI inventory: 21 frozen rows and 21 matching Gets, %u bytes per pass\n", bytes);
}

/* Each command uses the real frame dispatcher and a synthetic clock.
 * A cached reply must never refresh the frozen snapshot's idle time.
 * The high and low baseline priorities have independent replay slots. */
static int timed_mib(struct bench *b, unsigned int priority, unsigned int tci,
		     unsigned int op, unsigned int index, struct uf_omci_frame *reply)
{
	unsigned char m[48] = { 0, 0, 0, 10, 0, 2, 0, 0 };

	uf_put16(m, tci | (priority == 1 ? 0x8000 : 0));
	m[2] = op;
	uf_put16(m + (priority == 2 ? 10 : 8), index);
	if (priority == 2)
		return extended(b, m, op == 0x4d ? 0 : 2, reply);
	uf_omci_finish(m);
	return frame(b, m, reply);
}

static void open_mib_session(struct bench *b)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };

	operational(b);
	b->message = config;
	assert(!attempt(b, 0));
	b->ch.profile = (struct uf_mib_profile){
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "TEST", .image = { { "LAB-A", 1, 1, 1 }, { "LAB-B", 0, 0, 1 } },
	};
	assert(uf_inventory_valid(&b->ch.profile));
}

/* G.988 11.2.1, B.2.2. Interleave the same low 15 bits in all three
 * slots. Setting ONU data lets us observe any unintended re-execution. */
static void test_tci_slots(void)
{
	static const struct {
		unsigned int ext, tci, value, expected_sync;
	} cases[] = {
		{ 0, 0x0001, 10, 11 },
		{ 0, 0x8001, 20, 21 },
		{ 1, 0x0001, 30, 31 },
		{ 0, 0x0001, 40, 31 },
		{ 0, 0x8001, 50, 31 },
		{ 1, 0x0001, 60, 31 },
		/* Extended has one slot and uses all 16 TCI bits. */
		{ 1, 0x8001, 70, 71 },
		{ 1, 0x0001, 80, 81 },
		{ 0, 0x8001, 90, 81 },
		{ 0, 0x0002, 100, 101 },
		{ 0, 0x0001, 110, 111 },
	};
	struct uf_omci_frame reply;
	struct bench b;
	unsigned int i;

	open_mib_session(&b);
	for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
		unsigned char m[48] = { 0, 0, 0x48, 10, 0, 2 };
		unsigned int off = cases[i].ext ? 10 : 8;

		uf_put16(m, cases[i].tci);
		m[off] = 0x80;
		m[off + 2] = cases[i].value;
		if (cases[i].ext) {
			assert(!extended(&b, m, 3, &reply));
		} else {
			uf_omci_finish(m);
			assert(!frame(&b, m, &reply));
		}
		assert(uf_be16(reply.bytes) == cases[i].tci && !reply.bytes[off]);
		assert(b.ch.mib.sync == cases[i].expected_sync && !b.maps);
	}
}

static void test_mib_timing(void)
{
	static const unsigned long long limit = 60000000000ULL;
	const unsigned long long start = 90000000000ULL;
	struct uf_omci_frame reply, saved;
	struct bench b;
	unsigned int priority, trial;

	for (priority = 0; priority < 3; priority++) {
		const unsigned int offset = priority == 2 ? 12 : 8;

		for (trial = 0; trial < 5; trial++) {
			unsigned long long last;

			open_mib_session(&b);
			b.clock_reads = 1;
			b.end = start;
			assert(!timed_mib(&b, priority, 1, 0x4d, 0, &reply));
			assert(b.ch.mib.last_ns == start && b.ch.mib.count == (priority == 2 ? 8U : 10U));
			b.end = start + limit - 1;
			assert(!timed_mib(&b, priority, 2, 0x4e, 0, &saved));
			assert(uf_be16(saved.bytes + offset) == 2);
			last = b.ch.mib.last_ns;
			assert(last == b.end);
			b.end += limit / 2;
			/* Same transaction identifier, different row. */
			assert(!timed_mib(&b, priority, 2, 0x4e, 1, &reply));
			assert(!memcmp(&reply, &saved, sizeof(reply)) && b.ch.mib.last_ns == last);
			assert(!timed_mib(&b, priority, 2, 0x4e, 0, &reply));
			assert(!memcmp(&reply, &saved, sizeof(reply)) && b.ch.mib.last_ns == last);
			if (trial == 4) {
				/* A different format cannot refresh this snapshot either. */
				assert(!timed_mib(&b, priority == 2 ? 0 : 2, 3, 0x4e, 1, &reply));
				assert(b.ch.mib.last_ns == last && b.ch.mib.count);
			}
			b.end = trial == 0 ? last + limit - 1 : trial == 2 ? last + limit + 1 :
				trial == 3 ? last - 1 : last + limit;
			assert(!timed_mib(&b, priority, 4, 0x4e, 1, &reply));
			if (!trial) {
				assert(uf_be16(reply.bytes + offset) == 256 && b.ch.mib.last_ns == b.end);
			} else {
				assert(!b.ch.mib.count && b.ch.mib.last_ns == last);
				assert(priority == 2 ? reply.len == 14 : !uf_be16(reply.bytes + offset + 4));
			}
			b.end = last + limit + 2;
			assert(!timed_mib(&b, priority, 5, 0x4d, 0, &reply));
			assert(!timed_mib(&b, priority, 6, 0x4e, 1, &reply));
			assert(uf_be16(reply.bytes + offset) == 256 && !b.maps && !b.ch.mib.sync);
		}
	}
	puts("OMCI timing: 15 snapshot windows, 15 conflicting retries and 15 fresh uploads");
}

/* Adapter for the fixed offline JSON scenarios in test_sequence.py.
 * Reuse test_channel.c's simulated assignment, register and map callbacks.
 * Input contains five integers per request, never a subscriber payload. */
static int replay_sequence(void)
{
	static const unsigned int config[] = { 0x2a0e, 0x0112, 0x3000, 0, 0, 0 };
	static const unsigned int alloc[] = { 0x2a0a, 0x1000, 0x0100, 0, 0, 0 };
	static const unsigned char ctp[] = { 5, 0x55, 0x80, 1, 3, 0, 4, 0, 5, 0, 6, 0, 7 };
	static const unsigned char iw[] = { 1, 0x45, 1, 0, 3, 0, 0, 0, 1 };
	struct bench b;
	unsigned int ext, op, entity, instance, mask, seq = 0, tci = 0;
	int rc;

	operational(&b);
	b.message = config;
	assert(!attempt(&b, 0));
	b.message = alloc;
	assert(!attempt(&b, 0));
	b.ch.profile = (struct uf_mib_profile){
		.present = 1, .extended = 1, .unit = 255, .security = 1, .queues = 8,
		.version = "TEST", .image = { { "LAB-A", 1, 1, 1 }, { "LAB-B", 0, 0, 1 } },
	};
	assert(uf_inventory_valid(&b.ch.profile));
	while ((rc = scanf("%u%u%u%u%u", &ext, &op, &entity, &instance, &mask)) == 5) {
		struct uf_omci_frame reply, repeated;
		unsigned char m[64] = {0}, *body = m + (ext ? 10 : 8);
		const unsigned char *out = reply.bytes + (ext ? 10 : 8);
		unsigned int size = 0, revision = b.ch.revision, sync = b.ch.mib.sync;
		unsigned int maps = b.maps, code = 0, count = 0, reported = 0, id = 0, bits = 0;
		struct uf_mib saved;

		assert(ext <= 1 && entity <= 65535 && instance <= 65535 && mask <= 65535);
		assert(++tci < 32768);
		uf_put16(m, tci);
		m[2] = op;
		m[3] = ext ? 11 : 10;
		uf_put16(m + 4, entity);
		uf_put16(m + 6, instance);
		switch (op) {
		case 0x4b:
			size = 1;
			break;
		case 0x4c:
			size = 2;
			break;
		case 0x58:
			break;
		case 0x49:
			uf_put16(body, mask);
			size = 2;
			break;
		case 0x48:
			assert(entity == 262 && mask == 0x8000);
			uf_put16(body, mask);
			uf_put16(body + 2, 256);
			size = 4;
			break;
		case 0x44:
			if (entity == 268) {
				memcpy(body, ctp, sizeof(ctp));
				size = sizeof(ctp);
			} else if (entity == 266) {
				memcpy(body, iw, sizeof(iw));
				size = sizeof(iw);
			} else {
				assert(entity == 272);
				uf_put16(body, 48);
				size = 2;
			}
			break;
		case 0x4e:
			uf_put16(body, seq);
			size = 2;
			break;
		default:
			assert(op == 0x46 || op == 0x4d || op == 0x4f);
		}
		if (ext)
			assert(!extended(&b, m, size, &reply));
		else {
			uf_omci_finish(m);
			assert(!frame(&b, m, &reply));
			assert(reply.len == 48 && uf_be16(reply.bytes + 42) == 40);
			assert(uf_omci_crc(reply.bytes) == (((unsigned int)uf_be16(reply.bytes + 44) << 16) |
							 uf_be16(reply.bytes + 46)));
		}
		assert(uf_be16(reply.bytes) == tci && reply.bytes[2] == op - 0x20 &&
		       !memcmp(reply.bytes + 3, m + 3, 5));
		if (op == 0x4d) {
			count = uf_be16(out);
			seq = 0;
		} else if (op == 0x4e) {
			const unsigned char *row = out + (ext ? 2 : 0);

			/* A zero-length extended reply has no row before its trailer. */
			if (!ext || reply.len > 14) {
				reported = uf_be16(row);
				id = uf_be16(row + 2);
				bits = uf_be16(row + 4);
			}
			if (bits)
				seq++;
		} else if (op == 0x4b || op == 0x4c) {
			assert(!ext || reply.len == (op == 0x4b ? 16U : 14U));
			assert(op != 0x4b || !uf_be16(out));
		} else {
			code = out[0];
			if (!code && op == 0x49) {
				assert(uf_be16(out + 1) == mask);
				if (entity == 2)
					assert(out[ext ? 7 : 3] == b.ch.mib.sync);
			}
		}
		assert(b.ch.revision == revision + (b.maps - maps) && b.maps - maps <= 1);
		if (code || op == 0x49 || (op >= 0x4b && op <= 0x4e) || op == 0x58)
			assert(b.maps == maps && b.ch.mib.sync == sync);
		memcpy(&saved, &b.ch.mib, sizeof(saved));
		maps = b.maps;
		revision = b.ch.revision;
		b.end += 1000;
		assert(!(ext ? extended(&b, m, size, &repeated) : frame(&b, m, &repeated)));
		assert(repeated.len == reply.len && !memcmp(repeated.bytes, reply.bytes, reply.len));
		assert(!memcmp(&saved, &b.ch.mib, sizeof(saved)) && b.maps == maps && b.ch.revision == revision);
		printf("%u %u %u %u %u %u %u %u %u %u\n", code, b.ch.mib.sync, maps, count,
		       reported, id, bits, b.ch.path.iw_present, b.ch.path.created, b.ch.path.gal_present);
	}
	return rc == EOF && !ferror(stdin) && tci ? 0 : 1;
}
