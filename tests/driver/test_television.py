# SPDX-License-Identifier: GPL-2.0-only
"""Check which bridges the ONU driver accepts above the PON with openwrt/gpon/television.patch."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

GPON = Path(__file__).resolve().parents[2]/'openwrt/gpon'


class Television(unittest.TestCase):
    def test_bridges(self):
        with tempfile.TemporaryDirectory() as folder:
            stage = Path(folder)
            text = (GPON/'rtl9607c_onu.c').read_text()
            (stage/'rtl9607c_onu.c').write_text(text)
            subprocess.run(['patch', '--batch', '--silent', '--no-backup-if-mismatch', '-p1', '-i', GPON/'television.patch'],
                           cwd=stage, check=True)
            text = (stage/'rtl9607c_onu.c').read_text()
            parts = []
            for start in ('static bool uf_has_ipv4(', 'static bool uf_television(', 'static int uf_onu_lower_event('):
                at = text.index(start)
                parts.append(text[at:text.index('\n}\n', at) + 3])
            (stage/'driver_code.h').write_text(''.join(parts))
            subprocess.run(['cc', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter', '-Wno-missing-field-initializers',
                            '-I', stage, '-o', stage/'test', Path(__file__).with_suffix('.c')], check=True)
            subprocess.run([stage/'test'], check=True)


if __name__ == '__main__':
    unittest.main()
