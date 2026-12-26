# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/gmac-hash.patch on this computer and as a MIPS program."""
import os, subprocess, sys, tempfile, unittest
from pathlib import Path
from driver_tools import CROSS, QEMU

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import ROOT, pinned_gmac, router_driver

WORK = ROOT/'work'
SOURCE = WORK/'uf-wifi-build/linux-6.18.68.tar.xz'


def section(source, start, end):
    pos = source.index(start)
    return source[pos:source.index(end, pos)]


@unittest.skipUnless(pinned_gmac() and SOURCE.is_file(), 'No OpenWrt or kernel source here')
class Hash(unittest.TestCase):
    def test_hash(self):
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            router_driver(stage)
            driver = (stage/'rtl960x_gmac.c').read_text()
            body = section(driver, 'static int rtl960x_gmac_rx(', '\n}\n')
            # Only a frame that PON did not claim, before the stack sees it.
            self.assertEqual(body.count('rtl960x_gmac_rx_hash('), 1)
            self.assertRegex(body, r'if \(!uf_gmac_ingress_receive\(&priv->management, index, skb\)\) \{\s+'
                                   r'rtl960x_gmac_rx_hash\(priv, skb\);')
            self.assertLess(body.index('rtl960x_gmac_rx_hash('), body.index('list_add_tail('))
            self.assertIn('priv->rx_seed = get_random_u32();', driver)
            (stage/'gmac_hash.inc').write_text(section(driver, 'static void rtl960x_gmac_rx_hash(', '\n}\n')+'\n}\n')
            jhash = subprocess.run(['tar', 'xJOf', SOURCE, '--occurrence=1', 'linux-6.18.68/include/linux/jhash.h'],
                                   check=True, capture_output=True, text=True).stdout
            (stage/'jhash.inc').write_text(
                section(jhash, '#define __jhash_mix(', '/* An arbitrary') + '#define JHASH_INITVAL 0xdeadbeef\n'
                + section(jhash, 'static inline u32 __jhash_nwords(', 'static inline u32 jhash_2words('))
            flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fno-strict-aliasing', '-I', stage,
                     Path(__file__).with_suffix('.c')]
            subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error',
                            '-o', stage/'host'], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True, timeout=300).stdout.strip())
            if not (CROSS.is_file() and QEMU.is_file()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True, timeout=300).stdout.strip())


if __name__ == '__main__':
    unittest.main()
