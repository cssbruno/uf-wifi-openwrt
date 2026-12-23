/* SPDX-License-Identifier: GPL-2.0-only */
/* Diskless guest only. These snapshots take RTNL with rtnl_trylock().
 * Do not retry commands, preflight, loopback or acquisition of the file. */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static int guest_snapshot_path(const char *path)
{
	static const char prefix[] = "/sys/class/net/pon0/onu_";
	static const char *const names[] = {
		"binding", "guard", "gtc", "dma", "data", "ingress", "wan",
		"vlans", "service", "handoffs"
	};

	if (strncmp(path, prefix, sizeof(prefix) - 1))
		return 0;
	for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (!strcmp(path + sizeof(prefix) - 1, names[i]))
			return 1;
	return 0;
}

static int guest_snapshot(const char *path, char *line, size_t capacity)
{
	for (unsigned int attempt = 0; ; attempt++) {
		int fd = open(path, O_RDONLY | O_CLOEXEC);
		ssize_t n;
		int err;
		char extra;

		if (fd < 0)
			return -1;
		n = read(fd, line, capacity);
		err = errno;
		if (n < 0) {
			if (close(fd))
				return -1;
			if (err != EBUSY || attempt >= 9) {
				errno = err;
				return -1;
			}
			usleep(10000);
			continue;
		}
		/* A partial result is final, even if the next read is busy. */
		if (!n || line[n-1] != '\n' || memchr(line, '\n', n-1) ||
		    memchr(line, '\0', n) || read(fd, &extra, 1) != 0) {
			close(fd);
			errno = EIO;
			return -1;
		}
		return close(fd) ? -1 : (int)n;
	}
}
