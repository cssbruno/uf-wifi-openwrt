# SPDX-License-Identifier: GPL-2.0-only
"""Drive the controller's BER timer and worker with a virtual clock."""
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES
from driver_tools import CROSS, QEMU


class Ber(unittest.TestCase):
    def exercise(self, cc, flags, runner=()):
        header = (GPON/'rtl9607c_controller.h').read_text()
        source = (GPON/'rtl9607c_controller.c').read_text()
        report = header.index('struct uf_error_report {')
        send = source.index('static int uf_ctl_send(')
        end_send = source.index('\n}', send) + 2
        first = source.index('static enum hrtimer_restart uf_ctl_errors_due(')
        last = source.index('static const struct uf_oam_ops uf_ctl_oam', first)
        with tempfile.TemporaryDirectory() as tmp:
            folder = Path(tmp)
            (folder/'report.inc').write_text(header[report:header.index('\n};', report)+3] + '\n')
            (folder/'ber.inc').write_text(source[send:end_send] + '\n' + source[first:last])
            subprocess.run([cc, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', *flags,
                            *INCLUDES, '-I', folder, Path(__file__).with_suffix('.c'),
                            '-o', folder/'test'], check=True)
            subprocess.run([*runner, folder/'test'], check=True, timeout=15, cwd=folder)

    def test_native(self):
        self.exercise('cc', ['-fsanitize=undefined', '-fsanitize-undefined-trap-on-error'])

    @unittest.skipUnless(CROSS.is_file() and QEMU.is_file(), 'Needs MIPS toolchain and QEMU')
    def test_mips(self):
        self.exercise(CROSS, ['-static'], [QEMU])


if __name__ == '__main__':
    unittest.main()
