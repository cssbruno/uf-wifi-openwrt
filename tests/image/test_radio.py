# SPDX-License-Identifier: GPL-2.0-only
"""Where the radio's threads and ports go when sharing opens. Host only, no radio."""
import fnmatch
from pathlib import Path
import re
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common  # noqa: F401  (adds openwrt/ to the path)

import router

SOURCE = (router.HERE/'gpon/uf-router').read_text()
THREADS = {7: 'ksoftirqd/0', 31: 'napi/phy0-5', 32: 'napi/phy0-6', 40: 'mt76-tx phy0', 41: 'napi/eth0-9'}
# Same name matching as BusyBox: a regular expression over the thread name.
TOOLS = {
    'pgrep': 'cd "$LAB/proc" || exit 2; found=1\n'
             'for pid in *; do if grep -q -- "$1" "$pid"; then echo "$pid"; found=0; fi; done; exit $found',
    'taskset': '[ "$1 $#" = "-p 3" ] || exit 2; echo "$3 $2" >> "$LAB/log"; [ ! -e "$LAB/refuse" ]',
}


def piece(pattern):
    found = re.findall(pattern, SOURCE, re.M | re.S)
    assert len(found) == 1, pattern
    return found[0]


class Radio(unittest.TestCase):
    def setUp(self):
        temp = TemporaryDirectory()
        self.addCleanup(temp.cleanup)
        self.lab = Path(temp.name)
        for name in ('bin', 'proc', 'cpu/cpu3', 'net/br-lan/brif'):
            (self.lab/name).mkdir(parents=True)
        for name, body in TOOLS.items():
            tool = self.lab/'bin'/name
            tool.write_text('#!/bin/sh\n'+body+'\n')
            tool.chmod(0o755)

    def run_sh(self, script):
        # The supervisor runs with "set -eu". A failure here must not end it.
        result = sp.run(['sh', '-euc', script+'\necho reached'], timeout=10, capture_output=True, text=True,
                        env={'PATH': f'{self.lab}/bin:/usr/bin:/bin', 'LAB': str(self.lab)})
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(result.stderr, '')
        *output, last = result.stdout.splitlines()
        self.assertEqual(last, 'reached')
        return output

    def place(self, threads):
        for pid, name in threads.items():
            (self.lab/f'proc/{pid}').write_text(name+'\n')
        call = piece(r'^( *\[ ! -e /sys/devices/system/cpu/cpu3 \] \|\| router_radio .*?)$')
        self.assertEqual(self.run_sh(piece(r'^(router_radio\(\) \{\n.*?^\})$')+'\n'+
                                     call.replace('/sys/devices/system/cpu', str(self.lab/'cpu'))), [])
        log = self.lab/'log'
        return sorted(log.read_text().splitlines()) if log.exists() else []

    def test_threads_leave_the_first_cpu(self):
        placed = self.place(THREADS)
        self.assertEqual(placed, ['31 e', '32 e', '40 2'])
        for line in placed:
            self.assertFalse(int(line.split()[1], 16) & 1, 'CPU 0 serves the fiber')

    def test_no_radio_and_refusal(self):
        self.assertEqual(self.place({7: 'ksoftirqd/0'}), [])
        (self.lab/'refuse').touch()
        self.assertEqual(self.place(THREADS), ['31 e', '32 e', '40 2'])

    def test_fewer_processors(self):
        (self.lab/'cpu/cpu3').rmdir()
        self.assertEqual(self.place(THREADS), [])

    def ports(self, *members):
        for name in members:
            (self.lab/'net/br-lan/brif'/name).mkdir()
        loop = piece(r'^( *router_ports="\$\{dev%%\.\*\}, .*?^ *done)$')
        line, = self.run_sh(f'dev=pon0.600 net={self.lab}/net\n{loop}\necho "$router_ports"')
        ports = line.split(', ')
        # nft refuses a list with a repeated name.
        self.assertEqual(len(ports), len(set(ports)))
        return ports

    def test_every_network_of_the_radio(self):
        ports = self.ports('lan1', 'lan2', 'lan3', 'lan4', 'phy0-ap0', 'phy0-ap1')
        self.assertEqual(ports, ['pon0', '"phy0-ap*"', 'lan1', 'lan2', 'lan3', 'lan4'])

    def test_networks_added_later(self):
        self.assertEqual(self.ports('lan1'), ['pon0', '"phy0-ap*"', 'lan1'])

    def test_no_merging_where_the_fast_path_receives(self):
        devices = router.BOARD['network_device']
        for port in self.ports('lan1', 'lan2', 'lan3', 'lan4')[1:]:
            self.assertTrue(fnmatch.filter(devices, port.strip('"')), port)
        for index in range(4):
            self.assertIn(f'phy0-ap{index}', devices)
        self.assertTrue(all(value == {'gro': False} for value in devices.values()))


class Address(unittest.TestCase):
    def test_same_after_every_power_on(self):
        """The function that the patch adds to mt76, with a plain hash in place of the kernel's."""
        patch = (router.HERE/'wifi/bssid.patch').read_text()
        added = '\n'.join(line[1:] for line in patch.splitlines() if line[:1] == '+' and line[:3] != '+++')
        body = re.search(r'^static void mt76_fixed_addr\(.*?^\}', added, re.M | re.S)[0]
        self.assertIn('mt76_fixed_addr(phy->macaddr, dev->eeprom.data, dev->eeprom.size);', added)
        program = '#include <stdint.h>\n#include <stdio.h>\n#include <string.h>\ntypedef uint8_t u8; typedef uint32_t u32;\n' \
            'static u32 jhash(const void *key, u32 n, u32 h)\n{\n\tfor (h ^= 2166136261u; n--; key = (const u8 *)key + 1)\n' \
            '\t\th = (h ^ *(const u8 *)key) * 16777619u;\n\treturn h;\n}\n' + body + '\nint main(void)\n{\n' \
            '\tu8 rom[1024], a[6];\n\tfor (int i = 0; i < 300; i++) {\n\t\tmemset(rom, 0, sizeof(rom));\n' \
            '\t\trom[i % 100] = i / 100;\n\t\tmt76_fixed_addr(a, rom, sizeof(rom));\n' \
            '\t\tfor (int j = 0; j < 6; j++) printf("%02x%c", a[j], j < 5 ? \':\' : \'\\n\');\n\t}\n}\n'
        with TemporaryDirectory() as folder:
            source = Path(folder)/'a.c'
            source.write_text(program)
            sp.run(['cc', '-Wall', '-Werror', '-o', folder+'/a', source], check=True)
            found = sp.run([folder+'/a'], capture_output=True, text=True, check=True).stdout.split()
        # The first hundred are the same contents.
        self.assertEqual((len(set(found[:100])), len(set(found))), (1, 201))
        for address in found:
            self.assertRegex(address, r'^12(:[0-9a-f]{2}){5}$')
        # Only the image that keeps the other addresses takes it.
        build = (router.HERE/'build.sh').read_text()
        self.assertEqual(re.findall(r'if \[\[ (.*) \]\]; then patch .*bssid[.]patch', build), ['$profile == --fiber-bank'])


if __name__ == '__main__':
    unittest.main()
