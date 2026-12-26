/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * A computer of its own inside the virtual board: a network namespace.
 *
 * apart keep FILE         makes one, writes its process id to FILE and stays
 * apart PID COMMAND...    runs the command in it
 */
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	char path[64];
	FILE *out;
	int fd;

	if (argc == 3 && !strcmp(argv[1], "keep")) {
		if (unshare(CLONE_NEWNET) || !(out = fopen(argv[2], "w")))
			return 1;
		fprintf(out, "%d\n", getpid());
		if (fclose(out))
			return 1;
		for (;;)
			pause();
	}
	if (argc < 3)
		return 2;
	snprintf(path, sizeof(path), "/proc/%.20s/ns/net", argv[1]);
	fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0 || setns(fd, CLONE_NEWNET))
		return 1;
	execvp(argv[2], argv + 2);
	return 127;
}
