# SPDX-License-Identifier: GPL-2.0-only
"""The readiness bytes of the laser chip in the router images, with failed transfers."""
from pathlib import Path
import shutil
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, router_last


class Ready(unittest.TestCase):
    def test_one_disturbed_byte(self):
        with tempfile.TemporaryDirectory() as tmp:
            shutil.copy(GPON/'rtl8290_profile.h', tmp)
            router_last(tmp)
            sp.run(['cc', '-I', tmp, *INCLUDES, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', Path(__file__).with_suffix('.c'), '-o', Path(tmp)/'test'], check=True)
            sp.run([Path(tmp)/'test'], check=True, timeout=30)


if __name__ == '__main__':
    unittest.main()
