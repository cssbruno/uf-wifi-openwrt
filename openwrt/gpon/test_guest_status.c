// SPDX-License-Identifier: GPL-2.0-only
/* Use only in-memory records. No test opens a device or sysfs file. */
#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

#define ATTR(name) "/sys/class/net/pon0/onu_" name

static unsigned int opens, closes, reads, waits, busy;
enum problem { OK, OPEN_BUSY, READ_ERROR, EMPTY, SHORT, MULTIPLE, NUL_BYTE,
	       SECOND_BUSY, SECOND_ROW, CLOSE_BUSY };
static enum problem fault;

static int fixture_open(const char *path, int mode)
{
	assert(!strcmp(path, ATTR("binding")) && mode == (O_RDONLY | O_CLOEXEC));
	opens++;
	reads = 0;
	if (fault == OPEN_BUSY) {
		errno = EBUSY;
		return -1;
	}
	return 5;
}

static int fixture_close(int fd)
{
	assert(fd == 5 && ++closes == opens);
	if (fault == CLOSE_BUSY) {
		errno = EBUSY;
		return -1;
	}
	return 0;
}

static ssize_t fixture_read(int fd, void *buf, size_t capacity)
{
	const char *row = "binding=unavailable\n";
	size_t n;

	assert(fd == 5 && opens == closes + 1);
	if (reads++) {
		assert(capacity == 1);
		if (fault == SECOND_BUSY) {
			errno = EBUSY;
			return -1;
		}
		if (fault == SECOND_ROW) {
			*(char *)buf = 'x';
			return 1;
		}
		return 0;
	}
	if (opens <= busy || fault == READ_ERROR) {
		errno = fault == READ_ERROR ? EIO : EBUSY;
		return -1;
	}
	if (fault == EMPTY)
		return 0;
	if (fault == SHORT)
		row = "binding=";
	if (fault == MULTIPLE)
		row = "one\ntwo\n";
	n = strlen(row);
	assert(capacity >= n);
	memcpy(buf, row, n);
	if (fault == NUL_BYTE)
		((char *)buf)[1] = '\0';
	return n;
}

#define open fixture_open
#define read fixture_read
#define close fixture_close
#define usleep(n) do { assert((n) == 10000 && closes == opens); waits++; } while (0)
#include "vm/guest_status.h"

int main(void)
{
	char buf[128];

	assert(guest_snapshot_path(ATTR("binding")) && guest_snapshot_path(ATTR("guard")));
	assert(!guest_snapshot_path(ATTR("binding/")) && !guest_snapshot_path(ATTR("binding2")));
	assert(!guest_snapshot_path(ATTR("loopback")) && !guest_snapshot_path(ATTR("preflight")));
	assert(!guest_snapshot_path(ATTR("identity")) && !guest_snapshot_path(ATTR("test")));
	assert(!guest_snapshot_path("/sys/class/net/pon1/onu_binding"));
	for (busy = 0; busy <= 10; busy++) {
		int n;

		opens = closes = waits = 0;
		n = guest_snapshot(ATTR("binding"), buf, sizeof(buf));
		if (busy < 10) {
			assert(n == 20 && !memcmp(buf, "binding=unavailable\n", 20));
			assert(waits == busy);
		} else {
			assert(n == -1 && errno == EBUSY && waits == 9);
		}
		assert(opens == waits + 1 && closes == opens);
	}
	busy = 0;
	for (fault = OPEN_BUSY; fault <= CLOSE_BUSY; fault++) {
		opens = closes = waits = 0;
		assert(guest_snapshot(ATTR("binding"), buf, sizeof(buf)) == -1);
		assert(opens == 1 && closes == (fault != OPEN_BUSY) && !waits);
	}
	return 0;
}
