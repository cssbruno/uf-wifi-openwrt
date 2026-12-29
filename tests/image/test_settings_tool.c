// SPDX-License-Identifier: GPL-2.0-only
/* The whole of uf-settings, run as separate processes over one simulated
 * flash in shared memory. Only the system calls that reach the flash are
 * replaced. The lock is the real one of the system.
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
#include <time.h>
#include <unistd.h>

static FILE *flash_table(const char *path, const char *mode);
static int flash_open(const char *path, int mode, ...);
static int flash_ioctl(int fd, unsigned long what, ...);
static int flash_lock(int fd, int how);
static ssize_t flash_read(int fd, void *out, size_t n, off_t at);
static ssize_t flash_write(int fd, const void *in, size_t n, off_t at);

#define fopen flash_table
#define open flash_open
#define ioctl flash_ioctl
#define flock flash_lock
#define pread flash_read
#define pwrite flash_write
#define main tool
#include "uf-settings.c"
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
#define COUNT(list) (sizeof(list) / sizeof(*(list)))
#define SELF "/proc/self/exe"		/* A file of this run alone, for the lock */

#define TITLE "dev:    size   erasesize  name\n"
#ifdef UF_FILES
#define PART0 "mtd0: 00090000 00010000 \"uf-bank1\"\n"
#define BANK_SIZE (9 * UF_BLOCK)
#else
#define PART0 "mtd0: 00010000 00010000 \"uf-bank1\"\n"
#define BANK_SIZE UF_BLOCK
#endif
#define PART1 "mtd1: 00020000 00010000 \"uf-settings\"\n"
#ifdef UF_FILES
#define PART2 "mtd2: 000a0000 00010000 \"uf-data\"\n"
#else
#define PART2 ""
#endif
#define DATA_SIZE (10 * UF_BLOCK)
#define DIGEST "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ./0123456789abcdefghijkl"

static struct board {
	unsigned char header[UF_BLOCK], store[2 * UF_BLOCK], data[DATA_SIZE];
	char table[1024];
	int no_table, no_device, no_lock, report;
	int fail_read, fail_verify;
	struct mtd_info_user info[3];
	int slow;			/* Give way inside every operation */
	int kill;			/* Writes and erases until the process dies, or -1 */
	int waiting, reads, writes, erases, header_reads, data_reads;
} *board;

static char out[2 * UF_TEXT], err[4096];
static int step_now;
/* Of this process: descriptor of each device, its mode, and the lock. */
static int device[3] = { -1, -1, -1 }, writable, locked;
static uint32_t dice = 1;

static unsigned int roll(unsigned int n)
{
	dice ^= dice << 13, dice ^= dice >> 17, dice ^= dice << 5;
	return dice % n;
}

static void nap(long us)
{
	nanosleep(&(struct timespec){ us / 1000000, us % 1000000 * 1000 }, NULL);
}

static FILE *flash_table(const char *path, const char *mode)
{
	RULE(!strcmp(path, "/proc/mtd") && *mode == 'r');
	if (board->no_table)
		return NULL;
	return board->table[0] ? fmemopen(board->table, strlen(board->table), "r") : fopen("/dev/null", "r");
}

static int flash_open(const char *path, int mode, ...)
{
	int which = !strcmp(path, "/dev/mtd1") ? 1 : !strcmp(path, "/dev/mtd2") ? 2 : 0;

	RULE((which || !strcmp(path, "/dev/mtd0")) && mode & O_CLOEXEC && device[which] < 0);
	RULE(which || (mode & O_ACCMODE) == O_RDONLY);
	if (board->no_device == which + 1) {
		errno = ENOENT;
		return -1;
	}
	RULE(which != 2 || (mode & O_ACCMODE) == O_RDWR);
	if (which == 1)
		writable = (mode & O_ACCMODE) == O_RDWR;
	return device[which] = open(SELF, O_RDONLY | O_CLOEXEC);
}

static int flash_lock(int fd, int how)
{
	RULE(fd >= 0 && fd == device[1]);
	RULE(how == (writable || device[2] >= 0 ? LOCK_EX : LOCK_SH));
	if (board->no_lock) {
		errno = ENOLCK;
		return -1;
	}
	__atomic_add_fetch(&board->waiting, 1, __ATOMIC_SEQ_CST);
	RULE(!flock(fd, how));
	locked = how;
	return 0;
}

/* The process may die inside this change of the flash. */
static int dies(void)
{
	if (board->slow)
		nap(roll(100));
	return board->kill >= 0 && !board->kill--;
}

static int flash_ioctl(int fd, unsigned long what, ...)
{
	va_list list;
	void *data;

	va_start(list, what);
	data = va_arg(list, void *);
	va_end(list);
	if (what == MEMGETINFO) {
		RULE(fd == device[0] || fd == device[1] || fd == device[2]);
		*(struct mtd_info_user *)data = board->info[fd == device[1] ? 1 : fd == device[2] ? 2 : 0];
	} else {
		struct erase_info_user *block = data;
		int own = fd == device[1], cut;

		RULE(what == MEMERASE && locked == LOCK_EX && (own ? writable : fd == device[2]));
		RULE(block->length == UF_BLOCK && !(block->start % UF_BLOCK) && block->start < (own ? 2 * UF_BLOCK : DATA_SIZE));
		cut = dies();
		memset((own ? board->store : board->data) + block->start, 0xff, cut ? UF_BLOCK / 2 : UF_BLOCK);
		if (cut)
			raise(SIGKILL);
		board->erases++;
	}
	return 0;
}

/* Transfers may be short or interrupted, as the call allows. */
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
	int which = fd == device[1] ? 1 : fd == device[2] ? 2 : 0;
	const unsigned char *from[] = { board->header, board->store, board->data };
	const size_t size[] = { sizeof(board->header), sizeof(board->store), sizeof(board->data) };
	int *count[] = { &board->header_reads, &board->reads, &board->data_reads };
	ssize_t got = part(n);

	RULE(fd >= 0 && locked && fd == device[which]);
	RULE(n && at >= 0 && at + n <= size[which]);
	if (which == 1 && (board->fail_read || (board->fail_verify && board->writes))) {
		errno = EIO;
		return -1;
	}
	if (got > 0)
		memcpy(to, from[which] + at, got);
	__atomic_add_fetch(count[which], 1, __ATOMIC_SEQ_CST);
	return got;
}

static ssize_t flash_write(int fd, const void *from, size_t n, off_t at)
{
	ssize_t got;
	int own = fd == device[1], cut;

	RULE(fd >= 0 && locked == LOCK_EX && (own ? writable : fd == device[2]));
	RULE(n && at >= 0 && at + n <= (own ? sizeof(board->store) : sizeof(board->data)));
	cut = dies();
	got = cut ? (ssize_t)n / 2 : part(n);
	for (ssize_t i = 0; i < got; i++)
		(own ? board->store : board->data)[at + i] &= ((const unsigned char *)from)[i];
	if (cut)
		raise(SIGKILL);
	board->writes++;
	return got;
}

static void fresh(void)
{
	int report = board->report;

	memset(board, 0, sizeof(*board));
	memset(board->store, 0xff, sizeof(board->store));
	memset(board->data, 0xff, sizeof(board->data));
	board->kill = -1;
	board->report = report;
	strcpy(board->table, TITLE PART0 PART1 PART2);
	memcpy(board->header, "\x27\x05\x19\x56", 4);
	memcpy(board->header + 32, UF_IMAGE_NAME, sizeof(UF_IMAGE_NAME) - 1);
	uf_put32(board->header + 4, uf_crc(board->header, 64));
	for (int i = 0; i < 3; i++)
		board->info[i] = (struct mtd_info_user){
			.type = MTD_NORFLASH, .flags = i || BANK_WRITABLE ? MTD_CAP_NORFLASH : MTD_CAP_NORFLASH & ~MTD_WRITEABLE,
			.size = i == 2 ? DATA_SIZE : i ? 2 * UF_BLOCK : BANK_SIZE, .erasesize = UF_BLOCK, .writesize = 1,
		};
}

struct job {
	pid_t pid;
	int out, err;
};

static struct job start(const char *input, size_t size, const char *action, const char *field)
{
	struct job job;
	int in, to[2], bad[2];

	fflush(stdout);
	dice = dice * 69069 + 1;	/* Every process rolls its own numbers */
	dice += !dice;
	/* An oversized input can exceed the pipe capacity before the reader starts. */
	in = memfd_create("settings-input", MFD_CLOEXEC);
	if (in < 0 || pipe2(to, O_CLOEXEC) || pipe2(bad, O_CLOEXEC))
		abort();
	if (size && (write(in, input, size) != (ssize_t)size || lseek(in, 0, SEEK_SET)))
		abort();
	job.pid = fork();
	if (job.pid < 0)
		abort();
	if (!job.pid) {
		char *args[] = { "uf-settings", (char *)action, (char *)field, NULL };

		dup2(in, 0), dup2(to[1], 1), dup2(bad[1], 2);
		close(in);
		exit(tool(1 + !!action + !!field, args));
	}
	close(in), close(to[1]), close(bad[1]);
	job.out = to[0], job.err = bad[0];
	return job;
}

static size_t collect(int fd, char *text, size_t room)
{
	size_t n = 0;
	ssize_t got;

	while ((got = read(fd, text + n, room - 1 - n)) > 0)
		n += got;
	close(fd);
	text[n] = 0;
	return n;
}

static size_t answered;

/* The exit code, or 1000 plus the signal. */
static int finish(struct job job)
{
	int status;

	answered = collect(job.out, out, sizeof(out));
	collect(job.err, err, sizeof(err));
	if (waitpid(job.pid, &status, 0) != job.pid)
		abort();
	status = WIFSIGNALED(status) ? 1000 + WTERMSIG(status) : WEXITSTATUS(status);
	CHECK(status < 2 || status == 1000 + SIGKILL);
	return status;
}

static int run(const char *action, const char *field)
{
	return finish(start(NULL, 0, action, field));
}

static int set(const char *text)
{
	return finish(start(text, strlen(text), "set", NULL));
}

static int gives(const char *field, const char *value)
{
	int code = run("get", field);
	size_t n = strlen(value);

	return *value ? !code && answered == n + 1 && !memcmp(out, value, n) && out[n] == '\n' && !*err :
			code == 1 && !answered && !*err;
}

static int says(const char *status)
{
	return !run("status", NULL) && !strcmp(out, status) && !*err;
}

static int untouched(void)
{
	return !board->erases && !board->writes;
}

/* One line for each caller at the same time. */
static const struct { int field; const char *value, *line; } own[] = {
	{ F_SERIAL, "TEST00ABCDEF", "serial=TEST00ABCDEF\n" },
	{ F_MAC, "02:00:00:00:00:01", "mac=02:00:00:00:00:01\n" },
	{ F_SLID, "0011223344556677889F", "slid=0011223344556677889F\n" },
	{ F_SECRET, "a\"b\\c=#1'$x", "user=customer@test\nsecret=a\"b\\c=#1'$x\nvlan=600\n" },
#ifdef UF_FILES
	{ F_WIRELESS, "Y29uZmlnCg==", "wireless=Y29uZmlnCg==\n" },
	{ F_SYSTEM, "YWJj", "system=YWJj\n" },
	{ F_LUCI, "YWI=", "luci=YWI=\n" },
	{ F_PACKAGES, "YWM=", "packages=YWM=\n" },
	{ F_PANEL, "$6$saltsaltsaltsalt$" DIGEST, "panel=$6$saltsaltsaltsalt$" DIGEST "\n" },
	{ F_LABEL, "496e7465726e6574", "label=496e7465726e6574\npriority=5\n" },
	{ F_VLANS, "manual,100:4:5456,1200:0:", "vlans=manual,100:4:5456,1200:0:\n" },
	{ F_DEVICES, "02000000000a:50:5456:0:", "devices=02000000000a:50:5456:0:\n" },
	{ F_FORWARDS, "t:5000:5010:50:5000:47616d65", "forwards=t:5000:5010:50:5000:47616d65\n" },
	{ F_DNS, "9.9.9.9,149.112.112.112", "dns=9.9.9.9,149.112.112.112\n" },
	{ F_RESTART, "7f0400", "restart=7f0400\n" },
	{ F_GUIDE, "off", "guide=off\n" },
	{ F_SIX, "on", "six=on\n" },
	{ F_GUARD, "adglsux", "guard=adglsux\n" },
	{ F_KNOWN, "02000000000a,02000000000b", "known=02000000000a,02000000000b\n" },
#endif
};

static void commands(void)
{
	static const char *const wrong[][2] = {
		{ NULL, NULL }, { "", NULL }, { "Status", NULL }, { "get", NULL }, { "set", "serial" }, { "erase", "now" },
		{ "layout", "x" }, { "status", "x" }, { "test", "x" }, { "help", NULL },
	};

	fresh();
	for (unsigned int i = 0; i < COUNT(wrong); i++)
		CHECK(run(wrong[i][0], wrong[i][1]) == 1 && !*out && strstr(err, "Usage:"));
	CHECK(!board->reads && !board->header_reads);
	CHECK(!run("layout", NULL) && !*out && !*err && !board->reads);
	CHECK(says("settings=v1 state=empty generation=0 serial=0 mac=0 slid=0 login=0 vlan=none\n"));
	CHECK(gives("serial", "") && gives("slid-raw", "") && run("get", "SERIAL") == 1 && strstr(err, "Unknown field."));
	for (unsigned int i = 0; i < COUNT(own); i++) {
		CHECK(!set(own[i].line) && !strncmp(out, "settings=v1 state=saved generation=", 35) && !*err);
		for (unsigned int k = 0; k <= i; k++) {
			CHECK(gives(uf_names[own[k].field], own[k].value));
			/* No message or status shows a value. "generation" has an "on" of its own. */
			CHECK(!run("status", NULL) && !strstr(out, strcmp(own[k].value, "on") ? own[k].value : "six") &&
			      !strstr(out, "customer"));
		}
	}
	CHECK(!run("status", NULL) && strstr(out, " serial=1 mac=1 slid=1 login=1 vlan=600\n"));
	CHECK(gives("user", "customer@test") && gives("vlan", "600"));
	CHECK(!run("get", "slid-raw") && answered == 10 && !memcmp(out, "\x00\x11\x22\x33\x44\x55\x66\x77\x88\x9f", 10));
	CHECK(set("slid=ab 12345xy\n") == 1 && strstr(err, "Refused values.") && !strstr(err, "12345"));
	CHECK(!set("slid=ABCDE12345\n") && !run("get", "slid-raw") && answered == 10 && !memcmp(out, "ABCDE12345", 10));
#ifdef UF_FILES
	CHECK(!run("get", "lan") && !strcmp(out, "02000000000a:50:5456:0:\nt:5000:5010:50:5000:47616d65\n9.9.9.9,149.112.112.112\n"));
	/* All of it at once has the form that "set" takes. */
	{
		static char all[UF_TEXT];

		CHECK(!run("get", "all") && !*err);
		strcpy(all, out);
		CHECK(!strncmp(all, "serial=TEST00ABCDEF\nmac=", 24) && strstr(all, "\ndns=9.9.9.9,149.112.112.112\n"));
		CHECK(!run("erase", NULL) && !run("get", "all") && !*out && !set(all) && !run("get", "all") && !strcmp(out, all));
	}
#else
	CHECK(run("get", "lan") == 1 && strstr(err, "Unknown field."));
	CHECK(run("get", "all") == 1 && strstr(err, "Unknown field."));
#endif
	/* The self test rewrites the same values, and "erase" leaves none. */
	step_now = board->erases;
	CHECK(!run("test", NULL) && board->erases > step_now && gives("serial", own[0].value));
	CHECK(!run("erase", NULL) && strstr(out, " serial=0 mac=0 slid=0 login=0 vlan=none\n"));
#ifdef UF_FILES
	CHECK(!run("get", "lan") && !strcmp(out, "\n\n\n"));
#endif
	for (unsigned int i = 0; i < COUNT(own); i++)
		CHECK(gives(uf_names[own[i].field], "") && !memmem(board->store, sizeof(board->store), own[i].value, strlen(own[i].value)));
	CHECK(!run("test", NULL) && !run("erase", NULL));
	step_now = 0;
}

/* Input around the size of the buffer, and the longest that is accepted. */
static void inputs(void)
{
	static char text[UF_TEXT + 4096];
	static const unsigned int sizes[] = { 0, 1, UF_TEXT + 63, UF_TEXT + 64, UF_TEXT + 65, UF_TEXT + 4096 };

	fresh();
	CHECK(!set("serial=TEST00ABCDEF\n"));
	board->erases = board->writes = 0;
	for (unsigned int i = 0; i < COUNT(sizes); i++) {
		memset(text, '\n', sizeof(text));
		memcpy(text, "slid=ABCDE12345\n", 16);
		step_now = sizes[i];
		CHECK(finish(start(text, sizes[i], "set", NULL)) == 1 && strstr(err, "Refused values.") && untouched());
	}
	memset(text, 'A', sizeof(text));
	CHECK(finish(start(text, sizeof(text), "set", NULL)) == 1 && untouched());
	CHECK(gives("serial", "TEST00ABCDEF") && gives("slid", ""));
#ifdef UF_FILES
	{
		static char file[UF_WIDTH];

		memset(file, '+', UF_WIDTH - 4);
		snprintf(text, sizeof(text), "wireless=%s\nsystem=%s\nluci=%s\n", file, file, file);
		CHECK(!set(text) && gives("wireless", file) && gives("system", file) && gives("luci", file));
		CHECK(!strstr(out, "TEST00"));
	}
#endif
}

/* Any other description of the flash: nothing is opened for writing, erased
 * or written, and nothing is read from the settings.
 */
static void layouts(void)
{
	static const char *const table[] = {
		"", TITLE, TITLE PART0, TITLE PART1, TITLE PART1 PART0, PART0 PART1, TITLE PART0 PART1 "mtd2: 00010000 00010000 \"boot\"\n",
		TITLE "mtd0: 00010000 00010000 \"uf-bank2\"\n" PART1, TITLE PART0 "mtd1: 00030000 00010000 \"uf-settings\"\n",
#ifdef UF_FILES
		TITLE "mtd0: 00010000 00010000 \"uf-bank1\"\n" PART1 PART2, TITLE "mtd0: 00098000 00010000 \"uf-bank1\"\n" PART1 PART2,
		TITLE "mtd1: 00090000 00010000 \"uf-bank1\"\n" PART1 PART2, TITLE PART0 PART2, TITLE PART0 PART1 PART1,
		TITLE PART0 PART1, TITLE PART0 PART1 "mtd2: 000a0000 00010000 \"uf-data\"", TITLE PART0 PART1 PART2 PART2,
		TITLE PART0 PART1 "mtd2: 000a8000 00010000 \"uf-data\"\n", TITLE PART0 PART1 "mtd2: 00010000 00010000 \"uf-data\"\n",
		TITLE PART0 PART1 "mtd2: 000a0000 00010000 \"rootfs2\"\n", TITLE PART0 PART1 "mtd2: 000a0000 00001000 \"uf-data\"\n",
#endif
		TITLE PART0 "mtd1: 00020000 00001000 \"uf-settings\"\n", TITLE PART0 "mtd1: 00020000 00010000 \"uf-settings\"",
	};
	static const char *const actions[] = { "set", "erase", "test", "status" };
	static const char absent[] = "settings=v1 state=unavailable generation=0 serial=0 mac=0 slid=0 login=0 vlan=none\n";

	for (int i = 0; i < (int)COUNT(table) + 17; i++) {
		int plain = i - (int)COUNT(table);

		step_now = i;
		fresh();
		if (plain < 0) {
			strcpy(board->table, table[i]);
			CHECK(run("layout", NULL) == (i != 1));		/* No flash at all is accepted here */
		} else {
			struct mtd_info_user *info = &board->info[plain % 2];

			switch (plain / 2) {
			case 0: info->type = MTD_NANDFLASH; break;
			case 1: info->size += UF_BLOCK; break;
			case 2: info->size = UF_BLOCK / 2; break;
			case 3: info->erasesize = 4096; break;
			case 4: info->writesize = 256; break;
			case 5: info->flags ^= MTD_WRITEABLE; break;
			case 6: board->no_device = plain % 2 + 1; break;
			case 7: board->header[plain % 2 ? 40 : 4] ^= 1; break;
			default: board->no_table = 1;
			}
			CHECK(run("layout", NULL) == (plain == 16));
		}
		for (unsigned int k = 0; k < COUNT(actions); k++) {
			CHECK(finish(start("serial=TEST00ABCDEF\n", k ? 0 : 20, actions[k], NULL)) == 1);
			CHECK(k == 3 ? !strcmp(out, absent) : !*out && strstr(err, plain / 2 == 6 && plain >= 0 ? "did not" : "Nothing was written."));
		}
		CHECK(run("get", "serial") == 1 && !*out && untouched() && !board->reads);
	}
	fresh();
	board->no_lock = 1;
	CHECK(set("serial=TEST00ABCDEF\n") == 1 && run("status", NULL) == 1 && untouched() && !board->reads);
}

/* Unknown data and a failed copy, as the owner sees them. */
static void contents(void)
{
#ifdef UF_FILES
	static const char *const change[] = { "set", "erase", "test", "undo", "tidy", "wipe", "wipe-later" };

	/* While uf-image replaces the image the settings can be read, and nothing else. */
	fresh();
	CHECK(!set("serial=TEST00ABCDEF\n") && !set("serial=NEXT00000002\n"));
	memset(board->header, 0xff, UF_BLOCK);
	memcpy(board->header, MARK, sizeof(MARK));
	board->writes = board->erases = 0;
	CHECK(!run("get", "serial") && !strcmp(out, "NEXT00000002\n") && !run("previous", NULL) && !run("status", NULL) && strstr(out, "state=saved"));
	for (unsigned int i = 0; i < COUNT(change); i++)
		CHECK(finish(start("serial=TEST00ABCDEF\n", i ? 0 : 20, change[i], NULL)) == 1 && !*out && !board->writes && !board->erases);
	board->header[14] ^= 1;
	CHECK(run("get", "serial") == 1 && !*out && run("status", NULL) == 1);
#endif
	fresh();
	memset(board->store, 0, 2 * UF_BLOCK);
	CHECK(says("settings=v1 state=damaged generation=0 serial=0 mac=0 slid=0 login=0 vlan=none\n"));
	CHECK(set("serial=TEST00ABCDEF\n") == 1 && strstr(err, "unknown data") && untouched());
	CHECK(run("erase", NULL) == 1 && run("test", NULL) == 1 && untouched());
	fresh();
	CHECK(!set("serial=TEST00ABCDEF\n") && !set("serial=NEXT00000002\n"));
	board->store[UF_BLOCK + 30] ^= 8;
	CHECK(says("settings=v1 state=fallback generation=1 serial=1 mac=0 slid=0 login=0 vlan=none\n"));
	CHECK(gives("serial", "TEST00ABCDEF") && !run("test", NULL));
	CHECK(says("settings=v1 state=saved generation=2 serial=1 mac=0 slid=0 login=0 vlan=none\n"));
}

#ifdef UF_FILES
static int undo(const char *text)
{
	return finish(start(text, strlen(text), "undo", NULL));
}

/* The panel can distinguish absence, refusal and a failed confirmation.
 * A complete new record may survive the last one, even on undo. */
static void confirmation(void)
{
	static const char io[] = "uf-settings: The flash did not confirm the operation.\n";

	fresh();
	CHECK(!set("restart=7f0500\n"));
	CHECK(run("previous", NULL) == 1 && !*out && !*err);
	CHECK(set("restart=7f2500\n") == 1 && !strcmp(err, "uf-settings: Refused values. Nothing was written.\n"));
	board->writes = 0;
	board->fail_verify = 1;
	CHECK(set("restart=7f0400\n") == 1 && !*out && !strcmp(err, io));
	board->fail_verify = 0;
	CHECK(gives("restart", "7f0400"));
	board->fail_read = 1;
	CHECK(run("previous", NULL) == 1 && !*out && !strcmp(err, io));
	board->fail_read = 0;
	CHECK(!run("previous", NULL) && strstr(out, "changes=restart\n"));
	board->writes = 0;
	board->fail_verify = 1;
	CHECK(undo("2 \n") == 1 && !*out && !strcmp(err, io));
	board->fail_verify = 0;
	CHECK(gives("restart", "7f0500"));
}

/* The page asks first, and then names what it saw. */
static void undoing(void)
{
	static const char *const wrong[] = {
		"", "\n", "2", "2\n", " \n", "2 x\n", "02 \n", "-2 \n", "2 \n\n", "2 \nserial=\n", "4294967298 \n", "18446744073709551618 \n",
		"2 1797619815 \n", "2  1797619815\n", "0 \n", "1 \n", "3 \n",
	};

	fresh();
	CHECK(run("previous", NULL) == 1 && !*out && !*err && undo("1 \n") == 1 && untouched());
	CHECK(run("previous", "x") == 1 && run("undo", "x") == 1 && strstr(err, "Usage:"));
	CHECK(!set("serial=TEST00ABCDEF\nuser=customer@test\nsecret=s\nvlan=600\ndns=9.9.9.9\n"));
	CHECK(run("previous", NULL) == 1 && !*out && !*err && undo("1 \n") == 1 && strstr(err, "nothing to go back to"));
	CHECK(!set("vlan=700\ndns=\nguide=off\nsaved=1797619815\n") && gives("dns", ""));
	/* Names only, without a value. */
	CHECK(!run("previous", NULL) && !*err);
	CHECK(!strcmp(out, "previous=v1 generation=2 saved=1797619815 before=none changes=vlan,+dns,-guide\n"));
	board->erases = board->writes = 0;
	for (unsigned int i = 0; i < COUNT(wrong); i++) {
		step_now = i;
		CHECK(undo(wrong[i]) == 1 && !*out && strstr(err, "Nothing was written.") && untouched());
	}
	step_now = 0;
	CHECK(!undo("2 1797620000\n") && strstr(out, "state=saved generation=3 ") && gives("vlan", "600") && gives("dns", "9.9.9.9"));
	CHECK(gives("guide", "") && gives("saved", "1797620000") && gives("user", "customer@test"));
	CHECK(undo("2 \n") == 1 && gives("vlan", "600"));
	CHECK(!undo("3 \n") && gives("vlan", "700") && gives("dns", "") && gives("guide", "off") && gives("saved", ""));
	/* Killed inside each change of the flash: the old or the new ones. */
	for (int code = 1; code; step_now++) {
		fresh();
		CHECK(!set("serial=TEST00ABCDEF\nslid=ABCDE12345\n") && !set("serial=NEXT00000002\ndns=1.1.1.1\n"));
		board->kill = step_now;
		code = undo("2 \n");
		CHECK(!code || code == 1000 + SIGKILL);
		board->kill = -1;
		CHECK(!run("get", "all") && (!strcmp(out, "serial=TEST00ABCDEF\nslid=ABCDE12345\n") ||
		      (code && !strcmp(out, "serial=NEXT00000002\nslid=ABCDE12345\ndns=1.1.1.1\n"))));
		CHECK(!set("mac=02:00:00:00:00:01\n") && gives("slid", "ABCDE12345"));
	}
	CHECK(step_now > 3);
}

/* The owner's files: all of it goes, or the mark stays for the next try. The
 * settings are not touched, and "tidy" does nothing without a mark.
 */
static void wiping(void)
{
	static const unsigned char files[] = "\x19\x85 private";
	static const char *const action[] = { "tidy", "wipe", "wipe-later" };

	for (unsigned int i = 0; i < COUNT(action); i++) {
		fresh();
		CHECK(run(action[i], "x") == 1 && strstr(err, "Usage:"));
		board->info[2].type = MTD_NANDFLASH;
		CHECK(run(action[i], NULL) == 1 && untouched());
		fresh();
		board->header[40] ^= 1;
		CHECK(run(action[i], NULL) == 1 && untouched() && !board->data_reads);
		fresh();
		board->no_device = 3;
		CHECK(run(action[i], NULL) == 1 && untouched());
	}
	for (int later = 0; later < 2; later++) {
		int code = 1000 + SIGKILL;

		for (step_now = 0; code; step_now++) {
			fresh();
			CHECK(!set("serial=TEST00ABCDEF\n"));
			for (int i = 0; i < 10; i += 1 + (i == 4))	/* One block is blank */
				memcpy(board->data + i * UF_BLOCK + 100 * i, files, sizeof(files));
			CHECK(!run("tidy", NULL) && !memcmp(board->data, files, sizeof(files)));
			board->kill = step_now;
			code = run(later ? "wipe-later" : "wipe", NULL);
			CHECK(!code || code == 1000 + SIGKILL);
			board->kill = -1;
			CHECK(code || later || !memmem(board->data, DATA_SIZE, "UF-WIFI", 7));
			/* Before the mark is whole nothing else is gone. After it all of it goes. */
			CHECK(!run("tidy", NULL));
			if (code && board->data[0] != 0xff)
				CHECK(!memcmp(board->data + 8 * UF_BLOCK + 800, files, sizeof(files)) && !run("wipe", NULL));
			for (unsigned int i = 0; i < DATA_SIZE; i++)
				CHECK(board->data[i] == 0xff);
			CHECK(gives("serial", "TEST00ABCDEF"));
		}
		CHECK(step_now >= (later ? 2 : 10));
	}
	fresh();
	memset(board->data, 0, DATA_SIZE);
	CHECK(!run("wipe", NULL) && board->data[0] == 0xff && board->data[DATA_SIZE - 1] == 0xff);
	board->erases = 0;
	CHECK(!run("wipe", NULL) && board->erases == 1);	/* Only the mark */
	step_now = 0;
}
#endif

/* A writer must wait for the lock before its first look at the flash. */
static struct job waiting_set(void)
{
	struct job job;

	board->waiting = board->reads = board->header_reads = 0;
	job = start("serial=TEST00ABCDEF\n", 20, "set", NULL);
	for (int i = 0; !__atomic_load_n(&board->waiting, __ATOMIC_SEQ_CST); i++) {
		CHECK(i < 60000);
		nap(1000);
	}
	nap(20000);
	CHECK(!__atomic_load_n(&board->header_reads, __ATOMIC_SEQ_CST));
	CHECK(!__atomic_load_n(&board->reads, __ATOMIC_SEQ_CST) && untouched());
	return job;
}

static void waiting(void)
{
	static struct uf_fields other;
	static unsigned char raw[UF_RECORD];
	struct job job;
	int fd = open(SELF, O_RDONLY | O_CLOEXEC);

	fresh();
	CHECK(fd >= 0 && !flock(fd, LOCK_EX));
	job = waiting_set();
	strcpy(other.v[F_MAC], "02:00:00:00:00:01");
	memcpy(board->store, raw, uf_encode(&other, 1, raw));
	CHECK(!flock(fd, LOCK_UN) && !close(fd));	/* The child inherited it */
	CHECK(!finish(job) && gives("mac", "02:00:00:00:00:01") && gives("serial", "TEST00ABCDEF"));
}

/* While one reader holds the lock, other readers finish but a writer waits. */
static void sharing(void)
{
	struct job job;
	int fd = open(SELF, O_RDONLY | O_CLOEXEC);

	fresh();
	CHECK(!set("serial=TEST00ABCDEF\n") && !set("serial=NEXT00000002\n"));
	board->erases = board->writes = 0;
	CHECK(fd >= 0 && !flock(fd, LOCK_SH));
	CHECK(!run("status", NULL) && strstr(out, "state=saved generation=2 "));
	CHECK(gives("serial", "NEXT00000002"));
#ifdef UF_FILES
	CHECK(!run("previous", NULL) && strstr(out, "changes=serial\n"));
#endif
	CHECK(untouched());
	job = waiting_set();
	CHECK(!flock(fd, LOCK_UN) && !close(fd));
	CHECK(!finish(job) && gives("serial", "TEST00ABCDEF"));
}

/* Many callers at once: every change survives, every reader sees a complete
 * value or none, and nobody sees a half-written block.
 */
static void together(int rounds)
{
	enum { EACH = 3 };
	static struct job job[EACH * COUNT(own)];

	for (step_now = 0; step_now < rounds; step_now++) {
		unsigned int count = COUNT(own) + step_now % 2;
		char text[64];

		fresh();
		board->slow = 1;
		for (unsigned int i = 0; i < COUNT(own); i++) {
			job[EACH * i] = start(own[i].line, strlen(own[i].line), "set", NULL);
			job[EACH * i + 1] = start(NULL, 0, "get", uf_names[own[i].field]);
			job[EACH * i + 2] = start(NULL, 0, i || !(step_now % 2) ? "status" : "test", NULL);
		}
		for (unsigned int i = 0; i < COUNT(own); i++) {
			int code = finish(job[EACH * i]);
			size_t n = strlen(own[i].value);

			CHECK(!code && strstr(out, "state=saved"));
			code = finish(job[EACH * i + 1]);
			CHECK(!*err && (code ? !answered : answered == n + 1 && !memcmp(out, own[i].value, n)));
			CHECK(!finish(job[EACH * i + 2]) && (strstr(out, "state=saved") || strstr(out, "state=empty")));
		}
		board->slow = 0;
		for (unsigned int i = 0; i < COUNT(own); i++)
			CHECK(gives(uf_names[own[i].field], own[i].value));
		snprintf(text, sizeof(text), "state=saved generation=%u serial=1", count);
		CHECK(!run("status", NULL) && strstr(out, text));
	}
}

/* A caller killed inside each change of the flash leaves the old or the new
 * values and no lock, also for one that was waiting.
 */
static void killed(void)
{
	static const char *const text[] = { "serial=NEXT00000002\n", "user=\nsecret=\nvlan=\n" };

	for (int kind = 0; kind < 2; kind++) {
		int code = 1000 + SIGKILL;

		for (step_now = 0; code; step_now++) {
			fresh();
			CHECK(!set("serial=TEST00ABCDEF\nuser=u\nsecret=s\nvlan=1\n") && !set("slid=ABCDE12345\n"));
			board->kill = step_now;
			code = set(text[kind]);
			CHECK(!code || code == 1000 + SIGKILL);
			board->kill = -1;
			CHECK(!run("status", NULL) && !strstr(out, "state=empty") && !strstr(out, "state=damaged"));
			CHECK(!run("get", "serial") && (!strcmp(out, "TEST00ABCDEF\n") || (!kind && !strcmp(out, "NEXT00000002\n"))));
			CHECK(!set("mac=02:00:00:00:00:01\n") && gives("slid", "ABCDE12345") && gives("mac", "02:00:00:00:00:01"));
			CHECK(!run("status", NULL) && strstr(out, "state=saved"));
		}
		CHECK(step_now > 3 + kind);
	}
}

int main(void)
{
	static void (*const part[])(void) = { commands, inputs, layouts, contents, waiting, sharing, killed,
#ifdef UF_FILES
		undoing, confirmation, wiping,
#endif
	};

	board = mmap(NULL, sizeof(*board), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
	if (board == MAP_FAILED)
		return 1;
	board->report = dup(2);
	for (unsigned int i = 0; i < COUNT(part); i++) {
		step_now = 0;
		part[i]();
	}
	together(10);
	puts("settings tool: commands, layouts, interrupted and simultaneous callers");
	return 0;
}
