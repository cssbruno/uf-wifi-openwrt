# SPDX-License-Identifier: GPL-2.0-only
"""Check openwrt/gpon/gmac-rx.patch on this computer and as a MIPS program."""
import os, subprocess, sys, tempfile, unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, ROOT, pinned_gmac

WORK = ROOT/'work'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
QEMU = Path(os.environ.get('UF_QEMU_MIPS', WORK/'emulation/usr/bin/qemu-mips-static'))


def added(name):
    return ''.join(line[1:]+'\n' for line in (GPON/name).read_text().splitlines()
                   if line.startswith('+') and not line.startswith('+++'))


def functions():
    """The patch carries each function complete, so no source tree is needed."""
    text = added('gmac-rx.patch')
    defines = ''.join(line+'\n' for line in text.splitlines() if line.startswith('#define '))
    bodies = []
    for name in ('void *rtl960x_gmac_rx_alloc', 'void rtl960x_gmac_free_rx', 'int rtl960x_gmac_init_rings',
                 'void rtl960x_gmac_rx_count', 'int rtl960x_gmac_rx'):
        start = text.index(f'static {name}(')
        bodies.append(text[start:text.index('\n}\n', start)+3])
    return defines, '\n'.join(bodies)


class Receive(unittest.TestCase):
    def test_loop(self):
        defines, bodies = functions()
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            (stage/'gmac_rx_defines.inc').write_text(defines)
            (stage/'gmac_rx.inc').write_text(bodies)
            flags = ['-std=gnu11', '-O2', '-Wall', '-Wextra', '-Werror', '-fno-strict-aliasing', '-I', stage,
                     Path(__file__).with_suffix('.c')]
            subprocess.run(['cc', *flags, '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error',
                            '-o', stage/'host'], check=True)
            print(subprocess.run([stage/'host'], check=True, capture_output=True, text=True, timeout=60).stdout.strip())
            if not (CROSS.exists() and QEMU.exists()):
                self.skipTest('No MIPS compiler or QEMU here')
            subprocess.run([CROSS, *flags, '-static', '-o', stage/'mips'], check=True,
                           env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
            print(subprocess.run([QEMU, stage/'mips'], check=True, capture_output=True, text=True, timeout=60).stdout.strip())

    def test_applies(self):
        """Both later layers must still fit, with no fuzz, on the pinned driver."""
        source = pinned_gmac()
        if not source:
            self.skipTest('No OpenWrt source here')
        with tempfile.TemporaryDirectory() as name:
            stage = Path(name)
            (stage/'rtl960x_gmac.c').write_bytes(source.read_bytes())
            for patch in ('gmac.patch', 'gmac-rx.patch', 'gmac-owner.patch'):
                subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', 'rtl960x_gmac.c', GPON/patch],
                               cwd=stage, check=True)
            text = (stage/'rtl960x_gmac.c').read_text()
        self.assertNotIn('rx_skb', text)
        # The old mark of a slot decides about its frame before the slot is armed again.
        body = text[text.index('static int rtl960x_gmac_rx('):text.index('/* Reclaim TX descriptors')]
        self.assertLess(body.index('uf_gmac_ingress_receive('), body.index('uf_gmac_ingress_rearm('))

    def test_profiles(self):
        """Only the images that forward traffic get it. The passive image must not change."""
        build = (ROOT/'openwrt/build.sh').read_text()
        lines = [line for line in build.splitlines() if 'gmac-rx.patch' in line]
        self.assertEqual(len(lines), 1)
        self.assertTrue(lines[0].startswith('if [[ $family == --router ]]; then patch --batch --fuzz=0 "$tree/$gmac"'))
        first, last = (build.index(f'< "$here/gpon/{name}"') for name in ('gmac.patch', 'gmac-owner.patch'))
        self.assertLess(first, build.index(lines[0]))
        self.assertLess(build.index(lines[0]), last)


if __name__ == '__main__':
    unittest.main()
