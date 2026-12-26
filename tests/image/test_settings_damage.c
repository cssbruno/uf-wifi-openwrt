// SPDX-License-Identifier: GPL-2.0-only
/* What the store makes of damaged, foreign, extreme and newer flash contents.
 * test_settings.c cuts the power. Here the cells change afterwards. The random
 * cases use fixed seeds, and buffers end where the next page cannot be read.
 */
#include <regex.h>
#include <stdlib.h>
#include <sys/mman.h>
#include "settings.h"

#define CHECK(ok) do { if (!(ok)) { printf("line %d, round %d\n", __LINE__, round_now); exit(1); } } while (0)
#define COUNT(list) (sizeof(list) / sizeof(*(list)))

static int round_now;
static uint32_t seed = 1;

static struct {
	unsigned char data[2][UF_BLOCK], header[64];
	/* What the last save left, to recognize an intact record without a CRC. */
	unsigned char wrote[2][UF_RECORD];
	unsigned int size[2];
	int left;			/* Flash operations until one fails, or -1 */
	int heads, lost;		/* Header reads until the address is lost, or -1 */
	int erases, programs;
} board;

static unsigned int roll(unsigned int n)
{
	seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
	return seed % n;
}

/* One roll in each statement, so that every compiler draws the same cases. */
static void flip(unsigned char *p, unsigned int n)
{
	unsigned int bit = roll(8 * n);

	p[bit / 8] ^= 1 << bit % 8;
}

/* The magic is known without flash, so a record is only lost with the rest. */
static int intact(unsigned int slot)
{
	return board.size[slot] && !memcmp(board.data[slot] + 8, board.wrote[slot] + 8, board.size[slot] - 8);
}

static int mended(unsigned int slot)
{
	return intact(slot) && memcmp(board.data[slot], UF_MAGIC, 8);
}

static uint32_t number(unsigned int slot)
{
	return uf_get32(board.wrote[slot] + 8);
}

/* The newest intact record, or -1. */
static int newest(void)
{
	int a = intact(0), b = intact(1);

	return a && b ? number(1) > number(0) : a ? 0 : b ? 1 : -1;
}

static int works(void)
{
	return board.left < 0 || board.left-- > 0;
}

static int header(void *ctx, unsigned char *out, unsigned int n)
{
	(void)ctx;
	board.lost = !board.heads;
	if (board.lost)
		memset(out, 0x3c, n);
	else
		memcpy(out, board.header, n);
	board.heads -= board.heads > 0;
	return works() ? 0 : -EIO;
}

static int rd(void *ctx, unsigned int slot, unsigned int at, unsigned char *out, unsigned int n)
{
	(void)ctx;
	CHECK(slot < 2 && at + n <= UF_BLOCK);
	if (!works())
		return -EIO;
	memcpy(out, board.data[slot] + at, n);
	return 0;
}

static int er(void *ctx, unsigned int slot)
{
	(void)ctx;
	/* Never without the right address, and never the best copy there is. */
	CHECK(slot < 2 && !board.lost);
	CHECK(newest() != (int)slot);
	if (!works())
		return -EIO;
	board.erases++;
	memset(board.data[slot], 0xff, UF_BLOCK);
	board.size[slot] = 0;
	return 0;
}

static int pr(void *ctx, unsigned int slot, unsigned int at, const unsigned char *in, unsigned int n)
{
	(void)ctx;
	CHECK(slot < 2 && at + n <= UF_RECORD && !board.lost);
	if (!works())
		return -EIO;
	board.programs++;
	for (unsigned int i = 0; i < n; i++) {
		CHECK(board.data[slot][at + i] == 0xff);
		board.data[slot][at + i] = in[i];
	}
	memcpy(board.wrote[slot] + at, in, n);
	board.size[slot] = at ? at + n : 0;
	return 0;
}

static const struct uf_flash flash = { .header = header, .read = rd, .erase = er, .program = pr };

static void fresh(void)
{
	memset(&board, 0, sizeof(board));
	memset(board.data, 0xff, sizeof(board.data));
	board.left = board.heads = -1;
	memcpy(board.header, "\x27\x05\x19\x56", 4);
	memcpy(board.header + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME) - 1);
	uf_put32(board.header + 4, uf_crc(board.header, 64));
}

/* A record with a good checksum around any contents. */
static void forge(unsigned int slot, const char *magic, uint32_t generation, const char *text, unsigned int n)
{
	unsigned char *raw = board.data[slot];

	memset(raw, 0xff, UF_BLOCK);
	memcpy(raw, magic, 8);
	uf_put32(raw + 8, generation);
	uf_put32(raw + 12, n);
	memcpy(raw + UF_HEAD, text, n);
	uf_put32(raw + UF_HEAD + n, uf_crc(raw, UF_HEAD + n));
	memcpy(board.wrote[slot], raw, UF_RECORD);
	board.size[slot] = memcmp(magic, UF_MAGIC, 8) ? 0 : UF_HEAD + n + 4;
}

static const struct uf_store *now(void)
{
	static struct uf_store s;

	CHECK(!uf_load(&flash, &s));
	return &s;
}

static int change(const char *text)
{
	static struct uf_store s;
	static struct uf_fields next;
	int err = uf_load(&flash, &s);

	if (err)
		return err;
	memset(&next, 0, sizeof(next));
	if (s.current >= 0)
		next = s.slot[s.current].fields;
	err = uf_parse(text, strlen(text), &next);
	return err ? err : uf_replace(&flash, &s, &next);
}

static int same(const struct uf_fields *a, const struct uf_fields *b)
{
	for (int i = 0; i < F_COUNT; i++)
		if (strcmp(a->v[i], b->v[i]))
			return 0;
	return 1;
}

/* Memory whose last byte is followed by a page that cannot be touched. */
static unsigned char *edge(unsigned int n)
{
	enum { ROOM = 1 << 16, PAGE = 1 << 16 };
	static unsigned char *base;

	if (!base) {
		base = mmap(NULL, ROOM + PAGE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
		CHECK(base != MAP_FAILED && !mprotect(base + ROOM, PAGE, PROT_NONE));
	}
	CHECK(n <= ROOM);
	return base + ROOM - n;
}

#define DIGEST "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ./0123456789abcdefghijkl"
#define FULL "serial=TEST00ABCDEF\nmac=02:00:00:00:00:01\nslid=ABCDE12345\nuser=u@test\nsecret=s=1\nvlan=600\n"

/* The bytes in flash outlive an update of the image, so they are fixed here.
 * The checksum comes from another implementation (zlib).
 */
static void format(void)
{
	static const unsigned char record[] =
		"UFCONF1\0\0\0\0\1\0\0\0\x5a" FULL "\x4d\x38\xfb\xcb";

	fresh();
	CHECK(!change(FULL));
	CHECK(!memcmp(board.data[0], record, sizeof(record) - 1));
	CHECK(board.data[0][sizeof(record) - 1] == 0xff && board.data[1][0] == 0xff);
	CHECK(uf_crc((const unsigned char *)"123456789", 9) == 0xcbf43926U);
}

/* Every single bit of the newest record: the older one answers, and the next
 * save repairs the damage. Without an older one, nothing invented is returned.
 * Damage in the magic alone loses nothing, and the next save repairs it too.
 */
static void every_bit(void)
{
	static typeof(board) saved;
	const struct uf_store *s;

	for (int copies = 1; copies < 3; copies++) {
		int slot = copies - 1;

		fresh();
		CHECK(!change(FULL) && (copies < 2 || !change("serial=NEXT00000002\n")));
		saved = board;
		for (unsigned int bit = 0; bit < 8 * saved.size[slot]; bit++) {
			round_now = bit;
			board = saved;
			board.data[slot][bit / 8] ^= 1 << bit % 8;
			s = now();
			CHECK(s->damaged);
			if (bit < 64) {
				CHECK(s->current == slot && !strcmp(s->slot[slot].fields.v[F_USER], "u@test"));
				CHECK(!strcmp(s->slot[slot].fields.v[F_SERIAL], copies == 2 ? "NEXT00000002" : "TEST00ABCDEF"));
				CHECK(!change("serial=LAST00000003\n"));
				s = now();
				CHECK(!s->damaged && s->current == !slot && !strcmp(s->slot[!slot].fields.v[F_USER], "u@test"));
				continue;
			}
			CHECK(s->current == copies - 2 && s->slot[slot].state == SLOT_TORN && !s->slot[slot].fields.v[F_SERIAL][0]);
			if (copies > 1)
				CHECK(!strcmp(s->slot[0].fields.v[F_SERIAL], "TEST00ABCDEF"));
			CHECK(!change("serial=LAST00000003\n"));
			s = now();
			CHECK(!s->damaged && s->current == 1 && s->slot[1].generation == 2);
			CHECK(!strcmp(s->slot[1].fields.v[F_USER], copies < 2 ? "" : "u@test"));
		}
	}
	/* The rest of the block is not part of the record. */
	board = saved;
	for (unsigned int at = saved.size[1]; at < UF_BLOCK; at += 1 + roll(4096))
		board.data[1][at] = roll(256);
	s = now();
	CHECK(s->current == 1 && !s->damaged);
}

/* The newest record stops at every length, before three kinds of rubbish. */
static void truncated(void)
{
	static typeof(board) saved;

	fresh();
	CHECK(!change(FULL) && !change("serial=NEXT00000002\n"));
	saved = board;
	for (unsigned int n = 0; n < saved.size[1]; n++) {
		for (int kind = 0; kind < 3; kind++) {
			const struct uf_store *s;

			round_now = n;
			board = saved;
			for (unsigned int i = n; i < UF_BLOCK; i++)
				board.data[1][i] = kind ? (kind > 1) * (i * 167 + 13) : 0xff;
			CHECK(!intact(1));
			s = now();
			CHECK(!s->current && s->damaged == (n || kind) && !strcmp(s->slot[0].fields.v[F_SERIAL], "TEST00ABCDEF"));
			CHECK(!change("slid=ZZZZZ99999\n"));
			s = now();
			CHECK(s->current == 1 && !s->damaged && !strcmp(s->slot[1].fields.v[F_SLID], "ZZZZZ99999"));
		}
	}
}

static void harm(unsigned int slot)
{
	unsigned char *raw = board.data[slot];
	unsigned int n = board.size[slot] ? board.size[slot] : 64, at = roll(n), kind = roll(9);

	switch (kind) {
	case 0: break;
	case 1: for (int i = roll(8); i >= 0; i--) flip(raw, n); break;
	case 2: for (unsigned int i = roll(64); i && at < n; i--) raw[at++] = roll(256); break;
	case 3: memset(raw + at, roll(2) ? 0xff : 0, UF_BLOCK - at); break;
	case 4: flip(raw + n, UF_BLOCK - n); break;
	case 5: memset(raw, roll(2) ? 0xff : 0, UF_BLOCK); break;
	case 6: memcpy(raw, board.data[!slot], UF_BLOCK); break;	/* In the wrong block */
	case 7: memmove(raw + at + 1, raw + at, n - at); break;
	default:					/* First write cut in the magic */
		memset(raw + 8, 0xff, UF_BLOCK - 8);
		raw[at % 8] |= roll(256);
	}
}

static int all_ones(const unsigned char *p, unsigned int n)
{
	while (n && p[n - 1] == 0xff)
		n--;
	return !n;
}

/* The state that the comment in settings.h promises, from what was written. */
static int expected(unsigned int slot)
{
	const unsigned char *raw = board.data[slot];

	if (intact(slot))
		return SLOT_VALID;
	if (!memcmp(raw, UF_MAGIC, 8))
		return SLOT_TORN;
	if (all_ones(raw, UF_BLOCK))
		return SLOT_BLANK;
	for (int i = 0; i < 8; i++)
		if (UF_MAGIC[i] & ~raw[i])
			return SLOT_FOREIGN;
	return all_ones(raw + 8, UF_BLOCK - 8) ? SLOT_TORN : SLOT_FOREIGN;
}

/* Up to three damages over either block or both, after any short history. */
static void random_damage(int rounds)
{
	static struct uf_fields kept[2], want;
	int seen[4][4] = { 0 }, refused = 0;

	for (round_now = 0; round_now < rounds; round_now++) {
		const struct uf_store *s;
		char text[128];
		int state[2], best, stuck, err;
		uint32_t next;

		fresh();
		for (int i = roll(4); i; i--) {
			unsigned int name = roll(1U << 31);

			snprintf(text, sizeof(text), "serial=SAVE%08X\nslid=%s\n", name, roll(2) ? "0011223344556677889F" : "");
			CHECK(!change(text));
			if (roll(2))
				CHECK(!change(roll(2) ? "user=\nsecret=\nvlan=\n" : "user=u\nsecret=s\nvlan=7\n"));
		}
		s = now();
		for (int i = 0; i < 2; i++)
			kept[i] = s->slot[i].fields;
		for (int i = roll(4); i; i--)
			harm(roll(2));
		best = newest();
		s = now();
		for (int i = 0; i < 2; i++) {
			state[i] = expected(i);
			CHECK(s->slot[i].state == state[i]);
			if (state[i] == SLOT_VALID)
				CHECK(same(&s->slot[i].fields, &kept[i]) && s->slot[i].generation == number(i));
		}
		seen[state[0]][state[1]]++;
		CHECK(s->current == best);
		CHECK(s->damaged == (state[0] >= SLOT_TORN || state[1] >= SLOT_TORN || mended(0) || mended(1)));
		stuck = best < 0 && ((state[0] == SLOT_FOREIGN && state[1] != SLOT_TORN) ||
				     (state[1] == SLOT_FOREIGN && state[0] != SLOT_TORN));
		memset(&want, 0, sizeof(want));
		if (best >= 0)
			want = kept[best];
		strcpy(want.v[F_SERIAL], "DONE00000001");
		next = best >= 0 ? number(best) + 1 : 0;
		board.erases = board.programs = 0;
		err = change("serial=DONE00000001\n");
		if (stuck) {
			CHECK(err == -EEXIST && !board.erases && !board.programs);
			refused++;
			continue;
		}
		CHECK(!err && board.programs == 2);
		s = now();
		CHECK(s->current >= 0 && !s->damaged && same(&s->slot[s->current].fields, &want));
		CHECK(s->slot[s->current].generation == (best >= 0 ? next : (uint32_t)s->current + 1));
	}
	/* The dice must have reached every pair of states. */
	for (int i = 0; i < 16; i++)
		CHECK(seen[i / 4][i % 4]);
	CHECK(refused > rounds / 100);
	printf("settings damage: %d random cases, %d refused\n", rounds, refused);
}

/* The number of saves: comparison without a sign, one parity for each block,
 * no zero, and a stop at the end instead of a new record that looks old.
 */
static void counters(void)
{
	static const uint32_t pairs[][2] = {	/* Block 0 holds odd numbers */
		{ 1, 2 }, { 3, 2 }, { 0x7fffffff, 0x80000000 }, { 0x80000001, 0x80000000 },
		{ 0xffffffff, 0xfffffffe }, { 0xfffffffd, 0xfffffffe }, { 1, 0xfffffffe }, { 0xffffffff, 2 },
	};
	const struct uf_store *s;

	for (unsigned int i = 0; i < COUNT(pairs); i++) {
		uint32_t top = pairs[i][0] > pairs[i][1] ? pairs[i][0] : pairs[i][1];

		round_now = i;
		fresh();
		forge(0, UF_MAGIC, pairs[i][0], "serial=ODDS00000001\n", 20);
		forge(1, UF_MAGIC, pairs[i][1], "serial=EVEN00000002\n", 20);
		s = now();
		CHECK(s->current == (pairs[i][1] > pairs[i][0]) && s->slot[s->current].generation == top && !s->damaged);
		if (top == 0xffffffff) {
			CHECK(change("slid=ABCDE12345\n") == -EOVERFLOW && change("serial=\n") == -EOVERFLOW);
			CHECK(!board.erases && !board.programs && now()->slot[0].generation == top);
			/* Its loss leaves the other copy, which can still be replaced. */
			board.data[0][20] ^= 4;
		}
		top = now()->slot[now()->current].generation;
		CHECK(!change("slid=ABCDE12345\n"));
		s = now();
		CHECK(s->slot[s->current].generation == top + 1 && !strcmp(s->slot[s->current].fields.v[F_SLID], "ABCDE12345"));
	}
	/* Saves in a row across the sign bit alternate and never go back. */
	fresh();
	forge(1, UF_MAGIC, 0x7ffffff0, "", 0);
	for (uint32_t i = 0x7ffffff1; i != 0x80000010; i++) {
		CHECK(!change(i & 1 ? "serial=ODDS00000001\n" : "serial=EVEN00000002\n"));
		s = now();
		CHECK(s->slot[s->current].generation == i && s->current == !(i & 1));
	}
	for (uint32_t i = 0; i < 4; i++) {
		static const uint32_t wrong[4][2] = { { 0, 0 }, { 1, 0 }, { 0, 2 }, { 1, 0xffffffff } };

		fresh();
		forge(wrong[i][0], UF_MAGIC, wrong[i][1], "serial=EVEN00000002\n", 20);
		s = now();
		CHECK(s->current < 0 && s->damaged && s->slot[wrong[i][0]].state == SLOT_TORN);
	}
}

/* Records of a later version. Another magic is unknown data: it stays while
 * it is alone. The same magic with contents this version cannot read, even
 * under a good checksum, is a damaged record of ours.
 */
static void versions(void)
{
	static const struct { const char *text; unsigned int n; } odd[] = {
#define TEXT(s) { s, sizeof(s) - 1 }
		TEXT("serial=TEST00ABCDEF\ncolor=blue\n"), TEXT("color=blue\n"), TEXT("Serial=TEST00ABCDEF\n"),
		TEXT("serial=TEST00ABCDEF\nserial=TEST00ABCDEF\n"), TEXT("serial=TEST00ABCDEF"), TEXT("\n"), TEXT("\0"),
		TEXT("serial=TEST00ABCDEF\n\0"), TEXT("user=u\0x\nsecret=s\nvlan=1\n"), TEXT("user=u\n"),
		TEXT("serial=TEST00ABCDEF\n\xff\xff\xff\xff"), TEXT("vlan=4084\nuser=u\nsecret=s\n"),
	};
	static unsigned char before[2][UF_BLOCK];
	const struct uf_store *s;
	char magic[8] = UF_MAGIC;

	for (int c = '0'; c <= 'Z'; c++) {
		if (c == '1')
			continue;
		magic[6] = c;
		for (int both = 0; both < 2; both++) {
			round_now = c;
			fresh();
			forge(both ? 1 : c & 1, magic, 2 - !both * (c & 1), FULL, sizeof(FULL) - 1);
			if (both)
				forge(0, magic, 1, FULL, sizeof(FULL) - 1);
			memcpy(before, board.data, sizeof(before));
			s = now();
			CHECK(s->current < 0 && s->damaged);
			CHECK(change("serial=NEXT00000002\n") == -EEXIST && change("serial=\n") == -EEXIST);
			CHECK(!memcmp(before, board.data, sizeof(before)) && !board.erases && !board.programs);
		}
		/* Next to a record of this version it is only the damaged copy. */
		fresh();
		forge(0, UF_MAGIC, 1, FULL, sizeof(FULL) - 1);
		forge(1, magic, 2, FULL, sizeof(FULL) - 1);
		s = now();
		CHECK(!s->current && s->damaged && !change("serial=NEXT00000002\n"));
		s = now();
		CHECK(s->current == 1 && !s->damaged && !strcmp(s->slot[1].fields.v[F_USER], "u@test"));
	}
	for (unsigned int i = 0; i < COUNT(odd); i++) {
		round_now = i;
		fresh();
		forge(1, UF_MAGIC, 2, odd[i].text, odd[i].n);
		s = now();
		CHECK(s->current < 0 && s->slot[1].state == SLOT_TORN && !s->slot[1].fields.v[F_SERIAL][0]);
		forge(0, UF_MAGIC, 1, FULL, sizeof(FULL) - 1);
		s = now();
		CHECK(!s->current && s->damaged && !strcmp(s->slot[0].fields.v[F_SERIAL], "TEST00ABCDEF"));
	}
}

/* Any length in the header, with the record at the edge of memory. */
static void lengths(void)
{
	static const uint32_t sizes[] = {
		0, 1, UF_TEXT - 1, UF_TEXT, UF_TEXT + 1, UF_TEXT + 4, UF_RECORD, UF_BLOCK, 0x7fffffff, 0x80000000,
		0xffffffff, 0xfffffffc, 0xfffffff0, 0xffffffec, (uint32_t)-UF_HEAD - 4,
	};
	static struct uf_slot s;
	unsigned char *raw = edge(UF_RECORD);

	for (round_now = 0; round_now < 3000; round_now++) {
		uint32_t n = round_now < (int)COUNT(sizes) ? sizes[round_now] :
			     roll(2) ? roll(2 * UF_TEXT) : roll(1U << 31) << 1;

		for (unsigned int i = 0; i < UF_RECORD; i++)
			raw[i] = roll(256);
		memcpy(raw, UF_MAGIC, 8);
		uf_put32(raw + 8, 1);
		uf_put32(raw + 12, n);
		if (n <= UF_TEXT)	/* Rubbish under a good checksum reaches the parser */
			uf_put32(raw + UF_HEAD + n, uf_crc(raw, UF_HEAD + n));
		memset(&s, 0, sizeof(s));
		uf_decode(raw, 0, &s);
		CHECK(s.state == (n ? SLOT_TORN : SLOT_VALID) && !s.fields.v[F_SERIAL][0]);
	}
}

/* The longest value of every field at once. */
static void longest(void)
{
	static const char *const top[] = {
		"TEST00ABCDEF", "02:00:00:00:00:01", "0123456789abcdefABCD",
		"~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~",
		"!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!!", "untagged",
	};
	static struct uf_fields f, g;
	static struct uf_slot s;
	unsigned char *raw = edge(UF_RECORD), *text;
	unsigned int n;

	memset(&f, 0, sizeof(f));
	for (unsigned int i = 0; i < COUNT(top); i++)
		strcpy(f.v[i], top[i]);
#ifdef UF_FILES
	for (int i = F_WIRELESS; i <= F_PACKAGES; i++)
		memset(f.v[i], '/', UF_WIDTH - 4);
	strcpy(f.v[F_PANEL], "$6$saltsaltsaltsalt$" DIGEST);
	strcpy(f.v[F_PRIORITY], "7");
	memset(f.v[F_LABEL], 'f', 2 * UF_LABEL);
	strcpy(f.v[F_VLANS], "manual");
	for (int i = 0; i < 8; i++)
		sprintf(f.v[F_VLANS] + strlen(f.v[F_VLANS]), ",%d:7:%s", 4083 - i, f.v[F_LABEL]);
	for (int i = 0; i < 16; i++) {
		sprintf(f.v[F_DEVICES] + strlen(f.v[F_DEVICES]), "%s0200000000%02x:%d:%s:1:%s:o", i ? "," : "", i, 239 + i,
			f.v[F_LABEL], i < 8 ? "" : "7f23592359");
		sprintf(f.v[F_FORWARDS] + strlen(f.v[F_FORWARDS]), "%sb:%d:%d:254:%d:%s", i ? "," : "", 60000 + 9 * i,
			60008 + 9 * i, 60000 + 9 * i, f.v[F_LABEL]);
	}
	strcpy(f.v[F_DNS], "223.255.255.254,223.255.255.255");
	strcpy(f.v[F_RESTART], "7f2359");
	strcpy(f.v[F_GUIDE], "off");
	strcpy(f.v[F_SIX], "on");
	strcpy(f.v[F_GUARD], "adflp");
	for (int i = 0; i < 64; i++)
		sprintf(f.v[F_KNOWN] + strlen(f.v[F_KNOWN]), "%s0200000000%02x", i ? "," : "", i);
	strcpy(f.v[F_SAVED], "9999999999");
#endif
	for (int i = 0; i < F_COUNT; i++) {
		CHECK(uf_field_ok(i, f.v[i]));
		g = f;		/* No value grows by a letter */
		n = strlen(g.v[i]);
		g.v[i][n] = n ? g.v[i][n - 1] : 'x';
		CHECK(n + 1 >= UF_WIDTH || !uf_field_ok(i, g.v[i]));
	}
	n = uf_encode(&f, 1, raw);
	CHECK(n <= UF_RECORD);
#ifdef UF_FILES
	/* Every field was as long as it can be, so this is what a block must take. */
	CHECK(n > 3 * UF_WIDTH + strlen(f.v[F_DEVICES]) + strlen(f.v[F_FORWARDS]) && UF_RECORD < UF_BLOCK);
#endif
	uf_decode(raw, 0, &s);
	CHECK(s.state == SLOT_VALID && same(&s.fields, &f));
	/* The same text as input, ending where the memory ends. */
	n -= UF_HEAD + 4;
	text = edge(n);
	memmove(text, raw + UF_HEAD, n);
	memset(&g, 0, sizeof(g));
	CHECK(!uf_parse((char *)text, n, &g) && same(&f, &g));
	for (unsigned int cut = 1; cut < 200 && cut < n; cut++) {
		CHECK(uf_parse((char *)text + cut, n - cut, &g) || !memcmp(text + cut - 1, "\n", 1));
		g = f;
	}
	fresh();
	{
		static struct uf_store all;

		CHECK(!uf_load(&flash, &all) && !uf_replace(&flash, &all, &f) && !uf_replace(&flash, &all, &f));
		CHECK(all.current == 1 && same(&all.slot[0].fields, &f) && same(&all.slot[1].fields, &f));
	}
}

#ifdef UF_FILES
/* What no pattern can say about the lists: repeated and empty entries. */
static int lists(int field, const char *s)
{
	static struct { char mac[13], host[4]; int kinds, first, last; } met[64];
	int n = 0;

	for (const char *p = s, *next; p; p = next, n++) {
		char part[6][200] = { "" };
		int k = 0, at = 0, inside;

		next = strchr(p, ',');
		if (next)
			next++;
		if (field == F_DNS) {
			if (!strncmp(p, "127.", 4) || !strncmp(p, "169.254.", 8) || !strncmp(p, "192.168.58.", 11))
				return 0;
			if (n && !strncmp(s, p, strlen(p)) && s[strlen(p)] == ',')
				return 0;
			continue;
		}
		for (const char *c = p; *c && *c != ','; c++)
			if (*c == ':')
				k++, at = 0;
			else if (k < 6)
				part[k][at++] = *c;
		if (field == F_DEVICES) {
			strcpy(met[n].mac, part[0]), strcpy(met[n].host, part[1]);
			if (!strcmp(part[0], "000000000000") || !strncmp(part[4], "00", 2) ||
			    (!part[1][0] && !part[2][0] && part[3][0] == '0' && !part[4][0] && !part[5][0]))
				return 0;
			for (int i = 0; i < n; i++)
				if (!strcmp(met[i].mac, part[0]) || (part[1][0] && !strcmp(met[i].host, part[1])))
					return 0;
			continue;
		}
		if (field == F_KNOWN) {
			strcpy(met[n].mac, part[0]);
			if (!strcmp(part[0], "000000000000"))
				return 0;
			for (int i = 0; i < n; i++)
				if (!strcmp(met[i].mac, part[0]))
					return 0;
			continue;
		}
		met[n].kinds = part[0][0] == 't' ? 1 : part[0][0] == 'u' ? 2 : 3;
		met[n].first = atoi(part[1]), met[n].last = atoi(part[2]), inside = atoi(part[4]);
		if (met[n].last > 65535 || met[n].last < met[n].first || inside > 65535 ||
		    (met[n].last != met[n].first && inside != met[n].first))
			return 0;
		for (int port = met[n].first; port <= met[n].last; port++) {
			if (met[n].kinds > 1 && (port == 67 || port == 68))
				return 0;
			for (int i = 0; i < n; i++)
				if (met[i].kinds & met[n].kinds && port >= met[i].first && port <= met[i].last)
					return 0;
		}
	}
	return 1;
}
#endif

/* The rules for each value, written again as patterns. */
static void values(int rounds)
{
#define B64 "[0-9A-Za-z+/]"
#define FILE_RULE "^(" B64 "{4})*(" B64 "{4}|" B64 "{3}=|" B64 "{2}==)$", "Y29uZmlnCg=="
#define HOST_RULE "([2-9]|[1-9][0-9]|1[0-9][0-9]|2[0-4][0-9]|25[0-4])"
#define CLOCK_RULE "([01][0-9]|2[0-3])[0-5][0-9]"
#define MAC_RULE "[0-9a-f][02468ace][0-9a-f]{10}"
#define DEVICE_RULE MAC_RULE ":" HOST_RULE "?:([0-9a-f]{2}){0,80}:[01]:([0-7][0-9a-f]" CLOCK_RULE CLOCK_RULE ")?(:[pctrago])?"
#define FORWARD_RULE "[tub]:[1-9][0-9]{0,4}:[1-9][0-9]{0,4}:" HOST_RULE ":[1-9][0-9]{0,4}:([0-9a-f]{2}){0,80}"
#define BYTE_RULE "(0|[1-9][0-9]?|1[0-9][0-9]|2[0-4][0-9]|25[0-5])"
#define SERVER_RULE "([1-9][0-9]?|1[0-9][0-9]|2[01][0-9]|22[0-3])[.]" BYTE_RULE "[.]" BYTE_RULE "[.]" BYTE_RULE
	static const char *const rule[F_COUNT][2] = {
		{ "^[0-9A-Za-z]{4}[0-9A-F]{8}$", "TEST00ABCDEF" },
		{ "^[0-9a-f][02468ace](:[0-9a-f]{2}){5}$", "02:00:00:00:00:01" },
		{ "^([!-~]{10}|[0-9A-Fa-f]{20})$", "0011223344556677889F" },
		{ "^[!-~]{1,63}$", "customer@test" }, { "^[!-~]{1,63}$", "a\"b\\c=#1'$x" },
		{ "^(untagged|[1-9][0-9]{0,3})$", "4083" },
#ifdef UF_FILES
		{ FILE_RULE }, { FILE_RULE }, { FILE_RULE }, { FILE_RULE }, { FILE_RULE },
		{ "^[$]6[$][./0-9A-Za-z]{1,16}[$][./0-9A-Za-z]{86}$", "$6$saltsaltsaltsalt$" DIGEST },
		{ "^[1-7]$", "5" }, { "^([0-9a-f]{2}){1,80}$", "c3a7" },
		{ "^(auto|manual)(,[1-9][0-9]{0,3}:[0-7]:([0-9a-f]{2}){0,80}){0,8}$", "auto,9:0:,8:7:0a" },
		{ "^" DEVICE_RULE "(," DEVICE_RULE "){0,15}$", "02000000000a:50::0::p,0200000000fa::0a:1:7f22000630" },
		{ "^" FORWARD_RULE "(," FORWARD_RULE "){0,15}$", "t:80:80:2:8080:,b:99:102:30:99:0a,u:80:80:9:9:" },
		{ "^" SERVER_RULE "(," SERVER_RULE ")?$", "1.1.1.1,192.168.5.80" },
		{ "^([1-7][0-9a-f]|0[1-9a-f])" CLOCK_RULE "$", "7f0400" }, { "^off$", "off" }, { "^on$", "on" },
		{ "^(none|a?d?f?g?l?p?s?t?u?x?)$", "dfp" }, { "^" MAC_RULE "(," MAC_RULE "){0,63}$", "02000000000a,0200000000fa" },
		{ FILE_RULE },
		{ "^[1-9][0-9]{9}$", "1797619815" },
#endif
	};
	static const char pool[] = "0099aafFAGgZz/:@[`{!~ =+-.$,\n\t\x7f\x80\xff";
	regex_t want[F_COUNT];
	int taken = 0;

	for (int i = 0; i < F_COUNT; i++)
		CHECK(!regcomp(&want[i], rule[i][0], REG_EXTENDED | REG_NOSUB));
	for (round_now = 0; round_now < rounds; round_now++) {
		char s[256];
		int i = roll(F_COUNT), n, ok;

		strcpy(s, rule[roll(8) ? i : (int)roll(F_COUNT)][1]);
		n = strlen(s);
		for (int edits = roll(4); edits; edits--) {
			int at = roll(n + 1), c = pool[roll(sizeof(pool) - 1)];

			switch (roll(4)) {
			case 0: if (at < n) s[at] = c; break;
			case 1: if (n < 250) memmove(s + at + 1, s + at, n - at + 1), s[at] = c, n++; break;
			case 2: if (at < n) memmove(s + at, s + at + 1, n - at), n--; break;
			default: if (n && 2 * n < 250) memcpy(s + n, s, n), n *= 2, s[n -= roll(4) % n] = 0;
			}
		}
		s[n] = 0;
		ok = !n || !regexec(&want[i], s, 0, NULL, 0);
		if (i == F_MAC && !strcmp(s, "00:00:00:00:00:00"))
			ok = 0;
		if (i == F_VLAN && n && s[0] != 'u' && atoi(s) > 4083)
			ok = 0;
#ifdef UF_FILES
		if (i == F_VLANS && ok) {
			static unsigned char met[10000];

			memset(met, 0, sizeof(met));
			for (const char *p = strchr(s, ','); p; p = strchr(p + 1, ','))
				ok &= atoi(p + 1) <= 4083 && !met[atoi(p + 1)]++;
		}
		if (((i >= F_DEVICES && i <= F_DNS) || i == F_KNOWN) && n && ok)
			ok = lists(i, s);
#endif
		if (uf_field_ok(i, s) != ok) {
			printf("%s, expected %d: %s\n", uf_names[i], ok, s);
			CHECK(0);
		}
		taken += ok;
	}
	CHECK(taken > rounds / 5 && taken < rounds * 4 / 5);
	for (int i = 0; i < F_COUNT; i++)
		regfree(&want[i]);
}

/* Damaged input text: refused without a trace, or every line of it is kept. */
static void texts(int rounds)
{
	static const char *const line[] = {
		"serial=TEST00ABCDEF\n", "mac=02:00:00:00:00:01\n", "slid=ABCDE12345\n", "user=u\nsecret=s=1\nvlan=600\n", "slid=\n",
	};
	static struct uf_fields f, old;
	int taken = 0;

	for (round_now = 0; round_now < rounds; round_now++) {
		char s[256] = "", *text;
		unsigned int n, first = roll(5), lines = 0;
		int clean, err;

		for (unsigned int i = 0; i <= roll(4); i++)
			strcat(s, line[(first + i) % 5]);
		n = strlen(s);
		clean = !strstr(s, "slid=A") || !strstr(s, "slid=\n");
		if (roll(3)) {
			clean = -1;
			for (int i = roll(3); i >= 0; i--) {
				char *at = s + roll(n);

				*at = "\n=\0sv0 \xff"[roll(8)];
			}
			if (roll(2))
				n -= roll(n);
		}
		text = (char *)edge(n);
		memcpy(text, s, n);
		memset(&f, 0, sizeof(f));
		strcpy(f.v[F_SERIAL], "KEPT00000009");
		old = f;
		err = uf_parse(text, n, &f);
		CHECK(!err || (err == -EINVAL && same(&f, &old)));
		CHECK(clean < 0 || clean == !err);
		if (err)
			continue;
		taken++;
		CHECK(n && text[n - 1] == '\n' && uf_fields_ok(&f));
		for (char *at = text, *end; at < text + n; at = end + 1, lines++) {
			int i;

			end = memchr(at, '\n', text + n - at);
			for (i = 0; i < F_COUNT; i++) {
				char whole[UF_WIDTH + 16];
				int size = snprintf(whole, sizeof(whole), "%s=%s", uf_names[i], f.v[i]);

				if (size == end - at && !memcmp(whole, at, size))
					break;
			}
			CHECK(i < F_COUNT);
		}
		CHECK(lines && lines <= F_COUNT);
	}
	CHECK(taken > rounds / 10 && taken < rounds * 9 / 10);
}

/* Each flash operation in turn reports an error, and the bus loses the
 * address before each check of the header. No value is lost.
 */
static void failures(void)
{
	static const char *const text[] = { "serial=NEXT00000002\n", "user=\nsecret=\nvlan=\n" };

	for (int kind = 0; kind < 2; kind++) {
		for (int lose = 0; lose < 2; lose++) {
			int err = 1, bad = 0;

			for (int step = 0; err; step++, bad++) {
				const struct uf_store *s;
				const char *serial;

				round_now = step;
				fresh();
				CHECK(!change(FULL) && !change("slid=ZZZZZ99999\n"));
				if (lose)
					board.heads = step;
				else
					board.left = step;
				err = change(text[kind]);
				CHECK(!err || err == (lose ? -ENODEV : -EIO) || (!lose && err == -ENODEV));
				board.heads = board.left = -1;
				s = now();
				CHECK(s->current >= 0);
				serial = s->slot[s->current].fields.v[F_SERIAL];
				CHECK(!strcmp(serial, "TEST00ABCDEF") || (!kind && !strcmp(serial, "NEXT00000002")));
				CHECK(!change("serial=LAST00000003\n") && !now()->damaged);
			}
			/* One check when loading, one before each erase, one after each. */
			CHECK(lose ? bad == (kind ? 6 : 4) : bad > 60);
		}
	}
}

int main(void)
{
	static void (*const part[])(void) = { format, every_bit, truncated, counters, versions, lengths, longest, failures };

	for (unsigned int i = 0; i < COUNT(part); i++)
		part[i]();
	random_damage(4000);
	values(40000);
	texts(20000);
	return 0;
}
