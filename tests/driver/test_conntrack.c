/* SPDX-License-Identifier: GPL-2.0-only */
/* The two hashes of connection tracking after conntrack.patch, with the
 * kernel's own hash code. Only the structures around them are copied here. */
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "types.h"
#include "siphash.c"

struct nf_conntrack_man {
	union { __be32 all[4], ip; } u3;
	union { __be16 all; } u;
	u16 l3num;
};

struct nf_conntrack_tuple {
	struct nf_conntrack_man src;
	struct {
		union { __be32 all[4], ip; } u3;
		union { __be16 all; } u;
		u8 protonum;
		struct { } __nfct_hash_offsetend;
		u8 dir;
	} dst;
};

struct nf_conntrack_zone { u16 id; u8 flags, dir; };
struct net { u32 mix; };

#define NF_CT_DEFAULT_ZONE_DIR 3
#define net_hash_mix(net) ((net)->mix)
#define offsetofend(type, member) (offsetof(type, member) + sizeof(((type *)0)->member))
#define reciprocal_scale(value, size) ((u32)(((u64)(value) * (size)) >> 32))
#define get_random_once(key, size) ((void)(size))

/* A table of a realistic size. The spread is what counts. */
static unsigned int nf_nat_htable_size = 14000;

#include "hash.inc"

/* From lib/tests/siphash_kunit.c: bytes 0, 1, 2... of each length. */
static const u32 vectors[] = {
#include "vectors.inc"
};

#define CHECK(x) do { if (!(x)) { printf("Failed at line %d: %s\n", __LINE__, #x); return 1; } } while (0)

static struct nf_conntrack_tuple tuple(u32 client, u16 port, u32 server, u16 service, u8 protocol)
{
	struct nf_conntrack_tuple t;

	memset(&t, 0, sizeof(t));
	t.src.u3.ip = client;
	t.src.u.all = port;
	t.src.l3num = 2;
	t.dst.u3.ip = server;
	t.dst.u.all = service;
	t.dst.protonum = protocol;
	return t;
}

int main(void)
{
	static u8 bytes[64] __attribute__((aligned(8)));
	static u16 buckets[2][14000];
	const struct nf_conntrack_zone zone = { .dir = NF_CT_DEFAULT_ZONE_DIR };
	const struct net net = { 0x9e3779b9 };
	const size_t covered = offsetof(struct nf_conntrack_tuple, dst.dir);
	struct nf_conntrack_tuple a = tuple(0xc0a83a64, 40000, 0xcb007107, 443, 6), b;
	unsigned int most[2] = { 0, 0 };
	u32 hash, by_src;

	if (sizeof(long) == 4) {
		const hsiphash_key_t key = { { 0x03020100, 0x07060504 } };

		for (unsigned int i = 0; i < sizeof(bytes); i++)
			bytes[i] = i;
		for (unsigned int i = 0; i < sizeof(vectors) / sizeof(*vectors); i++)
			CHECK(__hsiphash_aligned(bytes, i, &key) == vectors[i]);
	}

	nf_conntrack_hash_rnd = (hsiphash_key_t){ { 0x31415926, 0x53589793 } };
	nf_nat_hash_rnd = (hsiphash_key_t){ { 0x27182818, 0x28459045 } };
	hash = hash_conntrack_raw(&a, 0, &net);
	by_src = hash_by_src(&net, &zone, &a);
	CHECK(by_src < nf_nat_htable_size);

	/* Everything that tells two connections apart counts. The direction,
	 * which comes after it, does not. */
	b = a;
	b.dst.dir = 1;
	CHECK(hash_conntrack_raw(&b, 0, &net) == hash);
	for (size_t bit = 0; bit < covered * 8; bit++) {
		b = a;
		((u8 *)&b)[bit / 8] ^= 1 << bit % 8;
		CHECK(hash_conntrack_raw(&b, 0, &net) != hash);
	}
	CHECK(hash_conntrack_raw(&a, 1, &net) != hash);
	CHECK(hash_conntrack_raw(&a, 0, &(struct net){ net.mix + 1 }) != hash);
	/* Neither hash can be foretold without its key. */
	nf_conntrack_hash_rnd.key[0] ^= 1;
	CHECK(hash_conntrack_raw(&a, 0, &net) != hash);
	nf_conntrack_hash_rnd.key[0] ^= 1;
	nf_conntrack_hash_rnd.key[1] ^= 1;
	CHECK(hash_conntrack_raw(&a, 0, &net) != hash);
	nf_conntrack_hash_rnd.key[1] ^= 1;

	/* The second hash groups the connections of one source port. */
	b = tuple(0xc0a83a64, 40000, 0x08080808, 53, 6);
	CHECK(hash_by_src(&net, &zone, &b) == by_src);

	/* 14,000 connections as a home makes them: few clients, ports in
	 * sequence, few servers. A random choice of 14,000 buckets for each
	 * leaves about 7 or 8 in the fullest one. */
	for (unsigned int i = 0; i < 14000; i++) {
		b = tuple(0xc0a83a64 + i % 7, 32768 + i / 7, 0xcb007107 + i % 3, i % 2 ? 443 : 53, i % 2 ? 6 : 17);
		hash = reciprocal_scale(hash_conntrack_raw(&b, 0, &net), 14000);
		by_src = hash_by_src(&net, &zone, &b);
		if (++buckets[0][hash] > most[0])
			most[0] = buckets[0][hash];
		if (++buckets[1][by_src] > most[1])
			most[1] = buckets[1][by_src];
	}
	CHECK(most[0] <= 11 && most[1] <= 11);
	printf("OK: %u-bit hash, at most %u and %u of 14,000 connections in one bucket\n",
	       (unsigned int)sizeof(long) * 8, most[0], most[1]);
	return 0;
}
