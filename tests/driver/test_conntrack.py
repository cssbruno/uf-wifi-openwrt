# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/conntrack.patch on this computer and as a MIPS program."""
import os, re, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_memcmp import CROSS, QEMU, ROOT, SOURCE

CORE, NAT = 'net/netfilter/nf_conntrack_core.c', 'net/netfilter/nf_nat_core.c'
FILES = CORE, NAT, 'lib/siphash.c', 'include/linux/siphash.h', 'lib/tests/siphash_kunit.c'
# Only what the hash code itself needs from the kernel's headers.
TYPES = r'''
#include <endian.h>
typedef uint8_t u8; typedef uint16_t u16, __be16; typedef uint32_t u32, __be32, __le32; typedef uint64_t u64, __le64;
#define bool _Bool
#define __force
#define __aligned(n) __attribute__((aligned(n)))
#define __read_mostly
#define EXPORT_SYMBOL(name)
#define fallthrough __attribute__((fallthrough))
#define IS_ENABLED(option) 0
#define IS_ALIGNED(value, size) (((value) & ((size) - 1)) == 0)
#define BITS_PER_LONG __LONG_WIDTH__
#define rol32(word, n) (((word) << (n)) | ((word) >> (32 - (n))))
#define rol64(word, n) (((word) << (n)) | ((word) >> (64 - (n))))
#define le16_to_cpup(p) le16toh(*(const u16 *)(p))
#define le32_to_cpup(p) le32toh(*(const u32 *)(p))
#define le64_to_cpup(p) le64toh(*(const u64 *)(p))
#define le32_to_cpu(v) le32toh(v)
#define le64_to_cpu(v) le64toh(v)
#define GET(type, p) ({ type value; memcpy(&value, p, sizeof(value)); value; })
#define get_unaligned_le16(p) le16toh(GET(u16, p))
#define get_unaligned_le32(p) le32toh(GET(u32, p))
#define get_unaligned_le64(p) le64toh(GET(u64, p))
'''


def function(text, name):
    start = text.rindex('\nstatic ', 0, text.index(f'{name}(const struct'))
    return text[start:text.index('\n}\n', start)+3]


class Conntrack(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not SOURCE.is_file():
            raise unittest.SkipTest('No kernel source here')
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.stage = stage = Path(tmp.name)
        subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=1', '--occurrence=1',
                        *('linux-6.18.68/'+path for path in FILES)], check=True)
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-i', ROOT/'openwrt/gpon/conntrack.patch'],
                       cwd=stage, check=True)
        core, nat = ((stage/path).read_text() for path in (CORE, NAT))
        keys = [re.search(rf'^static .*\b{key}( __read_mostly)?;$', text, re.M)[0] for key, text in
                (('nf_conntrack_hash_rnd', core), ('nf_nat_hash_rnd', nat))]
        hashes = function(core, 'hash_conntrack_raw'), function(nat, 'hash_by_src')
        for body in (*keys, *hashes):
            if re.search(r'\bsiphash', body):
                raise AssertionError('Unexpected hash in patched path')
        (stage/'hash.inc').write_text('\n'.join((*keys, *hashes)))
        # The identifier of a connection can leave the kernel. It keeps the long hash.
        if 'siphash(&ct->tuplehash' not in core:
            raise AssertionError('Connection identifier changed')
        kunit = (stage/FILES[4]).read_text().split('#else')[-1]
        vectors = kunit.split('test_vectors_hsiphash[64] = {')[1].split('}')[0]
        if vectors.count('0x') != 64:
            raise AssertionError('Expected 64 kernel test vectors')
        (stage/'vectors.inc').write_text(vectors)
        (stage/'types.h').write_text(TYPES)
        (stage/'linux').mkdir()
        for header in ('types', 'kernel', 'unaligned'):
            (stage/'linux'/(header+'.h')).write_text('')
        (stage/'linux/siphash.h').write_text((stage/FILES[3]).read_text())
        (stage/'siphash.c').write_text((stage/FILES[2]).read_text())
        cls.flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-fno-strict-aliasing',
                     '-I', stage, Path(__file__).with_suffix('.c')]

    def test_hashes(self):
        stage, flags = self.stage, self.flags
        subprocess.run(['cc', *flags, '-o', stage/'host'], check=True)
        print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())

    @unittest.skipUnless(CROSS.is_file() and QEMU.is_file(), 'No MIPS compiler or QEMU here')
    def test_hashes_mips(self):
        stage, flags = self.stage, self.flags
        subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                       env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
