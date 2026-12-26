# SPDX-License-Identifier: GPL-2.0-only
"""Check what the forwarding benchmark takes from the repository, and how it
judges a result. Needs no kernel, compiler or emulator."""
from pathlib import Path
import re
import sys
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import test_forward as bench


class Inputs(unittest.TestCase):
    def edited(self, name, before, after):
        """The repository with one file changed, for this test only."""
        path, real = bench.OPENWRT/name, Path.read_text
        self.assertEqual(real(path).count(before), 1, before)
        return mock.patch.object(Path, 'read_text', lambda file, *args, **kwargs:
                                 real(file, *args, **kwargs).replace(before, after) if file == path else real(file, *args, **kwargs))

    def test_build(self):
        self.assertIn('-mtune=interaptiv', bench.flags())
        with self.edited('build.sh', ' -mtune=interaptiv', ' -mtune=24kc'):
            self.assertIn('-mtune=24kc', bench.flags())
        self.assertIn('lib/string.c', bench.patches()[bench.GPON/'memcmp.patch'])
        for file in {file for files in bench.patches().values() for file in files}:
            self.assertRegex(file, r'^(arch/mips|include|kernel|lib|mm|net)/')
        with self.edited('build.sh', 'in memcmp memmove', 'in memmove'):
            self.assertNotIn(bench.GPON/'memcmp.patch', bench.patches())

    def test_options(self):
        options = bench.options()
        self.assertEqual((options['CC_OPTIMIZE_FOR_PERFORMANCE'], options['CC_OPTIMIZE_FOR_SIZE']), ('y', 'n'))
        self.assertEqual((options['SLAB_FREELIST_HARDENED'], options['NF_TABLES']), ('y', 'y'))
        with self.edited('build.sh', '-d CC_OPTIMIZE_FOR_SIZE -e CC_OPTIMIZE_FOR_PERFORMANCE', ''):
            self.assertEqual(bench.options()['CC_OPTIMIZE_FOR_SIZE'], 'y')
        with self.edited('kernel.config', 'CONFIG_HARDENED_USERCOPY=y', '# CONFIG_HARDENED_USERCOPY is not set'):
            self.assertEqual(bench.options()['HARDENED_USERCOPY'], 'n')
        # A misspelled option must not pass as one that is off.
        with mock.patch.object(bench, 'IMAGE', ['NO_SUCH_OPTION']), self.assertRaises(KeyError):
            bench.options()

    def test_rules(self):
        for link, wan in bench.LINKS.items():
            with self.subTest(link=link):
                fast, slow = bench.rules(link), bench.rules(link, fast=False)
                self.assertEqual(fast.count('flow add @fast'), 1)
                self.assertNotIn('flow add', slow)
                self.assertIn('devices = { pon0, "phy0-ap*", lan1 }', fast)
                self.assertIn('oif @live', slow)
                self.assertIn('policy drop', slow)
                self.assertEqual('maxseg size set 1452' in slow, link == 'pppoe')
                self.assertNotIn('$', fast)

    def test_judge(self):
        same = dict(bench.MEASURED)
        cases = ('fast.up', 'fast.down', 'new.up', 'slow.up', 'slow.down')
        self.assertEqual(set(same), {f'{link}.{case}' for link in bench.LINKS for case in cases})
        self.assertEqual(bench.judge(same)[1], [])
        for name, value in same.items():
            with self.subTest(name=name):
                limit = value*(1+bench.MARGIN[name.split('.')[1]])
                self.assertEqual(bench.judge({**same, name: int(limit)})[1], [])
                self.assertRegex(bench.judge({**same, name: int(limit)+1})[1][0], '^'+re.escape(name))
                table, wrong = bench.judge({**same, name: int(value*.9)})
                self.assertFalse(wrong)
                self.assertIn('store the new number', table)
                self.assertEqual(bench.judge({k: v for k, v in same.items() if k != name})[1], [f'{name}: no measurement'])
        self.assertEqual(bench.judge({**same, 'other.fast.up': 1})[1], ['other.fast.up: no stored number'])
        # Even if someone stores the numbers of a broken fast path.
        broken = {**same, 'vlan.fast.up': same['vlan.slow.up']}
        self.assertEqual(bench.judge(broken, broken)[1], ['vlan.up: the fast path does not carry the connection'])


if __name__ == '__main__':
    unittest.main()
