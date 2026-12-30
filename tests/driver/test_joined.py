# SPDX-License-Identifier: GPL-2.0-only
"""A data frame through the GPON and the Ethernet driver, each compiled as openwrt/build.sh stages it.

The two drivers pass structures to each other. With another version of a header on
one side both still build, and no frame passes.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from driver_tools import CROSS, QEMU

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, OPENWRT, ROOT, TESTS, pinned_gmac, staged_router

FLAGS = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-function', '-Wno-unused-parameter',
         '-Wno-unused-variable', '-fno-strict-aliasing']


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


@unittest.skipUnless(pinned_gmac(), 'No OpenWrt source here')
class Joined(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.gpon, self.ethernet = staged_router(self.work)

    def sides(self):
        """Only the headers of each folder, and the code that this test needs."""
        for folder in self.gpon, self.ethernet:
            for path in folder.glob('*.h'):
                path.write_text(re.sub(r'^#include <(linux|net)/.*\n', '', path.read_text(), flags=re.M))
        onu = (self.gpon/'rtl9607c_onu.c').read_text()
        (self.gpon/'vlan_sample.h').write_text(section(onu, 'struct uf_vlan_sample {', 'struct uf_onu {'))
        (self.gpon/'onu_code.h').write_text(
            section(onu, 'static int uf_tx_frame(', '/* Exercise both transformations')
            + section(onu, 'static bool uf_service_live_at(', 'static int uf_onu_begin(')
            + section(onu, 'static bool uf_service_frame(', '/* Keep exclusive use of the lower RX handler')
            + section(onu, 'static void uf_service_priority(', 'static const struct net_device_ops'))
        gmac = (self.ethernet/'rtl960x_gmac.c').read_text()
        (self.ethernet/'inband_code.h').write_text(
            section((self.gpon/'rtl9607c_controller.c').read_text(),
                    'static bool uf_omcc_publish_inband(', '/* Publish only after a fresh check'))
        (self.ethernet/'gmac_code.h').write_text(
            section(gmac, 'struct uf_gmac_tx_port *rtl9607c_gmac_data_port(', 'const struct uf_gmac_irq_owner *')
            + section(gmac, 'int rtl9607c_gmac_data_submit(', 'struct uf_omcc_poller *rtl9607c_gmac_rx_poller('))

    def run_sides(self, compiler, *flags, runner=()):
        env = {**os.environ, 'STAGING_DIR': str(CROSS.parents[1])}
        for name, folder in ('test_joined.c', self.ethernet), ('test_joined_pon.c', self.gpon):
            subprocess.run([compiler, *FLAGS, *flags, '-I', folder, '-idirafter', TESTS/'driver', '-c',
                            TESTS/'driver'/name, '-o', self.work/(name+'.o')], check=True, env=env)
        subprocess.run([compiler, *flags, *self.work.glob('*.c.o'), '-o', self.work/'joined'], check=True, env=env)
        return subprocess.run([*runner, self.work/'joined'], capture_output=True, text=True, timeout=60, cwd=self.work)

    def check(self, *args, **kwargs):
        result = self.run_sides(*args, **kwargs)
        self.assertEqual(result.returncode, 0, result.stderr)
        print(result.stdout, end='')

    def test_frame(self):
        self.sides()
        self.check('cc', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error')

    def test_frame_mips(self):
        if not (CROSS.is_file() and QEMU.is_file()):
            self.skipTest('No MIPS compiler or QEMU here')
        self.sides()
        self.check(CROSS, '-static', runner=[QEMU])

    def test_other_header(self):
        """The test itself: the Ethernet driver with the header that it had before the priority."""
        shutil.copy(GPON/'rtl9607c_data.h', self.ethernet)
        self.sides()
        result = self.run_sides('cc')
        self.assertNotEqual(result.returncode, 0)
        self.assertIn('The drivers disagree on word 0', result.stderr)
        self.assertIn('Assertion', result.stderr)

    def test_same_headers(self):
        """build.sh compares the common headers itself, right before the compiler."""
        text = (OPENWRT/'build.sh').read_text()
        guard = section(text, '# The Ethernet and the GPON driver hand', 'nice -n 12 make')
        self.assertIn('cmp "$dsa/rtl9607c_$name.h" "${gmac%/*}/rtl9607c_$name.h"', guard)
        names = re.search(r'for name in ([a-z ]+); do cmp', guard)[1].split()
        self.assertEqual(names, ['data', 'dma', 'queues'])
        for name in names:
            self.assertEqual((self.gpon/f'rtl9607c_{name}.h').read_bytes(), (self.ethernet/f'rtl9607c_{name}.h').read_bytes())


if __name__ == '__main__':
    unittest.main()
