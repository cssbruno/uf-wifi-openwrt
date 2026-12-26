# SPDX-License-Identifier: GPL-2.0-only
"""Check the kernel options and the LuCI inputs used to build the images."""
import re
import sys
from pathlib import Path
import unittest
from unittest.mock import Mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
sys.path.insert(0, str(OPENWRT))
import router
from luci import package as luci

RECORDED = (OPENWRT/'kernel.config').read_text().splitlines()
BUILD = (OPENWRT/'build.sh').read_text()


class Packaging(unittest.TestCase):
    def test_incomplete_luci_inputs_stop_before_writing(self):
        files = dict.fromkeys(luci.OFFICIAL, ('file', b'', 0o644))
        css = 'www/luci-static/bootstrap/cascade.css'
        del files[css]
        add = Mock()
        with self.assertRaisesRegex(ValueError, 'cascade.css'):
            luci.install(files, add)
        files[css] = ('file', b'', 0o644)
        for body in (b'', b'dispatch(req);' * 2):
            files['www/cgi-bin/luci'] = ('file', body, 0o755)
            with self.assertRaisesRegex(ValueError, 'dispatch'):
                luci.install(files, add)
        add.assert_not_called()


class Options(unittest.TestCase):
    needed = [*router.SHARING, *router.PROTECTIONS]

    def test_checker(self):
        good = [f'CONFIG_{symbol}=y'.encode() for symbol in self.needed]
        router.check_options(good)
        for line in good:
            with self.assertRaises(ValueError):
                router.check_options([other for other in good if other != line])
        for symbol in router.COSTLY:
            for value in ('y', 'm', 'n', ''):
                with self.assertRaises(ValueError):
                    router.check_options([*good, f'CONFIG_{symbol}={value}'.encode()])
        router.check_options([*good, b'# CONFIG_DEBUG_NET is not set', b'CONFIG_DEBUG_NET_EXTRA=y'])

    def test_build_turns_them_off(self):
        # The recorded passive image keeps its configuration, so build.sh has
        # to turn off each of them that is on there, and only for this family.
        block = re.search(r'cp "\$here/kernel\.config" \.config\nif \[\[ \$family == --router \]\]; then\n(.*?)\nfi\n', BUILD, re.S)[1]
        on = [symbol for symbol in router.COSTLY if f'CONFIG_{symbol}=y' in RECORDED]
        self.assertEqual(on, ['DEBUG_SECTION_MISMATCH', 'HIGHMEM'])
        for symbol in on:
            self.assertRegex(block, rf' -d {symbol}\b')
        for symbol in self.needed:
            self.assertTrue(f'CONFIG_{symbol}=y' in RECORDED or re.search(rf' -e {symbol}\b', block), symbol)
            self.assertNotRegex(BUILD, rf' -d {symbol}\b')

    def test_no_ram_above_the_direct_map(self):
        # Without HIGHMEM the kernel reaches only the first 512 MiB of the bus.
        text = (OPENWRT/'uf-wifi.dts').read_text()
        nodes = re.findall(r'memory@\w+ \{[^}]*?reg = <(0x\w+) (0x\w+)>;', text)
        self.assertEqual(len(nodes), 1)
        at, size = (int(value, 16) for value in nodes[0])
        self.assertEqual((at, size), (0, 256 << 20))
        self.assertLessEqual(at + size, 512 << 20)
        for tree in OPENWRT.glob('*/*.dts'):
            self.assertNotIn('memory@', tree.read_text(), tree.name)


if __name__ == '__main__':
    unittest.main()
