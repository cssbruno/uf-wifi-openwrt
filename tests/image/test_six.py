# SPDX-License-Identifier: GPL-2.0-only
"""Prefix handling and local service failures in uf-six. See tests/vm/test_fiber_bank_vm.py for the virtual board."""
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


class Service(unittest.TestCase):
    def simulate(self, scenario):
        """Run the actual loop one pass at a time with a fake clock, links and processes."""
        source = (OPENWRT/'fiber/uf-six').read_text()
        functions = source.split('case "$#:', 1)[0].replace('/proc/net/ipv6_route', '"$dir/routes"')
        initial = source[source.index('prefix= way= link_open= asked='):].split('# What a killed service', 1)[0]
        loop = source.split('while [ -z "$stop" ]; do\n', 1)[1].split('    sleep 2 9>&- &', 1)[0]
        script = functions + initial + """
dir=$1 six=$1 net=$1 still=$1 seen=$1/seen
current=connected since=0 link=ppp-wan idx=8 mtu=1492 alive=yes fault=
seek() { key=connected; }
logger() { echo "$*"; }
mktemp() { [ "$fault" != directory ] && echo "$dir/mock"; }
nft() { [ "$1" != add ] || [ "$fault" != firewall ]; }
route() {
    zero=00000000000000000000000000000000
    echo "$zero 00 $zero 00 $zero $2 00000000 00000000 00000001 $1" >> "$dir/routes"
}
ip() {
    case "$*" in
        '-6 route add default '*)
            [ "$fault" != route ] || return 1
            echo "$*" >> "$dir/attempts"
            [ "$fault" = unconfirmed ] || route "$link" 00000258 ;;
        '-6 route del default '*) : > "$dir/routes" ;;
    esac
}
rm() { :; }
hush() { :; }
whole() { :; }
allow() { :; }
addressed() { return 1; }
call() { exit 2; }
take() { :; }
kill() { [ "$*" = '-0 client' ] || [ "$alive" = yes ]; }
wait() { :; }
odhcpd() { :; }
ready() { asked=$link client=client wanted=2001:db8::/48 gate=- until=999; }
tick() {
    now=$1
""" + loop + """
    cat "$dir/state"
}
""" + scenario
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for device in ('br-lan', 'ppp-wan', 'pon0'):
                (root/device).mkdir()
            for device in ('ppp-wan', 'pon0'):
                (root/device/'mtu').write_text('1492\n')
            (root/'routes').touch()
            done = sp.run(['sh', '-c', script, 'check', root], env={}, text=True, capture_output=True, timeout=5)
        self.assertEqual((done.returncode, done.stderr), (0, ''))
        lines = done.stdout.splitlines()
        self.assertNotIn('2001:db8', done.stdout)
        return ([line.split('phase=')[1] for line in lines if line.startswith('six=v1 phase=')],
                [line for line in lines if not line.startswith('six=v1 phase=')])

    def test_local_failure_and_recovery(self):
        for fault, step in [('directory', 'session directory'), ('accept_ra', 'accept_ra'),
                            ('disable_ipv6', 'enable IPv6'), ('firewall', 'firewall')]:
            with self.subTest(fault=fault):
                phases, logs = self.simulate(f'fault={fault}\n' + """
link=pon0
case "$fault" in accept_ra|disable_ipv6) mkdir "$dir/$link/$fault" ;; esac
for t in 0 28 30 42 60 88; do tick "$t"; done
case "$fault" in accept_ra|disable_ipv6) rmdir "$dir/$link/$fault" ;; esac
fault=
for t in 90 92 128 130; do tick "$t"; done
""")
                self.assertEqual(phases, ['failed']*6 + ['asking']*3 + ['none'])
                self.assertEqual(len(logs), 2, logs)
                self.assertIn('daemon.err', logs[0])
                self.assertIn(step, logs[0])
                self.assertIn('can ask for an IPv6 prefix again', logs[1])

    def test_restore_default_route(self):
        for link, gateway, path in [('ppp-wan', '-', ''), ('pon0', 'fe80::1', 'via fe80::1 ')]:
            with self.subTest(link=link):
                phases, logs = self.simulate(f'link={link}\nready\ngate={gateway}\n' + """
tick 90
tick 92
: > "$dir/routes"
route other 00000258
route "$link" 00000001
tick 94
tick 96
cat "$dir/attempts"
""")
                self.assertEqual(phases, ['starting', 'active', 'active', 'active'])
                self.assertEqual(logs[-2:], [f'-6 route add default {path}dev {link} metric 600']*2)
                self.assertIn('default route is missing', logs[1])
                self.assertIn('default route is back', logs[2])
                self.assertEqual(len(logs), 5, logs)

    def test_missing_route_until_confirmed(self):
        phases, logs = self.simulate("""
ready
tick 90
tick 92
: > "$dir/routes"
fault=route
tick 94
tick 96
tick 100
fault=unconfirmed
tick 106
fault=
tick 112
tick 114
""")
        self.assertEqual(phases, ['starting', 'active'] + ['failed']*4 + ['active']*2)
        self.assertEqual(len(logs), 4, logs)
        self.assertIn('default route is missing', logs[1])
        self.assertIn('default route is back', logs[2])
        self.assertIn('IPv6 is on.', logs[3])

    def test_advertiser_exits_immediately(self):
        phases, logs = self.simulate("""
ready
alive=no
for t in 90 92 94 96; do tick "$t"; done
alive=yes
tick 98
tick 100
""")
        self.assertEqual(phases, ['starting'] + ['failed']*3 + ['active']*2)
        self.assertEqual(len(logs), 3, logs)
        self.assertIn('advertisement service stopped', logs[0])
        self.assertIn('running again', logs[1])
        self.assertIn('IPv6 is on.', logs[2])

    def test_advertiser_cannot_restart(self):
        phases, logs = self.simulate("""
ready
tick 90
tick 92
alive=no
mv "$dir/config/dhcp" "$dir/config/old"
mkdir "$dir/config/dhcp"
for t in 94 96 98; do tick "$t"; done
rmdir "$dir/config/dhcp"
alive=yes
tick 100
tick 102
tick 104
""")
        self.assertEqual(phases, ['starting', 'active'] + ['failed']*4 + ['active']*2)
        self.assertEqual(len(logs), 4, logs)
        self.assertIn('IPv6 is on.', logs[0])
        self.assertIn('advertisement service stopped', logs[1])
        self.assertIn('advertisement configuration', logs[2])
        self.assertIn('running again', logs[3])

    def test_advertiser_mtu_change_is_intentional(self):
        phases, logs = self.simulate("""
ready
tick 90
tick 92
mtu=1400
tick 94
tick 96
""")
        self.assertEqual(phases, ['starting', 'active', 'starting', 'active'])
        self.assertEqual(logs, ['-t uf-six IPv6 is on.'])

    def test_advertiser_configuration_unavailable_on_open(self):
        phases, logs = self.simulate("""
ready
: > "$dir/config"
tick 90
tick 92
unlink "$dir/config"
tick 94
tick 96
tick 98
""")
        self.assertEqual(phases, ['failed']*3 + ['active']*2)
        self.assertEqual(len(logs), 3, logs)
        self.assertIn('advertisement configuration', logs[0])
        self.assertIn('running again', logs[1])
        self.assertIn('IPv6 is on.', logs[2])


if __name__ == '__main__':
    unittest.main()
