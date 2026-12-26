/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef UF_SETTINGS_H
#define UF_SETTINGS_H

/* Owner's settings in two 64 KiB flash blocks, one record in each.
 * A save always replaces the older record and leaves the newer one alone,
 * so a power cut can only cost the change being saved. The magic is
 * programmed first: a block cut in the middle is still known to be ours.
 * A block without the magic is only erased while the other one has it. If only
 * the magic is damaged, the checksum still proves that the record is ours.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#define UF_BLOCK 0x10000U
#ifndef UF_IMAGE_NAME			/* The fiber image passes its own */
#define UF_IMAGE_NAME "UF-WIFI PPPOE ON LAN4 BANK 1"
#endif
#define UF_MAGIC "UFCONF1"		/* Eight bytes with the terminator */
#ifdef UF_FILES				/* The fiber image also keeps whole files */
#define UF_WIDTH 4096U			/* Largest value, with its terminator */
#define UF_TEXT (9U * UF_WIDTH)		/* More than all the fields at their longest */
#else
#define UF_WIDTH 64U
#define UF_TEXT 320U
#endif
#define UF_HEAD 16U			/* Magic, generation, length */
#define UF_RECORD (UF_HEAD + UF_TEXT + 4)

enum {
	F_SERIAL, F_MAC, F_SLID, F_USER, F_SECRET, F_VLAN,
#ifdef UF_FILES
	F_WIRELESS, F_SYSTEM, F_LUCI,		/* Configuration files, in base64 */
	F_PACKAGES,				/* Programs of the owner, see uf-packages */
	F_KEYS,					/* Secrets of the options below, JSON in base64, see ufextra.uc */
	F_PANEL,				/* Hash of the panel password */
	F_PRIORITY,				/* 802.1p of the internet VLAN, unset for 0 */
	F_LABEL,				/* Its name, UTF-8 in hexadecimal */
	F_VLANS,				/* The other VLANs, see uf_vlans_ok() */
	F_DEVICES,				/* Named devices, see uf_devices_ok() */
	F_FORWARDS,				/* Forwarded ports, see uf_forwards_ok() */
	F_DNS,					/* Name servers for the LAN, unset for the provider's */
	F_RESTART,				/* Planned restart, "DDhhmm", see uf_restart_ok() */
	F_GUIDE,				/* "off" once the owner hid the first steps */
	F_SIX,					/* "on" for IPv6 on the LAN */
	F_GUARD,				/* Protections, see uf_guard_ok(). Unset for the usual ones */
	F_KNOWN,				/* Devices that may use the internet, see uf_known_ok() */
	F_EXTRAS,				/* The other options, JSON in base64, see ufextra.uc */
	F_SAVED,				/* When this record was saved, in seconds since 1970 */
#endif
	F_COUNT
};

static const char *const uf_names[F_COUNT] = {
	"serial", "mac", "slid", "user", "secret", "vlan",
#ifdef UF_FILES
	"wireless", "system", "luci", "packages", "keys", "panel", "priority", "label", "vlans",
	"devices", "forwards", "dns", "restart", "guide", "six", "guard", "known", "extras", "saved",
#endif
};

struct uf_fields {
	char v[F_COUNT][UF_WIDTH];	/* An empty string is an unset field */
};

struct uf_flash {
	void *ctx;
	/* Offsets are relative to the slot. header() reads bank 1's start. */
	int (*header)(void *ctx, unsigned char *out, unsigned int n);
	int (*marked)(void *ctx);	/* Or NULL. True if a mark there is enough, for reading */
	int (*read)(void *ctx, unsigned int slot, unsigned int at, unsigned char *out, unsigned int n);
	int (*erase)(void *ctx, unsigned int slot);
	int (*program)(void *ctx, unsigned int slot, unsigned int at, const unsigned char *in, unsigned int n);
};

enum { SLOT_BLANK, SLOT_VALID, SLOT_TORN, SLOT_FOREIGN };

struct uf_slot {
	int state;
	int mended;			/* Valid, but flash holds a damaged magic */
	uint32_t generation;
	struct uf_fields fields;
};

struct uf_store {
	struct uf_slot slot[2];
	int current;			/* Slot of the newest record, or -1 */
	int damaged;			/* A block holds something unreadable */
};

static inline uint32_t uf_crc(const unsigned char *p, unsigned int n)
{
	uint32_t crc = ~0U;

	while (n--) {
		crc ^= *p++;
		for (int i = 0; i < 8; i++)
			crc = crc >> 1 ^ (crc & 1 ? 0xedb88320U : 0);
	}
	return ~crc;
}

static inline uint32_t uf_get32(const unsigned char *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static inline void uf_put32(unsigned char *p, uint32_t v)
{
	p[0] = v >> 24, p[1] = v >> 16, p[2] = v >> 8, p[3] = v;
}

static inline int uf_hex(int c)
{
	return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

static inline int uf_letter(int c)
{
	return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

#ifdef UF_FILES
#define UF_LABEL 80U			/* Twenty characters of up to four bytes */

/* Length of a name in hexadecimal, or -1. It can be empty. */
static inline int uf_label(const char *s)
{
	unsigned int n = 0;

	while (n <= 2 * UF_LABEL && uf_hex(s[n]) && (s[n] < 'A' || s[n] > 'F'))
		n++;
	return n % 2 || n > 2 * UF_LABEL ? -1 : (int)n;
}

/* "auto" or "manual", then up to eight of ",VID:PRIORITY:NAME". */
static inline int uf_vlans_ok(const char *s)
{
	unsigned int seen[8], count = 0, vid, i;
	int n;

	s += !strncmp(s, "auto", 4) ? 4 : !strncmp(s, "manual", 6) ? 6 : 0;
	while (*s == ',' && count < 8) {
		if (*++s == '0')
			return 0;
		for (vid = 0, i = 0; s[0] >= '0' && s[0] <= '9' && i < 4; i++)
			vid = vid * 10 + (*s++ - '0');
		if (!i || vid > 4083 || s[0] != ':' || s[1] < '0' || s[1] > '7' || s[2] != ':')
			return 0;
		for (i = 0; i < count; i++)
			if (seen[i] == vid)
				return 0;
		seen[count++] = vid;
		n = uf_label(s + 3);
		if (n < 0)
			return 0;
		s += 3 + n;
	}
	return !*s;
}

/* Read a decimal number without leading zeros, and what must follow it. */
static inline int uf_number(const char **s, unsigned int max, char end, unsigned int *v)
{
	const char *p = *s;

	for (*v = 0; *p >= '0' && *p <= '9'; p++) {
		if (p > *s && !*v)
			return 0;
		*v = *v * 10 + (*p - '0');
		if (*v > max)
			return 0;
	}
	if (p == *s || *p != end)
		return 0;
	*s = p + !!end;
	return 1;
}

/* Two digits below max, or -1. */
static inline int uf_pair(const char *s, int max)
{
	int v;

	if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9')
		return -1;
	v = (s[0] - '0') * 10 + s[1] - '0';
	return v < max ? v : -1;
}

/* A device never takes the network's address, the router's or the broadcast. */
static inline int uf_host(unsigned int v)
{
	return v >= 2 && v <= 254;
}

#define UF_DEVICES 16U
#define UF_TIMES 8U
#define UF_TYPES "pctrago"		/* Phone, computer, TV, printer, camera, console, other */

/* A bit for each day in hexadecimal, Monday first. At least one day. */
static inline int uf_days(const char *s)
{
	return s[0] >= '0' && s[0] <= '7' && uf_hex(s[1]) && (s[1] < 'A' || s[1] > 'F') &&
	       (s[0] != '0' || s[1] != '0');
}

/* The days, then the hour and the minute. */
static inline int uf_restart_ok(const char *s)
{
	return strlen(s) == 6 && uf_days(s) && uf_pair(s + 2, 24) >= 0 && uf_pair(s + 4, 60) >= 0;
}

/* Up to sixteen of "MAC:HOST:NAME:PAUSED:TIMES", with commas between them. The
 * MAC has twelve digits. HOST is the last number of a fixed address, or empty.
 * PAUSED is 0 or 1. TIMES is empty or "DDhhmmhhmm", for eight devices at most:
 * the days, then the start and the end. A type may follow, as ":p" for a phone.
 */
static inline int uf_devices_ok(const char *s)
{
	const char *macs[UF_DEVICES];
	unsigned int hosts[UF_DEVICES], count = 0, times = 0, i, any;
	int n;

	do {
		if (count == UF_DEVICES)
			return 0;
		for (i = 0, any = 0; i < 12; i++) {
			if (!uf_hex(s[i]) || (s[i] >= 'A' && s[i] <= 'F'))
				return 0;
			any |= s[i] != '0';
		}
		if (!any || !strchr("02468ace", s[1]) || s[12] != ':')
			return 0;
		macs[count] = s;
		s += 13;
		hosts[count] = 0;
		if (*s == ':')
			s++;
		else if (!uf_number(&s, 254, ':', &hosts[count]) || !uf_host(hosts[count]))
			return 0;
		for (i = 0; i < count; i++)
			if (!memcmp(macs[i], macs[count], 12) || (hosts[count] && hosts[i] == hosts[count]))
				return 0;
		n = uf_label(s);
		if (n < 0 || s[n] != ':' || (s[n + 1] != '0' && s[n + 1] != '1') || s[n + 2] != ':')
			return 0;
		any = hosts[count] || n || s[n + 1] == '1';
		s += n + 3;
		if (*s && *s != ',' && *s != ':') {
			if (++times > UF_TIMES || !uf_days(s) || uf_pair(s + 2, 24) < 0 || uf_pair(s + 4, 60) < 0 ||
			    uf_pair(s + 6, 24) < 0 || uf_pair(s + 8, 60) < 0)
				return 0;
			s += 10;
			any = 1;
		}
		if (*s == ':') {
			if (!s[1] || !strchr(UF_TYPES, s[1]))
				return 0;
			s += 2;
			any = 1;
		}
		if (!any)
			return 0;
		count++;
	} while (*s++ == ',');
	return !s[-1];
}

/* "none", or letters in the order of the alphabet, see uf-guard. */
static inline int uf_guard_ok(const char *s)
{
	const char *next = "abdfgilpstux";

	if (!strcmp(s, "none"))
		return 1;
	for (; *s; s++) {
		next = strchr(next, *s);
		if (!next)
			return 0;
		next++;
	}
	return 1;
}

#define UF_KNOWN 64U

/* Up to sixty-four MACs of twelve digits, with commas between them. */
static inline int uf_known_ok(const char *s)
{
	const char *first = s;
	unsigned int count = 0, i, any;

	do {
		if (count++ == UF_KNOWN)
			return 0;
		for (i = 0, any = 0; i < 12; i++) {
			if (!uf_hex(s[i]) || (s[i] >= 'A' && s[i] <= 'F'))
				return 0;
			any |= s[i] != '0';
		}
		if (!any || !strchr("02468ace", s[1]))
			return 0;
		for (const char *old = first; old < s; old += 13)
			if (!memcmp(old, s, 12))
				return 0;
		s += 12;
	} while (*s++ == ',');
	return !s[-1];
}

#define UF_FORWARDS 16U

/* Up to sixteen of "PROTOCOL:FIRST:LAST:HOST:INSIDE:NAME", with commas between
 * them. PROTOCOL is t, u or b for both. A range keeps its numbers inside. Two
 * rules never want the same port. The router itself answers on UDP 68.
 */
static inline int uf_forwards_ok(const char *s)
{
	struct { unsigned int first, last, kinds; } seen[UF_FORWARDS], now;
	unsigned int count = 0, host, inside, i;
	int n;

	do {
		if (count == UF_FORWARDS)
			return 0;
		now.kinds = *s == 't' ? 1 : *s == 'u' ? 2 : *s == 'b' ? 3 : 0;
		if (!now.kinds || s[1] != ':')
			return 0;
		s += 2;
		if (!uf_number(&s, 65535, ':', &now.first) || !uf_number(&s, 65535, ':', &now.last) ||
		    !uf_number(&s, 254, ':', &host) || !uf_number(&s, 65535, ':', &inside))
			return 0;
		if (!now.first || now.last < now.first || !uf_host(host) || !inside ||
		    (now.last > now.first && inside != now.first) ||
		    (now.kinds & 2 && now.first <= 68 && now.last >= 67))
			return 0;
		for (i = 0; i < count; i++)
			if (seen[i].kinds & now.kinds && seen[i].first <= now.last && now.first <= seen[i].last)
				return 0;
		seen[count++] = now;
		n = uf_label(s);
		if (n < 0)
			return 0;
		s += n;
	} while (*s++ == ',');
	return !s[-1];
}

/* One or two IPv4 servers outside of this LAN, with a comma between them. */
static inline int uf_dns_ok(const char *s)
{
	unsigned int a[2][4], i;
	const char *comma = strchr(s, ',');

	for (i = 0; i < 2; i++) {
		if (!uf_number(&s, 223, '.', &a[i][0]) || !uf_number(&s, 255, '.', &a[i][1]) ||
		    !uf_number(&s, 255, '.', &a[i][2]) || !uf_number(&s, 255, comma && !i ? ',' : 0, &a[i][3]))
			return 0;
		if (!a[i][0] || a[i][0] == 127 || (a[i][0] == 169 && a[i][1] == 254) ||
		    (a[i][0] == 192 && a[i][1] == 168 && a[i][2] == 58))
			return 0;
		if (!comma)
			return 1;
	}
	return !!memcmp(a[0], a[1], sizeof(a[0]));
}
#endif

static inline int uf_field_ok(int field, const char *s)
{
	size_t n = strlen(s), i;
	unsigned int vlan = 0, bits = 0;

	if (!n)
		return 1;
	for (i = 0; i < n; i++)
		if (s[i] < '!' || s[i] > '~')
			return 0;
	switch (field) {
	case F_SERIAL:
		for (i = 0; i < n; i++)
			if (i < 4 ? !uf_letter(s[i]) : !uf_hex(s[i]) || s[i] >= 'a')
				return 0;
		return n == 12;
	case F_MAC:
		if (n != 17)
			return 0;
		for (i = 0; i < n; i++) {
			if (i % 3 == 2 ? s[i] != ':' : !uf_hex(s[i]) || (s[i] >= 'A' && s[i] <= 'F'))
				return 0;
			bits |= i % 3 != 2 && s[i] != '0';
		}
		return bits && strchr("02468ace", s[1]) != NULL;
	case F_SLID:
		if (n == 10)
			return 1;
		for (i = 0; i < n; i++)
			if (!uf_hex(s[i]))
				return 0;
		return n == 20;
	case F_VLAN:
		if (!strcmp(s, "untagged"))
			return 1;
		if (n > 4 || s[0] == '0')
			return 0;
		for (i = 0; i < n; i++) {
			if (s[i] < '0' || s[i] > '9')
				return 0;
			vlan = vlan * 10 + (s[i] - '0');
		}
		return vlan <= 4083;	/* The switch keeps the rest */
#ifdef UF_FILES
	case F_WIRELESS:
	case F_SYSTEM:
	case F_LUCI:
	case F_PACKAGES:
	case F_KEYS:
	case F_EXTRAS:
		if (n % 4)
			return 0;
		/* A nonempty multiple of four has room for both padding bytes. */
		if (s[n - 1] == '=')
			n -= s[n - 2] == '=' ? 2 : 1;
		for (i = 0; i < n; i++)
			if (!uf_letter(s[i]) && s[i] != '+' && s[i] != '/')
				return 0;
		return 1;
	case F_PANEL:			/* SHA-512, with a salt of up to 16 */
		if (strncmp(s, "$6$", 3) || n < 91 || n > 106 || s[n - 87] != '$')
			return 0;
		for (i = 3; i < n; i++)
			if (i != n - 87 && !uf_letter(s[i]) && s[i] != '.' && s[i] != '/')
				return 0;
		return 1;
	case F_PRIORITY:
		return n == 1 && s[0] >= '1' && s[0] <= '7';
	case F_LABEL:
		return uf_label(s) == (int)n;
	case F_VLANS:
		return uf_vlans_ok(s);
	case F_DEVICES:
		return uf_devices_ok(s);
	case F_FORWARDS:
		return uf_forwards_ok(s);
	case F_DNS:
		return uf_dns_ok(s);
	case F_RESTART:
		return uf_restart_ok(s);
	case F_GUIDE:
		return !strcmp(s, "off");
	case F_SIX:
		return !strcmp(s, "on");
	case F_GUARD:
		return uf_guard_ok(s);
	case F_KNOWN:
		return uf_known_ok(s);
	case F_SAVED:
		if (n != 10 || s[0] == '0')
			return 0;
		for (i = 0; i < n; i++)
			if (s[i] < '0' || s[i] > '9')
				return 0;
		return 1;
#endif
	default:
		return n <= 63;
	}
}

/* A login is complete or absent. A provider without login may still need
 * a VLAN, and only the fiber image accepts it alone.
 */
static inline int uf_fields_ok(const struct uf_fields *f)
{
	for (int i = 0; i < F_COUNT; i++)
		if (!uf_field_ok(i, f->v[i]))
			return 0;
#ifdef UF_LONE_VLAN
	if (!f->v[F_USER][0] && !f->v[F_SECRET][0])
		return 1;
#endif
	return !f->v[F_USER][0] == !f->v[F_SECRET][0] && !f->v[F_USER][0] == !f->v[F_VLAN][0];
}

/* Apply "name=value" lines. Unknown or repeated names and any malformed
 * value reject the whole text. An empty value clears the field.
 */
static inline int uf_parse(const char *text, size_t n, struct uf_fields *f)
{
	struct uf_fields next = *f;
	unsigned int seen = 0;
	const char *end = text + n;

	while (text < end) {
		const char *stop = memchr(text, '\n', end - text);
		const char *mark = stop ? memchr(text, '=', stop - text) : NULL;
		size_t size;
		int i;

		if (!mark)
			return -EINVAL;
		for (i = 0; i < F_COUNT; i++)
			if (strlen(uf_names[i]) == (size_t)(mark - text) && !memcmp(uf_names[i], text, mark - text))
				break;
		size = stop - mark - 1;
		if (i == F_COUNT || seen & 1U << i || size >= UF_WIDTH || memchr(mark + 1, 0, size))
			return -EINVAL;
		seen |= 1U << i;
		memset(next.v[i], 0, sizeof(next.v[i]));
		memcpy(next.v[i], mark + 1, size);
		text = stop + 1;
	}
	if (!seen || !uf_fields_ok(&next))
		return -EINVAL;
	*f = next;
	return 0;
}

#ifdef UF_FILES
/* The longest fields together: six files, 16 devices, 16 rules, 64 known devices and the rest. */
_Static_assert(6 * UF_WIDTH + UF_DEVICES * 196 + UF_FORWARDS * 192 + UF_KNOWN * 13 + 9 * 176 + 1024 < UF_TEXT, "Record too small");
#endif

static inline unsigned int uf_encode(const struct uf_fields *f, uint32_t generation, unsigned char *out)
{
	unsigned int n = UF_HEAD;

	memcpy(out, UF_MAGIC, 8);
	uf_put32(out + 8, generation);
	for (int i = 0; i < F_COUNT; i++)
		if (f->v[i][0])
			n += sprintf((char *)out + n, "%s=%s\n", uf_names[i], f->v[i]);
	uf_put32(out + 12, n - UF_HEAD);
	uf_put32(out + n, uf_crc(out, n));
	return n + 4;
}

static inline void uf_decode(unsigned char *raw, unsigned int index, struct uf_slot *s)
{
	uint32_t n = uf_get32(raw + 12);

	s->state = memcmp(raw, UF_MAGIC, 8) ? SLOT_FOREIGN : SLOT_TORN;
	/* The checksum covers the magic. If it matches with the right one, only
	 * the magic was damaged, and the record is still complete.
	 */
	memcpy(raw, UF_MAGIC, 8);
	s->generation = uf_get32(raw + 8);
	if (n > UF_TEXT || uf_get32(raw + UF_HEAD + n) != uf_crc(raw, UF_HEAD + n) ||
	    !s->generation || ((s->generation - 1) & 1) != index)
		return;
	if (n && uf_parse((const char *)raw + UF_HEAD, n, &s->fields))
		return;
	s->mended = s->state == SLOT_FOREIGN;
	s->state = SLOT_VALID;
}

/* Blank also covers a first write that stopped inside the magic itself:
 * programming only clears bits, on the way from 0xff to each byte.
 */
static inline int uf_empty_state(const struct uf_flash *f, unsigned int slot)
{
	unsigned char part[1024];
	int state = SLOT_BLANK;

	for (unsigned int at = 0; at < UF_BLOCK; at += sizeof(part)) {
		int err = f->read(f->ctx, slot, at, part, sizeof(part));

		if (err)
			return err;
		for (unsigned int i = 0; i < sizeof(part); i++) {
			if (part[i] == 0xff)
				continue;
			if (at + i >= 8 || (part[i] & UF_MAGIC[i]) != UF_MAGIC[i])
				return SLOT_FOREIGN;
			state = SLOT_TORN;
		}
	}
	return state;
}

/* Bank 1 starts above 16 MiB. A bus that lost the fourth address byte
 * would show the boot loader here instead of this image's own header.
 */
static inline int uf_address_ok(const struct uf_flash *f)
{
	static const unsigned char magic[] = { 0x27, 0x05, 0x19, 0x56 };
	unsigned char head[64];
	uint32_t crc;

	if (f->marked && f->marked(f->ctx))
		return 1;
	if (f->header(f->ctx, head, sizeof(head)))
		return 0;
	crc = uf_get32(head + 4);
	memset(head + 4, 0, 4);
	return !memcmp(head, magic, 4) && uf_crc(head, sizeof(head)) == crc &&
	       !strncmp((const char *)head + 32, UF_IMAGE_NAME, 32);
}

static inline int uf_load(const struct uf_flash *f, struct uf_store *s)
{
	unsigned char raw[UF_RECORD];

	memset(s, 0, sizeof(*s));
	s->current = -1;
	if (!uf_address_ok(f))
		return -ENODEV;
	for (unsigned int i = 0; i < 2; i++) {
		int err = f->read(f->ctx, i, 0, raw, sizeof(raw));

		if (err)
			return err;
		uf_decode(raw, i, &s->slot[i]);
		if (s->slot[i].state == SLOT_FOREIGN) {
			int state = uf_empty_state(f, i);

			if (state < 0)
				return state;
			s->slot[i].state = state;
		}
		if (s->slot[i].state == SLOT_VALID &&
		    (s->current < 0 || s->slot[i].generation > s->slot[s->current].generation))
			s->current = i;
		s->damaged |= s->slot[i].state == SLOT_TORN || s->slot[i].state == SLOT_FOREIGN || s->slot[i].mended;
	}
	memset(raw, 0, sizeof(raw));
	return 0;
}

static inline int uf_save(const struct uf_flash *f, struct uf_store *s, const struct uf_fields *fields)
{
	unsigned char raw[UF_RECORD], back[UF_RECORD];
	unsigned int slot, n;
	uint32_t generation;
	int err;

	if (!uf_fields_ok(fields))
		return -EINVAL;
	if (s->current >= 0) {
		slot = !s->current;
		generation = s->slot[s->current].generation + 1;
		if (!generation)
			return -EOVERFLOW;
	} else {
		int a = s->slot[0].state, b = s->slot[1].state;

		if ((a == SLOT_FOREIGN && b != SLOT_TORN) || (b == SLOT_FOREIGN && a != SLOT_TORN))
			return -EEXIST;
		/* Prefer a block that needs no erase. */
		slot = a != SLOT_BLANK && (b == SLOT_BLANK || b == SLOT_FOREIGN);
		generation = slot + 1;
	}
	/* Prove the addressing again right before the only erase. */
	if (!uf_address_ok(f))
		return -ENODEV;
	n = uf_encode(fields, generation, raw);
	err = s->slot[slot].state == SLOT_BLANK ? 0 : f->erase(f->ctx, slot);
	if (!err)
		err = uf_empty_state(f, slot) == SLOT_BLANK ? 0 : -EIO;
	if (!err)
		err = f->program(f->ctx, slot, 0, raw, 8);
	if (!err)
		err = f->program(f->ctx, slot, 8, raw + 8, n - 8);
	if (!err)
		err = f->read(f->ctx, slot, 0, back, n);
	if (!err && memcmp(raw, back, n))
		err = -EIO;
	memset(raw, 0, sizeof(raw));
	memset(back, 0, sizeof(back));
	if (err)
		return err;
	err = uf_load(f, s);
	if (err)
		return err;
	return s->current == (int)slot && s->slot[slot].generation == generation &&
	       !memcmp(&s->slot[slot].fields, fields, sizeof(*fields)) ? 0 : -EIO;
}

/* A cleared value also leaves the older copy, if it says who the owner is or
 * opens something. Lists and choices stay there for uf_undo(), until the next
 * save or until everything is erased.
 */
static inline int uf_private(int field)
{
#ifdef UF_FILES
	return field <= F_PANEL;
#else
	return field < F_COUNT;
#endif
}

/* Save, then remove the older copy if it holds a value that must go. */
static inline int uf_replace(const struct uf_flash *f, struct uf_store *s, const struct uf_fields *fields)
{
	int err = uf_save(f, s, fields), old = !s->current, stale = 0, none = 1;

	if (err)
		return err;
	for (int i = 0; i < F_COUNT; i++)
		none &= !fields->v[i][0];
	for (int i = 0; i < F_COUNT; i++)
		stale |= (none || uf_private(i)) && !fields->v[i][0] && s->slot[old].fields.v[i][0];
	stale |= s->slot[old].state == SLOT_TORN || s->slot[old].state == SLOT_FOREIGN || s->slot[old].mended;
	if (!stale)
		return 0;
	if (!uf_address_ok(f))
		return -ENODEV;
	err = f->erase(f->ctx, old);
	if (!err)
		err = uf_empty_state(f, old) == SLOT_BLANK ? 0 : -EIO;
	return err ? err : uf_load(f, s);
}

#ifdef UF_FILES
/* The settings from before the last save, or NULL. */
static inline const struct uf_fields *uf_before(const struct uf_store *s)
{
	const struct uf_slot *old = s->current >= 0 ? &s->slot[!s->current] : NULL;

	return old && old->state == SLOT_VALID && old->generation + 1 == s->slot[s->current].generation ?
	       &old->fields : NULL;
}

/* Go back to them, as one more save. It takes the place of the older record, so
 * a cut or a bad cell leaves the current settings, and a second undo returns
 * to them, whatever they hold. So nothing is erased here: only uf_replace()
 * does that, for a value that the owner cleared. "seen" is the generation that
 * the owner looked at.
 */
static inline int uf_undo(const struct uf_flash *f, struct uf_store *s, uint32_t seen, const char *saved)
{
	const struct uf_fields *before = uf_before(s);
	struct uf_fields next;

	if (!before || s->slot[s->current].generation != seen || !uf_field_ok(F_SAVED, saved))
		return -ESTALE;
	next = *before;			/* uf_save() loads the store again */
	memset(next.v[F_SAVED], 0, sizeof(next.v[F_SAVED]));
	strcpy(next.v[F_SAVED], saved);
	return uf_save(f, s, &next);
}
#endif
#endif
