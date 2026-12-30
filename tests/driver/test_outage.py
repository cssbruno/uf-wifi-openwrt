# SPDX-License-Identifier: GPL-2.0-only
"""Exercise laser temperature reporting and recovery from a silent bus."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES
from driver_tools import CROSS, QEMU, WORK
from test_shared import section, without_comments


class Outage(unittest.TestCase):
    def test_silent_bus(self):
        self.check_tracking('cc', (), ())

    def test_silent_bus_mips(self):
        # The profile header includes zlib even though tracking never reads NOR.
        include = WORK/'openwrt/tree/staging_dir/target-mips_24kc_musl/usr/include'
        if not (CROSS.is_file() and QEMU.is_file() and (include/'zlib.h').is_file()):
            self.skipTest('MIPS compiler, QEMU or target zlib headers unavailable')
        self.check_tracking(CROSS, ('-static', '-I', include), (QEMU,),
                            dict(os.environ, STAGING_DIR=str(CROSS.parents[1])))

    def check_tracking(self, compiler, extra, runner, env=None):
        fiber, line = ((GPON/f'rtl9607c_{name}.c').read_text() for name in ('fiber', 'uplink'))
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder/'outage.inc').write_text(
                section(fiber, '#define UF_FIBER_RESET', '#define UF_FIBER_MODE')
                + section(fiber, '#define UF_FIBER_TRIES', '#define UF_FIBER_UNI')
                + section(fiber, '/* A single disturbed byte', '/* Independent of what the driver commanded'))
            (folder/'dark.inc').write_text(
                section(line, '/* The bus of the laser driver can be silent', '/* The exact reverse of open.'))
            sp.run([compiler, *extra, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare',
                    '-Wno-unused-parameter', *INCLUDES,
                    '-I', folder, Path(__file__).with_suffix('.c'), '-o', folder/'test'], env=env, check=True)
            sp.run([*runner, folder/'test'], check=True, timeout=60)

    def test_the_fiber_line_has_the_second_stop(self):
        self.assertRegex(without_comments((GPON/'rtl9607c_fiber.c').read_text()), r'\.stop\s*=\s*uf_fiber_discard,')


if __name__ == '__main__':
    unittest.main()
