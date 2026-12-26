# SPDX-License-Identifier: GPL-2.0-only
"""What uf-six takes from the provider. The rest of it runs on the virtual board, see tests/vm/test_fiber_bank_vm.py."""
from pathlib import Path
import re
import shlex
import shutil
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT

GOOD = '2001:db8:7:100::/56,1800,3600,600,960'
WAY = '::/0,fe80::1,1800,512'


class Offer(unittest.TestCase):
    def offer(self, **values):
        """The line that the service would read, without its first number, the end in seconds."""
        with tempfile.TemporaryDirectory() as folder:
            script = Path(folder, 'uf-six')
            text = (OPENWRT/'fiber/uf-six').read_text().replace('dir=/tmp/uf-six\n', f'dir={shlex.quote(folder)}\n')
            script.write_text(text.replace('export LC_ALL=C PATH=/usr/sbin:/usr/bin:/sbin:/bin', 'export LC_ALL=C'))
            run = Path(folder, 'session.x')
            run.mkdir()
            done = sp.run([shutil.which('dash') or 'sh', script, 'ppp-wan', 'bound'], capture_output=True, text=True,
                          env={'PATH': '/usr/bin:/bin', 'UF_SIX_RUN': str(run), **values})
            self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
            text = (run/'event').read_text()
        self.assertEqual(text.count('\n'), 1)
        if text == 'none\n':
            return None
        end, rest = text.strip().split(' ', 1)
        self.assertTrue(0 < int(end)-float(Path('/proc/uptime').read_text().split()[0]) <= 2**32, end)
        return rest

    def test_good(self):
        self.assertEqual(self.offer(PREFIXES=GOOD, RA_ROUTES=WAY), '2001:db8:7:100::/56 fe80::1')
        self.assertEqual(self.offer(PREFIXES=GOOD, SERVER='fe80::2'), '2001:db8:7:100::/56 fe80::2')
        self.assertEqual(self.offer(PREFIXES=GOOD, RA_ROUTES='2001:db8::/32,fe80::9,1800,512 '+WAY, SERVER='fe80::2'), '2001:db8:7:100::/56 fe80::1')
        self.assertEqual(self.offer(PREFIXES=GOOD, SERVER='2001:db8::2'), '2001:db8:7:100::/56 -')
        self.assertEqual(self.offer(PREFIXES='fd00:1::/48,9,9,1,1 '+GOOD), '2001:db8:7:100::/56 -')

    def test_compact_prefix_and_its_address(self):
        for prefix, expected in (('2a01::/48', '2a01000000000000'), ('2001:db8:7:100::/56', '20010db800070100')):
            self.assertEqual(self.offer(PREFIXES=prefix+',9,9'), prefix+' -')
            with tempfile.TemporaryDirectory() as folder:
                root = Path(folder)
                for device in ('br-lan', 'ppp-wan'):
                    (root/device).mkdir()
                (root/'ppp-wan/mtu').write_text('1492\n')
                (root/'addresses').write_text('fd001234000000000000000000000001 02 40 00 00 br-lan\n')
                source = (OPENWRT/'fiber/uf-six').read_text().split('case "$#:', 1)[0]
                script = source.replace('/proc/net/if_inet6', '"$dir/addresses"') + """
dir=$1 net=$1 six=$1 still=$1 wanted=$2 link=ppp-wan gate=-
ip() { :; }
nft() { :; }
allow() { :; }
advertise() { :; }
hush() { :; }
open || exit 2
if whole; then exit 3; fi
echo "$3 02 40 00 00 br-lan" >> "$dir/addresses"
whole
"""
                sp.run(['sh', '-c', script, 'check', root, prefix, expected+'0000000000000001'], check=True, timeout=5)

    def test_withdrawal_during_take(self):
        source = (OPENWRT/'fiber/uf-six').read_text().split('case "$#:', 1)[0]
        with tempfile.TemporaryDirectory() as folder:
            script = source + """
session=$1
echo '99 2a01::/48 -' > "$session/event"
mv() {
    command mv "$@" || return 1
    echo none > "$session/event"
}
take
[ "$wanted" = '2a01::/48' ] || exit 2
take
[ -z "$wanted" ]
"""
            sp.run(['sh', '-c', script, 'check', folder], check=True, timeout=5)

    def test_bad(self):
        """What the provider sends cannot be an address of this house, a command or a second line."""
        for entry in ('', ' ', '2001:db8::/80,9,9', '2001:db8::/31,9,9', '2001:db8::1/64,9,9', 'fe80::/64,9,9', 'fd00::/48,9,9', '::/0,9,9',
                      '2001:db8::/64', '2001:db8::/64,9', '2001:db8::/64,0,9', '2001:db8::/64,9,0', '2001:db8::/64,-1,9', '2001:db8::/64,9,9x',
                      '2001:db8::/64,9,99999999999', '2001:db8::/6 4,9,9', '2001:db8::/$(id),9,9', '2001:db8:`id`::/64,9,9', '2001:db8::/64;id,9,9',
                      '2001:DB8::/64,9,9', '2'*60+'::/64,9,9', 'ff02::/64,9,9'):
            self.assertIsNone(self.offer(PREFIXES=entry, RA_ROUTES=WAY), entry)
        for way in ('::/0,,1800,512', '::/0,fe80::1,0,512', '::/0,2001:db8::1,1800,512', '::/0,fe80::1$(id),1800,512', '::/0,fe80::1;id,9,9'):
            self.assertEqual(self.offer(PREFIXES=GOOD, RA_ROUTES=way), '2001:db8:7:100::/56 -', way)

    def test_only_for_the_service(self):
        for run in {}, {'UF_SIX_RUN': '/tmp'}, {'UF_SIX_RUN': '/etc/session.x'}:
            done = sp.run(['sh', OPENWRT/'fiber/uf-six', 'ppp-wan', 'bound'], env={'PATH': '/usr/bin:/bin', 'PREFIXES': GOOD, **run}, capture_output=True)
            self.assertEqual((done.returncode, done.stdout), (1, b''))

    def test_rules(self):
        """Closed unless something opens it: both chains, and nothing in a set."""
        text = (OPENWRT/'fiber/uf-six').read_text()
        rules = re.search(r"^rules\(\) \{\n.*?<<'EOF'\n(.*?)^EOF$", text, re.M | re.S)[1].splitlines()
        self.assertIn('add chain ip6 uf_six route { type filter hook forward priority filter; policy drop; }', rules)
        self.assertEqual([line for line in rules if ' wire ' in line and 'rule' in line][-1], 'add rule ip6 uf_six wire drop')
        self.assertFalse(any('add element' in line for line in rules))
        opening = [line for line in rules if line.startswith('add rule ip6 uf_six route') and re.search(r'accept|goto|jump', line)]
        self.assertEqual(len(opening), 2)
        self.assertTrue(all('@live' in line and '@own' in line for line in opening))


if __name__ == '__main__':
    unittest.main()
