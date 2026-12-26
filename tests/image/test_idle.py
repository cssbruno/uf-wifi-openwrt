# SPDX-License-Identifier: GPL-2.0-only
"""What the router does without traffic: the lease helper and the seconds of its supervisors.

The helper is compiled for the PC and asks a real kernel, in a private network
namespace without any physical interface. The scripts run on synthetic files,
with a PATH that holds nothing but a stand-in for the helper.
"""
from pathlib import Path
import os
import shutil
import subprocess as sp
import sys
import tempfile
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON
import shared
import router

PRIVATE = ['unshare', '--user', '--map-root-user', '--net']
DNS = '203.0.113.53 203.0.113.54'
NETWORK = '''set -eu
index() { ip -o link show dev "$1" | cut -d: -f1; }
says() {
    want=$1 got=0
    shift
    "$LEASE" "$@" || got=$?
    [ "$got" = "$want" ] || { echo "Expected $want, not $got: $*"; exit 1; }
}
ip link set lo up
ip link add br-lan type bridge
ip addr add 192.168.58.1/24 dev br-lan
ip link set br-lan up
lan=$(index br-lan)
'''
ENDINGS = '''ip link add ppp-wan type veth peer name far
ip link set far up
ip link set ppp-wan up
wan=$(index ppp-wan)
ip addr add 100.64.7.20 peer 100.64.0.1/32 dev ppp-wan
ip route add default dev ppp-wan metric 600
'''


def namespaces():
    return bool(shutil.which('ip') and shutil.which('nft')) and not sp.run(
        [*PRIVATE, 'nft', 'list', 'tables'], capture_output=True).returncode


@unittest.skipUnless(namespaces(), 'Needs unprivileged network namespaces, iproute2 and nftables')
class Lease(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        folder = tempfile.TemporaryDirectory()
        cls.addClassCleanup(folder.cleanup)
        cls.tool = Path(folder.name)/'uf-lease'
        sp.run(['cc', '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-o', cls.tool, GPON/'uf-lease.c'], check=True)

    def network(self, script):
        done = sp.run([*PRIVATE, 'sh', '-c', NETWORK+script], env={**os.environ, 'LEASE': str(self.tool)},
                      capture_output=True, text=True, timeout=40)
        self.assertEqual(done.returncode, 0, done.stdout+done.stderr)
        return done.stdout

    def test_pppoe(self):
        good = f'ppp-wan "$wan" 100.64.7.20 100.64.0.1 {DNS}'
        self.network(ENDINGS + f'''
says 0 {good}
says 0 ppp-wan "$wan" 100.64.7.20 100.64.0.1 203.0.113.53
says 1 ppp-wan "$lan" 100.64.7.20 100.64.0.1 {DNS}
says 1 ppp-wan "$wan" 100.64.7.21 100.64.0.1 {DNS}
says 1 ppp-wan "$wan" 100.64.7.20 100.64.0.2 {DNS}
says 2 ppp-wan "$wan" 100.64.7.20/32 100.64.0.1 {DNS}
says 2 ppp-wan "$wan" 100.64.7.20 100.64.0.1
# A second address, a resolver on another path, and each wrong default route.
ip addr add 198.51.100.9/32 dev ppp-wan
says 1 {good}
ip addr del 198.51.100.9/32 dev ppp-wan
ip route add 203.0.113.54/32 via 192.168.58.7
says 1 {good}
ip route del 203.0.113.54/32
ip route add default via 192.168.58.7 metric 900
says 1 {good}
ip route del default metric 900
says 0 {good}
ip route del default
says 1 {good}
ip route add default dev ppp-wan metric 601
says 1 {good}
''')

    def test_dhcp(self):
        good = f'pon0.600 "$wan" 198.51.100.20/24 198.51.100.1 {DNS}'
        self.network(f'''
ip link add pon0 type veth peer name far
ip link set far up
ip link set pon0 up
ip link add link pon0 name pon0.600 type vlan id 600
ip link set pon0.600 up
wan=$(index pon0.600)
ip addr add 198.51.100.20/24 dev pon0.600
says 1 {good}
ip route add default via 198.51.100.1 dev pon0.600 metric 600
says 0 {good}
says 2 ppp-wan "$wan" 198.51.100.20/24 198.51.100.1 {DNS}
ip route add default dev lo metric 50
says 1 {good}
ip route del default dev lo
ip route replace default via 198.51.100.3 dev pon0.600 metric 600
says 1 {good}
ip route del default
ip route add default via 198.51.100.1 dev pon0.600 metric 599
says 1 {good}
''')

    def test_lan_address(self):
        self.network('''
says 0 only "$lan" 192.168.58.1/24
says 1 only "$lan" 192.168.58.1/25
says 1 only "$lan" 192.168.58.2/24
says 1 only 1 192.168.58.1/24
says 2 only 0 192.168.58.1/24
says 2 only "$lan" 192.168.58.1
ip addr add 10.58.58.1/24 dev br-lan
says 1 only "$lan" 192.168.58.1/24
ip addr flush dev br-lan
says 1 only "$lan" 192.168.58.1/24
''')

    def test_permission(self):
        """The same set as after nft's flush and add, and a watcher that ends soon after it."""
        self.network('''
set_of() { nft list set ip uf_ipoe live | sed -n 's/.*elements = //p' | sed 's/ expires [0-9a-z]*//g'; }
says 1 allow "$lan" 5
nft 'create table ip uf_ipoe; add set ip uf_ipoe live { type iface_index; flags timeout; timeout 10s; }'
nft 'add element ip uf_ipoe live { "lo" timeout 9s }'
for seconds in 3 10; do
    says 0 allow "$lan" "$seconds"
    mine=$(set_of)
    nft "flush set ip uf_ipoe live; add element ip uf_ipoe live { \\"br-lan\\" timeout ${seconds}s }"
    [ "$mine" = "$(set_of)" ] && [ "$mine" ]
done
for bad in 0 11 1s ''; do says 2 allow "$lan" "$bad"; done
for bad in '' 0 br-lan; do says 2 allow "$bad" 5; done
# Renewed for 7 s, so the watcher cannot stop before that.
says 0 allow "$lan" 7
start=$(date +%s%N)
says 0 live "$lan"
took=$((($(date +%s%N) - start) / 1000000))
[ "$took" -ge 6900 ] && [ "$took" -lt 9000 ] || { echo "Closed after $took ms"; exit 1; }
''')

    def test_watcher_ends_with_its_shell(self):
        self.network('''
nft 'create table ip uf_ipoe; add set ip uf_ipoe live { type iface_index; flags timeout; timeout 10s; }'
says 0 allow "$lan" 10
( "$LEASE" live "$lan"; : ) &
shell=$!
sleep 1
child=$(ps -o pid= --ppid "$shell" | tr -d ' ')
[ "$child" ] && kill -0 "$child"
kill "$shell"
sleep 1
if kill -0 "$child" 2>/dev/null; then echo 'The watcher outlived its shell'; exit 1; fi
''')


class Seconds(unittest.TestCase):
    def test_waiting_for_wan_cable(self):
        """Neither a missing carrier reading nor an unplugged cable needs a process on every tick."""
        source = (GPON.parent/'wan/uf-wan').read_text()
        functions = source[source.index('progress()'):source.index('\nacquire\n')]
        with tempfile.TemporaryDirectory() as folder:
            steps = '''
net=. port=. lock=. client= vid=600
lan_ready() { return 1; }
step
echo 0 > carrier
PATH=/nonexistent
hash -r
step
IFS= read -r message < state
[ "$message" = 'wan=v1 vid=600 phase=cable' ] && [ ! -e state.new ] || exit 1
PATH=/usr/bin:/bin
echo 1 > carrier
step
IFS= read -r message < state
[ "$message" = 'wan=v1 vid=600 phase=lan' ] || exit 2
'''
            done = sp.run(['/bin/sh', '-euc', functions+steps], cwd=folder, capture_output=True, text=True, timeout=10)
            self.assertEqual((done.returncode, done.stderr), (0, ''))

    """The supervisor may start only the helper while nothing changes."""

    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.root = Path(folder.name)
        write = self.write
        for link, index in (('pon0', 7), ('pon0.600', 8), ('ppp-wan', 9), ('br-lan', 3)):
            write(f'net/{link}/ifindex', f'{index}\n')
            write(f'conf/{link}/forwarding', '1\n')
        write('net/pon0.600/iflink', '7\n')
        (self.root/'net/br-lan/bridge').mkdir()
        write('vlan', 'pon0.600       | 600  | pon0\n')
        write('ip_forward', '0\n')
        write('uptime', '1000.95 1.00\n')
        write('opts/dnsmasq.pid', '77\n')
        write('77/comm', 'dnsmasq\n')
        write('opts/options', '3,192.168.58.1\n6,203.0.113.53,203.0.113.54\n')
        write('session/dns', 'nameserver 203.0.113.53\nnameserver 203.0.113.54\n')
        (self.root/'resolv.conf').symlink_to(self.root/'session/dns')
        binding = (EXAMPLES/'onu.status').read_text().split('untagged=')[0] + 'untagged=0 vlans=600'
        self.binding = binding
        write('status', f'{binding}\nguard=running last=none phase=5 trips=0\n'
                        'handoffs=v1 generation=9 600:8:1:1:0:0\n')
        write('bin/uf-lease', f'#!/bin/sh\necho "$1" >> {self.root}/log\n[ "$1" != status ] || while read -r line; '
                              f'do echo "$line"; done < {self.root}/status\n')
        (self.root/'bin/uf-lease').chmod(0o700)

    def write(self, name, text):
        path = self.root/name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def run_checks(self, steps, tools=()):
        source = router.overlay()['usr/bin/uf-ipoe'][1].decode()
        # The functions, without the arguments before and the owner after them.
        functions = source[source.index('same_link() {'):source.index('[ ! -e /proc/mtd ]')]
        shared = '\n'.join((GPON/name).read_text() for name in ('uf-router', 'uf-ppp'))
        text = shared + functions
        for before, after in (('/proc/sys/net/ipv4/ip_forward', 'ip_forward'), ('/proc/sys/net/ipv4/conf', 'conf'),
                              ('/proc/net/vlan/config', 'vlan'), ('/proc/uptime', 'uptime'),
                              ('/proc/$router_pid', '$router_pid'), ('/tmp/uf-router', 'opts')):
            self.assertIn(before, text)
            text = text.replace(before, after)
        for tool in tools:
            (self.root/'bin'/tool).symlink_to(shutil.which(tool))
        (self.root/'log').write_text('')
        start = f'''set -efu
net=net pon=net/pon0 resolver=resolv.conf session=session newline='
'
parent=7 idx=8 vid=600 dev=pon0.600 wan=ppp-wan wan_idx=9 held=0 access=pppoe tagged= approved=
binding='{self.binding}' address=100.64.7.20 gateway=100.64.0.1 dns1=203.0.113.53 dns2=203.0.113.54
expires=4294967295
'''
        # Set after the shared files, which start with their own values.
        ready = 'router_table=1 router_lan=3 router_guard=$$\n'
        done = sp.run([shutil.which('sh'), '-c', start+text+ready+steps], cwd=self.root,
                      env={'PATH': str(self.root/'bin')}, capture_output=True, text=True, timeout=10)
        return done, (self.root/'log').read_text().split()

    first = 'check_service 1 0 || exit 3\n'
    second = first + 'router_due=0\nlease_current && router_refresh || exit 4\n'

    def test_only_the_helper_runs(self):
        # The first look at a link and at a record may use grep and awk. The
        # helper is the only program in the second folder.
        (self.root/'only').mkdir()
        shutil.copy2(self.root/'bin/uf-lease', self.root/'only/uf-lease')
        done, log = self.run_checks(self.first + 'PATH=$PWD/only\nhash -r\n' + self.second + self.first*2,
                                    ('grep', 'awk'))
        self.assertEqual((done.returncode, done.stderr), (0, ''))
        self.assertEqual(log, ['status', 'status', 'ppp-wan', 'only', 'allow', 'status', 'status'])

    def test_every_change_is_noticed(self):
        """Each change comes after a good second, so no remembered answer may hide it."""
        status = (self.root/'status').read_text()
        lines = status.splitlines()
        cases = {
            'nothing': (0, 'status', status),
            'grant': (3, 'status', status.replace('generation=9', 'generation=10')),
            'no grant': (3, 'status', f'binding=unavailable\n{lines[1]}\nhandoffs=unavailable\n'),
            'guard': (3, 'status', status.replace('guard=running last=none', 'guard=blocked last=signal')),
            'link down': (3, 'status', status.replace('600:8:1:1:0:0', '600:8:0:0:0:0')),
            'other link': (3, 'status', status.replace('600:8:', '600:11:')),
            'an address': (3, 'status', status.replace('600:8:1:1:0:0', '600:8:1:1:1:0')),
            'left over': (3, 'status', status.replace('600:8:1:1:0:0', '600:8:1:1:0:1')),
            'two lines': (3, 'status', '\n'.join(lines[:2])+'\n'),
            'four lines': (3, 'status', status+'more\n'),
            'global forwarding': (3, 'ip_forward', '1\n'),
            'new VLAN link': (3, 'net/pon0.600/ifindex', '12\n'),
            'moved VLAN link': (3, 'net/pon0.600/iflink', '6\n'),
            'new PON link': (3, 'net/pon0/ifindex', '12\n'),
            'bridged': (3, 'net/pon0/master', ''),
            'PPP link': (4, 'net/ppp-wan/ifindex', '10\n'),
            'resolver': (4, 'session/dns', 'nameserver 203.0.113.53\n'),
            'extra resolver': (4, 'session/dns', 'nameserver 203.0.113.53\nnameserver 203.0.113.54\nnameserver 192.0.2.1'),
            'LAN link': (4, 'net/br-lan/ifindex', '4\n'),
            'LAN options': (4, 'opts/options', '3\n6\n58,15\n'),
            'LAN forwarding': (4, 'conf/br-lan/forwarding', '0\n'),
            'WAN forwarding': (4, 'conf/ppp-wan/forwarding', '0\n'),
        }
        for name, (code, path, text) in cases.items():
            with self.subTest(name):
                self.setUp()
                self.write('changed', text)
                change = f'read -r nothing < changed || :\ncat changed > {path}\n'
                done, _ = self.run_checks(self.second + change + self.second, ('grep', 'awk', 'cat'))
                self.assertEqual(done.returncode, code, done.stderr)
        with self.subTest('resolver link'):
            self.setUp()
            self.write('other', 'nameserver 203.0.113.53\nnameserver 203.0.113.54\n')
            done, _ = self.run_checks(self.second + 'ln -sf other resolv.conf\n' + self.second, ('grep', 'awk', 'ln'))
            self.assertEqual(done.returncode, 4, done.stderr)

    def test_lan_daemon_may_come_back(self):
        """procd restarts it within seconds. Only a longer absence is a change."""
        away = 'read -r nothing < changed || :\ncat changed > 77/comm\n' + self.second
        later = 'read -r now rest < uptime\necho "$((${now%.*} + SECONDS_AWAY)).00 1.00" > uptime\n' + self.second
        for seconds, code in ((59, 0), (60, 4)):
            with self.subTest(seconds):
                self.setUp()
                self.write('uptime', '1000.00 1.00\n')
                self.write('changed', 'other\n')
                done, _ = self.run_checks(self.second + away + later.replace('SECONDS_AWAY', str(seconds)), ('grep', 'awk', 'cat'))
                self.assertEqual(done.returncode, code, done.stderr)

    def test_expired_lease(self):
        for end, code in ((1002, 0), (1001, 4), (1000, 4), (999, 4)):
            # One second is left at 1002, and the permission needs that much.
            with self.subTest(end):
                self.setUp()
                self.write('uptime', '1000.00 1.00\n')
                lease = f'''access=dhcp wan=pon0.600 wan_idx=8 address=198.51.100.20/24 gateway=198.51.100.1 expires={end}
router_due=0
lease_current && router_refresh || exit 4
'''
                done, log = self.run_checks(lease, ('grep', 'awk'))
                self.assertEqual(done.returncode, code, done.stderr)
                self.assertEqual('allow' in log, code == 0)


class Worker(unittest.TestCase):
    """The VLAN worker of the router images looks at the same links every 5 s."""

    def test_quiet_pass(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            for name, text in {'net/pon0/ifindex': '17', 'net/pon0/onu_vlans': 'live=1 untagged=0 other=0 101=5',
                               'net/pon0.600/iflink': '17', 'net/pon0.600/ifindex': '18', 'net/pon0.600/flags': '0x1002',
                               'net/pon0.101/iflink': '17', 'net/pon0.101/ifindex': '19', 'net/pon0.101/flags': '0x1002',
                               'table': 'pon0.600 | 600 | pon0\npon0.101 | 101 | pon0', 'run/managed': ' 101:19'}.items():
                path = root/name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text+'\n')
            source = shared.vlan_worker().replace('/sys/class/net', 'net').replace('/tmp/uf-luci', 'run')
            source = source.replace('/proc/net/vlan/config', 'table')
            functions = source[:source.rindex('\nwhile :; do\n')+1]
            steps = '''reconcile || exit 3
PATH=/nonexistent
hash -r
reconcile || exit 4
read -r line < run/active && [ "$line" = '600 101' ] || exit 5
echo 0x1003 > net/pon0.101/flags
reconcile && exit 6
echo 0x1002 > net/pon0.101/flags
reconcile || exit 7
echo 'live=1 untagged=0 other=0 101=6' > net/pon0/onu_vlans
reconcile || exit 8
# A link with another index was replaced, and is looked up again.
PATH=/usr/bin:/bin
echo 20 > net/pon0.101/ifindex
reconcile || exit 9
[ "$tagged" = " 600:18 101:20" ] || exit 11
echo 21 > net/pon0.101/ifindex
printf '%s\n' 'pon0.600 | 600 | pon0' 'pon0.101 | 102 | pon0' > table
reconcile && exit 10
exit 0
'''
            done = sp.run(['/bin/sh', '-c', functions+steps], cwd=root, env={'PATH': '/usr/bin:/bin'},
                          capture_output=True, text=True, timeout=10)
            self.assertEqual(done.returncode, 0, done.stderr)


if __name__ == '__main__':
    unittest.main()
