// SPDX-License-Identifier: GPL-2.0-only
/* The whole of uf-image, run as separate processes over one simulated flash in
 * shared memory. Only the system calls that reach the flash are replaced.
 */
#include <errno.h>
#include <fcntl.h>
#include <mtd/mtd-user.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static FILE *flash_table(const char *path, const char *mode);
static int flash_open(const char *path, int mode, ...);
static int flash_ioctl(int fd, unsigned long what, ...);
static int flash_lock(int fd, int how);
static ssize_t flash_read(int fd, void *out, size_t n, off_t at);
static ssize_t flash_write(int fd, const void *in, size_t n, off_t at);

/* An invented image of bank 0, small enough for this flash. */
static unsigned int first_crc;
#define FIRST_SIZE 300000U
#define FIRST_CRC first_crc

#define fopen flash_table
#define open flash_open
#define ioctl flash_ioctl
#define flock flash_lock
#define pread flash_read
#define pwrite flash_write
#define main tool
#include "../fiber/uf-image.c"
#undef fopen
#undef open
#undef ioctl
#undef flock
#undef pread
#undef pwrite
#undef main

#define CHECK(ok) do { if (!(ok)) { printf("line %d, step %d: %s%s\n", __LINE__, step_now, out, err); exit(1); } } while (0)
/* Inside the tool a broken rule ends the process with a code of its own. */
#define RULE(ok) do { if (!(ok)) { dprintf(board->report, "rule at line %d\n", __LINE__); _exit(99); } } while (0)
#define SELF "/proc/self/exe"
#ifndef BLOCKS
#define BLOCKS 9
#endif
#define ROOM (BLOCKS * UF_BLOCK)
#define TITLE "dev:    size   erasesize  name\n"
#define GOOD "mtd1: 00020000 00010000 \"uf-settings\"\nmtd2: 00080000 00010000 \"uf-data\"\n"

static struct board {
	unsigned char bank[ROOM];
	char table[512];
	struct mtd_info_user info[2];
	int report, no_lock, no_read;
	int kill;			/* Changes of the flash until the power goes, or -1 */
	int stuck;			/* A byte that never leaves 0, or -1 */
	int dull;			/* This many erases fail */
	int changes, erases;
} *board;

static char out[8192], err[1024], path[] = "/tmp/uf-image.XXXXXX";
static int step_now, device[2] = { -1, -1 }, writable, locked;
static unsigned char old[ROOM], fresh[ROOM];
static unsigned int old_size, fresh_size;
static uint32_t dice = 7;

static unsigned int roll(unsigned int n)
{
	dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
	return dice % n;
}

static FILE *flash_table(const char *name, const char *mode)
{
	RULE(!strcmp(name, "/proc/mtd") && *mode == 'r');
	return board->table[0] ? fmemopen(board->table, strlen(board->table), "r") : NULL;
}

static int flash_open(const char *name, int mode, ...)
{
	int which = !strcmp(name, "/dev/mtd0") ? 0 : !strcmp(name, "/dev/mtd1") ? 1 : 2;

	if (which == 2) {
		RULE((mode & O_ACCMODE) == O_RDONLY && !strcmp(name, path));
		return open(name, mode);
	}
	RULE(device[which] < 0 && (!which || (mode & O_ACCMODE) == O_RDONLY));
	if (!which)
		writable = (mode & O_ACCMODE) == O_RDWR;
	return device[which] = open(SELF, O_RDONLY | O_CLOEXEC);
}

static int flash_lock(int fd, int how)
{
	RULE(fd >= 0 && fd == device[1] && (how == LOCK_EX || how == LOCK_UN));
	if (board->no_lock == 1 || (board->no_lock == 2 && how == LOCK_EX && board->changes)) {
		errno = ENOLCK;
		return -1;
	}
	locked = how == LOCK_EX;
	return 0;
}

static int cut(void)
{
	board->changes++;
	return board->kill >= 0 && !board->kill--;
}

static int prepared(void)
{
	const unsigned char *tail = board->bank + ROOM - UF_BLOCK;

	if (memcmp(tail, PREPARE, sizeof(PREPARE)))
		return 0;
	for (unsigned int n = sizeof(PREPARE); n < UF_BLOCK; n++)
		if (tail[n] != 0xff)
			return 0;
	return 1;
}

/* The end may hold a temporary marker while the original header is intact. */
static void order(unsigned int at)
{
	if (locked && at >= ROOM - UF_BLOCK) {
		RULE(writable && header(board->bank) && !memcmp(board->bank + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME)));
		return;
	}
	RULE(writable && locked == (at < UF_BLOCK));
	RULE(board->changes || at < UF_BLOCK || memcmp(board->bank, old, 4));
	if (!at && header(board->bank) && !memcmp(board->bank + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME)))
		RULE(prepared());
}

static int flash_ioctl(int fd, unsigned long what, ...)
{
	struct erase_info_user *block;
	va_list list;
	int dies;

	va_start(list, what);
	block = va_arg(list, void *);
	va_end(list);
	if (what == MEMGETINFO) {
		RULE(fd >= 0 && (fd == device[0] || fd == device[1]));
		*(struct mtd_info_user *)block = board->info[fd == device[1]];
		return 0;
	}
	RULE(what == MEMERASE && fd == device[0]);
	RULE(block->length == UF_BLOCK && !(block->start % UF_BLOCK) && block->start < ROOM);
	order(block->start);
	board->erases++;
	if (board->dull) {
		board->dull--;
		errno = EIO;
		return -1;
	}
	dies = cut();
	memset(board->bank + block->start, 0xff, dies ? roll(UF_BLOCK) : UF_BLOCK);
	if (board->stuck >= 0)
		board->bank[board->stuck] = 0;
	if (dies)
		raise(SIGKILL);
	return 0;
}

static ssize_t part(size_t n)
{
	switch (roll(8)) {
	case 0: errno = EINTR; return -1;
	case 1: return 1 + roll(n);
	default: return n;
	}
}

static ssize_t flash_read(int fd, void *to, size_t n, off_t at)
{
	ssize_t got = part(n);

	if (fd != device[0])
		return pread(fd, to, n, at);
	RULE(at >= 0 && at + n <= ROOM);
	if (board->no_read == 1 || (board->no_read == 3 && !at && n == UF_BLOCK) ||
	    (board->no_read == 4 && at >= ROOM - UF_BLOCK && board->changes) ||
	    (board->no_read == 2 && !at && n == HEAD &&
				    board->changes && !memcmp(board->bank, fresh, HEAD))) {
		errno = EIO;
		return -1;
	}
	if (got > 0)
		memcpy(to, board->bank + at, got);
	return got;
}

static ssize_t flash_write(int fd, const void *from, size_t n, off_t at)
{
	ssize_t got;
	int dies;

	RULE(fd == device[0] && at >= 0 && at + n <= ROOM && n);
	order(at);
	dies = cut();
	got = dies ? (ssize_t)roll(n) : part(n);
	for (ssize_t i = 0; i < got; i++) {
		unsigned char want = ((const unsigned char *)from)[i];

		/* Only an erase brings a bit back. */
		RULE(board->stuck >= 0 || (board->bank[at + i] & want) == want);
		if (at + i != board->stuck)
			board->bank[at + i] &= want;
	}
	if (dies)
		raise(SIGKILL);
	return got;
}

static int run(int count, ...)
{
	char *args[6] = { "uf-image" };
	int to[2], bad[2], status;
	size_t n[2] = { 0 };
	va_list list;
	pid_t pid;

	va_start(list, count);
	for (int i = 0; i < count; i++)
		args[i + 1] = va_arg(list, char *);
	va_end(list);
	board->changes = board->erases = 0;
	dice = dice * 69069 + 1;
	dice += !dice;
	fflush(stdout);
	if (pipe(to) || pipe(bad) || (pid = fork()) < 0)
		abort();
	if (!pid) {
		dup2(to[1], 1), dup2(bad[1], 2);
		close(to[0]), close(bad[0]);
		exit(tool(count + 1, args));
	}
	close(to[1]), close(bad[1]);
	for (int i = 0; i < 2; i++) {
		char *text = i ? err : out;
		size_t room = i ? sizeof(err) : sizeof(out);
		ssize_t got;

		while ((got = read(i ? bad[0] : to[0], text + n[i], room - 1 - n[i])) > 0)
			n[i] += got;
		text[n[i]] = 0;
		close(i ? bad[0] : to[0]);
	}
	if (waitpid(pid, &status, 0) != pid)
		abort();
	status = WIFSIGNALED(status) ? 1000 + WTERMSIG(status) : WEXITSTATUS(status);
	CHECK(status == 0 || status == 1 || status == 3 || status == 1000 + SIGKILL);
	CHECK(status != 1 || (*err && (!board->changes || (strstr(err, "previous image is intact") &&
		!memcmp(board->bank, old, old_size)))));
	return status;
}

static void seal(unsigned char *image, unsigned int size)
{
	uf_put32(image + 12, size - 64);
	uf_put32(image + 24, uf_crc(image + 64, size - 64));
	uf_put32(image + 4, 0);
	uf_put32(image + 4, uf_crc(image, 64));
}

static void make(unsigned char *image, unsigned int size)
{
	memset(image, 0xff, ROOM);
	/* With stretches of empty flash, as at the end of an image. */
	for (unsigned int i = 0; i < size; i++)
		image[i] = i / 5000 % 7 == 3 ? 0xff : roll(256);
	image[size - 1] = 1;
	memcpy(image, "\x27\x05\x19\x56", 4);
	memcpy(image + 16, "\x81\0\0\0\x81\0\0\0", 8);
	memcpy(image + 28, "\5\5\2\0", 4);
	memset(image + 32, 0, 32);
	memcpy(image + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME) - 1);
	seal(image, size);
}

static void put_file(const unsigned char *data, unsigned int size)
{
	int fd = open(path, O_WRONLY | O_TRUNC);

	if (fd < 0 || write(fd, data, size) != (ssize_t)size || close(fd))
		abort();
}

static char *sum(const unsigned char *data, unsigned int size)
{
	static char text[2][9];
	static int turn;

	turn ^= 1;
	snprintf(text[turn], 9, "%08x", (unsigned int)uf_crc(data, size));
	return text[turn];
}

static void reset(void)
{
	int report = board->report;

	memset(board, 0, sizeof(*board));
	board->report = report;
	board->kill = board->stuck = -1;
	snprintf(board->table, sizeof(board->table), TITLE "mtd0: %08x 00010000 \"uf-bank1\"\n" GOOD, ROOM);
	memcpy(board->bank, old, ROOM);
	for (int i = 0; i < 2; i++)
		board->info[i] = (struct mtd_info_user){ .type = MTD_NORFLASH, .flags = MTD_CAP_NORFLASH,
			.size = i ? 2 * UF_BLOCK : ROOM, .erasesize = UF_BLOCK, .writesize = 1 };
	put_file(fresh, fresh_size);
}

static int same(const unsigned char *image)
{
	return !memcmp(board->bank, image, ROOM);
}

/* What the boot loader would say. */
static int starts(void)
{
	unsigned int size = header(board->bank);

	return size && size <= ROOM && uf_crc(board->bank + 64, size - 64) == uf_get32(board->bank + 24);
}

static void answers(void)
{
	char text[128];

	reset();
	CHECK(run(0) == 1 && strstr(err, "Usage:") && run(1, "check") == 1 && run(2, "running", "x") == 1);
	CHECK(run(2, "write", path) == 1 && run(4, "write", path, sum(fresh, fresh_size), "now") == 1 && strstr(err, "Usage:"));
	CHECK(!run(1, "running") && !*err);
	snprintf(text, sizeof(text), "image=v1 flash=%s\n", sum(old, old_size));
	CHECK(!strcmp(out, text));
	CHECK(!run(2, "check", path) && !*err && !board->changes);
	snprintf(text, sizeof(text), "image=v1 file=%s size=%u flash=%s\n", sum(fresh, fresh_size), fresh_size, sum(old, old_size));
	CHECK(!strcmp(out, text) && same(old));
	board->bank[70000] ^= 1;
	CHECK(!run(1, "running") && !strcmp(out, "image=v1 flash=broken\n"));
	CHECK(!run(2, "check", path) && strstr(out, " flash=broken\n"));
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && !board->changes);
	CHECK(!run(4, "write", path, sum(fresh, fresh_size), "again") && same(fresh));
	board->bank[0] ^= 1;
	CHECK(!run(1, "running") && !strcmp(out, "image=v1 flash=unknown\n"));
	CHECK(!run(2, "check", path) && strstr(out, " flash=unknown\n"));
	reset();
	unlink(path);
	CHECK(run(2, "check", path) == 1 && strstr(err, "no file"));
	CHECK(!symlink("/proc/self/exe", path) && run(2, "check", path) == 1 && strstr(err, "no file"));
	unlink(path);
	close(open(path, O_CREAT | O_EXCL | O_WRONLY, 0600));
}

/* Nothing of these files reaches the flash, whatever the caller says. */
static void files(void)
{
	static unsigned char bad[ROOM + 4096];
	static const struct { int at, sealed; const char *says; } wrong[] = {
		{ 0, 1, "not an image" }, { 16, 1, "not an image" }, { 20, 1, "not an image" }, { 28, 1, "not an image" }, { 29, 1, "not an image" },
		{ 30, 1, "not an image" }, { 31, 1, "not an image" }, { 32, 1, "not an image" }, { 63, 1, "not an image" }, { 5, 0, "not an image" },
		{ 14, 0, "not an image" }, { 64, 0, "incomplete" }, { 70001, 0, "incomplete" },
	};
	unsigned int size;

	for (unsigned int i = 0; i < sizeof(wrong) / sizeof(*wrong) + 6; i++) {
		int more = i - (int)(sizeof(wrong) / sizeof(*wrong));

		step_now = i;
		reset();
		memset(bad, 0xff, sizeof(bad));
		memcpy(bad, fresh, ROOM);
		size = fresh_size;
		if (more < 0) {
			bad[wrong[i].at] ^= 1;
			if (wrong[i].sealed)
				seal(bad, size);
		} else {
			unsigned int sizes[] = { 0, 63, UF_BLOCK + 64, fresh_size - 1, fresh_size + 1, ROOM + 1 };

			size = sizes[more];
			if (more == 5)
				seal(bad, size);
		}
		put_file(bad, size);
		CHECK(run(2, "check", path) == 1 && !*out && strstr(err, more < 0 ? wrong[i].says : more < 2 ? "not an image" : more < 5 ? "incomplete" : "too large"));
		CHECK(run(3, "write", path, sum(bad, size)) == 1 && run(4, "write", path, sum(bad, size), "again") == 1 && same(old));
	}
	step_now = 0;
	reset();
	CHECK(run(3, "write", path, "00000000") == 1 && strstr(err, "meantime") && same(old));
	put_file(old, old_size);
	CHECK(run(3, "write", path, sum(old, old_size)) == 1 && strstr(err, "already holds") && same(old));
	/* The largest that fits. */
	reset();
	make(bad, ROOM);
	put_file(bad, ROOM);
	CHECK(!run(3, "write", path, sum(bad, ROOM)) && same(bad));
}

/* The one other image that may come here, and nothing that only looks like it. */
static void first_bank(void)
{
	static unsigned char back[ROOM];
	char text[128];

	reset();
	make(back, FIRST_SIZE);
	memset(back + 32, 0, 32);
	strcpy((char *)back + 32, "UF-WIFI GPON MONITOR V3 RAM");
	seal(back, FIRST_SIZE);
	first_crc = uf_crc(back, FIRST_SIZE);
	put_file(back, FIRST_SIZE);
	CHECK(!run(2, "check", path) && !*err);
	snprintf(text, sizeof(text), "image=v1 file=%08x size=%u flash=%s bank=0\n", first_crc, FIRST_SIZE, sum(old, old_size));
	CHECK(!strcmp(out, text));
	CHECK(!run(3, "write", path, sum(back, FIRST_SIZE)) && same(back));
	/* From there the usual image is a file like any other. */
	put_file(fresh, fresh_size);
	CHECK(!run(3, "write", path, sum(fresh, fresh_size)) && same(fresh));
	/* Another build, or another length, with this name. */
	reset();
	back[70000] ^= 1;
	seal(back, FIRST_SIZE);
	put_file(back, FIRST_SIZE);
	CHECK(run(2, "check", path) == 1 && !*out && strstr(err, "not an image"));
	CHECK(run(3, "write", path, sum(back, FIRST_SIZE)) == 1 && same(old));
	back[70000] ^= 1;
	seal(back, FIRST_SIZE - 1);
	put_file(back, FIRST_SIZE - 1);
	CHECK(run(2, "check", path) == 1 && strstr(err, "not an image"));
}

/* A flash that is not the one of this router. */
static void boards(void)
{
	static const char *const table[] = {
		"", TITLE, TITLE "mtd0: 00010000 00010000 \"uf-bank1\"\nmtd1: 00020000 00010000 \"uf-settings\"\nmtd2: 00080000 00010000 \"uf-data\"\n",
		TITLE "mtd0: 00090000 00001000 \"uf-bank1\"\nmtd1: 00020000 00010000 \"uf-settings\"\nmtd2: 00080000 00010000 \"uf-data\"\n",
		TITLE "mtd0: 00090000 00010000 \"boot\"\nmtd1: 00020000 00010000 \"uf-settings\"\nmtd2: 00080000 00010000 \"uf-data\"\n",
		TITLE "mtd0: 00090000 00010000 \"uf-bank1\"\nmtd1: 00020000 00010000 \"uf-settings\"\n", TITLE "mtd0: 00090000 00010000 \"uf-bank1\"\n" GOOD "mtd3: 00010000 00010000 \"boot\"\n",
	};

	for (int i = 0; i < (int)(sizeof(table) / sizeof(*table)) + 10; i++) {
		step_now = i;
		reset();
		if (i < (int)(sizeof(table) / sizeof(*table)))
			strcpy(board->table, table[i]);
		else switch (i - (int)(sizeof(table) / sizeof(*table))) {
		case 0: board->info[0].type = MTD_NANDFLASH; break;
		case 1: board->info[0].size += UF_BLOCK; break;
		case 2: board->info[0].erasesize = 4096; break;
		case 3: board->info[0].flags &= ~MTD_WRITEABLE; break;
		case 4: board->no_read = 1; break;
		case 5: board->no_lock = 1; break;
		case 6: board->info[1].size = UF_BLOCK; break;
		/* Another image, or the boot loader, where this one should be. */
		case 7: board->bank[40] ^= 1; break;
		case 8: board->bank[old_size - 1] ^= 1; break;
		default: memset(board->bank, 0x5a, UF_BLOCK);
		}
		CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && !*out && strstr(err, "Nothing was written."));
	}
	step_now = 0;
}

/* The power goes in every single change. The flash starts the old image, the
 * whole new one, or nothing. The next program finishes the work.
 */
static void power(void)
{
	int code = 1, whole_new = 0, none = 0, mark = 0, backup = 0;

	for (step_now = 0; code; step_now++) {
		reset();
		board->kill = step_now;
		code = run(3, "write", path, sum(fresh, fresh_size));
		CHECK(!code || code == 1000 + SIGKILL);
		board->kill = -1;
		if (starts()) {
			CHECK(same(fresh) || !memcmp(board->bank, old, old_size));
			whole_new++;
		} else {
			none++;
			mark += !memcmp(board->bank, MARK, sizeof(MARK));
			if (prepared())
				backup++;
			else if (memcmp(board->bank, MARK, sizeof(MARK)))
				CHECK((old_size > ROOM - UF_BLOCK && !memcmp(board->bank, old, HEAD)) ||
				      !memcmp(board->bank + UF_BLOCK, fresh + UF_BLOCK, ROOM - UF_BLOCK));
			CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && strstr(err, "started from"));
		}
		if (code) {
			CHECK(!run(4, "write", path, sum(fresh, fresh_size), "again"));
			CHECK(same(fresh));
		}
	}
	CHECK(whole_new && none > 30 && mark > 20 && backup);
	step_now = 0;
}

static void faults(void)
{
	unsigned int done, all;
	char *at;

	/* Two failed erases are tried again, a bad cell is told. */
	reset();
	board->dull = 2;
	CHECK(!run(3, "write", path, sum(fresh, fresh_size)) && same(fresh));
	/* The progress ends with all of it. */
	at = strrchr(out, '\n');
	*at = 0;
	at = strrchr(out, '\n');
	CHECK(at && sscanf(at, "%u %u", &done, &all) == 2 && done == all && all == BLOCKS + 4);
	/* Only the final read of the header fails. A retry must check the
	 * complete image and finish without touching another flash cell. */
	reset();
	board->no_read = 2;
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 3 && same(fresh));
	board->no_read = 0;
	CHECK(!run(4, "write", path, sum(fresh, fresh_size), "again"));
	CHECK(!board->changes && !board->erases && same(fresh));
	reset();
	board->dull = 1000;
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && strstr(err, "previous image is intact"));
	CHECK(!*out && board->erases == TRIES && prepared() && !memcmp(board->bank, old, old_size));
	reset();
	board->no_read = 3;
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && !*out && !board->erases && prepared());
	/* Losing the readback of the second marker must leave the header alone. */
	reset();
	board->no_read = 4;
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 1 && !*out && !board->erases && prepared());
	board->no_read = 0;
	CHECK(!run(3, "write", path, sum(fresh, fresh_size)) && same(fresh));
	reset();
	board->no_lock = 2;
	CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 3 && !memcmp(board->bank, MARK, sizeof(MARK)));
	at = strrchr(out, '\n');
	CHECK(at);
	*at = 0;
	at = strrchr(out, '\n');
	CHECK(at && sscanf(at, "%u %u", &done, &all) == 2 && done + 1 == all && all == BLOCKS + 4);
	board->no_lock = 0;
	CHECK(!run(4, "write", path, sum(fresh, fresh_size), "again") && same(fresh));
	for (unsigned int i = 0; i < 3; i++) {
		static const unsigned int cell[] = { 100, 3 * UF_BLOCK + 9, 5 * UF_BLOCK + 77 };

		reset();
		board->stuck = cell[i];
		fresh[cell[i]] |= 1;
		seal(fresh, fresh_size);
		put_file(fresh, fresh_size);
		CHECK(run(3, "write", path, sum(fresh, fresh_size)) == 3 && !starts());
		if (!i)
			CHECK(!*out);
		/* The old one can go back too, once the cell works. */
		board->stuck = -1;
		put_file(old, old_size);
		CHECK(!run(4, "write", path, sum(old, old_size), "again") && same(old));
	}
}

/* A real image, into a flash that held another one. */
static void real(const char *name)
{
	int fd = open(name, O_RDONLY);
	ssize_t size = fd < 0 ? -1 : read(fd, fresh, ROOM);

	unsigned char extra;

	if (size <= 0 || read(fd, &extra, 1) != 0)
		abort();
	memset(fresh + size, 0xff, ROOM - size);
	fresh_size = size;
	reset();
	CHECK(!run(2, "check", path) && !run(3, "write", path, sum(fresh, fresh_size)) && same(fresh));
	CHECK(!run(1, "running") && strstr(out, sum(fresh, fresh_size)));
}

int main(int argc, char **argv)
{
	board = mmap(NULL, sizeof(*board), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (board == MAP_FAILED || close(mkstemp(path)))
		return 1;
	board->report = dup(2);
	old_size = 7 * UF_BLOCK + 1234;
	fresh_size = 5 * UF_BLOCK + 4321;
	make(old, old_size);
	make(fresh, fresh_size);
	if (argc > 1) {
		real(argv[1]);
		unlink(path);
		return 0;
	}
	answers();
	files();
	first_bank();
	boards();
	power();
	faults();
	old_size = ROOM;
	make(old, old_size);
	power();
	unlink(path);
	puts("image tool: files, boards, power cuts in every change and bad cells");
	return 0;
}
