# SPDX-License-Identifier: GPL-2.0-only
"""The owner's lists for the LAN against the kernel of this computer: forwarded
ports, paused devices, and the fixed addresses that dnsmasq gives.

The functions come from the fiber image. Two devices, the provider and the
router have a private network each. Needs nft, ip, unshare and dnsmasq, but no
root, image or hardware.
"""
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT

import fiber_bank
from test_flows import DEV, LAN, OFFLOADED, PEER, WAN, Agent, Peer, Router, connections, ip, nft, sysctl, until

DESK, TV, SPARE = '192.168.58.50', '192.168.58.101', '192.168.58.150'
GATE = '198.51.100.1'		# Where the provider's own connections come from
MACS = {'desk': '02:00:00:00:00:0a', 'tv': '02:00:00:00:00:0b'}
FILES = fiber_bank.overlay()
# As uf-settings would keep it.
GAME, DISK = 't:5000:5000:50:80:47', 'b:6000:6005:50:6000:'


class Box(Agent):
    """A computer that answers with its own name, and keeps connections by name."""
    def __init__(self, name, link, addresses, mac=None):
        super().__init__()
        self.name, self.link, self.open, self.heard, self.others = name, link, {}, [], []
        ip('link', 'set', 'lo', 'up')
        if mac:
            ip('link', 'set', link, 'address', mac)
        ip('link', 'set', link, 'up')
        for address in addresses:
            ip('addr', 'add', address, 'dev', link)

    def listen(self, port, proto='tcp', address=''):
        sock = socket.socket(type=socket.SOCK_STREAM if proto == 'tcp' else socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        sock.bind((address, port))
        if proto == 'tcp':
            sock.listen()
        self.events.register(sock, 1, self.accept if proto == 'tcp' else self.datagram)

    def accept(self, server):
        sock, source = server.accept()
        self.others.append(sock)
        self.events.register(sock, 1, lambda _: self.reply(sock, source, server.getsockname()[1]))

    def reply(self, sock, source, port):
        try:
            data = sock.recv(4096)
        except OSError:
            data = b''
        if not data:
            self.events.unregister(sock)
            return
        self.heard.append(data.decode())
        try:
            sock.send(f'{self.name} {port} {source[0]} {data.decode()}'.encode())
        except OSError:
            pass  # The other side ended meanwhile. The next look finds that

    def datagram(self, sock):
        data, source = sock.recvfrom(4096)
        self.heard.append(data.decode())
        sock.sendto(f'{self.name} {sock.getsockname()[1]} {source[0]} {data.decode()}'.encode(), source)

    def connect(self, name, address, port, proto='tcp', source=None, limit=5):
        sock = socket.socket(type=socket.SOCK_STREAM if proto == 'tcp' else socket.SOCK_DGRAM)
        sock.settimeout(limit)
        if source:
            sock.bind((source, 0))
        try:
            sock.connect((address, port))
        except OSError as error:
            return type(error).__name__
        self.open[name] = sock
        return 'open'

    def say(self, name, text, limit=5):
        """The answer to this text, or nothing."""
        sock = self.open[name]
        end = time.monotonic()+limit
        got = ''
        try:
            sock.send(text.encode())
            while text not in got and time.monotonic() < end:
                sock.settimeout(max(.01, end-time.monotonic()))
                got += sock.recv(4096).decode()
        except OSError:
            pass
        return got if text in got else None

    def tell(self, name, text):
        """Only send, as a stream without answers does."""
        try:
            self.open[name].send(text.encode())
        except OSError:
            pass

    def took(self):
        self.turn(.3)
        heard, self.heard = self.heard, []
        return heard

    def push(self, text):
        """To everyone who connected here, without being asked."""
        for sock in self.others:
            try:
                sock.send(text.encode())
            except OSError:
                pass

    def hears(self, name, text, limit=5):
        sock, got, end = self.open[name], '', time.monotonic()+limit
        while text not in got and time.monotonic() < end:
            sock.settimeout(max(.01, end-time.monotonic()))
            try:
                got += sock.recv(4096).decode()
            except OSError:
                break
        return text in got

    def move(self, old, new):
        ip('addr', 'add', new+'/24', 'dev', self.link)
        ip('addr', 'del', old+'/24', 'dev', self.link)
        ip('route', 'replace', 'default', 'via', LAN)

    def route(self, to):
        ip('route', 'replace', *to.split())

    def pings(self, address):
        """The raw request and its answer, since ping needs more rights than this."""
        sysctl('ipv4/ping_group_range', '0 0')
        with socket.socket(type=socket.SOCK_DGRAM, proto=socket.IPPROTO_ICMP) as sock:
            sock.settimeout(3)
            sock.sendto(struct.pack('>BBHHH', 8, 0, 0, 1, 1)+b'x'*8, (address, 0))
            try:
                return len(sock.recv(100)) > 0
            except OSError:
                return False

    def lease(self, wanted=None, known=None, limit=5):
        """One DHCP conversation: [address given or refused, its options]."""
        raw = bytes.fromhex(MACS[self.name].replace(':', ''))
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_BINDTODEVICE, self.link.encode())
            sock.bind(('', 68))
            sock.settimeout(limit)

            def ask(kind, *options):
                body = struct.pack('>BBBBIHH16s16s', 1, 1, 6, 0, 7, 0, 0x8000, bytes(16), raw) + bytes(192) + b'\x63\x82\x53\x63'
                body += bytes([53, 1, kind]) + b''.join(options) + bytes([55, 3, 3, 6, 51, 255])
                sock.sendto(body.ljust(300, b'\0'), ('255.255.255.255', 67))
                data = sock.recv(2000)
                found, rest = {}, data[240:]
                while rest and rest[0] != 255:
                    if rest[0]:
                        found[rest[0]] = rest[2:2+rest[1]]
                        rest = rest[2+rest[1]:]
                    else:
                        rest = rest[1:]
                return found[53][0], socket.inet_ntoa(data[16:20]), found
            try:
                if not known:
                    kind, known, found = ask(1, *([bytes([50, 4])+socket.inet_aton(wanted)] if wanted else []))
                    assert kind == 2
                    server = [bytes([54, 4])+found[54]]
                else:
                    server = []
                kind, address, found = ask(3, bytes([50, 4])+socket.inet_aton(known), *server)
            except TimeoutError:
                return ['silence', None]
        return [address if kind == 5 else 'refused' if kind == 6 else kind,
                ','.join(socket.inet_ntoa(found[6][i:i+4]) for i in range(0, len(found.get(6, b'')), 4))]


class Lab:
    def __init__(self, folder):
        self.lab = folder
        script = folder/'uf-router'
        text = FILES['usr/libexec/uf-router'][1].decode()
        assert text.count('/tmp/uf-clock') == 1
        script.write_text(text.replace('/tmp/uf-clock', str(folder/'clock')))
        # The settings program, for uf-lan. "date" is the clock on the wall.
        snapshot = f'''[ ! -e {folder}/broken ] || exit 1
# The flash stays silent from the reading of "mute" on.
[ ! -e {folder}/deaf ] || exit 1
if [ -e {folder}/mute ] && [ "$(cat {folder}/mute)" = "$2" ]; then : > {folder}/deaf; exit 1; fi
[ "$1" != status ] || exit 0
[ "$*" = "get lan" ] || exec cat "{folder}/kept.$2"
for name in devices forwards dns; do cat {folder}/kept.$name 2>/dev/null || echo; done'''
        for name, body in (('uf-settings', snapshot),
                           ('date', f'exec cat {folder}/date')):
            (folder/name).write_text(f'#!/bin/sh\n{body}\n')
            (folder/name).chmod(0o755)
        (folder/'logger').write_text(f'#!/bin/sh\necho "$*" >> {folder}/said\n')
        (folder/'net').mkdir()
        for name in ('uf-lan', 'uf-guard', 'uf-drop'):
            text = FILES[f'usr/libexec/{name}'][1].decode()
            for old, new in (('/tmp/uf-router', str(folder)), ('/usr/libexec/uf-guard', folder/'uf-guard'), ('/usr/libexec/uf-drop', folder/'uf-drop'),
                             ('/etc/uf-drop', folder/'drop-home'), ('/tmp/uf-clock', folder/'drop-clock'), ('PATH=/usr/sbin', f"PATH={folder/'net' if name == 'uf-drop' else folder}:/usr/sbin")):
                assert old in text or name != 'uf-lan' or 'drop' in old or 'clock' in old, old
                text = text.replace(old, str(new))
            (folder/name).write_text(text)
            (folder/name).chmod(0o755)
        (folder/'logger').chmod(0o755)
        self.router = Router(folder, script, ('lan1', 'lan2'))
        self.run = self.router.run

    def keep(self, **fields):
        for name, value in fields.items():
            (self.lab/f'kept.{name}').write_text(value+'\n' if value else '')
            if not value:
                (self.lab/f'kept.{name}').unlink()
        assert sp.run(['sh', self.lab/'uf-lan'], timeout=10).returncode == 0

    def apply(self, **fields):
        self.keep(**fields)
        self.refresh()

    def refresh(self):
        self.run('router_due=0; router_refresh && hold')

    def clock(self, text):
        (self.lab/'date').write_text(f'#!/bin/sh\necho {text}\n')
        self.run('router_look=0; router_due=0; router_refresh && hold')


def fast(port, source=None):
    """Check the original source too when several devices share a destination."""
    return any(flags & OFFLOADED for _, original, _, flags in connections()
               if original[3] == port and (source is None or original[0] == source))


def ruleset():
    return sp.check_output(['nft', '-s', 'list', 'table', 'ip', 'uf_ipoe'], text=True, timeout=10)


def forwarding(lab, desk, tv, provider):
    for port in (80, 81, 5000):
        desk.listen(port=port)
    desk.listen(port=6003, proto='udp')
    provider.listen(port=7000)
    provider.listen(port=7000, proto='udp', address=PEER)
    # The panel of the router itself, on every address.
    panel = socket.create_server(('', 443), backlog=8)
    closed = lambda port, address=WAN, **more: provider.connect(name='try', address=address, port=port, limit=1, **more) != 'open'

    # Before the session there is neither a table nor a way in.
    lab.keep(forwards=f'{GAME},{DISK}')
    assert closed(5000) and not desk.took()
    lab.run('lease '+WAN+' 600; router_open && hold')
    assert provider.connect(name='game', address=WAN, port=5000) == 'open'
    # The device sees who called, and the port inside is another one.
    assert provider.say(name='game', text='one') == f'desk 80 {GATE} one'
    assert provider.say(name='game', text='two')
    until(lambda: fast(5000), 'forwarded connection in the fast path')
    provider.connect(name='disk', address=WAN, port=6003, proto='udp')
    for text in ('three', 'four', 'five'):
        assert provider.say(name='disk', text=text) == f'desk 6003 {GATE} {text}'
    until(lambda: fast(6003), 'forwarded datagrams in the fast path')
    assert tv.connect(name='out', address=PEER, port=7000) == 'open'
    assert tv.say(name='out', text='six') == f'provider 7000 {WAN} six' and tv.say(name='out', text='seven')
    until(lambda: fast(7000), 'connection of a device in the fast path')

    # Nothing else is open: other ports, the numbers inside, the router itself.
    for port in (80, 81, 443, 5001, 5999, 6006):
        assert closed(port), port
    provider.route(to=f'{LAN}/32 via {WAN}')
    provider.route(to=f'192.168.58.0/24 via {WAN}')
    for address in (LAN, DESK, '192.168.58.255', '192.168.58.0'):
        for port in (80, 443, 5000):
            assert closed(port, address), (address, port)
    # A sender with an address of the LAN is a liar.
    provider.route(to='local 192.168.58.77/32 dev lo')
    assert closed(5000, source='192.168.58.77') and closed(6003, proto='udp', source='192.168.58.77') is False
    provider.tell(name='try', text='liar')
    assert 'liar' not in desk.took()
    # Even a rule that should never exist does not lead to the router.
    for target in (LAN, '192.168.58.255', '255.255.255.255'):
        nft(f'insert rule ip uf_ipoe aim tcp dport 4430 dnat to {target}:443')
        nft(f'add element ip uf_ipoe open {{ tcp . 4430 . {target} . 443 }}')
        assert closed(4430), target
        nft('flush chain ip uf_ipoe aim')
    panel.setblocking(False)
    try:
        panel.accept()
        raise AssertionError('The provider reached the panel')
    except BlockingIOError:
        pass
    print('Forwarded ports work and use the fast path. Nothing else answers from outside.')

    # Another list. The flows of the rule that is gone stop, both ways, and the
    # others go on through the same connections. The session stays open.
    lab.run('router_applied=x; router_due=0; router_refresh && hold')
    before = [row[1:3] for row in connections() if row[1][3] in (6003, 7000)]
    lab.apply(forwards=DISK)
    desk.took()
    assert provider.say(name='game', text='gone', limit=1) is None and 'gone' not in desk.took()
    desk.push(text='pushed')
    assert not provider.hears(name='game', text='pushed', limit=1)
    assert closed(5000)
    assert provider.say(name='disk', text='still') and tv.say(name='out', text='still')
    assert provider.say(name='disk', text='still2') and tv.say(name='out', text='still2')
    assert [row[1:3] for row in connections() if row[1][3] in (6003, 7000)] == before
    until(lambda: fast(6003) and fast(7000), 'the others back in the fast path')
    # The same port to another device: only the new target counts.
    lab.apply(forwards='t:5000:5000:50:81:')
    assert provider.say(name='disk', text='over', limit=1) is None
    assert provider.say(name='game', text='gone too', limit=1) is None
    assert provider.connect(name='game', address=WAN, port=5000) == 'open'
    assert provider.say(name='game', text='new') == f'desk 81 {GATE} new'
    print('Changing the list stops the removed flows only, without a new session.')

    # A new name is no change for the rules, so nobody leaves the fast path.
    provider.say(name='game', text='again')
    assert tv.say(name='out', text='again') and tv.say(name='out', text='again2')
    until(lambda: fast(5000) and fast(7000), 'both connections in the fast path')
    lab.apply(forwards='t:5000:5000:50:81:4e6577')
    assert fast(5000) and fast(7000)

    # The watcher has closed the fast path. A change may not open it again
    # without a new watcher.
    lab.run('router_slow')
    lab.run('router_lists; router_openings= router_aim=; router_apply')
    assert 'flowtable' not in ruleset() and closed(5000)
    lab.run('router_read; router_look=0; kill $router_guard; wait $router_guard 2>/dev/null; router_due=0; router_refresh && hold')
    assert 'flowtable' in ruleset()

    # Without its owner the permission ends for forwarded connections too.
    provider.connect(name='game', address=WAN, port=5000)
    assert provider.say(name='game', text='a') and provider.say(name='game', text='b')
    until(lambda: fast(5000), 'connection in the fast path again')
    lab.run('lease '+WAN+' 9; nft flush set ip uf_ipoe live; router_due=0; router_refresh')
    until(lambda: 'flowtable' not in ruleset(), 'end of the permission', 30)
    desk.took()
    assert provider.say(name='game', text='late', limit=1) is None and closed(5000) and not desk.took()
    desk.push(text='late too')
    assert not provider.hears(name='game', text='late too', limit=1)
    lab.run('router_close')
    assert closed(5000) and not desk.took()
    print('The permission of the session also ends forwarded connections.')

    # What does not belong in the file costs the lists, never the session.
    lab.run('lease '+WAN+' 600; router_open && hold')
    for wrong in ('tcp 5000 5000 1 443', 'tcp 5000 5000 255 80', 'tcp 5000 5000 50 80; flush ruleset', 'tcp 5000 5000 50 80 9',
                  'what 1', 'tcp', 'tcp 5000 $(reboot) 50 80', ''):
        (lab.lab/'lan').write_text(f'{wrong}-tag\ntcp 5000 5000 50 80\n{wrong}\n')
        lab.refresh()
        assert 'dnat' not in ruleset().split('chain aim')[1].split('}')[0] and closed(5000), wrong
    # Right by itself, but the kernel refuses ranges that overlap.
    (lab.lab/'lan').write_text('double\nquiet 02:00:00:00:00:0b\ntcp 5000 5004 50 5000\ntcp 5003 5008 50 5003\n')
    for _ in range(4):
        lab.refresh()
    assert closed(5000) and closed(5006) and '02:00:00:00:00:0b' in ruleset()
    assert desk.connect(name='alive', address=PEER, port=7000) == 'open'
    lab.apply(forwards=GAME)
    assert not closed(5000)
    (lab.lab/'broken').touch()
    sp.run(['nft', 'destroy', 'table', 'ip', 'uf_guard'], check=True)
    assert sp.run(['sh', lab.lab/'uf-lan']).returncode == 1
    # The usual protections do not depend on the flash.
    assert 'chain' in sp.check_output(['nft', 'list', 'table', 'ip', 'uf_guard'], text=True)
    (lab.lab/'broken').unlink()
    lab.refresh()
    assert not closed(5000)
    print('A damaged list opens nothing and closes no session.')


def pausing(lab, desk, tv, provider):
    entry = lambda paused, times='': f'02000000000b:::{paused}:{times}' if paused or times else ''
    lab.apply(devices='', forwards='t:9000:9000:101:9000:')
    tv.listen(port=9000)
    assert desk.connect(name='out', address=PEER, port=7000) == tv.connect(name='out', address=PEER, port=7000) == 'open'
    tv.connect(name='stream', address=PEER, port=7000, proto='udp')
    for text in ('one', 'two'):
        assert desk.say(name='out', text=text) and tv.say(name='out', text=text) and tv.say(name='stream', text=text)
    until(lambda: fast(7000, DESK) and fast(7000, TV), 'connections in the fast path')
    provider.took()

    lab.apply(devices=entry(1))
    assert tv.say(name='out', text='held', limit=1) is None and tv.say(name='stream', text='held', limit=1) is None
    assert not provider.took(), 'A paused device still reaches the provider'
    # The other way too, once the device showed its address.
    provider.push(text='down')
    assert not tv.hears(name='out', text='down', limit=1)
    assert provider.connect(name='tv', address=WAN, port=9000, limit=1) != 'open'
    # A new address does not help, the LAN still works, and so do the others.
    tv.move(old=TV, new=SPARE)
    assert tv.connect(name='new', address=PEER, port=7000, limit=1) != 'open'
    assert tv.pings(address=LAN) and tv.pings(address=DESK)
    assert desk.say(name='out', text='three') and desk.say(name='out', text='four')
    tv.move(old=SPARE, new=TV)
    lab.apply(devices='')
    assert tv.say(name='out', text='back', limit=15) and tv.say(name='stream', text='back')
    assert tv.say(name='out', text='back2')
    until(lambda: fast(7000, TV), 'released device in the fast path')
    print('A paused device loses the internet at once, whatever its address, and keeps the LAN.')

    # Mondays, Wednesdays and Fridays from 22:00 to 6:30 of the next day.
    lab.apply(devices=entry(0, '1522000630'))
    free = lambda: tv.connect(name='try', address=PEER, port=7000, limit=1) == 'open'
    lab.clock('12300')
    assert free(), 'The hours counted before the clock was set'
    (lab.lab/'clock').touch()
    for moment, paused in (('12300', True), ('12159', False), ('12200', True), ('20000', True), ('20629', True), ('20630', False),
                           ('22300', False), ('32359', True), ('60100', True), ('61200', False), ('70100', False), ('10100', False),
                           ('52200', True), ('10800', False), ('40808', False), ('nonsense', False), ('99999', False)):
        lab.clock(moment)
        assert free() != paused, moment
    # Within one day, and the whole day.
    lab.apply(devices=entry(0, '7f08001730'))
    for moment, paused in (('30759', False), ('30800', True), ('31729', True), ('31730', False), ('70900', True)):
        lab.clock(moment)
        assert free() != paused, moment
    lab.apply(devices=entry(0, '4000000000'))
    for moment, paused in (('72359', True), ('70000', True), ('10000', False), ('62359', False)):
        lab.clock(moment)
        assert free() != paused, moment
    lab.apply(devices='')
    assert free()
    print('Paused hours follow the clock over midnight, only once it is set, and also after a jump.')
    lab.run('router_close')


def addresses(lab, desk, tv):
    """The command line of the image with this computer's dnsmasq."""
    init = FILES['etc/init.d/uf-luci'][1].decode()
    words = re.search(r'/usr/libexec/uf-dhcp (.*?)\n    procd', init, re.S)[1].replace('\\\n', ' ')
    words = re.sub('/tmp/(uf-router/)?', f'{lab.lab}/', words).split()
    assert f'--dhcp-hostsfile={lab.lab}/hosts' in words
    lab.router.daemon.kill()
    lab.router.daemon.wait()
    (lab.lab/'dnsmasq.pid').unlink()
    lab.keep(devices='', dns='')
    (lab.lab/'options').write_text('3,192.168.58.1\n6,203.0.113.53\n')
    daemon = sp.Popen([shutil.which('dnsmasq') or '/usr/sbin/dnsmasq', *words, '--no-daemon'], stderr=sp.PIPE, text=True)
    # In the foreground it stays the user that it is here, and writes no pid.
    (lab.lab/'dnsmasq.pid').write_text(f'{daemon.pid}\n')
    try:
        until(lambda: tv.lease(limit=4)[0] != 'silence', 'dnsmasq')
        first, servers = tv.lease()
        assert re.fullmatch(r'192[.]168[.]58[.](1\d\d|2[0-4]\d)', first) and servers == '203.0.113.53', (first, servers)
        assert tv.lease(known=first)[0] == first
        # With a fixed address the old one ends at the next renewal, not before.
        lab.keep(devices='02000000000b:60:5456:0:')
        time.sleep(.3)
        assert daemon.poll() is None
        assert tv.lease(known=first)[0] == 'refused'
        assert tv.lease()[0] == '192.168.58.60' and tv.lease(known='192.168.58.60')[0] == '192.168.58.60'
        # Nobody else gets that address, also when asking for it.
        assert desk.lease(wanted='192.168.58.60')[0] not in ('192.168.58.60', 'silence')
        # An address that another device still holds waits for its lease.
        held = desk.lease()[0]
        lab.keep(devices=f'02000000000b:{held.split(".")[3]}::0:')
        time.sleep(.3)
        assert tv.lease()[0] not in (held, 'silence')
        assert desk.lease(known=held)[0] == 'refused'
        lab.keep(devices='')
        time.sleep(.3)
        assert tv.lease()[0].startswith('192.168.58.')
        print('dnsmasq gives the fixed addresses after a signal, without a restart.')
    finally:
        daemon.terminate()
        said = daemon.communicate(timeout=10)[1]
        assert 'bad' not in said and 'cannot' not in said, said


def home(script=__file__):
    """The router's network with two devices and the provider."""
    assert socket.if_nameindex() == [(1, 'lo')], 'Expected a private network'
    ip('link', 'set', 'lo', 'up')
    sysctl('ipv4/ip_forward', 0)
    ip('link', 'add', 'br-lan', 'type', 'bridge', 'forward_delay', '0')
    ip('addr', 'add', LAN+'/24', 'dev', 'br-lan')
    ip('link', 'set', 'br-lan', 'up')
    desk, tv, provider = (Peer(name, links, script) for name, links in (
        ('desk', ('lan1', 'port')), ('tv', ('lan2', 'port')), ('provider', ('pon0', 'olt0'))))
    for port in ('lan1', 'lan2'):
        ip('link', 'set', port, 'master', 'br-lan')
    ip('link', 'add', 'link', 'pon0', 'name', DEV, 'type', 'vlan', 'id', '600')
    ip('link', 'set', DEV, 'up')
    for box in (desk, tv):
        box.route(to=f'default via {LAN}')
    return desk, tv, provider


def main():
    desk, tv, provider = home()
    with TemporaryDirectory() as folder:
        lab = Lab(Path(folder))
        lab.router.address(WAN)
        forwarding(lab, desk, tv, provider)
        pausing(lab, desk, tv, provider)
        addresses(lab, desk, tv)


def start(main, script, kind=Box):
    role = sys.argv[1] if len(sys.argv) > 1 else ''
    if role in ('desk', 'tv', 'provider'):
        assert sys.stdin.readline() == 'go\n'
        if role == 'provider':
            ip('link', 'set', 'olt0', 'up')
            ip('link', 'add', 'link', 'olt0', 'name', 'olt0.600', 'type', 'vlan', 'id', '600')
            kind(role, 'olt0.600', [GATE+'/24', PEER+'/32']).serve()
        else:
            kind(role, 'port', [(DESK if role == 'desk' else TV)+'/24'], MACS[role]).serve()
    elif role == 'private':
        main()
    else:
        for tool in ('nft', 'ip', 'unshare'):
            if not shutil.which(tool):
                raise SystemExit(f'This test needs {tool}')
        raise SystemExit(sp.call(['unshare', '--user', '--map-root-user', '--net', '--mount', '--pid', '--fork',
                                  '--kill-child', '--mount-proc', sys.executable, '-B', script, 'private']))


if __name__ == '__main__':
    start(main, __file__)
