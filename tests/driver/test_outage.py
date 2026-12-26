# SPDX-License-Identifier: GPL-2.0-only
"""The laser chip must become usable again after its bus was silent during a stop."""
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES
from test_shared import section, without_comments


class Outage(unittest.TestCase):
    def test_silent_bus(self):
        fiber, line = ((GPON/f'rtl9607c_{name}.c').read_text() for name in ('fiber', 'uplink'))
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder/'outage.inc').write_text(
                section(fiber, '#define UF_FIBER_RESET', '#define UF_FIBER_MODE')
                + section(fiber, '#define UF_FIBER_TRIES', '#define UF_FIBER_UNI')
                + section(fiber, '/* A single disturbed byte', '/* Independent of what the driver commanded'))
            (folder/'dark.inc').write_text(
                section(line, '/* The bus of the laser driver can be silent', '/* The exact reverse of open.'))
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare',
                    '-Wno-unused-parameter', *INCLUDES,
                    '-I', folder, Path(__file__).with_suffix('.c'), '-o', folder/'test'], check=True)
            sp.run([folder/'test'], check=True, timeout=60)

    def test_the_fiber_line_has_the_second_stop(self):
        self.assertRegex(without_comments((GPON/'rtl9607c_fiber.c').read_text()), r'\.stop\s*=\s*uf_fiber_discard,')


if __name__ == '__main__':
    unittest.main()
