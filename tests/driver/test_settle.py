# SPDX-License-Identifier: GPL-2.0-only
"""A data path that was not confirmed closed must not bar the fiber until the router restarts."""
from pathlib import Path
import re
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES
from test_shared import section, service_types


class Settle(unittest.TestCase):
    def test_closed_line_releases(self):
        rx2 = (GPON/'rtl9607c_rx2.c').read_text()
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            service_types(folder)
            (folder/'settle.inc').write_text(
                (GPON/'rtl9607c_tables.c').read_text().split('#include "rtl9607c_data.h"', 1)[1]
                + section(rx2, '/* Whether the closed stream is at rest', 'int uf_rx2_unbind('))
            sp.run(['cc', '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-sign-compare', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', *INCLUDES, '-I', folder,
                    Path(__file__).with_suffix('.c'), '-o', folder/'test'], check=True)
            sp.run([folder/'test'], check=True, timeout=120)

    def test_only_when_detached(self):
        body = section((GPON/'rtl9607c_rx2.c').read_text(), 'int uf_rx2_unbind(', '\n}\n')
        self.assertEqual(len(re.findall(r'\buf_rx2_settle\s*\(', body)), 1)
        self.assertRegex(body, re.compile(r'if \(c->net\.conduit \|\| c->omcc\.poller \|\| c->omcc\.rx\)\s+return -EBUSY;\s+'
                                          r'if \(uf_rx2_data_busy\(b\)\) \{\s+rc = uf_rx2_settle\(b, c\);\s+if \(rc\)\s+return rc;'))


if __name__ == '__main__':
    unittest.main()
