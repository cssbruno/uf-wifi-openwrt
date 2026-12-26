# SPDX-License-Identifier: GPL-2.0-only
"""Compare the Ethernet transmit path of the router images with and without openwrt/gpon/gmac-tx.patch."""
import os, re, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import INCLUDES, ROOT, pinned_gmac, router_driver
from test_shared import section

WORK = ROOT/'work'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))


def generate(folder):
    """The shipped functions, without the rest of the kernel driver."""
    dma, driver = (folder/'rtl9607c_dma.h').read_text(), (folder/'rtl960x_gmac.c').read_text()
    # The extra room for short frames is meant to differ. test_pon_slow.py has it.
    dma = dma.replace('? room + room / 4 : room;', '? room : room;')
    (folder/'gmac_tx_ring.h').write_text(
        section(dma, 'static inline void uf_gmac_count(', 'static inline bool uf_gmac_rx_dimensions(')
        + section(dma, 'struct uf_gmac_tx_desc {', '/* The device owner sets the 32-bit DMA mask first.')
        + section(dma, 'static inline bool uf_gmac_tx_lan_full(', '/* One shared in-band RX ring'))
    (folder/'gmac_tx_code.h').write_text(
        section(dma, 'static inline int uf_gmac_tx_ring_doorbell(', 'static inline int uf_gmac_port_reserve(')
        + section(driver, 'static void rtl960x_gmac_tx_reclaim(', 'static irqreturn_t rtl960x_gmac_isr(')
        + section(driver, 'static void rtl960x_gmac_tx_timer(', 'static int rtl960x_gmac_open('))


class GmacTx(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if not pinned_gmac():
            raise unittest.SkipTest('No OpenWrt source here')
        temporary = tempfile.TemporaryDirectory()
        cls.addClassCleanup(temporary.cleanup)
        cls.stage = Path(temporary.name)
        for name, before, owner in (('plain', 'gmac-tx', False), ('owner', 'gmac-tx', True),
                                    ('fast', None, False), ('fast-owner', None, True)):
            folder = cls.stage/name
            folder.mkdir()
            router_driver(folder, before, owner)
            generate(folder)

    def build(self, name, compiler='cc', extra=(), env=None):
        folder = self.stage/name
        binary = folder/Path(compiler).name
        subprocess.run([compiler, '-std=gnu11', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', '-Werror', *extra, '-I', folder, *INCLUDES,
                        Path(__file__).with_suffix('.c'), '-o', binary], check=True, env=env)
        return binary

    def run_model(self, *command):
        return subprocess.run(command, check=True, capture_output=True, text=True, timeout=120).stdout

    def compare(self, before, after, *emulator):
        outputs = [self.run_model(*emulator, binary, 'trace').splitlines() for binary in (before, after)]
        # The same frames, results, counters and doorbells in the same order.
        self.assertEqual(outputs[0][1], outputs[1][1])
        print(outputs[0][1])
        # The original could ring for a PON frame without arming the timer,
        # if a poll had emptied the ring in the middle of its batch.
        self.assertNotEqual(outputs[0][0], 'gaps=0')
        self.assertEqual(outputs[1][0], 'gaps=0')
        work = [{k: int(v) for k, v in re.findall(r'(\w+)=(\d+)', out[2])} for out in outputs]
        print(*(out[2] for out in outputs), sep='\n')
        frames = work[1]['per']
        self.assertEqual(work[0]['doorbells'], work[1]['doorbells'])
        # One look at OWN to reclaim a frame. The model asks the ring once
        # per poll, and an empty ring reads nothing.
        self.assertEqual(work[0]['reads'], 2*frames)
        self.assertEqual(work[1]['reads'], frames)
        self.assertEqual(work[0]['syncs'], 2*frames)
        self.assertEqual(work[1]['syncs'], frames)
        self.assertEqual(work[0]['timers'], 2*frames)
        self.assertLessEqual(work[1]['timers'], 1)
        print(self.run_model(*emulator, after, 'backstop').strip())

    def test_same_frames(self):
        options = ['-fsanitize=undefined', '-fsanitize-undefined-trap-on-error']
        self.compare(self.build('plain', extra=options), self.build('fast', extra=options))

    def test_owner(self):
        self.compare(self.build('owner'), self.build('fast-owner'))

    def test_mips(self):
        if not (CROSS.exists() and QEMU.exists()):
            self.skipTest('No MIPS compiler or QEMU here')
        env = {**os.environ, 'STAGING_DIR': str(CROSS.parents[1])}
        self.compare(self.build('plain', CROSS, ['-static'], env), self.build('fast-owner', CROSS, ['-static'], env), QEMU)

    def test_no_queue_above_the_ring(self):
        # Without one, a stopped device or a refusal loses the frame with a
        # console message. Only open and close touch that state.
        driver, dma = ((self.stage/'fast-owner'/name).read_text() for name in ('rtl960x_gmac.c', 'rtl9607c_dma.h'))
        self.assertEqual(driver.count('IFF_NO_QUEUE'), 1)
        self.assertNotIn('NETDEV_TX_BUSY', driver)
        self.assertNotRegex(dma, r'netif_\w*queue')
        self.assertEqual(re.findall(r'netif_\w*queue\w*', driver), ['netif_start_queue', 'netif_stop_queue'])

    def test_images(self):
        # Only the images that forward traffic get these patches. The recorded
        # passive image and the copy that the checks link stay as they are.
        build = (ROOT/'openwrt/build.sh').read_text()
        block = section(build, 'paths="$ROOT/paths"', '\nfi\n')
        before = build[:build.index(block)]
        self.assertTrue(before.endswith('if [[ $family == --router ]]; then\n    '))
        self.assertLess(build.index('if [[ $laser ]]; then cp "$owner_driver" "$gmac"; fi'), len(before))
        self.assertNotIn('gmac-tx', before)


if __name__ == '__main__':
    unittest.main()
