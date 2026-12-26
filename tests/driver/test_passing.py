# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/passing.patch and gmac-passing.patch with a model of the
cache, on this computer and as a MIPS program. The forwarding benchmark
(tests/perf) checks the same rule with the kernel's own fast path."""
import os, re, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, ROOT, pinned_gmac, router_driver

WORK = ROOT/'work'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


class Passing(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.stage = Path(temporary.name)
        router_driver(self.stage)
        self.kernel = ''.join(line[1:]+'\n' for line in (GPON/'passing.patch').read_text().splitlines()
                              if line.startswith('+') and not line.startswith('+++'))

    def test_model(self):
        dma = (self.stage/'rtl9607c_dma.h').read_text()
        (self.stage/'passing.inc').write_text(
            section(self.kernel, '#define SKB_RING_HEADERS', '\n}\n')+'\n}\n'
            + section(dma, 'static inline int uf_gmac_tx_map(', '/* On success the ring owns'))
        flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', self.stage, Path(__file__).with_suffix('.c')]
        subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error', '-o', self.stage/'host'], check=True)
        print(subprocess.run([self.stage/'host'], check=True, capture_output=True, text=True).stdout.strip())
        if not (CROSS.exists() and QEMU.exists()):
            self.skipTest('No MIPS compiler or QEMU here')
        subprocess.run([CROSS, *flags, '-static', '-o', self.stage/'mips'], check=True,
                       env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        print(subprocess.run([QEMU, self.stage/'mips'], check=True, capture_output=True, text=True).stdout.strip())

    @unittest.skipUnless(pinned_gmac(), 'No OpenWrt source here')
    def test_marks(self):
        """One place sets each mark. The first is on a buffer that the CPU owns again."""
        driver = (self.stage/'rtl960x_gmac.c').read_text()
        self.assertEqual(re.findall(r'ring_\w+ = .*;', driver), ['ring_frame = 1;'])
        body = section(driver, 'static int rtl960x_gmac_rx(', '\n}\n')
        self.assertLess(body.index('dma_unmap_page('), body.index('ring_frame = 1;'))
        self.assertIn('BUILD_BUG_ON(RX_HEADROOM != NET_SKB_PAD || RX_SHIFT != NET_IP_ALIGN);', body)
        self.assertEqual(re.findall(r'ring_\w+ = .*;', self.kernel), ['ring_passed = skb->ring_frame && !skb_is_nonlinear(skb);'])
        # Every producer of the ring maps its frames in one way.
        for name in ('rtl960x_gmac.c', 'rtl9607c_dma.h', 'rtl9607c_onu.c'):
            self.assertNotIn('dma_map_single(', (self.stage/name).read_text())

    def test_images(self):
        """Only the images that forward traffic get it, and the kernel's part comes back to the original."""
        build = (ROOT/'openwrt/build.sh').read_text()
        self.assertIn('include/linux/skbuff.h', section(build, 'fast=(', ')'))
        for name in ('fastpath passing', 'pon-slow gmac-passing'):
            self.assertEqual(build.count(name), 1)


if __name__ == '__main__':
    unittest.main()
