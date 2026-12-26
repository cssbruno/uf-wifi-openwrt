// SPDX-License-Identifier: GPL-2.0-only
/* Keep the owner's settings in the two flash blocks of the WAN image.
 * Values arrive on standard input and leave only through "get". They never
 * appear in arguments, messages or the status line.
 */
#include "flash.h"

#define WIPE "UF-WIFI WIPE\0\0\0"		/* In its last block until all of it is erased */

struct mtd {
	int header, store, data, reading;
	struct sizes size;
};

/* Whoever only reads does no harm while uf-image replaces the image, which can
 * take minutes. Its mark stands at the same place, so the address is right.
 */
static int marked(void *ctx)
{
	struct mtd *mtd = ctx;
	char text[sizeof(MARK)];

	return BANK_WRITABLE && mtd->reading && !whole(mtd->header, 0, text, sizeof(text), 0) && !memcmp(text, MARK, sizeof(text));
}

static int read_header(void *ctx, unsigned char *out, unsigned int n)
{
	return whole(((struct mtd *)ctx)->header, 0, out, n, 0);
}

static int read_slot(void *ctx, unsigned int slot, unsigned int at, unsigned char *out, unsigned int n)
{
	return whole(((struct mtd *)ctx)->store, slot * UF_BLOCK + at, out, n, 0);
}

static int erase_slot(void *ctx, unsigned int slot)
{
	struct erase_info_user block = { .start = slot * UF_BLOCK, .length = UF_BLOCK };

	return ioctl(((struct mtd *)ctx)->store, MEMERASE, &block) ? -errno : 0;
}

static int program_slot(void *ctx, unsigned int slot, unsigned int at, const unsigned char *in, unsigned int n)
{
	return whole(((struct mtd *)ctx)->store, slot * UF_BLOCK + at, (void *)in, n, 1);
}

static int fail(const char *what)
{
	fprintf(stderr, "uf-settings: %s\n", what);
	return 1;
}

static const char *reason(int err)
{
	switch (err) {
	case -EINVAL: return "Refused values. Nothing was written.";
	case -ENODEV: return "The flash did not show this image where expected. Nothing was written.";
#ifdef UF_FILES
	case -ESTALE: return "There is nothing to go back to. Nothing was written.";
#endif
	case -EEXIST: return "The flash blocks hold unknown data. Nothing was written.";
	default: return "The flash did not confirm the operation.";
	}
}

static void show(const struct uf_store *s, int err)
{
	static const struct uf_fields none;
	const struct uf_slot *now = s->current >= 0 ? &s->slot[s->current] : NULL;
	const struct uf_fields *f = now ? &now->fields : &none;

	printf("settings=v1 state=%s generation=%lu serial=%d mac=%d slid=%d login=%d vlan=%s\n",
	       err ? "unavailable" : now ? (s->damaged ? "fallback" : "saved") : s->damaged ? "damaged" : "empty",
	       now ? (unsigned long)now->generation : 0UL, !!f->v[F_SERIAL][0], !!f->v[F_MAC][0],
	       !!f->v[F_SLID][0], !!f->v[F_USER][0], f->v[F_VLAN][0] ? f->v[F_VLAN] : "none");
}

static int raw_slid(const char *s)
{
	unsigned char out[10];

	if (strlen(s) == 20) {
		for (int i = 0; i < 10; i++) {
			char pair[3] = { s[2 * i], s[2 * i + 1], 0 };

			out[i] = strtoul(pair, NULL, 16);
		}
	} else {
		memcpy(out, s, 10);
	}
	return fwrite(out, 1, 10, stdout) == 10 && !fflush(stdout) ? 0 : 1;
}

#ifdef UF_FILES
/* What an undo would do: the times of both records and the names of the
 * fields that differ, never a value. "+" comes back, "-" goes away.
 */
static int previous(const struct uf_store *s)
{
	const struct uf_fields *now, *old = uf_before(s);

	if (!old)
		return 1;
	now = &s->slot[s->current].fields;
	printf("previous=v1 generation=%lu saved=%s before=%s changes=", (unsigned long)s->slot[s->current].generation,
	       now->v[F_SAVED][0] ? now->v[F_SAVED] : "none", old->v[F_SAVED][0] ? old->v[F_SAVED] : "none");
	for (int i = 0, n = 0; i < F_SAVED; i++)
		if (strcmp(now->v[i], old->v[i]))
			printf("%s%s%s", n++ ? "," : "", !now->v[i][0] ? "+" : !old->v[i][0] ? "-" : "", uf_names[i]);
	return puts("") < 0 || fflush(stdout);
}

/* "GENERATION SAVED\n", as the page learned the first one. SAVED can be empty. */
static int go_back(const struct uf_flash *flash, struct uf_store *s, char *text, size_t given)
{
	char *end;
	unsigned long seen;

	if (given < 3 || given > 32 || text[given - 1] != '\n' || text[0] < '1' || text[0] > '9')
		return -EINVAL;
	text[given - 1] = 0;
	errno = 0;
	seen = strtoul(text, &end, 10);
	if (errno || seen > 0xffffffffUL || *end != ' ')
		return -EINVAL;
	return uf_undo(flash, s, seen, end + 1);
}

static int blank(int fd, unsigned int at)
{
	unsigned char part[4096];
	int err;

	for (unsigned int n = 0; n < UF_BLOCK; n += sizeof(part)) {
		err = whole(fd, at + n, part, sizeof(part), 0);
		if (err)
			return err;
		for (unsigned int i = 0; i < sizeof(part); i++)
			if (part[i] != 0xff)
				return 0;
	}
	return 1;
}

static int clear(int fd, unsigned int at)
{
	struct erase_info_user block = { .start = at, .length = UF_BLOCK };
	int empty = blank(fd, at);

	if (empty)
		return empty < 0 ? empty : 0;
	if (ioctl(fd, MEMERASE, &block))
		return -errno;
	empty = blank(fd, at);
	return empty == 1 ? 0 : empty ? empty : -EIO;
}

/* Erase the partition of the owner's files, never while it is mounted. The
 * mark in the last block goes last, so that a power cut leaves no remains:
 * the next start-up asks for "tidy" and finishes. "later" writes only the mark.
 */
static int wipe(const struct mtd *mtd, const char *action)
{
	unsigned int last = mtd->size.data - UF_BLOCK;
	char mark[sizeof(WIPE)];
	int err = whole(mtd->data, last, mark, sizeof(mark), 0), marked = !memcmp(mark, WIPE, sizeof(mark));

	if (err || (!marked && !strcmp(action, "tidy")))
		return err;
	if (!marked) {
		err = clear(mtd->data, last);
		if (!err)
			err = whole(mtd->data, last, (void *)WIPE, sizeof(WIPE), 1);
	}
	if (!strcmp(action, "wipe-later"))
		return err;
	for (unsigned int at = 0; !err && at <= last; at += UF_BLOCK)
		err = clear(mtd->data, at);
	return err;
}
#endif

int main(int argc, char **argv)
{
	const char *action = argc > 1 ? argv[1] : "";
	int get = argc == 3 && !strcmp(action, "get");
	int set = !strcmp(action, "set"), test = !strcmp(action, "test"), erase = !strcmp(action, "erase");
#ifdef UF_FILES
	int back = !strcmp(action, "undo"), before = !strcmp(action, "previous");
	int files = !strcmp(action, "tidy") || !strcmp(action, "wipe") || !strcmp(action, "wipe-later");
#else
	const int back = 0, before = 0, files = 0;
#endif
	struct mtd mtd = { .header = -1, .store = -1, .data = -1 };
	struct uf_flash flash = {
		.ctx = &mtd, .header = read_header, .marked = marked, .read = read_slot, .erase = erase_slot, .program = program_slot,
	};
	struct uf_store store = { .current = -1 };
	struct uf_fields next = { 0 };
	char text[UF_TEXT + 64];
	size_t given = 0;
	int err;

	if (argc == 2 && !strcmp(action, "layout"))
		return layout(0, &mtd.size) ? 1 : 0;
	if (!get && (argc != 2 || !(set || test || erase || back || before || files || !strcmp(action, "status"))))
#ifdef UF_FILES
		return fail("Usage: uf-settings layout | status | set | get FIELD | previous | undo | erase | test | tidy | wipe | wipe-later");
#else
		return fail("Usage: uf-settings layout | status | set | get FIELD | erase | test");
#endif
	mtd.reading = get || before || !strcmp(action, "status");
	/* Take the input first, so that the sender never meets a closed pipe. */
	if (set || back)
		given = fread(text, 1, sizeof(text), stdin);
	err = layout(1, &mtd.size);
	if (!err && (mtd.header = open_mtd("/dev/mtd0", O_RDONLY, mtd.size.bank, BANK_WRITABLE)) < 0)
		err = mtd.header;
	if (!err && (mtd.store = open_mtd("/dev/mtd1", set || test || erase || back ? O_RDWR : O_RDONLY,
					  2 * UF_BLOCK, 1)) < 0)
		err = mtd.store;
#ifdef UF_FILES
	if (!err && files && (mtd.data = open_mtd("/dev/mtd2", O_RDWR, mtd.size.data, 1)) < 0)
		err = mtd.data;
#endif
	if (!err && flock(mtd.store, mtd.reading ? LOCK_SH : LOCK_EX))
		err = -errno;
	if (!err)
		err = uf_load(&flash, &store);
	if (!strcmp(action, "status")) {
		show(&store, err);
		return !!err;
	}
	if (err)
		return fail(reason(err));
#ifdef UF_FILES
	if (files) {
		err = wipe(&mtd, action);
		return err ? fail(reason(err)) : 0;
	}
	if (before)
		return previous(&store);
	if (back) {
		err = go_back(&flash, &store, text, given);
		if (err)
			return fail(reason(err));
		show(&store, 0);
		return 0;
	}
#endif
	if (store.current >= 0)
		next = store.slot[store.current].fields;
	if (get) {
		int i, raw = !strcmp(argv[2], "slid-raw");

		for (i = 0; i < F_COUNT && strcmp(argv[2], uf_names[i]); i++)
			;
		if (raw)
			i = F_SLID;
#ifdef UF_FILES
		/* A single generation for uf-lan. Empty fields still occupy a line. */
		if (!strcmp(argv[2], "lan"))
			return printf("%s\n%s\n%s\n", next.v[F_DEVICES], next.v[F_FORWARDS], next.v[F_DNS]) < 0 ||
			       fflush(stdout);
		/* For a copy of everything, as "set" takes it. */
		if (!strcmp(argv[2], "all")) {
			for (i = 0; i < F_COUNT; i++)
				if (next.v[i][0])
					printf("%s=%s\n", uf_names[i], next.v[i]);
			return ferror(stdout) || fflush(stdout);
		}
#endif
		if (i == F_COUNT)
			return fail("Unknown field.");
		if (!next.v[i][0])
			return 1;
		return raw ? raw_slid(next.v[i]) : puts(next.v[i]) < 0 || fflush(stdout);
	}
	if (set) {
		err = given == sizeof(text) || ferror(stdin) ? -EINVAL : uf_parse(text, given, &next);
		memset(text, 0, sizeof(text));
	} else if (erase) {
		memset(&next, 0, sizeof(next));
	}
	if (!err)
		err = uf_replace(&flash, &store, &next);
	if (err)
		return fail(reason(err));
	show(&store, 0);
	return 0;
}
