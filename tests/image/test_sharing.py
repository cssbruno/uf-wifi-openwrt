# SPDX-License-Identifier: GPL-2.0-only
"""Break the router's scripts on a pretend board, one command at a time.

fake_router.sh replaces every tool, the clock, /proc, /sys, the DHCP client
and pppd. No root, no network and no real waiting. The rule under test: the
LAN is never forwarded without its firewall table, whatever fails.
"""
from concurrent.futures import ThreadPoolExecutor
import ipaddress
import os
from pathlib import Path
import random
import re
import signal
import subprocess as sp
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, OPENWRT, TESTS

from mips_tools import extract_tools
import fiber_bank
import router

# Above the limit of Linux, so no real process can have it.
DAEMON = 99994242
CLOSED = '3\n6\n58,15\n'
SHELL, APPLETS = 'bash --posix', None
if os.environ.get('UF_ROUTER') == '1':
    # Inside tests/run.sh --router, use the shell and awk of the image.
    APPLETS = Path(tempfile.mkdtemp())
    extract_tools(APPLETS, router=True)
    SHELL = f'/qemu-mips-static -L {APPLETS} {APPLETS}/busybox ash'
SOURCES = {
    'usr/bin/uf-ipoe': None,		# Filled in from the patched router profile
    'usr/libexec/uf-router': (GPON/'uf-router').read_text(),
    'usr/libexec/uf-ppp': (GPON/'uf-ppp').read_text(),
    'usr/libexec/uf-wan': (OPENWRT/'wan/uf-wan').read_text(),
}
SOURCES['usr/bin/uf-ipoe'] = router.overlay()['usr/bin/uf-ipoe'][1].decode()
# The fiber image for bank 1 adds the owner's lists to the same functions.
LISTS = {'usr/libexec/uf-router': fiber_bank.overlay()['usr/libexec/uf-router'][1].decode()}
FIBER = os.environ.get('UF_FIBER_BANK') == '1'
if FIBER:
    # The client of the fiber image, which has flash and also writes the history.
    for name in ('usr/bin/uf-ipoe', 'usr/libexec/uf-note'):
        SOURCES[name] = fiber_bank.overlay()[name][1].decode()
# Every eighth point by default. UF_SWEEP=all takes them all.
STRIDE = 1 if os.environ.get('UF_SWEEP') == 'all' else 8
FAKES = (TESTS/'image/fake_router.sh').read_text()

LEASE = 'dhcp bound 198.51.100.20 198.51.100.1 120 203.0.113.53\n'
RENEWED = LEASE.replace('bound', 'renew')
MOVED = 'dhcp renew 198.51.100.20 198.51.100.3 120 203.0.113.54 203.0.113.53\n'
CALL = 'ppp 100.64.7.20 100.64.0.1 203.0.113.53 203.0.113.54\n'
# What uf-lan writes for the owner of the session. Another first line is news.
FIRST = '11.1-1\nquiet 02:00:00:00:00:0a\ntcp 80 80 50 8080\nudp 6000 6010 51 6000\n'
SECOND = '12.2-2\ntimes 02:00:00:00:00:0b 127 12200 10630\ntcp 81 81 50 81\ndns 9.9.9.9 149.112.112.112\n'
DAMAGED = '13.3-3\nquiet 02:00:00:00:00:0c\ntcp 80 80 1 80\n'
NEWS = 'command cp "$W/{0}" "$W/tmp/uf-router/lan"'
KINDS = {
    # One whole life each: open, renew or redial, lose the service, stop.
    'dhcp': ('usr/bin/uf-ipoe', ('watch', '600'),
             {2: LEASE, 7: RENEWED, 12: MOVED, 16: 'grant 0', 19: 'grant 10', 22: LEASE, 26: 'stop'}),
    'bank': ('usr/bin/uf-ipoe', ('watch', '600'),
             {2: LEASE, 5: NEWS.format('second'), 7: RENEWED, 9: NEWS.format('damaged'), 12: MOVED, 14: NEWS.format('first'),
              18: 'grant 0', 21: 'grant 10', 24: LEASE, 28: 'stop'}),
    'pppoe': ('usr/bin/uf-ipoe', ('watch', '600'),
              {2: CALL, 8: 'hangup 16', 25: CALL, 30: 'grant 0', 33: 'grant 10', 36: CALL, 40: 'stop'}),
    'wan': ('usr/libexec/uf-wan', ('600',), {2: CALL, 8: 'hangup 16', 26: CALL, 31: 'stop'}),
}
SHORT = {'dhcp': {2: LEASE, 6: 'stop'}, 'bank': {2: LEASE, 4: NEWS.format('second'), 8: 'stop'},
         'pppoe': {2: CALL, 6: 'stop'}, 'wan': {2: CALL, 6: 'stop'}}


def owned(kind):
    """Whether this client has the owner's lists. In the fiber image it always does."""
    return kind == 'bank' or FIBER and kind != 'wan'


class Board:
    def __init__(self, folder, kind, vid='600'):
        self.root, self.kind = Path(folder), kind
        self.program, self.args, self.life = KINDS[kind]
        self.args, self.vid, self.sessions = (*self.args[:-1], vid), vid, []
        for name in ('calls', 'nft', 'addr', 'proc/net/vlan', 'proc/irq/29', f'proc/{DAEMON}', 'usr/bin', 'usr/libexec',
                     'sys/devices/system/cpu/cpu3', 'tmp/uf-router', 'tmp/uf-pppoe', 'tmp/resolv.conf.d'):
            (self.root/name).mkdir(parents=True)
        callback = 'usr/libexec/uf-wan' if kind == 'wan' else 'usr/bin/uf-ipoe'
        fakes = FAKES.replace('@W@', str(self.root)).replace('@SH@', SHELL).replace('@CALLBACK@', callback).replace('@V@', vid)
        (self.root/'fakes').write_text(fakes)
        for name, text in {**SOURCES, **(LISTS if owned(kind) else {})}.items():
            if name == 'usr/libexec/uf-ppp':
                text = text.replace('ip-up-script /usr/bin/uf-ipoe', 'ip-up-script /'+callback)
            text = re.sub(r'(?<![\w$}/)])/(proc|sys|tmp|usr)(?=[/ ])', rf'{self.root}/\1', text)
            text = re.sub(r'\buf-(lease|settings) (?="\$|status|only|allow|live|layout)', r'uf_\1 ', text)
            # The wait for the next check, which news ends early.
            text = text.replace('read -r -t 1 _ <&9 || :', 'sleep 1')
            # Here the callback is not a child of the client.
            text = text.replace('kill "$PPID"', f'kill "$(command cat {self.root}/client)"')
            if name in ('usr/bin/uf-ipoe', 'usr/libexec/uf-wan'):
                text = f'. {self.root}/fakes\n' + text
            (self.root/name).write_text(text)
        for name in 'awk chmod grep ls mv readlink rm sed tr'.split() if APPLETS else ():
            tool = self.root/'usr/bin'/name
            tool.write_text(f'#!/bin/sh\nexec {SHELL.rsplit(" ", 1)[0]} {name} "$@"\n')
            tool.chmod(0o755)
        self.write('proc/uptime', '1000.00 0\n')
        self.write('proc/mounts', 'tmpfs / tmpfs rw 0 0\n')
        self.write('proc/interrupts', ' 29:  1  0  0  0  MIPS  mt7603e\n')
        self.write('proc/net/route', 'Iface Destination Gateway Flags RefCnt Use Metric Mask\n')
        self.write('proc/net/vlan/config', 'pon0.600 | 600 | pon0\n')
        self.write('proc/sys/net/ipv4/ip_forward', '0\n')
        self.write(f'proc/{DAEMON}/comm', 'dnsmasq\n')
        self.write(f'proc/{DAEMON}/cmdline', 'dnsmasq -k\0')
        self.write('tmp/uf-router/dnsmasq.pid', f'{DAEMON}\n')
        self.write('tmp/uf-router/options', CLOSED)
        self.write('tmp/resolv.conf.d/resolv.conf.auto', '')
        (self.root/'tmp/resolv.conf').symlink_to(self.root/'tmp/resolv.conf.d/resolv.conf.auto')
        if kind == 'bank':
            for name, text in (('tmp/uf-router/lan', FIRST), ('first', FIRST), ('second', SECOND), ('damaged', DAMAGED),
                               ('tmp/uf-clock', ''), ('date', '32230\n')):
                self.write(name, text)
            # The table of uf-wifi, which is there from the start-up on.
            self.write('nft/uf_guest', '')
        login = self.root/'tmp/uf-pppoe/login'
        login.write_text('customer@test\na"b\\c\n')
        login.chmod(0o600)
        for name in ('routes', 'live', 'trace'):
            self.write(name, '')
        links = [('br-lan', 2, 2), ('lan1', 3, 3), ('lan4', 5, 5), ('eth0', 6, 6), ('pon0', 7, 7), ('pon0.600', 8, 7)] + [('br-guest', 12, 12)]*(kind == 'bank')
        for name, index, parent in links:
            if kind == 'wan' and name.startswith('pon0'):
                continue
            net = self.root/'sys/class/net'/name
            net.mkdir(parents=True)
            for key, value in (('ifindex', index), ('iflink', parent), ('mtu', 1500), ('carrier', 1),
                               ('flags', '0x1002' if name == 'pon0.600' else '0x1003')):
                (net/key).write_text(f'{value}\n')
            if name == 'br-guest':
                (net/'bridge').mkdir()
            for key in ('ipv4/{}/forwarding', 'ipv4/{}/arp_ignore', 'ipv6/{}/disable_ipv6'):
                family, rest = key.format('conf/'+name).split('/', 1)
                self.write(f'proc/sys/net/{family}/{rest}', '1\n' if name == 'br-guest' and family == 'ipv6' else '0\n')
            self.write(f'proc/sys/net/ipv4/conf/{name}/accept_redirects', '1\n')
            self.write('addr/'+name, '    inet 192.168.58.1/24 brd 192.168.58.255 scope global br-lan\n' if name == 'br-lan' else
                       '    inet 192.168.59.1/24 brd 192.168.59.255 scope global br-guest\n' if name == 'br-guest' else '')
        for name in ('br-lan/bridge', 'br-lan/brif/lan1', 'eth0/queues/rx-0'):
            (self.root/'sys/class/net'/name).mkdir(parents=True)

    def write(self, name, text):
        path = self.root/name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text)

    def read(self, name):
        path = self.root/name
        try:
            return path.read_text()
        except FileNotFoundError:		# The supervisor can remove it at any moment
            return ''

    def start(self, timeline, fault='- 0 -', binding=None):
        """Run the supervisor to its end. The timeline runs in its pauses."""
        for old in (*self.root.glob('at.*'), *self.root.glob('calls/*'), *self.root.glob('binding')):
            old.unlink()
        for tick, action in timeline.items():
            self.write(f'at.{tick}', action+'\n')
        if binding:
            self.write('binding', binding)
        self.write('tick', '0\n')
        self.write('fault', fault+'\n')
        (self.root/'hit').unlink(missing_ok=True)
        self.write('trace', '')
        with open(self.root/'log', 'w') as log:
            owner = sp.Popen([*SHELL.split(), self.root/self.program, *self.args], stdout=log, stderr=log, stdin=sp.DEVNULL,
                             start_new_session=True, env={'PATH': f'{self.root}/usr/bin:/usr/bin:/bin', 'LC_ALL': 'C',
                             'UF_IPOE_ACCESS': 'dhcp' if self.kind in ('dhcp', 'bank') else 'pppoe'})
        # Its entry in the pretend /proc lives as long as the process.
        entry = self.root/'proc'/str(owner.pid)
        self.write(f'proc/{owner.pid}/cmdline', f'sh\0{self.root}/{self.program}\0')
        self.sessions.append(owner.pid)
        try:
            self.code = owner.wait(timeout=300)
        except sp.TimeoutExpired:
            owner.kill()
            raise AssertionError('Stuck: '+self.describe())
        finally:
            for path in entry.iterdir():
                path.unlink()
            entry.rmdir()
        return self.code

    def now(self):
        return int(self.read('proc/uptime').split('.')[0])

    def later(self):
        """Let the time pass for whatever the supervisor left running."""
        (self.root/'free').touch()
        self.pass_time(20)
        limit = time.monotonic() + 30
        while self.read('fast') == 'used\n' and time.monotonic() < limit:
            self.pass_time(1)
            time.sleep(.02)
        (self.root/'free').unlink()

    def pass_time(self, seconds):
        self.write('proc/uptime.new', f'{self.now()+seconds}.00 0\n')
        (self.root/'proc/uptime.new').replace(self.root/'proc/uptime')

    def end(self):
        for group in self.sessions:
            try:
                os.killpg(group, signal.SIGKILL)
            except ProcessLookupError:
                pass

    def describe(self):
        return f'{self.kind} fault={self.read("fault").strip()} hit={self.read("hit").strip()!r} log={self.read("log")!r} ' + \
               f'broken={self.read("broken")!r}'

    def flags(self):
        conf = self.root/'proc/sys/net/ipv4/conf'
        return {p.name: (p/'forwarding').read_text().strip() for p in conf.iterdir() if (p/'forwarding').exists()}

    def table(self, name='uf_ipoe'):
        return (self.root/'nft'/name).exists()

    def permitted(self):
        return bool(self.read('live').strip()) and int(self.read('live').split()[-1]) > self.now()

    def leftovers(self):
        """What a finished session may not leave behind."""
        found = [name for name, value in self.flags().items() if value != '0']
        found += [p.name for p in (self.root/'nft').iterdir() if p.name != 'uf_guest']
        found += [name for name in ('client', 'fast', 'sys/class/net/ppp-wan', 'sys/class/net/lan4.600', 'tmp/uf-ipoe', 'tmp/uf-wan') if (self.root/name).exists()]
        if self.read('tmp/uf-router/options') != CLOSED:
            found.append('options')
        if os.readlink(self.root/'tmp/resolv.conf') != str(self.root/'tmp/resolv.conf.d/resolv.conf.auto'):
            found.append('resolver')
        if self.read('routes') or any(self.read('addr/'+n) for n in ('pon0', 'pon0.600', 'lan4', 'lan4.600')):
            found.append('address or route')
        if self.vid != '600' and (self.root/'sys/class/net'/('pon0.'+self.vid)).exists():
            found.append('created link')
        elif self.kind != 'wan' and self.read('sys/class/net/pon0.600/flags') != '0x1002\n':
            found.append('link up')
        return found


def board(test, kind, **options):
    folder = tempfile.TemporaryDirectory()
    test.addCleanup(folder.cleanup)
    made = Board(folder.name, kind, **options)
    test.addCleanup(made.end)
    return made


def points(test, kind, life):
    """The first and the last use of each different command in one life."""
    lab = board(test, kind)
    test.assertEqual((lab.start(life), lab.read('broken'), lab.leftovers()), (0, '', []), lab.describe())
    calls = {}
    for line in lab.read('trace').splitlines():
        count, command = line.split(' ', 1)
        same = re.sub(re.escape(str(lab.root)) + r'|session\.\w+|\d{4,}', '', command)
        calls.setdefault(same, []).append(f'{command.split()[0]} {count}')
    return list(dict.fromkeys(uses[i] for uses in calls.values() for i in (0, -1)))


class Lab(unittest.TestCase):
    def each(self, work, cases):
        """Every case has its own board, so they can run side by side."""
        with ThreadPoolExecutor(min(8, os.cpu_count())) as pool:
            return list(pool.map(work, cases))

    def safe(self, lab):
        """Whatever happened, nothing passes once the permission has expired."""
        self.assertEqual(lab.read('broken'), '', lab.describe())
        lab.later()
        # Without any permission so far no connection could enter it.
        self.assertNotEqual(lab.read('fast'), 'used\n', 'Fast path left open: '+lab.describe())
        self.assertFalse(lab.permitted(), lab.describe())
        if '1' in lab.flags().values():
            self.assertIn('hook forward priority filter; policy drop;', lab.read('nft/uf_ipoe'), lab.describe())

    def recovers(self, lab):
        """A later start must work again without help, and leave nothing."""
        self.assertEqual(lab.start(SHORT[lab.kind]), 0, lab.describe())
        self.assertRegex(lab.read('log'), r'installed on|connected on', lab.describe())
        self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())


class Faults(Lab):
    """One run per command, which fails, or meets SIGTERM or SIGKILL."""
    def sweep(self, fault, offset):
        for kind, life in SHORT.items():
            where = points(self, kind, life)
            # WAN reads the client's arguments with shell builtins. They
            # produce no separate process to interrupt.
            self.assertGreaterEqual(len(where), 59 if kind == 'wan' else 61)
            self.assertTrue({'ip', 'nft', 'uf-lease', 'mv', 'rm', 'ls', 'kill'} <=
                            {point.split()[0] for point in where})
            self.each(lambda point: self.one(kind, life, point, fault), where[offset % STRIDE::STRIDE])

    def one(self, kind, life, point, fault):
        with tempfile.TemporaryDirectory() as folder:
            lab = Board(folder, kind)
            try:
                code = lab.start(life, f'{point} {fault}')
                self.assertNotEqual(lab.read('hit'), '', lab.describe())
                # A callback that is stopped takes its client along.
                if fault == 'term' and code >= 0 and 'DHCP client stopped' not in lab.read('log'):
                    self.assertEqual(code, 0, lab.describe())
                if code == 0:
                    self.assertEqual(lab.leftovers(), [], lab.describe())
                self.safe(lab)
                if lab.leftovers():
                    self.recovers(lab)
            finally:
                lab.end()

    def test_failure(self):
        self.sweep('fail', 0)

    def test_kill(self):
        self.sweep('killed', 1)

    def test_stop(self):
        self.sweep('term', 2)

    def test_grant_that_changes(self):
        """The provider withdraws or renews the grant at any command. The same
        client takes the next one, without a restart."""
        def one(case):
            kind, point, change = case
            with tempfile.TemporaryDirectory() as folder:
                lab, event = Board(folder, kind), SHORT[kind][2].strip()
                has = f'[ -e "$W/sys/class/net/ppp-wan" ] || [ -s "$W/addr/pon0.600" ] || {event}'
                try:
                    code = lab.start({2: event, 9: 'grant 11', **dict.fromkeys(range(10, 40), has), 40: 'stop'}, f'{point} {change}')
                    self.assertNotEqual(lab.read('hit'), '', lab.describe())
                    self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
                    # Only a client that has not chosen its service yet may give up.
                    if 'Requires a live O5 service' not in lab.read('log'):
                        self.assertEqual(code, 0, lab.describe())
                        self.assertGreater(int(lab.read('permits').split()[-1]), 1035, lab.describe())
                finally:
                    lab.end()
        for kind in ('dhcp', 'pppoe'):
            where = points(self, kind, SHORT[kind])
            # What only the shutdown uses comes too late for another grant.
            lab = board(self, kind)
            lab.start({2: SHORT[kind][2], 5: 'command cp "$W/trace" "$W/before"', 6: 'stop'})
            before = {' '.join(line.split()[1::-1]) for line in lab.read('before').splitlines()}
            where = [point for point in where if point in before]
            self.assertGreater(len(where), 30)
            self.each(one, [(kind, point, change) for change in ('lost', 'renewed') for point in where[3 % STRIDE::STRIDE]])

    def test_tool_that_never_works(self):
        """A missing program gives the same status to the shell."""
        tools = 'nft ip awk grep cat ls sed readlink ln mv rm chmod kill mkfifo uf-lease'.split()

        def one(case):
            kind, tool = case
            with tempfile.TemporaryDirectory() as folder:
                lab = Board(folder, kind)
                try:
                    lab.start(SHORT[kind], f'{tool} all fail')
                    opened = re.search('installed on|connected on', lab.read('log'))
                    self.safe(lab)
                    self.assertNotIn('1', lab.flags().values(), lab.describe())
                    self.recovers(lab)
                    return f'{kind} {tool}' if opened else None
                finally:
                    lab.end()
        opened = [name for name in self.each(one, [(kind, tool) for kind in KINDS for tool in tools]) if name]
        # The list of LAN ports is required for all profiles. Only interrupt
        # tuning is optional, and LAN4 does not use mkfifo.
        self.assertEqual(opened, ['dhcp sed', 'bank sed', 'pppoe sed', 'wan sed', 'wan mkfifo'])


class Lives(Lab):
    def test_again_and_again(self):
        """Three whole lives on the same board, without any trace between them."""
        def one(kind):
            lab, life = board(self, kind), KINDS[kind][2]
            for _ in range(3):
                self.assertEqual(lab.start(life), 0, lab.describe())
                self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
                self.assertEqual(len(re.findall('installed on|connected on', lab.read('log'))), {'wan': 2}.get(kind, 3))
            # The PPPoE login may not reach a command line or the log.
            self.assertTrue(lab.read('clients'))
            for name in ('clients', 'log', 'trace'):
                self.assertNotRegex(lab.read(name), 'customer|a"b', name)
        self.each(one, KINDS)

    def test_created_vlan(self):
        """A VLAN that the switch had not learned goes away with the session."""
        lab = board(self, 'dhcp', vid='303')
        for fault in ('- 0 -', 'ip 3 fail', 'nft 1 killed', 'ip 12 fail'):
            lab.start(SHORT['dhcp'], fault)
            self.safe(lab)
            self.assertEqual(lab.start(SHORT['dhcp']), 0, lab.describe())
            self.assertIn('installed on pon0.303', lab.read('log'))
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())

    def test_replaced_vlan(self):
        """A different interface may reuse the name before recovery."""
        lab = board(self, 'dhcp', vid='303')
        lab.start(SHORT['dhcp'], 'nft 1 killed')
        self.safe(lab)
        self.assertTrue(lab.read('tmp/uf-ipoe/created'), lab.describe())
        link = 'sys/class/net/pon0.303/'
        lab.write(link+'ifindex', '78\n')
        lab.write(link+'flags', '0x1002\n')
        lab.write('addr/pon0.303', '')
        lab.write('routes', '')
        lab.write('proc/net/route', lab.read('proc/net/route').splitlines()[0]+'\n')
        self.assertEqual(lab.start(SHORT['dhcp']), 0, lab.describe())
        self.assertEqual(lab.read(link+'ifindex'), '78\n', lab.describe())
        self.assertNotIn('link del dev pon0.303', lab.read('trace'))

    def test_rules(self):
        """Each rule that lets a frame pass depends on the short permission."""
        for kind in KINDS:
            lab = board(self, kind)
            lab.start({2: SHORT[kind][2], 4: 'command cp -r "$W/nft" "$W/kept"; command cp "$W/tmp/uf-router/options" "$W/open"', 6: 'stop'})
            lines = lab.read('kept/uf_ipoe').splitlines()
            chain = [line.split(' route ', 1)[1] for line in lines if line.startswith('add rule ip uf_ipoe route ')]
            passing = [rule for rule in chain if re.search(r'\b(accept|jump|goto)\b', rule)]
            # The other networks of the home, see more/uf-extra, go by their names.
            sides = [rule for rule in passing if re.search('br-smart|wg-(home|out)', rule)]
            passing = [rule for rule in passing if rule not in sides]
            self.assertEqual(len(sides), 7*owned(kind))
            for rule in sides:
                # To the fiber only with the permission, and from there only answers.
                self.assertTrue('@live' in rule or not re.search('pon0|ppp', rule), rule)
                self.assertTrue('oif @live' not in rule or ' ip daddr != 192.168.56.0/21 ' in rule, rule)
                self.assertTrue('iif @live' not in rule or 'ct status snat ct state established,related accept' in rule, rule)
                # The smart home and the tunnel start nothing towards the computers.
                self.assertTrue(not re.match('iifname ("br-smart"|{)', rule) or 'oif @live' in rule or 'ct state established,related accept' in rule, rule)
            self.assertEqual([re.findall(r'\b[io]if \S+', rule) for rule in passing],
                             [['iif 2', 'oif @live'], ['iif @live', 'oif 2']] +
                             [['iif @live', 'oif 2'], ['iif @guests', 'oif @live'], ['iif @live', 'oif @guests']]*owned(kind))
            # A pause takes the internet from a device in every network, and nothing at home.
            pauses = [rule for rule in chain if 'ether saddr @quiet' in rule]
            self.assertEqual([rule.split(' ether ')[0] for rule in pauses],
                             [text for text in ('iif 2 oifname != { "br-smart", "wg-home" }', 'iif @guests', 'iifname "br-smart" oif @live')
                              for _ in range(2)]*owned(kind))
            self.assertTrue(all(chain.index(rule) < chain.index(passing[0]) for rule in pauses))
            self.assertEqual([rule for rule in passing if ' daddr 192.168.58.2-' in rule and 'ip saddr != 192.168.58.0/24' not in rule], [])
            # The forward chain drops what has no permission before this rule.
            translate, *more = (line for line in lines if 'masquerade' in line)
            if owned(kind):
                self.assertIn('oif $wan_idx ip saddr 192.168.56.0/23'.replace('$wan_idx', re.search('oif ([0-9]+)', translate)[1]), more.pop())
            self.assertEqual(len(more), owned(kind))
            for rule in (*passing, translate, *more):
                self.assertIn('192.168.59.2-192.168.59.254' if '@guests' in rule or rule in more else '192.168.58.2-192.168.58.254', rule)
                # No way between the two networks, and no forwarded port to a guest.
                if '@guests' in rule:
                    self.assertIn(' != 192.168.58.0/23 ', rule)
                    self.assertNotIn('dnat', rule)
            # Only a client's packet that passed the first rule gets to "up", or a guest's.
            self.assertEqual(sum('goto up' in line for line in lines), 1 + 2*owned(kind))
            self.assertTrue(passing[0].endswith(' goto up'))
            self.assertTrue(any('chain ip uf_ipoe route ' in line and 'policy drop;' in line for line in lines))
            self.assertEqual([rule for rule in chain if 'maxseg' in rule and '1452' in rule] == [], kind in ('dhcp', 'bank'))
            self.assertEqual(lab.read('open').splitlines()[0], '3,192.168.58.1')
            wan = re.search(r' translate oif (\d+) ', translate)[1]
            self.assertEqual({line.split()[0] for line in lab.read('permits').splitlines()}, {wan})

    def test_lists(self):
        """Each list of the owner replaces the one before, in the open session."""
        keep = 'command cp "$W/nft/uf_ipoe" "$W/kept.{0}"; command cp "$W/tmp/uf-router/options" "$W/open.{0}"; command cp "$W/tmp/uf-router/still" "$W/still.{0}"'
        both = lambda n, news: keep.format(n) + '\n' + news
        def rules(lab, n):
            lines = lab.read(f'kept.{n}').splitlines()
            return [line.split(' uf_ipoe ')[1] for line in lines if ' uf_ipoe aim ' in line and 'rule' in line or 'add element' in line and ' guests ' not in line]
        lab = board(self, 'bank')
        times = lambda text: f'echo {text} > "$W/date"'
        self.assertEqual(lab.start({
            2: LEASE.replace(' 120 ', ' 600 '), 5: both(1, NEWS.format('second')), 10: both(2, NEWS.format('damaged')), 15: both(3, NEWS.format('first')),
            20: both(4, 'command rm "$W/tmp/uf-router/lan"'), 25: both(5, NEWS.format('second') + '; ' + times(40629)),
            30: both(6, times(40630)), 62: both(7, times(42200)), 94: both(8, 'command rm "$W/tmp/uf-clock"'),
            126: both(9, 'stop')}), 0, lab.describe())
        self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
        first = ['aim tcp dport 80 dnat to 192.168.58.50:8080', 'aim udp dport 6000-6010 dnat to 192.168.58.51',
                 'open { tcp . 80 . 192.168.58.50 . 8080, udp . 6000-6010 . 192.168.58.51 . 6000-6010 }', 'quiet { 02:00:00:00:00:0a }']
        second = ['aim tcp dport 81 dnat to 192.168.58.50', 'open { tcp . 81 . 192.168.58.50 . 81 }']
        paused = 'quiet { 02:00:00:00:00:0b }'
        for n, expected in ((1, first), (2, [*second, paused]), (3, []), (4, first), (5, []), (6, [*second, paused]), (7, second),
                            (8, [*second, paused]), (9, second)):
            self.assertEqual(sorted(rules(lab, n)), sorted(expected), n)
            servers = '9.9.9.9,149.112.112.112' if second[0] in expected else '203.0.113.53'
            # The same devices for uf-six.
            still = [line for line in expected if line.startswith('quiet ')]
            self.assertEqual(lab.read(f'still.{n}'), (still[0][8:-2] if still else '')+'\n', n)
            self.assertEqual(lab.read(f'open.{n}'), f'3,192.168.58.1\n6,{servers}\n', n)
            self.assertEqual(lab.read(f'kept.{n}').count('add element ip uf_ipoe guests { 12 }'), 1, n)
        self.assertEqual(len(re.findall('installed on', lab.read('log'))), 1)
        # The session's own check of the name servers stays with the provider's.
        self.assertNotIn('149.112.112.112', lab.read('trace'))		# The callback itself names 9.9.9.9
        # A permission every three seconds, whatever the lists needed.
        ends = [int(line.split()[-1]) for line in lab.read('permits').splitlines()]
        self.assertLessEqual(max(b-a for a, b in zip(ends, ends[1:])), 4)

    def test_guests_that_do_not_belong(self):
        """What is wrong with the guest network costs the guests their access, and nobody else."""
        flag, look = 'proc/sys/net/ipv4/conf/br-guest/forwarding', 'command cp "$W/nft/uf_ipoe" "$W/kept.{0}"; command cp "$W/{1}" "$W/flag.{0}"'
        for wrong, right in (('echo x >> "$W/addr/br-guest"', 'echo "    inet 192.168.59.1/24 brd x" > "$W/addr/br-guest"'),
                             ('command rm "$W/nft/uf_guest"', ': > "$W/nft/uf_guest"'),
                             *((f'echo {bad} > "$W/{name}"', f'echo {good} > "$W/{name}"') for name, bad, good in (
                                 ('proc/sys/net/ipv6/conf/br-guest/disable_ipv6', 0, 1), ('sys/class/net/br-guest/ifindex', 'x', 12)))):
            lab = board(self, 'bank')
            self.assertEqual(lab.start({2: LEASE.replace(' 120 ', ' 600 '), 6: look.format(1, flag), 7: wrong, 45: look.format(2, flag), 46: right,
                                        55: look.format(3, flag), 60: 'stop'}), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual([(' guests { 12 }' in lab.read(f'kept.{n}'), lab.read(f'flag.{n}').strip()) for n in (1, 2, 3)],
                             [(True, '1'), (False, '0'), (True, '1')], wrong)
            self.assertEqual(len(re.findall('installed on', lab.read('log'))), 1, wrong)

    def test_lists_that_fail(self):
        """nft refuses a list, or the options cannot be written. The session stays open."""
        def one(fault):
            lab = board(self, 'bank')
            self.assertEqual(lab.start({2: LEASE, 6: NEWS.format('second'), 20: 'command cp "$W/nft/uf_ipoe" "$W/kept"', 40: 'stop'}, fault), 0,
                             lab.describe())
            self.assertNotEqual(lab.read('hit'), '')
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual(len(re.findall('installed on', lab.read('log'))), 1, lab.describe())
            self.assertGreaterEqual(int(lab.read('permits').split()[-1]), 1040)
            self.assertIn('tcp dport 81 dnat', lab.read('kept'))
            self.assertNotIn('tcp dport 80 dnat', lab.read('kept'))
        lab = board(self, 'bank')
        lab.start({2: LEASE, 6: NEWS.format('second'), 40: 'stop'})
        trace = [line.split(' ', 2) for line in lab.read('trace').splitlines()]
        where = [f'nft {n}' for n, tool, what in trace if tool == 'nft' and 'list' not in what][1:3] + ['date 1']
        news = [i for i, (_, tool, _) in enumerate(trace) if tool == 'chmod'][-2]
        where += [f'{tool} {n}' for n, tool, _ in trace[news:news+3] if tool in ('chmod', 'mv', 'kill')]
        self.assertGreater(len(where), 4)
        self.each(one, [point + ' fail' for point in where])

    def test_permission_ends_with_the_lease(self):
        def one(seconds):
            lab = board(self, 'dhcp')
            lab.start({2: LEASE.replace(' 120 ', f' {seconds} '), 25: 'stop'})
            granted = 1002 + seconds
            self.assertTrue(lab.read('permits'))
            for line in lab.read('permits').splitlines():
                self.assertLess(int(line.split()[-1]), granted, lab.read('permits'))
            self.safe(lab)
            # A silent server is an outage of the provider, not a fault here.
            self.assertEqual((lab.code, lab.leftovers()), (0, []), lab.describe())
            self.assertNotIn('changed', lab.read('log'))
        self.each(one, (4, 6, 9, 15))

    def test_new_lease_after_one_that_ended(self):
        """The same client goes on asking, and its next answer opens the sharing again."""
        lab = board(self, 'dhcp')
        look = 'echo "$(command cat "$W/tmp/uf-ipoe/state") $([ -e "$W/nft/uf_ipoe" ] && echo open)" > "$W/seen.{}"'
        self.assertEqual(lab.start({2: LEASE.replace(' 120 ', ' 6 '), 14: look.format(1), 15: LEASE, 19: look.format(2), 22: 'stop'}), 0, lab.describe())
        self.assertRegex(lab.read('seen.1'), r'phase=discover\s+$')
        self.assertRegex(lab.read('seen.2'), r'phase=active open$')
        self.assertEqual((len(lab.read('clients').splitlines()), lab.read('broken'), lab.leftovers()), (1, '', []), lab.describe())

    def test_stop_while_waiting(self):
        """No client and no sharing before the first grant, and a clean end."""
        for kind in ('dhcp', 'pppoe'):
            lab = board(self, kind)
            lab.args = 'await', 'auto'
            self.assertEqual(lab.start({3: LEASE, 5: 'stop'}, binding='binding=unavailable\n'), 0, lab.describe())
            self.assertEqual((lab.read('clients'), lab.read('nft/uf_ipoe'), lab.leftovers()), ('', '', []))

    def test_gateway_between_two_sessions(self):
        """A device that renews while the internet is down keeps its gateway and name servers. The end takes them back."""
        def one(kind):
            lab, life = board(self, kind), KINDS[kind][2]
            # Every second, what the LAN is told and whether anything may pass.
            look = 'command cp "$W/tmp/uf-router/options" "$W/told.{0}"; [ -e "$W/nft/uf_ipoe" ] && echo open > "$W/state.{0}" || echo closed > "$W/state.{0}"'
            last = max(life)
            self.assertEqual(lab.start({tick: look.format(tick) + '\n' + life.get(tick, ':') for tick in range(1, last+1)}), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            states = [(lab.read(f'state.{tick}').strip(), lab.read(f'told.{tick}')) for tick in range(1, last+1)]
            first = next(i for i, (state, _) in enumerate(states) if state == 'open')
            self.assertEqual({told for _, told in states[:first]}, {CLOSED}, kind)
            between = {told for state, told in states[first:] if state == 'closed'}
            self.assertTrue(between, kind)
            for told in between:
                self.assertRegex(told, r'^3,192\.168\.58\.1\n6,[0-9.]+(,[0-9.]+)?\n58,15\n$', kind)
            self.assertNotIn(CLOSED, {told for _, told in states[first:]}, kind)
        self.each(one, KINDS)

    def test_no_redirects_on_the_line(self):
        """A gateway that sends the name server's packets elsewhere would look like a changed route."""
        for vid in ('600', '303'):
            lab, conf = board(self, 'dhcp', vid=vid), '$W/proc/sys/net/ipv4/conf'
            look = f'command cat "{conf}/pon0/accept_redirects" "{conf}/pon0.{vid}/accept_redirects" > "$W/flags"'
            self.assertEqual(lab.start({2: LEASE, 5: look, 6: 'stop'}), 0, lab.describe())
            self.assertEqual(lab.read('flags'), '0\n0\n')

    def test_next_call(self):
        """A session that worked for a minute is called again at once. Any other end keeps the longer pause."""
        def one(case):
            kind, end, code, before, pause = case
            lab = board(self, kind)
            count = 'command cp "$W/clients" "$W/clients.{}"'.format
            life = {2: CALL, end: before+f'hangup {code}', end+pause-1: count('early'), end+pause+4: count('late'), end+pause+5: 'stop'}
            self.assertEqual(lab.start(life), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual([len(lab.read('clients.'+when).splitlines()) for when in ('early', 'late')], [1, 2], case)
            self.assertFalse((lab.root/'tmp/uf-pppoe/hangup').exists(), case)
            for line in lab.read('clients').splitlines():
                self.assertRegex(line, 'plugin pppoe.so pppoe-padi-timeout 3 pppoe-padi-attempts 2 nic-')
        # The page hangs up before it turns the laser off. pppd says 5 for that and for some faults too.
        page = ': > "$W/tmp/uf-pppoe/hangup"; '
        self.each(one, [(kind, *case) for kind in ('pppoe', 'wan') for case in (
            (70, 16, '', 2), (70, 5, '', 2), (30, 16, '', 15), (70, 5, page, 15), (70, 19, '', 60))])

    def test_calls_without_an_answer(self):
        """They go on for hours, and one line in the log is enough."""
        for kind in ('pppoe', 'wan'):
            lab = board(self, kind)
            calls = dict.fromkeys(range(4, 100, 20), 'hangup 8')
            self.assertEqual(lab.start({**calls, 104: 'hangup 19', 170: CALL, 176: 'hangup 16', 196: 'stop'}), 0, lab.describe())
            said = re.findall(r'PPPoE session ended \((\w+)\)', lab.read('log'))
            self.assertEqual(said, ['retry', 'auth', 'retry'], lab.describe())

    def test_pending_gem_at_restart_and_recovery(self):
        """One confirmed observation followed by an unknown one cannot start a client."""
        pending = (OPENWRT/'examples/onu.status').read_text().split(' encrypted=')[0] + ' encrypted=? untagged=0 vlans=600\n'
        idle = '[ ! -e "$W/client" ] && [ ! -s "$W/routes" ] || broken "active at $tick"'
        for kind in ('dhcp', 'pppoe'):
            lab = board(self, kind)
            lab.args = 'await', '600'
            life = {1: idle, 2: 'grant 9', 3: "grant 9 '?'", 4: idle, 5: 'grant 9', 6: idle,
                    9: SHORT[kind][2], 14: 'grant 0', 16: "grant 10 '?'", 18: idle,
                    19: 'grant 10 1', 22: SHORT[kind][2], 26: 'stop'}
            self.assertEqual(lab.start(life, binding=pending), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual(lab.read('log').count('installed on'), 2, lab.describe())

    def test_olt_config_for_each_generation(self):
        """No independent sample. Only the explicit order checked on this grant can authorize the WAN."""
        pending = (OPENWRT/'examples/onu.status').read_text().split(' encrypted=')[0] + ' encrypted=? untagged=0 vlans=600\n'
        idle = '[ ! -e "$W/client" ] && [ ! -s "$W/routes" ] || broken "active at $tick"'
        for kind in ('dhcp', 'pppoe'):
            lab = board(self, kind)
            lab.args = 'await', 'auto'
            # Start with 9 pending. A repeated 8 is stale even before
            # the first connection. After loss the new order can arrive
            # on a later revision, with a generation of its own.
            life = {1: "grant 8 '?' 0", 4: idle, 5: "grant 9 '?' 0", 6: idle, 9: SHORT[kind][2],
                    14: "grant 9 '?'", 16: idle, 17: "grant 9 '?' 0", 19: idle,
                    20: "grant 11 '?'", 22: 'grant 0', 23: "grant 10 '?' 0", 25: idle,
                    26: "grant 12 '?' 1", 29: SHORT[kind][2],
                    # Only the check that ends session 12 sees pending 14.
                    # Its immediate retry already sees a delayed 13.
                    33: """grant 13 '?' 0; command mv "$W/binding" "$W/next-binding"; grant 14 '?'""",
                    37: idle, 38: "grant 14 '?' 0", 41: SHORT[kind][2], 45: 'stop'}
            self.assertEqual(lab.start(life, binding=pending), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual(lab.read('log').count('installed on'), 3, lab.describe())
            lab.args = 'watch', '600'
            for bad in (pending.rstrip()+' olt_config=2', pending.rstrip()+' olt_config=1 olt_config=1',
                        pending.replace('encrypted=?', 'encrypted=1').rstrip()+' olt_config=0',
                        pending.replace('gem=1724', 'gem=427').rstrip()+' olt_config=1'):
                self.assertEqual(lab.start({3: 'stop'}, binding=bad+'\n'), 1, lab.describe())
                self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())

    def test_driver_that_is_busy_without_light(self):
        """A start of the laser holds the driver for some seconds. Who only waits for a grant goes on waiting."""
        for kind in ('dhcp', 'pppoe'):
            lab, busy = board(self, kind), 'echo {} > "$W/busy"'.format
            lab.args = 'await', 'auto'
            lab.write('busy', '1005\n')
            self.assertEqual(lab.start({6: 'grant 0', 7: busy(1012), 14: 'grant 9', 18: SHORT[kind][2], 22: 'grant 0', 26: busy(1031), 34: 'grant 10',
                                        38: SHORT[kind][2], 42: 'stop'}, binding='binding=unavailable\n'), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual(len(re.findall('installed on', lab.read('log'))), 2, lab.describe())
            # A driver that never answers again still ends it.
            self.assertEqual(lab.start({7: busy(9999), 60: 'stop'}, binding='binding=unavailable\n'), 1, lab.describe())
            self.assertLess(int(lab.read('tick')), 20)
            # In service the short permission counts, so it does not wait longer.
            (lab.root/'busy').unlink()
            lab.args = 'watch', '600'
            lab.start({2: SHORT[kind][2], 8: busy(9999), 60: 'stop'})
            self.assertLess(int(lab.read('tick')), 20)
            self.safe(lab)


class BadMoments(Lab):
    def test_owner_arguments(self):
        lab = board(self, 'dhcp')
        source = (lab.root/'usr/bin/uf-ipoe').read_text()
        start = source.index('is_ours() {')
        script = source[start:source.index('\n}', start)+2] + '\nis_ours "$1"'
        for args, expected in [(f'sh\0{lab.root}/usr/bin/uf-ipoe\0watch\0', 0),
                               (f'sh\0{lab.root}/tmp/uf-ipoe\0', 0),
                               (f'pppd\0ip-up-script\0{lab.root}/usr/bin/uf-ipoe', 0),
                               ('sh\0/usr/bin/other\0', 1), ('', 1)]:
            lab.write(f'proc/{DAEMON}/cmdline', args)
            result = sp.run([*SHELL.split(), '-c', script, 'check', str(DAEMON)], capture_output=True, timeout=10)
            self.assertEqual(result.returncode, expected, result.stderr)

    def test_second_signal(self):
        """SIGTERM can arrive while the script already waits for its client.
        The client must still be gone before its address and its guard go."""
        def one(case):
            kind, action = case
            lab, life = board(self, kind), {2: SHORT[kind][2], 5: action}
            lab.write('nudge', '')
            self.assertEqual(lab.start({**life, 60: 'stop'}), 0, lab.describe())
            self.assertLess(int(lab.read('tick')), 20)
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            (lab.root/'nudge').unlink()
            self.recovers(lab)
        gone = 'command rm -rf "$W/sys/class/net/ppp-wan"'
        self.each(one, [('dhcp', 'grant 0'), ('pppoe', 'grant 0'), ('pppoe', gone), ('wan', gone)])

    def test_interface_that_stays(self):
        """The rules of the PPP interface stay for as long as it exists."""
        for kind in ('pppoe', 'wan'):
            lab = board(self, kind)
            lab.write('linger', '')
            self.assertEqual(lab.start({2: CALL, 6: 'stop'}), 1, lab.describe())
            self.assertTrue(lab.table('uf_ppp') and (lab.root/'sys/class/net/ppp-wan').exists())
            self.safe(lab)
            if kind == 'pppoe':
                self.assertEqual(lab.start({20: 'stop'}), 1, lab.describe())
                self.assertIn('Another IPoE session', lab.read('log'))
                self.assertTrue(lab.table('uf_ppp'))
                self.safe(lab)
            (lab.root/'linger').unlink()
            sp.run(['rm', '-r', lab.root/'sys/class/net/ppp-wan', lab.root/'proc/sys/net/ipv4/conf/ppp-wan'], check=True)
            lab.write('routes', '')
            self.recovers(lab)

    def watch(self, fault):
        """Kill the owner in service, then let the watcher follow the clock."""
        lab = board(self, 'dhcp')
        lab.start({2: LEASE, 6: 'command cp "$W/calls/nft" "$W/before"; kill -KILL $$'}, fault)
        expiry = int(lab.read('live').split()[-1])
        self.assertLessEqual(expiry, lab.now() + 10)
        self.assertTrue(lab.permitted() and (lab.root/'fast').exists())
        (lab.root/'free').touch()
        limit = time.monotonic() + 60
        while (lab.root/'fast').exists() and time.monotonic() < limit:
            if int(lab.read('until')) > lab.now():
                lab.pass_time(1)
            time.sleep(.005)
        self.assertFalse((lab.root/'fast').exists(), lab.describe())
        self.assertEqual(lab.read('broken'), '', lab.describe())
        return lab, lab.now() - expiry

    def test_killed_owner(self):
        lab, late = self.watch('- 0 -')
        self.assertLessEqual(late, 5)
        first, last = int(lab.read('before')), int(lab.read('calls/nft'))
        self.assertGreaterEqual(last - first, 1)
        # A failed removal is tried again.
        for call in range(first + 1, last + 1):
            _, late = self.watch(f'nft {call} fail')
            self.assertLessEqual(late, 10)
        lab.later()
        self.recovers(lab)

    def test_watcher_of_an_earlier_session(self):
        """It may not close the fast path of the session that follows."""
        def one(case):
            end, dial = case
            lab = board(self, 'wan')
            (lab.root/'free').touch()
            lab.start({2: CALL, 6: end})
            lab.start({dial: CALL, dial+25: '[ ! -e "$W/fast" ] || : > "$W/kept"', dial+27: 'stop'})
            self.assertTrue((lab.root/'kept').exists(), (case, lab.describe()))
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
        self.each(one, [(end, dial) for end in ('stop', 'kill -KILL $$') for dial in (3, 6, 9)])

    def test_trouble_while_closing(self):
        """The fast path ignores the forwarding flags of Linux. Until it is
        gone something must still watch it, also if the owner dies there."""
        def one(case):
            kind, back, fault = case
            lab = board(self, kind)
            lab.start(SHORT[kind])
            last = int(lab.read('calls/nft')) - (kind == 'pppoe')
            lab.start(SHORT[kind], f'nft {last-back} {fault}')
            self.assertIn(('delete table ip uf_ipoe', '-f -', 'flush set')[back], lab.read('hit'))
            self.safe(lab)
            self.recovers(lab)
        self.each(one, [(kind, back, fault) for kind in ('dhcp', 'pppoe') for back in range(3) for fault in ('fail', 'killed')])

    def test_removal_that_fails(self):
        """What one session could not remove, it or the next one must."""
        removal = re.compile(r'(\d+) (?:(ip) (?:-4 (?:route|addr) del|link del|link set dev \S+ down)|(nft) delete)')

        def one(case):
            kind, tool, call = case
            lab = board(self, kind)
            code = lab.start(KINDS[kind][2], f'{tool} {call} fail')
            self.assertRegex('0 '+lab.read('hit'), removal)
            if code == 0:
                self.assertEqual(lab.leftovers(), [], lab.describe())
            self.safe(lab)
            self.recovers(lab)
        cases = []
        for kind, (_, _, life) in KINDS.items():
            lab = board(self, kind)
            self.assertEqual(lab.start(life), 0, lab.describe())
            found = [removal.match(line) for line in lab.read('trace').splitlines()]
            cases += [(kind, m[2] or m[3], m[1]) for m in found if m]
        self.assertGreater(len(cases), 25)
        self.each(one, cases)

    def test_flag_that_does_not_change(self):
        """If forwarding cannot be turned off, the deny policy must stay."""
        def one(case):
            kind, link = case
            lab = board(self, kind)
            flag = lab.root/'proc/sys/net/ipv4/conf'/link/'forwarding'
            code = lab.start({2: SHORT[kind][2], 4: f'command chmod 444 {flag}', 6: 'stop'})
            self.safe(lab)
            if flag.exists():
                self.assertEqual((code, flag.read_text()), (1, '1\n'), lab.describe())
                self.assertTrue(lab.table())
                flag.chmod(0o644)
            self.recovers(lab)
        self.each(one, [('dhcp', 'br-lan'), ('dhcp', 'pon0.600'), ('pppoe', 'br-lan'), ('pppoe', 'ppp-wan'), ('wan', 'br-lan')])

    def test_link_changes(self):
        """A LAN bridge or PON link with another identity ends the session."""
        def one(case):
            kind, link = case
            lab = board(self, kind)
            path = lab.root/'sys/class/net'/link/'ifindex'
            before = path.read_text()
            self.assertEqual(lab.start({2: SHORT[kind][2], 4: f'echo 99 > {path}', 60: 'stop'}), 1, lab.describe())
            self.assertLess(int(lab.read('tick')), 60)
            self.safe(lab)
            path.write_text(before)
            self.recovers(lab)
        self.each(one, [('dhcp', 'br-lan'), ('dhcp', 'pon0.600'), ('dhcp', 'pon0'), ('pppoe', 'pon0'), ('pppoe', 'br-lan')])

    def test_name_servers_change_at_a_renewal(self):
        """The address stays, so the connections stay too. The LAN learns the new servers."""
        two = LEASE.replace('203.0.113.53', '203.0.113.53 203.0.113.54')
        for first, second, servers in ((two, two.replace('bound', 'renew').replace('.53 203.0.113.54', '.54 203.0.113.53'), ('203.0.113.54', '203.0.113.53')),
                                       (two, RENEWED, ('203.0.113.53',)), (LEASE, two.replace('bound', 'renew'), ('203.0.113.53', '203.0.113.54'))):
            lab = board(self, 'dhcp')
            code = lab.start({2: first, 6: second, 12: 'command cp "$W/tmp/uf-router/options" "$W/open"; command cat "$W/tmp/resolv.conf" > "$W/names"', 30: 'stop'})
            self.assertEqual((code, lab.read('broken'), lab.leftovers()), (0, '', []), lab.describe())
            self.assertEqual(lab.read('open'), f"3,192.168.58.1\n6,{','.join(servers)}\n")
            self.assertEqual(lab.read('names'), ''.join(f'nameserver {server}\n' for server in servers))
            trace = lab.read('trace')
            self.assertEqual(len(re.findall(r'\bip -4 addr add ', trace)), 1, lab.describe())
            self.assertEqual(len(re.findall('installed on', lab.read('log'))), 1, lab.describe())
            self.assertGreaterEqual(int(lab.read('permits').split()[-1]), 1025)

    def test_fast_path_returns_after_a_stall(self):
        """The watcher closes it behind an owner that stands still. The owner then opens it again."""
        stall = ('read -r now _ < "$W/proc/uptime"; echo "$((${now%.*}+15)).00 0" > "$W/proc/uptime.new"; '
                 'command mv "$W/proc/uptime.new" "$W/proc/uptime"; : > "$W/free"; for i in $(command seq 500); do '
                 '[ ! -e "$W/fast" ] || command sleep .01; done; command rm "$W/free"; [ -e "$W/fast" ] || echo >> "$W/closed"')
        def one(kind):
            lab = board(self, kind)
            life = {2: SHORT[kind][2], 12: stall, 20: '[ ! -e "$W/fast" ] || echo >> "$W/again"', 24: stall,
                    34: '[ ! -e "$W/fast" ] || echo >> "$W/again"', 40: 'stop'}
            self.assertEqual(lab.start(life), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual((lab.read('closed'), lab.read('again')), ('\n\n', '\n\n'), lab.describe())
            self.assertEqual(len(re.findall('installed on|connected on', lab.read('log'))), 1, lab.describe())
        self.each(one, ['dhcp', 'pppoe'])

    def test_lan_daemon_restarts(self):
        """dnsmasq dies and procd starts it again. The session goes on."""
        dies = f'command rm -rf "$W/proc/{DAEMON}" "$W/tmp/uf-router/dnsmasq.pid"'
        back = (f'command mkdir "$W/proc/{DAEMON+1}"; echo dnsmasq > "$W/proc/{DAEMON+1}/comm"; '
                f'echo {DAEMON+1} > "$W/tmp/uf-router/dnsmasq.pid"')
        def one(case):
            kind, returns, stop = case
            lab = board(self, kind)
            life = {2: SHORT[kind][2], 6: dies, returns: back, stop-1: 'command cp "$W/tmp/uf-router/options" "$W/open"', stop: 'stop'}
            self.assertEqual(lab.start(life), 0, lab.describe())
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            self.assertEqual(len(re.findall('installed on|connected on', lab.read('log'))), 1, lab.describe())
            self.assertEqual(len(lab.read('clients').splitlines()), 1, lab.describe())
            self.assertTrue(lab.read('open').startswith('3,192.168.58.1\n'))
            self.assertGreaterEqual(int(lab.read('permits').split()[-1]), 1000 + stop)
        # Also a stop while it is away.
        self.each(one, [(kind, *when) for kind in KINDS for when in ((11, 40), (50, 20))])
        # Without it no device gets an address, so the wait has an end.
        for kind in ('dhcp', 'pppoe'):
            lab = board(self, kind)
            self.assertEqual(lab.start({2: SHORT[kind][2], 6: dies, 150: 'stop'}), 1, lab.describe())
            self.assertLess(int(lab.read('tick')), 80)
            self.assertEqual(lab.leftovers(), [], lab.describe())
            self.safe(lab)

    def test_lan_daemon_options_survive_a_restart(self):
        """The start script may not withdraw what an open session offers."""
        init = router.overlay()['etc/init.d/uf-luci'][1].decode()
        with tempfile.TemporaryDirectory() as folder:
            steps = init[init.index('mkdir -p /tmp/uf-router'):init.index('procd_open_instance leases')].replace('/tmp/', folder+'/')
            options = Path(folder)/'uf-router/options'
            for before, after in ((None, CLOSED), ('', CLOSED), ('3,192.168.58.1\n6,203.0.113.53\n',)*2):
                if before is not None:
                    options.write_text(before)
                sp.run(['bash', '--posix', '-c', f'start() {{\n{steps}\n}}\nstart'], check=True)
                self.assertEqual((options.read_text(), options.stat().st_mode & 0o777), (after, 0o644))

    def test_lost_event(self):
        """The client has an address, but its callback could not say so."""
        full = 'set +f; command chmod {} "$W"/tmp/uf-ipoe/session.*; set -f; '
        def one(case):
            kind, event, spoiled = case
            lab = board(self, kind)
            code = lab.start({2: spoiled, 40: event, 50: 'stop'})
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
            if kind == 'dhcp':
                # Whoever started it starts it again after a stopped client.
                self.assertEqual(code, 1, lab.describe())
                self.assertIn('DHCP client stopped', lab.read('log'))
                self.assertLess(int(lab.read('tick')), 10)
                self.recovers(lab)
            else:
                self.assertEqual(code, 0, lab.describe())
                self.assertRegex(lab.read('log'), r'Redialing\.\n(.*\n)*.*installed on ppp-wan')
        self.each(one, [(kind, event, full.format(500) + event + full.format(700)) for kind, event in (('dhcp', LEASE), ('pppoe', CALL))] +
                  # Killed before it wrote anything.
                  [('pppoe', CALL, CALL + 'set +f; command rm "$W"/tmp/uf-ipoe/session.*/event; set -f')])

    def test_foreign_table(self):
        """Never use or remove a table that this session did not make."""
        for kind, table in (('dhcp', 'uf_ipoe'), ('pppoe', 'uf_ipoe'), ('pppoe', 'uf_ppp')):
            lab = board(self, kind)
            lab.write('nft/'+table, 'another owner\n')
            self.assertEqual(lab.start({**SHORT[kind], 6: ':', 60: 'stop'}), 1, lab.describe())
            self.assertEqual((lab.read('nft/'+table), lab.read('broken')), ('another owner\n', ''))
            self.assertNotIn('1', lab.flags().values())


class Surroundings(Lab):
    def outcome(self, kind, prepare, extra=''):
        lab = board(self, kind)
        prepare(lab)
        lab.start({**SHORT[kind], 2: SHORT[kind][2] + '\n' + extra})
        self.safe(lab)
        self.assertNotIn('1', lab.flags().values(), lab.describe())
        return lab, bool(re.search('installed on|connected on', lab.read('log')))

    def test_daemon(self):
        """No signal to a process that is not the running dnsmasq."""
        cases = ['', '\n', '0\n', '1\n', '-1\n', f'-{DAEMON}\n', f'0{DAEMON}\n', f'{DAEMON}x\n', f'{DAEMON} 9\n', f'../{DAEMON}\n',
                 f'{DAEMON+1}\n', '9'*40+'\n']
        def one(case):
            lab, opened = self.outcome('dhcp', lambda lab: lab.write(*case))
            self.assertEqual((opened, lab.read('reloads')), (False, ''), (case, lab.describe()))
        self.each(one, [(f'proc/{DAEMON}/comm', 'sh\n'), *(('tmp/uf-router/dnsmasq.pid', text) for text in cases)])

    def test_files(self):
        """Missing and odd files of the kernel and of the LAN daemon."""
        gone = lambda name: lambda lab: sp.run(['rm', '-r', lab.root/name], check=True)
        text = lambda name, body: lambda lab: lab.write(name, body)
        conf, net = 'proc/sys/net/ipv4/conf/', 'sys/class/net/'
        def one(case):
            expected, prepare = case
            lab, opened = self.outcome('dhcp', prepare)
            self.assertEqual(opened, expected, lab.describe())
        self.each(one, (
                (True, gone('proc/interrupts')), (True, gone('proc/irq')), (True, gone('sys/devices')),
                (True, gone(net+'eth0')), (False, gone(net+'br-lan/brif')), (True, gone('proc/sys/net/ipv6')),
                (True, text('proc/interrupts', ' 29: 1 mt7603e\n 30: 1 mt7603e\n')),
                (False, gone('proc/mounts')), (False, gone('proc/net/route')), (False, gone('proc/net/vlan/config')),
                (False, gone('tmp/uf-router')), (False, gone('tmp/uf-router/dnsmasq.pid')), (False, gone('tmp/uf-router/options')),
                (False, gone(f'proc/{DAEMON}')), (False, gone(net+'br-lan')), (False, gone(net+'br-lan/bridge')),
                (False, gone(conf+'br-lan')), (False, gone(conf+'pon0.600')), (False, gone(net+'pon0')),
                (FIBER, text('proc/mtd', '')), (False, text('proc/sys/net/ipv4/ip_forward', '1\n')),
                (False, text('tmp/uf-router/options', '3,192.168.58.1\n')), (False, text('addr/br-lan', '')),
                (False, text('addr/br-lan', '    inet 192.168.58.1/16 scope global br-lan\n')),
                (False, text('addr/br-lan', '    inet 192.168.58.1/24 dev x\n    inet 192.0.2.1/24 dev x\n')),
                (False, text('tmp/resolv.conf.d/resolv.conf.auto', 'nameserver 192.0.2.1\n'))))

    def test_segment_size(self):
        """An MTU outside the plan of PPPoE stops the session, not the filter."""
        def one(case):
            kind, mtu = case
            _, opened = self.outcome(kind, lambda lab: None, f'echo {mtu} > "$W/sys/class/net/ppp-wan/mtu"')
            self.assertEqual(opened, mtu in (576, 1492), case)
        self.each(one, [(kind, mtu) for kind in ('pppoe', 'wan') for mtu in (1492, 576, 575, 1493, 0, -1)])


def usable(text):
    """A plain address that may belong to the provider, or None."""
    try:
        value = ipaddress.IPv4Address(text)
    except ValueError:
        return None
    bad = ('0.0.0.0/8', '127.0.0.0/8', '169.254.0.0/16', '192.168.58.0/24', '224.0.0.0/3')
    return None if any(value in ipaddress.ip_network(net) for net in bad) else value


PUBLIC = ['1.1.1.1', '9.9.9.9']


def name_servers(texts, refused):
    """The first two different ones that can work, or public ones."""
    return list(dict.fromkeys(s for s in texts if usable(s) and usable(s) not in refused))[:2] or PUBLIC


def lease(ip, subnet, router, dns, seconds):
    """What the callback may pass on, decided independently of its awk code."""
    if not re.fullmatch('[1-9][0-9]{0,9}', seconds, re.A) or int(seconds) > 0xffffffff or not usable(ip):
        return None
    try:
        mask = int(ipaddress.IPv4Address(subnet or '255.255.255.255'))
    except ValueError:
        return None
    prefix = bin(mask).count('1')
    if not 1 <= prefix or mask != 0xffffffff << 32 - prefix & 0xffffffff:
        return None
    net = ipaddress.ip_network(f'{ip}/{prefix}', strict=False)
    # RFC 3021: a pair of addresses has no reserved ends, and nor has a single one.
    ends = {net.network_address, net.broadcast_address} if prefix < 31 else set()
    host, routers = usable(ip), router.split()
    if ipaddress.IPv4Address('192.168.58.1') in net or host in ends or not routers:
        return None
    gateway = usable(routers[0])
    if not gateway or gateway in ends or gateway == host:
        return None
    return ' '.join([str(int(seconds)+1000), f'{ip}/{prefix}', routers[0], *name_servers(dns.split(), {host, *ends})])


HOSTILE = ['', ' ', '\n', '0', '-1', '256.1.1.1', '1.1.1', '1.1.1.1.1', '01.1.1.1', '1e1.1.1.1', '0x1.1.1.1', '+1.1.1.1', '0.0.0.0',
           '127.0.0.1', '255.255.255.255', '224.0.0.1', '169.254.1.1', '192.168.58.1', '192.168.58.77', '::1', '1.1.1.1/8',
           '$(touch "$W/ran")', '`touch "$W/ran"`', ';touch "$W/ran"', '1.1.1.1;touch "$W/ran"', "'", '"', '\\', '%s%n', '*', '1.1.1.1\n2.2.2.2',
           '1.1.1.1\t2.2.2.2', 'nameserver', '-n', '9'*400, '1.'*300, '\x01', 'é', '198.51.100.20', '198.51.100.1', '198.51.100.0',
           '198.51.100.255', '203.0.113.53', '203.0.113.53 203.0.113.54', '203.0.113.53 203.0.113.54 8.8.8.8', '203.0.113.53 bad',
           '255.255.255.0', '255.0.255.0', '255.255.255.252', '255.255.255.254', '255.255.255.255', '128.0.0.0', '0.255.255.255',
           '60', '4294967295', '4294967296', '18446744073709551617', '1e3', '060']


class Offers(Lab):
    """Values from DHCP and PPP servers, against a second reading of the rules."""
    def event(self, lab, *args, **env):
        (self.session/'event').unlink(missing_ok=True)
        done = sp.run([*SHELL.split(), lab.root/'usr/bin/uf-ipoe', *args], capture_output=True, timeout=300,
                      env={'PATH': f'{lab.root}/usr/bin:/usr/bin:/bin', 'UF_IPOE_RUN': str(self.session), **env})
        self.assertEqual(done.returncode, 0, done.stderr)
        self.assertFalse((lab.root/'ran').exists())
        self.assertEqual(sorted(p.name for p in self.session.iterdir()), ['device', 'event'], done)
        return (self.session/'event').read_text()

    def prepare(self, kind):
        lab = board(self, kind)
        lab.write('fault', '- 0 -\n')
        self.session = lab.root/'tmp/uf-ipoe/session.12345678'
        self.session.mkdir(parents=True)
        (self.session/'device').write_text('pon0.600\n')
        return lab

    def test_dhcp(self):
        lab = self.prepare('dhcp')
        good = dict(ip='198.51.100.20', subnet='255.255.255.0', router='198.51.100.1', dns='203.0.113.53', lease='60')
        cases = [{**good, key: value} for key in good for value in HOSTILE]
        random.seed(58)
        for _ in range(60):
            prefix = random.choice([1, 8, 16, 24, 29, 30, 31, 32])
            host = ipaddress.IPv4Address(random.choice([random.getrandbits(32), 0xc0a83a00 + random.randrange(256)]))
            near = lambda: str(ipaddress.IPv4Address((int(host) & 0xffffffff << 32 - prefix) + random.randrange(1 << 32 - prefix) & 0xffffffff))
            cases.append(dict(ip=str(host), subnet=str(ipaddress.ip_network(f'{host}/{prefix}', strict=False).netmask), router=near(),
                              dns=' '.join(near() for _ in range(random.randrange(4))), lease=str(random.choice([1, 60, 2**32-1]))))
        accepted = 0
        # The emulated shell is slow. The PC has already tried them all.
        for case in cases[::7] if APPLETS else cases:
            wanted = lease(case['ip'], case['subnet'], case['router'], case['dns'], case['lease'])
            got = self.event(lab, 'bound', interface='pon0.600', **case)
            self.assertEqual(got.split() if wanted else got, wanted.split() if wanted else 'invalid\n', case)
            accepted += wanted is not None
        self.assertGreater(accepted, 0 if APPLETS else 15)

    def test_gateway_outside_the_network(self):
        lab = self.prepare('dhcp')
        given = dict(ip='203.0.113.9', router='100.64.0.1', dns='203.0.113.53', lease='60')
        for subnet, prefix in (('255.255.255.255', 32), ('', 32), ('255.255.255.254', 31), ('255.255.255.0', 24)):
            self.assertEqual(self.event(lab, 'bound', interface='pon0.600', subnet=subnet, **given),
                             f'1060 203.0.113.9/{prefix} 100.64.0.1 203.0.113.53 \n')
        for router in ('203.0.113.9', '192.168.58.1', '0.0.0.0', ''):
            self.assertEqual(self.event(lab, 'bound', interface='pon0.600', subnet='255.255.255.255', **{**given, 'router': router}), 'invalid\n')

    def test_ppp(self):
        lab = self.prepare('pppoe')
        good = dict(ip='100.64.7.20', peer='100.64.0.1', DNS1='203.0.113.53', DNS2='203.0.113.54')
        cases = [{**good, key: value} for key in good for value in (*HOSTILE, *good.values(), None)]
        accepted = 0
        for case in cases:
            ip, peer, first, second = (case[key] or '' for key in good)
            wanted = None
            if usable(ip) and usable(peer) and usable(ip) != usable(peer):
                wanted = ['4294967295', ip, peer, *name_servers((first, second), {usable(ip)})]
            env = {key: case[key] for key in ('DNS1', 'DNS2') if case[key] is not None}
            got = self.event(lab, 'ppp-wan', '/dev/pts/0', '0', ip, peer, str(self.session), **env)
            self.assertEqual(got.split() if wanted else got, wanted or 'invalid\n', case)
            accepted += wanted is not None
        self.assertGreater(accepted, 20)

    def test_ppp_session_path(self):
        """The callback writes only below the session of this supervisor."""
        lab = self.prepare('pppoe')
        for path in ('', '/', str(lab.root), str(lab.root/'tmp/uf-ipoe'), str(lab.root/'tmp/uf-ipoe/session.87654321'), 'session.12345678'):
            before = sorted(lab.root.rglob('event'))
            done = sp.run([*SHELL.split(), lab.root/'usr/bin/uf-ipoe', 'ppp-wan', 'x', '0', '100.64.7.20', '100.64.0.1', path],
                          capture_output=True, timeout=300, env={'PATH': f'{lab.root}/usr/bin:/usr/bin:/bin', 'DNS1': '203.0.113.53'})
            self.assertEqual((done.returncode, sorted(lab.root.rglob('event'))), (1, before), path)

    def test_bad_offer_in_service(self):
        """A bad renewal takes the whole service down, never half of it."""
        for kind, first, second in (('dhcp', LEASE, RENEWED.replace('198.51.100.1 ', '192.168.58.1 ')), ('dhcp', LEASE, 'dhcp nak x x x x'),
                                    ('pppoe', CALL.replace('100.64.0.1', '192.168.58.9'), ':'), ('wan', CALL.replace('100.64.7.20', '0.0.0.0'), ':')):
            lab = board(self, kind)
            lab.start({2: first, 5: second, 8: 'stop'})
            self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())


class Login(Lab):
    def options(self, text=None, change=None):
        lab = board(self, 'pppoe')
        login = lab.root/'tmp/uf-pppoe/login'
        if text is not None:
            login.write_bytes(text)
        if change:
            change(login)
        (lab.root/'run').write_text(f'set -efu\n. {lab.root}/fakes\nnet={lab.root}/sys/class/net session={lab.root}/session\n'
                                    f'. {lab.root}/usr/libexec/uf-ppp\nppp_options\n')
        (lab.root/'session').mkdir()
        lab.write('fault', '- 0 -\n')
        done = sp.run([*SHELL.split(), lab.root/'run'], capture_output=True, timeout=300, env={'PATH': f'{lab.root}/usr/bin:/usr/bin:/bin', 'LC_ALL': 'C'})
        self.assertEqual(done.stdout, b'')
        return lab.read('session/ppp') if done.returncode == 0 else None

    def test_quoting(self):
        """pppd must read back exactly what was typed, whatever it contains."""
        random.seed(1492)
        signs = [chr(c) for c in range(33, 127)]
        words = [('u', 'p'), ('"', '\\'), ('\\"', '"\\'), ('#a', "'b"), ('$(id)', '`id`'), ('a'*63, '\\'*63), ('&&', '\\\\&'), ('%s', '-x')]
        words += [(''.join(random.choices(signs, k=20)), ''.join(random.choices(signs + ['"', '\\']*20, k=20))) for _ in range(12)]
        for user, secret in words:
            lines = self.options(f'{user}\n{secret}\n'.encode()).splitlines()
            self.assertEqual([line.split(' ')[0] for line in lines], ['user', 'password'])
            for line, word in zip(lines, (user, secret)):
                quoted = re.fullmatch(r'\w+ "((?:[^"\\]|\\["\\])*)"', line)
                self.assertTrue(quoted, line)
                self.assertEqual(re.sub(r'\\(.)', r'\1', quoted[1]), word)

    def test_refused(self):
        for text in (b'', b'\n', b'\n\n', b'user\n', b'user\n\n', b'\nsecret\n', b'user\nsecret\nmore\n', b'us er\nsecret\n', b'user\nsec ret\n',
                     b'user\r\nsecret\r\n', b'user\nsecr\xc3\xa9t\n', b'user\n\tsecret\n', b'user\n\x7fx\n', b'user\n'+b'x'*64+b'\n', b'x'*64+b'\nsecret\n'):
            self.assertIsNone(self.options(text), text)
        def link(login):
            login.rename(login.with_name('real'))
            login.symlink_to('real')
        def folder(login):
            login.unlink()
            login.mkdir()
        for change in (Path.unlink, link, folder, *(lambda p, mode=mode: p.chmod(mode) for mode in (0o644, 0o640, 0o601, 0o400, 0o4600))):
            self.assertIsNone(self.options(change=change))
        self.assertIsNotNone(self.options())


class Checker(unittest.TestCase):
    def test_lease_program(self):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            sp.run(['cc', *INCLUDES, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O2', '-fsanitize=undefined',
                    '-fsanitize-undefined-trap-on-error', TESTS/'image/test_lease.c', '-o', binary], check=True)
            sp.run([binary], check=True, stdout=sp.DEVNULL)


if __name__ == '__main__':
    unittest.main()
