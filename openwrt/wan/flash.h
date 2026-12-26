/* SPDX-License-Identifier: GPL-2.0-only */
/* The partitions of the boot flash, for uf-settings and uf-image. Both refuse
 * a board description that they do not know, before they open anything.
 */
#ifndef UF_FLASH_H
#define UF_FLASH_H

#include <fcntl.h>
#include <mtd/mtd-user.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "settings.h"

#ifndef UF_MTD_TYPE
#define UF_MTD_TYPE MTD_NORFLASH	/* The diskless guest uses a RAM device */
#endif
#define BANK "uf-bank1"			/* The image. The WAN image only sees its first block */
#define STORE "uf-settings"
#define DATA "uf-data"			/* The owner's programs and files, see uf-root */

/* The fiber image brings its own successor, see uf-image.c. */
#ifdef UF_FILES
#define BANK_WRITABLE 1
#else
#define BANK_WRITABLE 0
#endif

#define MARK "UF-WIFI INSTALL"		/* Where an image starts whose write has not ended, see also bank.py */

struct sizes {
	unsigned int bank, data;
};

static int whole(int fd, unsigned int at, void *buf, unsigned int n, int out)
{
	unsigned char *p = buf;

	while (n) {
		ssize_t got = out ? pwrite(fd, p, n, at) : pread(fd, p, n, at);

		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return got ? -errno : -EIO;
		p += got, at += got, n -= got;
	}
	return 0;
}

#ifdef UF_FILES
/* A partition whose size only this board's description knows. Returns what
 * follows its line, or NULL.
 */
static const char *sized(const char *at, int number, const char *name, unsigned int *size)
{
	char line[64];

	if (!at || strncmp(at, "mtd", 3) || sscanf(at + 3, "%*1d: %8x ", size) != 1 || *size < 8 * UF_BLOCK || *size % UF_BLOCK)
		return NULL;
	snprintf(line, sizeof(line), "mtd%d: %08x 00010000 \"%s\"\n", number, *size, name);
	return strncmp(at, line, strlen(line)) ? NULL : at + strlen(line);
}
#endif

/* Exactly these partitions, in this order, or none if the flash did not
 * answer. Anything else means a different board description, and nothing is
 * opened.
 */
static int layout(int need, struct sizes *size)
{
	static const char title[] = "dev:    size   erasesize  name\n";
	static const char store[] = "mtd1: 00020000 00010000 \"" STORE "\"\n";
	char text[512];
	const char *at = text + sizeof(title) - 1;
	FILE *f = fopen("/proc/mtd", "re");
	size_t n;

	if (!f)
		return -ENODEV;
	n = fread(text, 1, sizeof(text) - 1, f);
	fclose(f);
	text[n] = 0;
	if (strncmp(text, title, sizeof(title) - 1))
		return -ENODEV;
	if (!need && !*at)
		return 0;
#ifdef UF_FILES
	at = sized(at, 0, BANK, &size->bank);
	if (!at || strncmp(at, store, sizeof(store) - 1))
		return -ENODEV;
	at = sized(at + sizeof(store) - 1, 2, DATA, &size->data);
#else
	{
		static const char bank[] = "mtd0: 00010000 00010000 \"" BANK "\"\n";

		size->bank = UF_BLOCK;
		if (strncmp(at, bank, sizeof(bank) - 1) || strncmp(at + sizeof(bank) - 1, store, sizeof(store) - 1))
			return -ENODEV;
		at += sizeof(bank) + sizeof(store) - 2;
	}
#endif
	return at && !*at ? 0 : -ENODEV;
}

static int open_mtd(const char *path, int mode, unsigned int size, int writable)
{
	struct mtd_info_user info;
	int fd = open(path, mode | O_CLOEXEC);

	if (fd < 0)
		return -errno;
	if (ioctl(fd, MEMGETINFO, &info) || info.type != UF_MTD_TYPE || info.size != size ||
	    info.erasesize != UF_BLOCK || info.writesize != 1 || !(info.flags & MTD_WRITEABLE) != !writable) {
		close(fd);
		return -ENODEV;
	}
	return fd;
}

#endif
