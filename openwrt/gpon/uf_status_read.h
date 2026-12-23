/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_STATUS_READ_H
#define UF_STATUS_READ_H
/* Read one complete, read-only sysfs record. A busy initial read on
 * these attributes can occur while Linux holds RTNL for a link change.
 * Never apply this retry to a command, a write or a partial observation.
 */
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static inline int uf_status_read(const char *path, char *line, size_t capacity)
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

/* A lease may observe only these three read-only records. Include the
 * entire binding on both sides of the guard and handoffs. Never return
 * mixed generations or publish any bytes until all four reads succeed. */
static inline int uf_ipoe_status(char *out, size_t size)
{
	static const char *const paths[] = {
		"/sys/class/net/pon0/onu_binding",
		"/sys/class/net/pon0/onu_guard",
		"/sys/class/net/pon0/onu_handoffs",
	};
	char confirm[512];
	size_t used = 0;
	int first = 0;

	for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		int n = uf_status_read(paths[i], out + used, size - used);

		if (n < 0)
			return -1;
		if (!i)
			first = n;
		used += n;
	}
	if (uf_status_read(paths[0], confirm, sizeof(confirm)) != first ||
	    memcmp(confirm, out, first))
		return -1;
	return (int)used;
}
#endif
