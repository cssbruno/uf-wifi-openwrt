# SPDX-License-Identifier: GPL-2.0-only
"""Compare the kernel's cache instructions with and without openwrt/gpon/cache-lines.patch."""
import os, re, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))
FILES = ['arch/mips/include/asm/r4kcache.h', 'arch/mips/mm/c-r4k.c', 'arch/mips/mm/sc-mips.c']


def block(text, start):
    pos = text.index(start)
    return text[pos:text.index('\n}\n', pos)+3]


def code(stage, patched):
    header, cache, second = ((stage/file).read_text() for file in FILES)
    loops = ''
    if not patched:
        # The patched file still has these, and both versions use them.
        begin = header.index('#define __BUILD_BLAST_CACHE_RANGE(')
        loops = header[begin:header.index('\n\n', header.index('__BUILD_BLAST_CACHE_RANGE(inv_s'))]+'\n'
        loops = '\n'.join(line for line in loops.splitlines() if 'protected_' not in line and 'icache' not in line)+'\n'
    else:
        loops = block(header, 'static __always_inline void blast_lines32(')
    return loops + ''.join(block(text, start) for text, start in (
        (second, 'static void mips_sc_wback_inv('), (second, 'static void mips_sc_inv('),
        (cache, 'static void r4k_dma_cache_wback_inv('), (cache, 'static void r4k_dma_cache_inv(')))


class CacheLines(unittest.TestCase):
    def test_same_instructions(self):
        if not SOURCE.is_file():
            self.skipTest('No kernel source here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=1', '--occurrence=1',
                            *[f'linux-6.18.68/{file}' for file in FILES]], check=True)
            (stage/'old.inc').write_text(code(stage, False))
            subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-i', ROOT/'openwrt/gpon/cache-lines.patch'],
                           cwd=stage, check=True)
            (stage/'new.inc').write_text(code(stage, True))
            self.assertEqual(sum((stage/file).read_text().count('blast_lines32(') for file in FILES), 5)
            flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-I', stage, Path(__file__).with_suffix('.c')]
            subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-o', stage/'host'], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True, timeout=300).stdout.strip())
            if not (CROSS.exists() and QEMU.exists()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True, timeout=300).stdout.strip())

    def test_images(self):
        """The recorded images keep the original files."""
        build = (ROOT/'openwrt/build.sh').read_text()
        names = re.search(r'^fast=\((.*?)\)$', build, re.M | re.S)[1]
        self.assertIn(' arch/mips/include/asm/r4kcache.h arch/mips/mm/{c-r4k,sc-mips}.c ', names)
        self.assertEqual(build.count('cache-lines'), 1)


if __name__ == '__main__':
    unittest.main()
