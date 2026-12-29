// SPDX-License-Identifier: GPL-2.0-only
/* Put a new image in the place of the one that this router started from. Linux
 * runs from RAM, so the flash under it can change while the router works. The
 * boot loader starts this one place only: from the first erase until the last
 * write, a power cut leaves a router that only the serial cable brings back.
 * So everything is checked before, and the start of the image is written last.
 *
 * uf-image check FILE           says what the file and the flash hold
 * uf-image running              says what the flash holds
 * uf-image write FILE CRC       replaces it, if the file still has this checksum
 * uf-image write FILE CRC again the same, after a write that did not end
 *
 * One other file is welcome: the exact image of bank 0. In this place it brings
 * back what the router did before, and that system cannot write to flash, so
 * only the serial cable leads here again.
 *
 * Returns 1 for a refusal or a verified unchanged image, and 3 when the
 * replacement could not be confirmed. Neither proves a failed boot.
 */
#include "../wan/flash.h"

#define HEAD 64U
#define FIRST (4 * UF_BLOCK)		/* bank.py compares blocks of this size */
#define PREPARE "UF-WIFI PREPARE"	/* Last sector until the first marker is complete */
#define TRIES 3
#ifndef FIRST_SIZE			/* the image of bank 0, as in bank.py */
#define FIRST_SIZE 4110823U
#define FIRST_CRC 0x9c457380U
#endif

struct file {
	unsigned char *data;
	unsigned int size;
	uint32_t crc;
};

static int fail(const char *what)
{
	fprintf(stderr, "uf-image: %s\n", what);
	return 1;
}

/* The size of a header of this board's fiber image with its contents, or 0. */
static unsigned int header(const unsigned char *head)
{
	/* Both addresses in RAM, then Linux, MIPS, a kernel, not packed again. */
	static const unsigned char place[] = { 0x81, 0, 0, 0, 0x81, 0, 0, 0 }, kind[] = { 5, 5, 2, 0 };
	static const unsigned char magic[] = { 0x27, 0x05, 0x19, 0x56 };
	static const char name[2][32] = { UF_IMAGE_NAME, "UF-WIFI GPON MONITOR V3 RAM" };
	unsigned char copy[HEAD];
	uint32_t size = uf_get32(head + 12);

	memcpy(copy, head, HEAD);
	memset(copy + 4, 0, 4);
	if (memcmp(head, magic, 4) || uf_crc(copy, HEAD) != uf_get32(head + 4) || memcmp(head + 16, place, 8) ||
	    memcmp(head + 28, kind, 4) || size < UF_BLOCK || size > 0x1000000)
		return 0;
	if (memcmp(head + 32, name[0], 32) && (memcmp(head + 32, name[1], 32) || size + HEAD != FIRST_SIZE))
		return 0;
	return size + HEAD;
}

/* The file goes to memory first, and only that copy counts from then on. */
static int read_file(const char *path, unsigned int room, struct file *f)
{
	struct stat st;
	unsigned int size;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW), bad;

	if (fd < 0)
		return fail("There is no file.");
	if (fstat(fd, &st) || !S_ISREG(st.st_mode) || st.st_size < HEAD + UF_BLOCK) {
		close(fd);
		return fail("This is not an image of this router.");
	}
	if (st.st_size > room) {
		close(fd);
		return fail("The image is too large.");
	}
	f->size = st.st_size;
	f->data = malloc(f->size);
	bad = !f->data || whole(fd, 0, f->data, f->size, 0);
	close(fd);
	if (bad)
		return fail("Could not read the file.");
	size = header(f->data);
	if (!size)
		return fail("This is not an image of this router.");
	if (size != f->size || uf_crc(f->data + HEAD, f->size - HEAD) != uf_get32(f->data + 24))
		return fail("The file is incomplete or damaged.");
	f->crc = uf_crc(f->data, f->size);
	/* Another build with the name of bank 0 has never run on this board. */
	if (f->size == FIRST_SIZE && strncmp((const char *)f->data + 32, UF_IMAGE_NAME, 32) && f->crc != FIRST_CRC)
		return fail("This is not an image of this router.");
	return 0;
}

/* The image in flash, if it is whole. */
static int read_flash(int fd, unsigned int room, struct file *f)
{
	unsigned char head[HEAD];

	if (whole(fd, 0, head, HEAD, 0))
		return -EIO;
	f->size = header(head);
	if (!f->size || f->size > room)
		return -ENOENT;
	f->data = malloc(f->size);
	if (!f->data)
		return -ENOMEM;
	if (whole(fd, 0, f->data, f->size, 0) || memcmp(head, f->data, HEAD))
		return -EIO;
	f->crc = uf_crc(f->data, f->size);
	if (uf_crc(f->data + HEAD, f->size - HEAD) == uf_get32(f->data + 24))
		return 0;
	/* Only the running fiber image's own intact header identifies a bank
	 * that can be repaired without a record of an interrupted write. */
	return memcmp(head + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME)) ? -ENOENT : -EBADMSG;
}

static unsigned char now[UF_BLOCK], next[UF_BLOCK];

/* One block, only as far as it differs. Its first bytes go last. */
static int renew(int fd, unsigned int at)
{
	struct erase_info_user block = { .start = at, .length = UF_BLOCK };
	int err = -EIO;

	for (int i = 0; i < TRIES; i++) {
		int erased = 1;

		err = whole(fd, at, now, UF_BLOCK, 0);
		if (!err && !memcmp(now, next, UF_BLOCK))
			return 0;
		for (unsigned int n = 0; !err && erased && n < UF_BLOCK; n++)
			erased = now[n] == 0xff;
		if (!err && !erased && ioctl(fd, MEMERASE, &block))
			err = -errno;
		/* A part that stays empty needs no write. */
		for (unsigned int n = UF_BLOCK; !err && n; n -= 4096) {
			unsigned int k = 0;

			while (k < 4096 && next[n - 4096 + k] == 0xff)
				k++;
			if (k < 4096)
				err = whole(fd, at + n - 4096, next + n - 4096, 4096, 1);
		}
		if (!err && !whole(fd, at, now, UF_BLOCK, 0) && !memcmp(now, next, UF_BLOCK))
			return 0;
	}
	return err ? err : -EIO;
}

static void take(const struct file *f, unsigned int at)
{
	unsigned int n = at < f->size ? f->size - at : 0;

	n = n < UF_BLOCK ? n : UF_BLOCK;
	memcpy(next, f->data + (n ? at : 0), n);
	memset(next + n, 0xff, UF_BLOCK - n);
}

/* Do not erase the first sector until a second marker has been read back.
 * The regular reverse pass replaces that marker with data or erased padding,
 * by then the first one is complete. Keep the lock across this handover.
 */
static int replace(int fd, int lock, unsigned int room, const struct file *f, const struct file *old)
{
	unsigned int all = room / UF_BLOCK + 4, done = 0;
	struct file back = { 0 };
	int err = 0;

	/* On a retry with the header already gone, leave any surviving marker
	 * alone until the first one is back. A restored bank 0 has its own
	 * recognizable contents and must keep its exact erased padding. */
	if (old->data && !memcmp(old->data + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME))) {
		memset(next, 0xff, UF_BLOCK);
		memcpy(next, PREPARE, sizeof(PREPARE));
		err = renew(fd, room - UF_BLOCK);
	}
	/* Preparation and marking the first sector count as one step. */
	for (unsigned int at = 0; at < FIRST; at += UF_BLOCK) {
		memset(next, 0xff, UF_BLOCK);
		if (!at)
			memcpy(next, MARK, sizeof(MARK));
		if (!err)
			err = renew(fd, at);
		if (!at && flock(lock, LOCK_UN))
			return 3;
		if (err) {
			/* A failed preparation can leave a marker in the padding.
			 * Only a full read can confirm the previous image itself. */
			if (!at && old->data && !read_flash(fd, room, &back) && back.size == old->size &&
			    !memcmp(back.data, old->data, old->size))
				return 1;
			return 3;
		}
		printf("%u %u\n", ++done, all);
		fflush(stdout);
	}
	for (unsigned int at = room; !err && at; at -= UF_BLOCK) {
		take(f, at - UF_BLOCK);
		if (at == UF_BLOCK && flock(lock, LOCK_EX))
			return 3;
		err = renew(fd, at - UF_BLOCK);
		if (err)
			break;
		printf("%u %u\n", ++done, all);
		fflush(stdout);
	}
	if (flock(lock, LOCK_UN))
		return 3;
	if (!err)
		err = read_flash(fd, room, &back);
	return !err && back.size == f->size && !memcmp(back.data, f->data, f->size) ? 0 : 3;
}

int main(int argc, char **argv)
{
	const char *action = argc > 1 ? argv[1] : "";
	int check = argc == 3 && !strcmp(action, "check"), running = argc == 2 && !strcmp(action, "running");
	int again = argc == 5 && !strcmp(argv[4], "again"), change = (argc == 4 || again) && !strcmp(action, "write");
	struct sizes size = { 0 };
	struct file new = { 0 }, old = { 0 };
	int fd, lock, state;
	char crc[9];

	if (!check && !running && !change)
		return fail("Usage: uf-image check FILE | running | write FILE CRC [again]");
	if (layout(1, &size))
		return fail("The flash did not answer as expected. Nothing was written.");
	if (!running && read_file(argv[2], size.bank, &new))
		return 1;
	snprintf(crc, sizeof(crc), "%08x", (unsigned int)new.crc);
	if (change && strcmp(argv[3], crc))
		return fail("The file changed in the meantime. Nothing was written.");
	fd = open_mtd("/dev/mtd0", change ? O_RDWR : O_RDONLY, size.bank, 1);
	if (fd < 0)
		return fail("The flash did not answer as expected. Nothing was written.");
	/* To find the whole running image here also proves the addresses. */
	state = read_flash(fd, size.bank, &old);
	if (state == -EIO || state == -ENOMEM)
		return fail("The flash did not answer as expected. Nothing was written.");
	if (!change) {
		printf("image=v1");
		if (check)
			printf(" file=%s size=%u", crc, new.size);
		if (state)
			printf(" flash=%s", state == -EBADMSG ? "broken" : "unknown");
		else
			printf(" flash=%08x", (unsigned int)old.crc);
		puts(check && new.size == FIRST_SIZE && new.crc == FIRST_CRC ? " bank=0" : "");
		return fflush(stdout) ? 1 : 0;
	}
	if (state && !again)
		return fail("The flash does not hold the image that this router started from. Nothing was written.");
	if (!state && old.crc == new.crc && old.size == new.size) {
		/* After a failed final read, the flash may already be complete.
		 * Retry only the verification, never erase an identical image. */
		if (again && !memcmp(old.data, new.data, new.size))
			return 0;
		return fail("The flash already holds this image. Nothing was written.");
	}
	/* A save or a restart that has begun comes first. The caller has already
	 * told the others to wait. Without the image's first block the settings
	 * refuse every change by themselves.
	 */
	lock = open_mtd("/dev/mtd1", O_RDONLY, 2 * UF_BLOCK, 1);
	if (lock < 0 || flock(lock, LOCK_EX))
		return fail("The flash did not answer as expected. Nothing was written.");
	state = replace(fd, lock, size.bank, &new, &old);
	if (state == 1)
		return fail("The flash did not take the image. The previous image is intact.");
	if (state)
		fail("Could not confirm the image in flash.");
	return state;
}
