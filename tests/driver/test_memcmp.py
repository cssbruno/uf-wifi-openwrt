# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/memcmp.patch on this computer and as a MIPS program."""
import os, subprocess, tarfile, tempfile, unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))


class Memcmp(unittest.TestCase):
    def test_order(self):
        if not SOURCE.is_file():
            self.skipTest('No kernel source here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            # tar stops as soon as it has the file.
            subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=2', '--occurrence=1',
                            'linux-6.18.68/lib/string.c'], check=True)
            subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'string.c', ROOT/'openwrt/gpon/memcmp.patch'],
                           cwd=stage, check=True)
            text = (stage/'string.c').read_text()
            start = text.index('__visible int memcmp(')
            body = text[start:text.index('\n}\n', start)+3]
            self.assertIn('IS_ALIGNED', body)
            (stage/'memcmp.inc').write_text(body)
            flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fno-builtin', '-fno-strict-aliasing',
                     '-I', stage, Path(__file__).with_suffix('.c')]
            subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-o', stage/'host'], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())
            if not (CROSS.exists() and QEMU.exists()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
