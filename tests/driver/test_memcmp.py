# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/memcmp.patch on this computer and as a MIPS program."""
import os, subprocess, tarfile, tempfile, unittest
from pathlib import Path
from driver_tools import CROSS, QEMU

ROOT = Path(__file__).resolve().parents[2]
WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'


class Memcmp(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not SOURCE.is_file():
            raise unittest.SkipTest('No kernel source here')
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.stage = stage = Path(tmp.name)
        subprocess.run(['tar', 'xJf', SOURCE, '-C', stage, '--strip-components=2', '--occurrence=1',
                        'linux-6.18.68/lib/string.c'], check=True)
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'string.c', ROOT/'openwrt/gpon/memcmp.patch'],
                       cwd=stage, check=True)
        text = (stage/'string.c').read_text()
        start = text.index('__visible int memcmp(')
        body = text[start:text.index('\n}\n', start)+3]
        if 'IS_ALIGNED' not in body:
            raise AssertionError('Missing patched alignment check')
        (stage/'memcmp.inc').write_text(body)
        cls.flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fno-builtin', '-fno-strict-aliasing',
                     '-I', stage, Path(__file__).with_suffix('.c')]

    def test_order(self):
        stage, flags = self.stage, self.flags
        subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-o', stage/'host'], check=True)
        print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True).stdout.strip())

    @unittest.skipUnless(CROSS.is_file() and QEMU.is_file(), 'No MIPS compiler or QEMU here')
    def test_order_mips(self):
        stage, flags = self.stage, self.flags
        subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                       env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())


if __name__ == '__main__':
    unittest.main()
