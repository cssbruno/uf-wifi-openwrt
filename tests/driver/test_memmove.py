# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/memmove.patch by running the kernel's assembly as a MIPS program."""
import os, subprocess, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))

# The kernel's macros for 32 bits. Areas that do not overlap leave for memcpy.
SHIM = '''#define zero $0
#define v0 $2
#define a0 $4
#define a1 $5
#define a2 $6
#define t0 $8
#define t1 $9
#define t2 $10
#define ra $31
#define LEAF(name) .globl name; .type name, @function; .ent name; name:
#define END(name) .end name; .size name, .-name
#define EXPORT_SYMBOL(name)
#define R10KCBARRIER(where)
#define ADD addu
#define SUB subu
#define memmove patched_memmove
	.text
	.set	noreorder
	.set	noat
	.align	5
.L__memcpy:
	j	memcpy
	 nop
'''


class Memmove(unittest.TestCase):
    def test_overlap(self):
        if not SOURCE.is_file():
            self.skipTest('No kernel source here')
        if not (CROSS.exists() and QEMU.exists()):
            self.skipTest('No MIPS compiler or QEMU here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            # tar stops as soon as it has the file.
            subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=4', '--occurrence=1',
                            'linux-6.18.68/arch/mips/lib/memcpy.S'], check=True)
            subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'memcpy.S', ROOT/'openwrt/gpon/memmove.patch'],
                           cwd=stage, check=True)
            text = (stage/'memcpy.S').read_text()
            end = '\tEND(__rmemcpy)\n'
            body = text[text.index('LEAF(memmove)'):text.index(end)+len(end)]
            self.assertIn('Two MAC addresses', body)
            (stage/'memmove.S').write_text(SHIM + body)
            subprocess.run([CROSS, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fno-builtin', '-static',
                            '-o', stage/'mips', Path(__file__).with_suffix('.c'), stage/'memmove.S'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
