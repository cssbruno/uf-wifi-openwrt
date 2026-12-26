// SPDX-License-Identifier: GPL-2.0-only
/* Store checks on a simulated NOR flash: erase sets bits, programming only
 * clears them, and the power can fail inside any operation.
 */
#include <stdlib.h>
#include "settings.h"

#define CHECK(ok) do { if (!(ok)) { printf("line %d, step %d\n", __LINE__, board.budget); exit(1); } } while (0)

static struct {
	unsigned char data[2][UF_BLOCK], header[64];
	int budget;			/* Operations until the power cut, or -1 */
	int partial;			/* How much of the cut operation happened */
	int erases, programs, flip;
} board;

static int power(void)
{
	if (board.budget < 0)
		return 1;
	return board.budget-- > 0;
}

static int header(void *ctx, unsigned char *out, unsigned int n)
{
	(void)ctx;
	memcpy(out, board.header, n);
	return 0;
}

static int rd(void *ctx, unsigned int slot, unsigned int at, unsigned char *out, unsigned int n)
{
	(void)ctx;
	CHECK(slot < 2 && at + n <= UF_BLOCK);
	memcpy(out, board.data[slot] + at, n);
	return 0;
}

static int er(void *ctx, unsigned int slot)
{
	(void)ctx;
	CHECK(slot < 2);
	board.erases++;
	if (power()) {
		memset(board.data[slot], 0xff, UF_BLOCK);
		return 0;
	}
	board.budget = 0;
	switch (board.partial) {
	case 0: break;						/* Cut before the first cell */
	case 1: memset(board.data[slot], 0, UF_BLOCK); break;	/* Pre-programmed */
	case 2: memset(board.data[slot], 0xff, 300); break;	/* Half erased */
	default: memset(board.data[slot] + 6, 0xff, UF_BLOCK - 6);
	}
	return -EIO;
}

static int pr(void *ctx, unsigned int slot, unsigned int at, const unsigned char *in, unsigned int n)
{
	int on = power();
	unsigned int done = on ? n : n * board.partial / 4;

	(void)ctx;
	CHECK(slot < 2 && at + n <= UF_BLOCK);
	board.programs++;
	for (unsigned int i = 0; i < done; i++)
		board.data[slot][at + i] &= in[i];
	if (board.flip && at)
		board.data[slot][at + n / 2] ^= 1;
	return on ? 0 : -EIO;
}

static const struct uf_flash flash = { .header = header, .read = rd, .erase = er, .program = pr };

static void sign(const char *name)
{
	memset(board.header, 0, 64);
	memcpy(board.header, "\x27\x05\x19\x56", 4);
	strncpy((char *)board.header + 32, name, 32);
	uf_put32(board.header + 4, uf_crc(board.header, 64));
}

static void fresh(void)
{
	memset(&board, 0, sizeof(board));
	memset(board.data, 0xff, sizeof(board.data));
	board.budget = -1;
	sign(UF_IMAGE_NAME);
}

static int change(const char *text)
{
	struct uf_store s;
	struct uf_fields next = { 0 };
	int err = uf_load(&flash, &s);

	if (err)
		return err;
	if (s.current >= 0)
		next = s.slot[s.current].fields;
	err = uf_parse(text, strlen(text), &next);
	return err ? err : uf_replace(&flash, &s, &next);
}

static struct uf_store now(void)
{
	struct uf_store s;

	CHECK(!uf_load(&flash, &s));
	return s;
}

static int holds(const struct uf_store *s, int field, const char *value)
{
	return s->current >= 0 && !strcmp(s->slot[s->current].fields.v[field], value);
}

static int found(const char *text)
{
	return memmem(board.data, sizeof(board.data), text, strlen(text)) != NULL;
}

/* A second cut may follow the first at any point, and the third save works. */
static void again(unsigned int *cases)
{
	static typeof(board) first;

	first = board;
	for (int partial = 0; partial < 4; partial++) {
		for (int step = 0, err = 1; err; step++) {
			struct uf_store s, before;

			board = first;
			before = now();
			board.budget = step;
			board.partial = partial;
			err = change("serial=LAST00000003\n");
			board.budget = -1;
			s = now();
			CHECK(before.current < 0 || s.current >= 0);
			CHECK(!change("serial=LAST00000004\n"));
			s = now();
			CHECK(holds(&s, F_SERIAL, "LAST00000004") && !s.damaged);
			(*cases)++;
		}
	}
}

#define DIGEST "0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ./0123456789abcdefghijkl"
#define HASH "$6$saltsaltsaltsalt$" DIGEST

#define DEVICE(n) "02000000000" n ":::1:,"
#define TIMES(n) "02000000000" n ":::0:7f22000630,"

static const char *const good[] = {
	"serial=TEST00ABCDEF\n", "mac=02:00:00:00:00:01\n", "slid=ABCDE12345\n", "slid=00112233445566778899\n",
	"user=customer@test\nsecret=a\"b\\c=#1'$x\nvlan=600\n", "user=u\nsecret=s\nvlan=untagged\n",
	"serial=\n", "serial=TEST00ABCDEF\nmac=02:00:00:00:00:01\nslid=ABCDE12345\nuser=u\nsecret=s\nvlan=4083\n",
#ifdef UF_LONE_VLAN
	"vlan=600\n", "slid=ABCDE12345\nvlan=untagged\nuser=\nsecret=\n",
#endif
#ifdef UF_FILES
	"wireless=Y29uZmlnCg==\nsystem=YWJj\nluci=YWI=\npackages=YWI=\n", "panel=" HASH "\n", "panel=$6$ab$" DIGEST "\n",
	"priority=7\nlabel=c3a7\n", "vlans=auto\n", "vlans=auto,1:0:,2:7:54,3:0:,4:0:,5:0:,6:0:,7:0:,4083:0:\n",
	"devices=02000000000a:50::0:\n", "devices=02000000000a::c3a7:0:,02000000000b:254::1:7f22000630,02000000000c:::0:0100000000\n",
	"devices=" DEVICE("0") DEVICE("1") DEVICE("2") DEVICE("3") DEVICE("4") DEVICE("5") DEVICE("6") DEVICE("7")
	DEVICE("8") DEVICE("9") DEVICE("a") DEVICE("b") DEVICE("c") DEVICE("d") DEVICE("e") "02000000000f:::1:\n",
	"forwards=t:80:80:2:8080:\n", "forwards=t:80:80:2:80:5765,u:80:80:3:80:\n", "forwards=b:5000:5010:254:5000:\n",
	"forwards=u:66:66:2:66:,t:67:68:2:67:,u:69:65535:2:69:\n",
	"dns=1.1.1.1\n", "dns=9.9.9.9,149.112.112.112\n", "dns=192.168.57.1,223.255.255.255\n",
	"devices=02000000000a:::0::p\n", "devices=02000000000a:50:c3a7:1:7f22000630:o,02000000000b:::0::t,02000000000c:::1:\n",
	"restart=010000\n", "restart=7f2359\n", "guide=off\n", "saved=1797619815\n",
#endif
};
static const char *const bad[] = {
	"", "serial", "serial=TEST00ABCDEF", "serial=TEST00abcdef\n", "serial=TE-T00ABCDEF\n", "serial=TEST00ABCDE\n",
	"other=1\n", "serial=\nserial=\n", "mac=01:00:00:00:00:01\n", "mac=00:00:00:00:00:00\n",
	"mac=02-00-00-00-00-01\n", "mac=02:00:00:00:00:0A\n", "slid=ABCDE1234\n", "slid=0011223344556677889g\n",
	"slid=ABCDE 1234\n", "user=u\n", "secret=s\n", "user=u\nsecret=s\n", "user=u v\nsecret=s\nvlan=1\n",
	"user=u\nsecret=s\nvlan=0\n", "user=u\nsecret=s\nvlan=4084\n", "user=u\nsecret=s\nvlan=010\n",
	"user=u\nsecret=s\nvlan=1\n\n", "user=u\nsecret=caf\xc3\xa9\nvlan=1\n",
	"user=u\nvlan=1\nsecret=0123456789012345678901234567890123456789012345678901234567890123\n",
#ifndef UF_LONE_VLAN
	"vlan=600\n",
#endif
#ifdef UF_FILES
	"wireless=Y29uZmlnCg=\n", "wireless=YWJ=c===\n", "system=====\n", "luci=YW J\n", "luci=YWJ-\n", "packages=YWI\n",
	"priority=0\n", "priority=8\n", "priority=05\n", "priority=x\n", "label=4\n", "label=4G\n", "label=4A\n",
	"vlans=auto,\n", "vlans=other\n", "vlans=100:4:\n", "vlans=auto,0:1:\n", "vlans=auto,0100:1:\n",
	"vlans=auto,4084:1:\n", "vlans=auto,10000:1:\n", "vlans=auto,100:8:\n", "vlans=auto,100:44:\n",
	"vlans=auto,100:4\n", "vlans=auto,100:4:4\n", "vlans=auto,100:4:4A\n", "vlans=auto,100:4:54,100:1:\n",
	"vlans=auto,:4:\n", "vlans=auto,1:0:,2:0:,3:0:,4:0:,5:0:,6:0:,7:0:,8:0:,9:0:\n", "vlans=autox\n",
	"panel=password\n", "panel=$1$ab$" DIGEST "\n", "panel=$6$a:b$" DIGEST "\n", "panel=$6$" DIGEST "\n",
	"panel=$6$ab$" DIGEST "x\n", "panel=$6$saltsaltsaltsaltx$" DIGEST "\n",
	"devices=02000000000a:::0::\n", "devices=02000000000a:::0::x\n", "devices=02000000000a:::0::pp\n", "devices=02000000000a:::0:p\n",
	"devices=02000000000a:::0:::p\n", "devices=02000000000a:::0::p:\n", "devices=02000000000a:::0:7f2200063:p\n",
	"restart=000400\n", "restart=800400\n", "restart=7f2400\n", "restart=7f0460\n", "restart=7F0400\n", "restart=7f040\n",
	"restart=7f04000\n", "restart=0400\n", "guide=on\n", "guide=1\n", "saved=179761981\n", "saved=17976198150\n",
	"saved=0797619815\n", "saved=179761981x\n",
	"devices=,\n", "devices=02000000000a:50::0\n", "devices=02000000000a:50::0:,\n", "devices=02000000000a:::0:\n",
	"devices=02000000000a:1::0:\n", "devices=02000000000a:0::0:\n", "devices=02000000000a:255::0:\n",
	"devices=02000000000a:050::0:\n", "devices=02000000000A:50::0:\n", "devices=01000000000a:50::0:\n",
	"devices=000000000000:50::0:\n", "devices=02:00:00:00:00:0a:50::0:\n", "devices=02000000000a:50:4:0:\n",
	"devices=02000000000a:50::2:\n", "devices=02000000000a:50::0:0022000630\n", "devices=02000000000a:50::0:8022000630\n",
	"devices=02000000000a:50::0:7f24000630\n", "devices=02000000000a:50::0:7f22600630\n", "devices=02000000000a:50::0:7f2200063\n",
	"devices=02000000000a:50::0:,02000000000a:51::0:\n", "devices=02000000000a:50::0:,02000000000b:50::0:\n",
	"devices=" DEVICE("0") DEVICE("1") DEVICE("2") DEVICE("3") DEVICE("4") DEVICE("5") DEVICE("6") DEVICE("7")
	DEVICE("8") DEVICE("9") DEVICE("a") DEVICE("b") DEVICE("c") DEVICE("d") DEVICE("e") DEVICE("f") "020000000010:::1:\n",
	"devices=" TIMES("0") TIMES("1") TIMES("2") TIMES("3") TIMES("4") TIMES("5") TIMES("6") TIMES("7") "020000000008:::0:7f22000630\n",
	"forwards=t:80:80:1:80:\n", "forwards=t:80:80:255:80:\n", "forwards=t:80:80:0:80:\n", "forwards=x:80:80:2:80:\n",
	"forwards=t:0:0:2:80:\n", "forwards=t:80:80:2:0:\n", "forwards=t:80:80:2:65536:\n", "forwards=t:81:80:2:81:\n",
	"forwards=t:80:81:2:8080:\n", "forwards=t:080:80:2:80:\n", "forwards=t:80:80:2:80\n", "forwards=t:80:80:2:80:4\n",
	"forwards=u:68:68:2:68:\n", "forwards=b:67:67:2:67:\n", "forwards=u:60:70:2:60:\n", "forwards=t:80:80:2:80:,\n",
	"forwards=t:80:80:2:80:,b:70:90:3:70:\n", "forwards=t:80:80:192.168.1.2:80:\n",
	"dns=1.1.1\n", "dns=1.1.1.1,\n", "dns=1.1.1.1,1.1.1.1\n", "dns=1.1.1.1,1.0.0.1,8.8.8.8\n", "dns=192.168.58.1\n",
	"dns=127.0.0.1\n", "dns=0.0.0.0\n", "dns=224.0.0.1\n", "dns=255.255.255.255\n", "dns=169.254.1.1\n", "dns=1.1.1.01\n",
	"dns=1.1.1.256\n", "dns=1.1.1.1 \n", "dns=1.1.1.1,192.168.58.9\n",
	"slid=ABCDE12345ABCDE12345ABCDE12345ABCDE12345ABCDE12345ABCDE12345ABCDE12345\n",
#else
	"wireless=YWJj\n", "panel=" HASH "\n",
	"priority=7\nlabel=c3a7\n", "vlans=auto\n", "vlans=auto,1:0:,2:7:54,3:0:,4:0:,5:0:,6:0:,7:0:,4083:0:\n",
	"devices=02000000000a:50::0:\n", "forwards=t:80:80:2:8080:\n", "dns=1.1.1.1\n",
#endif
};

int main(void)
{
	struct uf_store s;
	unsigned int cases = 0;

	for (unsigned int i = 0; i < sizeof(good) / sizeof(*good); i++) {
		fresh();
		CHECK(!change(good[i]));
		s = now();
		CHECK(s.current == 0 && s.slot[0].generation == 1 && !s.damaged);
	}
	for (unsigned int i = 0; i < sizeof(bad) / sizeof(*bad); i++) {
		fresh();
		if (change(bad[i]) != -EINVAL || board.erases || board.programs) {
			printf("accepted: %s\n", bad[i]);
			return 1;
		}
	}

	/* Fields are merged, the slots alternate and the numbers survive. */
	fresh();
	s = now();
	CHECK(s.current < 0 && !s.damaged);
	CHECK(!change(good[0]) && !change(good[1]) && !change(good[4]));
	s = now();
	CHECK(s.current == 0 && s.slot[0].generation == 3 && s.slot[1].generation == 2);
	CHECK(holds(&s, F_SERIAL, "TEST00ABCDEF") && holds(&s, F_MAC, "02:00:00:00:00:01") &&
	      holds(&s, F_SECRET, "a\"b\\c=#1'$x") && holds(&s, F_VLAN, "600"));
	/* A cleared value disappears from both blocks. */
	CHECK(found("customer@test"));
	CHECK(!change("user=\nsecret=\nvlan=\n"));
	s = now();
	CHECK(!found("customer@test") && !found("a\"b\\c") && holds(&s, F_SERIAL, "TEST00ABCDEF") && !s.damaged);

#ifdef UF_FILES
	/* The longest set of fields fits, and one letter more is refused. */
	static char text[UF_TEXT + 64], file[UF_WIDTH + 4];

	memset(file, 'A', UF_WIDTH - 4);
	fresh();
	CHECK(!change(good[7]) && !change("panel=" HASH "\n"));
	snprintf(text, sizeof(text), "wireless=%s\nsystem=%s\nluci=%s\npackages=%s\n", file, file, file, file);
	CHECK(!change(text));
	s = now();
	CHECK(holds(&s, F_WIRELESS, file) && holds(&s, F_LUCI, file) && holds(&s, F_PACKAGES, file) && holds(&s, F_PANEL, HASH) &&
	      holds(&s, F_SERIAL, "TEST00ABCDEF") && !s.damaged);
	memset(file, 'A', UF_WIDTH);
	snprintf(text, sizeof(text), "wireless=%s\n", file);
	CHECK(change(text) == -EINVAL);
	CHECK(!change("wireless=\nsystem=\nluci=\npackages=\npanel=\n"));
	s = now();
	CHECK(!found("AAAAAAAA") && !found("saltsalt") && holds(&s, F_SERIAL, "TEST00ABCDEF"));
#endif

#ifdef UF_FILES
	/* One step back and forth. A list that was cleared can come back, and
	 * what says who the owner is cannot. */
	fresh();
	s = now();
	CHECK(!uf_before(&s) && uf_undo(&flash, &s, 0, "") == -ESTALE);
	CHECK(!change("serial=TEST00ABCDEF\ndns=1.1.1.1\nsaved=1797619815\n"));
	s = now();
	CHECK(!uf_before(&s) && uf_undo(&flash, &s, 1, "") == -ESTALE && board.programs == 2);
	CHECK(!change("dns=\nguide=off\nsaved=1797619999\n"));
	s = now();
	CHECK(uf_before(&s) && found("dns=1.1.1.1"));
	CHECK(uf_undo(&flash, &s, 1, "") == -ESTALE && uf_undo(&flash, &s, 3, "") == -ESTALE);
	CHECK(uf_undo(&flash, &s, 2, "today") == -ESTALE && now().slot[1].generation == 2);
	CHECK(!uf_undo(&flash, &s, 2, "1797620000"));
	s = now();
	CHECK(s.slot[s.current].generation == 3 && holds(&s, F_DNS, "1.1.1.1") && holds(&s, F_GUIDE, "") &&
	      holds(&s, F_SAVED, "1797620000"));
	CHECK(!uf_undo(&flash, &s, 3, ""));
	s = now();
	CHECK(holds(&s, F_DNS, "") && holds(&s, F_GUIDE, "off") && holds(&s, F_SAVED, "") && holds(&s, F_SERIAL, "TEST00ABCDEF"));
	/* Also a login that the last save brought, or its old value. */
	CHECK(!change("user=first\nsecret=lab-one\nvlan=600\n"));
	s = now();
	CHECK(!uf_undo(&flash, &s, s.slot[s.current].generation, ""));
	s = now();
	CHECK(uf_before(&s) && holds(&s, F_SECRET, "") && found("lab-one"));
	CHECK(!uf_undo(&flash, &s, s.slot[s.current].generation, ""));
	s = now();
	CHECK(holds(&s, F_USER, "first") && holds(&s, F_SECRET, "lab-one") && holds(&s, F_SERIAL, "TEST00ABCDEF"));
	/* Undone, and then erased by the owner: it is in neither block. */
	CHECK(!uf_undo(&flash, &s, s.slot[s.current].generation, "") && found("lab-one"));
	CHECK(!change("user=\nsecret=\n"));
	s = now();
	CHECK(!found("lab-one") && holds(&s, F_SERIAL, "TEST00ABCDEF") && holds(&s, F_GUIDE, "off"));
	CHECK(!change("user=first\nsecret=lab-one\nvlan=600\n"));
	s = now();
	CHECK(!uf_undo(&flash, &s, s.slot[s.current].generation, "") && !change("dns=9.9.9.9\n") && !found("lab-one"));
	CHECK(!change("dns=\n"));
	CHECK(!change("panel=" HASH "\n") && !change("serial=\npanel=\n"));
	s = now();
	CHECK(!uf_before(&s) && !found("TEST00ABCDEF") && !found("saltsalt") && holds(&s, F_GUIDE, "off"));
	/* The older one is damaged: nothing to go back to. */
	CHECK(!change("dns=1.1.1.1\n"));
	s = now();
	CHECK(uf_before(&s) != NULL);
	/* Nor when it is not the save right before. */
	s.slot[!s.current].generation--;
	CHECK(!uf_before(&s) && uf_undo(&flash, &s, s.slot[s.current].generation, "") == -ESTALE);
	board.data[!s.current][20] ^= 1;
	s = now();
	CHECK(!uf_before(&s) && holds(&s, F_DNS, "1.1.1.1"));
	/* Erasing everything leaves nothing of it in either block. */
	CHECK(!change("devices=02000000000a:50:c3a7:0:\n") && !change("dns=\ndevices=\nguide=\n"));
	CHECK(!found("02000000000a") && !found("guide=off"));

	/* Power cut inside every operation of an undo. */
	for (int partial = 0; partial < 4; partial++) {
		for (int step = 0, err = 1; err; step++) {
			int undone;

			fresh();
			CHECK(!change(good[7]) && !change("serial=NEXT00000002\ndns=1.1.1.1\nlabel=c3a7\n"));
			s = now();
			board.budget = step;
			board.partial = partial;
			err = uf_undo(&flash, &s, 2, "");
			board.budget = -1;
			s = now();
			undone = holds(&s, F_SERIAL, "TEST00ABCDEF") && holds(&s, F_DNS, "") && holds(&s, F_LABEL, "");
			CHECK(undone || (err && holds(&s, F_SERIAL, "NEXT00000002") && holds(&s, F_DNS, "1.1.1.1")));
			CHECK(holds(&s, F_SECRET, "s"));
			again(&cases);
		}
	}
	/* A cell that does not keep its value: the current settings stay. */
	fresh();
	CHECK(!change(good[0]) && !change("serial=NEXT00000002\n"));
	s = now();
	board.flip = 1;
	CHECK(uf_undo(&flash, &s, 2, "") == -EIO);
	board.flip = 0;
	s = now();
	CHECK(holds(&s, F_SERIAL, "NEXT00000002"));
#endif

	/* Power cut inside every operation of every kind of change. After it,
	 * either the old or the new values load, and the next save works. */
	for (int kind = 0; kind < 3; kind++) {
		for (int history = 0; history < 3; history++) {
			for (int partial = 0; partial < 4; partial++) {
				for (int step = 0;; step++) {
					static const char *const text[] = {
						"serial=NEXT00000002\n", "user=\nsecret=\nvlan=\n", "slid=ZZZZZ99999\n",
					};
					struct uf_fields expected = { 0 };
					int before, err;

					fresh();
					for (int i = 0; i < history; i++)
						CHECK(!change(i ? good[2] : good[7]));
					s = now();
					before = history ? (int)s.slot[s.current].generation : 0;
					if (history)
						expected = s.slot[s.current].fields;
					CHECK(!uf_parse(text[kind], strlen(text[kind]), &expected));
					board.budget = step;
					board.partial = partial;
					err = change(text[kind]);
					board.budget = -1;
					s = now();
					if (s.current >= 0 && (int)s.slot[s.current].generation == before + 1)
						for (int i = 0; i < F_COUNT; i++)
							CHECK(holds(&s, i, expected.v[i]));
					if (!err) {
						CHECK(s.current >= 0 && !s.damaged);
						if (step > 8)
							break;
						continue;
					}
					CHECK(!history || s.current >= 0);
					if (s.current >= 0)
						CHECK((int)s.slot[s.current].generation == before ||
						      (int)s.slot[s.current].generation == before + 1);
					if (history && (int)s.slot[s.current].generation == before)
						CHECK(holds(&s, F_SERIAL, "TEST00ABCDEF") && holds(&s, F_USER, "u"));
					again(&cases);
				}
			}
		}
	}

	/* A cell that does not keep its value is reported and not accepted. */
	fresh();
	CHECK(!change(good[0]));
	board.flip = 1;
	CHECK(change("serial=NEXT00000002\n") == -EIO);
	board.flip = 0;
	s = now();
	CHECK(holds(&s, F_SERIAL, "TEST00ABCDEF"));

	/* Unknown data without a valid record of ours is never erased. */
	for (int i = 0; i < 2; i++) {
		fresh();
		board.data[i][40000] = 0;
		CHECK(change(good[0]) == -EEXIST && !board.erases && !board.programs);
		s = now();
		CHECK(s.current < 0 && s.damaged);
	}

	/* A lost address byte shows the loader. Nothing is read or erased. */
	fresh();
	memset(board.header, 0x3c, 64);
	CHECK(change(good[0]) == -ENODEV && uf_load(&flash, &s) == -ENODEV);
	sign("UF-WIFI RECEIVE FIELD BANK 1");
	CHECK(change(good[0]) == -ENODEV);
	sign(UF_IMAGE_NAME);
	board.header[20] ^= 1;
	CHECK(change(good[0]) == -ENODEV && !board.erases && !board.programs);

	fresh();
	s = now();
	CHECK(uf_encode(&s.slot[0].fields, 0xffffffff, board.data[0]) && now().current == 0);
	CHECK(change(good[0]) == -EOVERFLOW && !board.erases);
	printf("settings store: %u interrupted saves recovered\n", cases);
	return 0;
}
