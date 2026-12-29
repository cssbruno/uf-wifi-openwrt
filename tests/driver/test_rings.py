# SPDX-License-Identifier: GPL-2.0-only
"""Long random runs of the shared GMAC rings, on this computer and as a MIPS program.

The first part needs only this repository. The second part runs the real
Ethernet driver, from the pinned OpenWrt source with our patches.
"""
import os, re, subprocess, tempfile, unittest
from pathlib import Path
from driver_tools import CROSS, QEMU
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import INCLUDES, ROOT, TESTS, pinned_gmac, router_driver

WORK = ROOT/'work'


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


def without_kernel(text):
    return re.sub(r'^#include <linux/.*\n', '', text, flags=re.M)


def ring_code(folder):
    """The shared rings of the router images."""
    router_driver(folder)
    (folder/'dma_code.h').write_text(without_kernel((folder/'rtl9607c_dma.h').read_text()))


def driver_code(folder):
    """The conduit driver of the fiber images, with and without its large rings."""
    text = (folder/'rtl960x_gmac.c').read_text()
    (folder/'gmac_registers.h').write_text(without_kernel(pinned_gmac().with_suffix('.h').read_text()))
    code = (section(text, 'static_assert(sizeof(struct uf_gmac_tx_desc)', 'static int rtl960x_gmac_set_mac_address(')
            + section(text, 'static int rtl960x_gmac_read_ring(', 'static ssize_t uf_gmac_rings_show('))
    # test_gmac_hash.py runs this one, with real headers.
    code = code.replace(section(code, 'static void rtl960x_gmac_rx_hash(', 'static int rtl960x_gmac_rx('), '')
    for name in ('RX', 'TX'):
        code, count = re.subn(rf'^(#define {name}_RING_SIZE\s+)(\d+)', rf'#ifndef {name}_RING_SIZE\n\1\2\n#endif',
                              code, flags=re.M)
        assert count == 1
    (folder/'gmac_code.h').write_text(code)


class Rings(unittest.TestCase):
    def run_model(self, options, prepare, source='test_rings.c'):
        flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-Wno-unused-parameter',
                 '-fno-strict-aliasing', *options, *INCLUDES]
        with tempfile.TemporaryDirectory() as name:
            folder = Path(name)
            ring_code(folder)
            prepare(folder)
            build = [*flags, '-I', folder, TESTS/'driver'/source, '-o']
            subprocess.run(['cc', *build, folder/'host', '-fsanitize=undefined',
                            '-fsanitize-undefined-trap-on-error'], check=True)
            self.run_binary(folder, folder/'host')
            if not (CROSS.is_file() and QEMU.is_file()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *build, folder/'mips', '-static'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            self.run_binary(folder, QEMU, folder/'mips')

    def run_binary(self, folder, *command):
        # QEMU leaves its core dump in the current folder.
        result = subprocess.run(command, cwd=folder, capture_output=True, text=True, timeout=300)
        self.assertEqual(result.returncode, 0, result.stderr)
        print(result.stdout, end='')

    def test_rings(self):
        self.run_model([], lambda folder: None)

    @unittest.skipUnless(pinned_gmac(), 'No OpenWrt source here')
    def test_shared_readback(self):
        from test_shared import shared_code
        def prepare(folder):
            shared_code(folder, pinned_gmac().with_suffix('.h').read_text(),
                        (folder/'rtl960x_gmac.c').read_text(), (folder/'rtl9607c_dma.h').read_text())
        self.run_model([], prepare, 'test_shared.c')

    @unittest.skipUnless(pinned_gmac(), 'No OpenWrt source here')
    def test_driver(self):
        self.run_model(['-DUF_DRIVER'], driver_code)

    @unittest.skipUnless(pinned_gmac(), 'No OpenWrt source here')
    def test_driver_small(self):
        self.run_model(['-DUF_DRIVER', '-DRX_RING_SIZE=16', '-DTX_RING_SIZE=32'], driver_code)


if __name__ == '__main__':
    unittest.main()
