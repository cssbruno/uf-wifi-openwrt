# SPDX-License-Identifier: GPL-2.0-only
"""A switch isolation that a bus error left unconfirmed must not end the line for good."""
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON
from test_shared import section, without_comments


class Isolation(unittest.TestCase):
    def test_next_opening_confirms(self):
        tables, session, fiber = ((GPON/f'rtl9607c_{name}.c').read_text() for name in ('tables', 'session', 'fiber'))
        code = (section(tables, '#define UF_ISO(port)', '/* Pinned rtl960x_vlan.c.')
                + '#define UF_PON_PORT 5\n'
                + section(tables, 'int uf_switch_check(', 'static bool valid(')
                + section(session, 'static bool uf_session_barred(', 'static u32 uf_session_end(')
                + section(fiber, 'static void uf_fiber_isolate(', 'int uf_fiber_open('))
        with tempfile.TemporaryDirectory() as folder:
            (Path(folder)/'isolation.inc').write_text(code)
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', '-I', folder, Path(__file__).with_suffix('.c'),
                    '-o', folder+'/test'], check=True)
            sp.run([folder+'/test'], check=True)

    def test_before_the_line_opens(self):
        body = section((GPON/'rtl9607c_fiber.c').read_text(), 'int uf_fiber_open(', '\n}\n')
        self.assertRegex(without_comments(body), re.compile(r'rtnl_lock\(\);\s+uf_fiber_isolate\(c\);\s+rtnl_unlock\(\);\s+'
                                          r'err = uf_uplink_open\('))


if __name__ == '__main__':
    unittest.main()
