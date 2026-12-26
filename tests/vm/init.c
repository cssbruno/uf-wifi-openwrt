// SPDX-License-Identifier: GPL-2.0-only
/* Init for the diskless x86-64 guest. Run the linked applets with the
 * image's big-endian MIPS BusyBox without host binfmt handlers.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#include "guest_status.h"

static int applet(int argc, char **argv)
{
	char *args[argc + 3];
	int i;

	if (!strcmp(basename(argv[0]), "cat")) {
		if (argc == 2 && guest_snapshot_path(argv[1])) {
			char line[4096];
			int len = uf_status_read(argv[1], line, sizeof(line));

			if (len < 0) {
				perror(argv[1]);
				return 1;
			}
			return write(STDOUT_FILENO, line, len) != len;
		}
		execv("/bin/real-cat", argv);
		return 127;
	}
	args[0] = "/qemu";
	if (!strcmp(basename(argv[0]), "uf-lease")) {
		args[1] = "/mips/uf-lease";
		for (i = 1; i <= argc; i++)
			args[i+1] = argv[i];
	} else {
		args[1] = "/mips/busybox";
		args[2] = basename(argv[0]);
		for (i = 1; i <= argc; i++)
			args[i+2] = argv[i];
	}
	execv(args[0], args);
	return 127;
}

/* Quiet boot can hide WARN_ON output, including during module removal.
 * Check the guest's TAINT_WARN bit after the last teardown callback. */
static int kernel_warning(void)
{
	FILE *f = fopen("/proc/sys/kernel/tainted", "r");
	unsigned int taint = 0;
	int read;

	if (!f)
		return 1;
	read = fscanf(f, "%u", &taint);
	if (fclose(f) || read != 1 || (taint & (1U << 9))) {
		fprintf(stderr, "Guest kernel warning check failed (taint %u)\n", taint);
		return 1;
	}
	return 0;
}

static int run_tests(void)
{
	FILE *list = fopen("/modules", "r");
	pid_t child;
	int status, fd;
	char path[64];

	if (!list)
		return 1;
	while (fscanf(list, "%63s", path) == 1) {
		fd = open(path, O_RDONLY | O_CLOEXEC);
		if (fd < 0 || syscall(SYS_finit_module, fd, "", 0)) {
			perror(path);
			return 1;
		}
		close(fd);
	}
	if (ferror(list) || fclose(list))
		return 1;
	child = fork();
	if (!child) {
		setenv("PATH", "/bin", 1);
		setenv("QEMU_LD_PREFIX", "/mips", 1);
		execl("/bin/ash", "ash", "/verify.sh", NULL);
		_exit(127);
	}
	if (child < 0 || waitpid(child, &status, 0) != child || status)
		return 1;
	return syscall(SYS_delete_module, "onu_lab", O_NONBLOCK) ||
		!access("/sys/class/net/pon0", F_OK) || errno != ENOENT || kernel_warning();
}

int main(int argc, char **argv)
{
	int console;

	if (getpid() != 1)
		return applet(argc, argv);
	if (mount("devtmpfs", "/dev", "devtmpfs", 0, NULL) ||
	    mount("proc", "/proc", "proc", 0, NULL) ||
	    mount("sysfs", "/sys", "sysfs", 0, NULL))
		return 1;
	console = open("/dev/console", O_RDWR);
	for (int i = 0; i < 3; i++)
		if (dup2(console, i) < 0)
			return 1;
	puts(run_tests() ? "UF_ONU_VM_FAILED" : "UF_ONU_VM_OK");
	fflush(stdout);
	reboot(RB_POWER_OFF);
	return 1;
}
