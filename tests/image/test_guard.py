# SPDX-License-Identifier: GPL-2.0-only
"""The protections of the home network against the kernel of this computer.

uf-guard of the fiber image loads the rules next to those of the session. A
device that does what a virus or a prying neighbor would, a normal one and the
provider have a private network each. Needs nft, ip, unshare and dnsmasq, but
no root, image or hardware.
"""
import json
from pathlib import Path
import re
import socket
import struct
import subprocess as sp
from tempfile import TemporaryDirectory
import time

from test_lists import DESK, GATE, MACS, TV, Box, Lab, fast, home, start
from test_flows import LAN, PEER, WAN, ip, sysctl, until


class Prying(Box):
    def frame(self, kind, body, to='ffffffffffff'):
        with socket.socket(socket.AF_PACKET, socket.SOCK_RAW) as sock:
            sock.bind((self.link, 0))
            sock.send(bytes.fromhex(to + MACS[self.name].replace(':', '')) + kind.to_bytes(2, 'big') + body)

    def claim(self, address, to):
        """Say to everyone that this address belongs to this device."""
        own = bytes.fromhex(MACS[self.name].replace(':', ''))
        self.frame(0x0806, struct.pack('>HHBBH', 1, 0x0800, 6, 4, 2) + own + socket.inet_aton(address) + own + socket.inet_aton(to))

    def false(self, kind):
        """What only a router sends: the answer of a DHCP server, or the news of an IPv6 router."""
        udp = lambda a, b: struct.pack('>HHHH', a, b, 8+240, 0) + bytes(240)
        if kind == 'dhcp':
            head = struct.pack('>BBHHHBBH4s4s', 0x45, 0, 20+248, 0, 0, 64, 17, 0, socket.inet_aton(TV), b'\xff'*4)
            total = sum(struct.unpack('>10H', head))
            total = ~(total + (total >> 16)) & 0xffff
            return self.frame(0x0800, head[:10] + total.to_bytes(2, 'big') + head[12:] + udp(67, 68))
        proto, body = (17, udp(547, 546)) if kind == 'dhcp6' else (58, bytes([134 if kind == 'router' else 137]) + bytes(39))
        self.frame(0x86dd, struct.pack('>IHBB', 6 << 28, len(body), proto, 255) + bytes.fromhex('fe80'+'0'*27+'b') +
                   bytes.fromhex('ff02'+'0'*27+'1') + body, '333300000001')

    def ears(self):
        self.ear = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(3))
        self.ear.bind((self.link, 0))

    def news(self):
        """Frames from the other device since the last look."""
        self.turn(.3)
        self.ear.setblocking(False)
        got = []
        try:
            while True:
                data = self.ear.recv(2048)
                if data[6:12] == bytes.fromhex(MACS['tv'].replace(':', '')):
                    got.append(data[12:14].hex())
        except BlockingIOError:
            return got

    def neighbor(self, address):
        return sp.check_output(['ip', 'neigh', 'show', address], text=True)

    def crowd(self, address, port, senders, each):
        """How many connections open when many addresses call at once."""
        sysctl('ipv4/ip_nonlocal_bind', 1)
        ip('route', 'add', 'local', '198.18.0.0/24', 'dev', 'lo')
        socks = []
        for number in range(senders*each):
            sock = socket.socket()
            sock.setblocking(False)
            sock.bind((f'198.18.0.{1+number%senders}', 0))
            sock.connect_ex((address, port))
            socks.append(sock)
        time.sleep(.7)
        opened = 0
        for sock in socks:
            try:
                sock.getpeername()
                opened += 1
            except OSError:
                pass
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
            sock.close()
        return opened

    def segment(self, address, port, flags):
        """One TCP segment that belongs to nothing."""
        with socket.socket(socket.AF_INET, socket.SOCK_RAW, socket.IPPROTO_TCP) as sock:
            sock.bind((PEER, 0))
            body = struct.pack('>HHIIBBHHH', 20000+flags, port, 1, 1, 5 << 4, flags, 8192, 0, 0)
            total = sum(struct.unpack('>16H', socket.inet_aton(PEER)+socket.inet_aton(address)+struct.pack('>HH', 6, 20)+body))
            total = ~((total & 0xffff)+(total >> 16)) & 0xffff
            sock.sendto(body[:16]+total.to_bytes(2, 'big')+body[18:], (address, 0))

    def many(self, address, port, count):
        """As many new connections as possible, each with one datagram."""
        for _ in range(count):
            with socket.socket(type=socket.SOCK_DGRAM) as sock:
                sock.sendto(b'x', (address, port))

    def spread(self, port, count, net='203.0.114', first=1):
        """Call one port at one address after the other, like a virus that looks for victims."""
        for number in range(first, first+count):
            with socket.socket() as sock:
                sock.setblocking(False)
                sock.connect_ex((f'{net}.{number}', port))

    def look(self, count):
        """Ask for the hardware address of every device at home."""
        own = bytes.fromhex(MACS[self.name].replace(':', ''))
        for number in range(2, 2+count):
            self.frame(0x0806, struct.pack('>HHBBH', 1, 0x0800, 6, 4, 1) + own + socket.inet_aton(TV) + bytes(6) + socket.inet_aton(f'192.168.58.{number}'))


def networks(*names, records=None, more=''):
    """A list as The Spamhaus Project writes it."""
    return ''.join(f'{{"cidr":"{name}","sblid":"SBL{n}","rir":"apnic"}}\n' for n, name in enumerate(names)) + more + \
        f'{{"type":"metadata","timestamp":1797953204,"size":{len(names)*50},"records":{len(names) if records is None else records},' \
        '"copyright":"(c) 2026 The Spamhaus Project SLU","terms":"https://www.spamhaus.org/drop/terms/"}\n'


def held(family, name):
    dump = json.loads(sp.check_output(['nft', '-j', 'list', 'set', family, 'uf_guard', name], timeout=10))['nftables']
    return [e['elem']['val'].get('concat') if isinstance(e['elem']['val'], dict) else e['elem']['val']
            for row in dump for e in row.get('set', {}).get('elem', [])]


def counted():
    dump = json.loads(sp.check_output(['nft', '-j', 'list', 'counters'], timeout=10))['nftables']
    return {(row['counter']['family'], row['counter']['name']): row['counter']['packets'] for row in dump
            if row.get('counter', {}).get('table') == 'uf_guard'}


def main():
    desk, tv, provider = home(__file__)
    for box in (desk, tv, provider):
        box.listen(port=445)
        for port in (53, 7000):
            box.listen(port=port, proto='udp', address=PEER if box is provider else '')
            box.listen(port=port, address=PEER if box is provider else '')
        box.listen(port=853)
        box.listen(port=25)
    with TemporaryDirectory() as folder:
        lab = Lab(Path(folder))
        lab.router.address(WAN)
        out = lambda box, port, address=PEER: box.connect(name='try', address=address, port=port, limit=1) == 'open'

        # As it comes, also before there is a session.
        lab.keep(forwards='t:5000:5000:50:7000:')
        assert {name for name, _ in counted()} == {'ip', 'ip6', 'bridge'}
        lab.run('lease '+WAN+' 600; router_open && hold')
        assert out(desk, 7000) and out(tv, 7000) and provider.connect(name='game', address=WAN, port=5000) == 'open'
        assert not out(tv, 445) and not out(tv, 25) and out(tv, 853)
        assert out(tv, 445, DESK) and out(tv, 25, DESK)
        assert counted()['ip', 'ports'] >= 2
        before = counted()['ip', 'refused']
        assert provider.connect(name='panel', address=WAN, port=443, limit=1) != 'open'
        assert counted()['ip', 'refused'] > before
        print('The ways out of viruses are closed, only towards the internet, and refused visitors are counted.')

        # From now on the owner wants to be asked. "desk" is known already.
        assert tv.connect(name='old', address=PEER, port=7000) == 'open'
        for text in ('one', 'two', 'three'):
            assert tv.say(name='old', text=text)
        until(lambda: fast(7000), 'connection in the fast path')
        lab.apply(guard='adflps', known='02000000000a')
        assert tv.say(name='old', text='held', limit=1) is None and not out(tv, 7000) and out(desk, 7000)
        assert tv.pings(address=LAN) and out(tv, 445, DESK) and counted()['ip', 'strangers'] >= 1
        lab.apply(known='02000000000a,02000000000b')
        assert tv.say(name='old', text='allowed', limit=10) and out(tv, 7000)
        lab.apply(known='02000000000a')
        assert not out(tv, 7000)
        lab.apply(devices='02000000000b::5456:0:')
        assert out(tv, 7000)
        lab.apply(known='', devices='')
        assert not out(tv, 7000) and not out(desk, 7000)
        lab.apply(guard='')
        assert out(tv, 7000) and out(desk, 7000)
        print('A new device waits for the owner, also with a connection that was open, and the others go on.')

        # GATE has no server for names. The chosen one answers in its place.
        ask = lambda proto, address=GATE: tv.connect(name=proto, address=address, port=53, proto=proto, limit=1) == 'open' and \
            tv.say(name=proto, text='name?', limit=1)
        assert not ask('udp') and not ask('tcp')
        lab.apply(guard='dflps', dns=PEER)
        for proto in ('udp', 'tcp'):
            assert ask(proto) == f'provider 53 {WAN} name?', proto
            for text in ('again', 'and again', 'the last'):
                assert tv.say(name=proto, text=text), (proto, text)
            assert ask(proto, PEER)
        assert not out(tv, 853) and not out(tv, 853, GATE) and out(tv, 853, DESK) and out(tv, 7000)
        # A forwarded port is the other kind of translated connection.
        assert provider.connect(name='game', address=WAN, port=5000) == 'open'
        for text in ('one', 'two', 'three'):
            assert provider.say(name='game', text=text) == f'desk 7000 {GATE} {text}'
        # With the servers of the provider there is nothing to insist on.
        lab.apply(dns='')
        assert not ask('udp') and out(tv, 853)
        lab.apply(guard='')
        print('Every question for a name goes to the chosen server, and forwarded ports still work.')

        # A normal amount passes, a flood does not, and the others do not notice.
        provider.took()
        got = 0
        for _ in range(6):				# As many as the socket of a slow reader holds
            tv.many(address=PEER, port=7000, count=50)
            got += len(provider.took())
        for _ in range(20):				# On a busy computer the last ones take a while
            got += len(provider.took()) if got < 300 else 0
        assert got == 300, got
        tv.many(address=PEER, port=7000, count=3000)
        passed = len(provider.took())
        assert 100 <= passed <= 1500 and counted()['ip', 'flood'] >= 1500, passed
        assert out(desk, 7000)
        knock = lambda: provider.connect(name='knock', address=WAN, port=5000, limit=.2) == 'open'
        opened = [knock() for _ in range(80)]
        assert all(opened[:50]) and not all(opened[60:]) and counted()['ip', 'knocks'] >= 1, opened
        assert provider.connect(name='other', address=WAN, port=5000, source=PEER, limit=2) == 'open'
        assert out(desk, 7000)
        print(f'{passed} of 3000 connections of a flood passed. Guessing at a forwarded port gets slow for the guesser alone.')

        # Many senders at once, as in a flood with invented addresses.
        lab.apply(guard='')
        before = counted()['ip', 'knocks']
        opened = provider.crowd(address=WAN, port=5000, senders=120, each=5)
        assert 250 <= opened <= 500 and counted()['ip', 'knocks'] > before, opened
        time.sleep(6)
        assert provider.connect(name='after', address=WAN, port=5000, source=PEER, limit=2) == 'open' and out(desk, 7000)
        # The router itself: pings and connections of one device.
        flood = counted()['ip', 'flood']
        assert all(tv.pings(address=LAN) for _ in range(20)) and counted()['ip', 'flood'] == flood
        tv.many(address=LAN, port=9, count=2000)
        near = counted()['ip', 'flood']-flood
        assert near >= 1000 and desk.pings(address=LAN), near
        # A connection to a forwarded port starts with a SYN and nothing else.
        desk.took()
        refused = counted()['ip', 'refused']
        for flags in (0x10, 0x12, 0x01, 0x29, 0x00, 0x03, 0x04):
            provider.segment(address=WAN, port=5000, flags=flags)
        assert counted()['ip', 'refused'] >= refused+5
        print(f'A crowd opened {opened} of 600, one device {2000-near} of 2000 towards the router, and strange segments none.')

        # The same closed port again and again is a friend, ten of them a scanner.
        for _ in range(30):
            provider.connect(name='game', address=WAN, port=6100, limit=.05, source=PEER)
        assert provider.connect(name='friend', address=WAN, port=5000, source=PEER, limit=2) == 'open' and counted()['ip', 'scans'] == 0
        for port in range(6100, 6130):
            provider.connect(name='scan', address=WAN, port=port, limit=.05, source=PEER)
        assert provider.connect(name='scan', address=WAN, port=5000, source=PEER, limit=1) != 'open' and counted()['ip', 'scans'] >= 1
        assert provider.connect(name='other', address=WAN, port=5000, limit=2) == 'open'
        assert tv.connect(name='own', address=PEER, port=7000) == 'open' and tv.say(name='own', text='goes on')
        lab.apply(guard='fl')
        assert provider.connect(name='scan', address=WAN, port=5000, source=PEER, limit=2) == 'open'
        lab.apply(guard='')
        assert provider.connect(name='scan', address=WAN, port=5000, source=PEER, limit=1) != 'open'
        print('Who tries many closed ports loses the open ones, but not the answers to a device at home.')

        # A virus looks for victims: one port, many addresses.
        lab.apply(guard='i')
        for _ in range(4):
            tv.spread(port=22, count=60)			# The same ones again are no new ones
        assert held('ip', 'shut') == [] and out(tv, 7000)
        tv.spread(port=22, count=120, first=61)
        assert held('ip', 'shut') == [[MACS['tv'], 22]] and counted()['ip', 'spread'] > 0
        provider.listen(port=22, address=PEER)
        assert not out(tv, 22) and out(tv, 7000) and out(desk, 22)
        # A browser uses more addresses, and many ports at each address are something else.
        for net in range(114, 117):
            tv.spread(port=443, count=250, net=f'203.0.{net}')
        for port in range(3000, 3150):
            tv.spread(port=port, count=1)
        assert held('ip', 'shut') == [[MACS['tv'], 22]]
        for net in range(117, 121):
            tv.spread(port=443, count=250, net=f'203.0.{net}')
        assert sorted(held('ip', 'shut')) == [[MACS['tv'], 22], [MACS['tv'], 443]]
        sp.run(['nft', f'delete element ip uf_guard shut {{ {MACS["tv"]} . 22 }}; delete element ip uf_guard pace {{ {MACS["tv"]} . 22 }}'], check=True)
        assert out(tv, 22)
        assert held('bridge', 'snoops') == []
        tv.look(count=40)
        assert held('bridge', 'snoops') == []
        tv.look(count=120)
        assert held('bridge', 'snoops') == [MACS['tv']] and out(tv, 7000) and out(tv, 445, DESK)
        print('A device that calls address after address loses that port and nothing else. One that looks through the home is noted.')

        # Dangerous networks. The list only counts whole, and never against private addresses.
        check = lambda text, kind='4': sp.run(['sh', lab.lab/'uf-drop', 'check', kind], input=text, capture_output=True, text=True, timeout=20)
        good = check(networks('1.10.16.0/20', '42.128.0.0/12', '203.0.113.0/24'))
        assert good.returncode == 0 and good.stdout.splitlines()[0].endswith(' 1797953204') and \
            good.stdout.splitlines()[1:] == ['1.10.16.0/20', '42.128.0.0/12', '203.0.113.0/24', '# end'], good
        assert check(networks('2a00:1234::/32', '2001:db8:10::/48'), '6').returncode == 0
        for name in ('0.0.0.0/8', '10.1.0.0/16', '192.168.58.0/24', '192.0.0.0/8', '100.64.0.0/10', '172.16.0.0/12', '127.0.0.0/8', '224.0.0.0/8',
                     '1.0.0.0/7', '0.0.0.0/0', '1.2.3.4/20', '1.2.3.256/32', '1.2.3/24', '1.2.3.0/33', '1.2.3.0/24 }; flush ruleset', '$(id)', '2a00::/32', ''):
            assert check(networks('1.10.16.0/20', name)).returncode == 1, name
        for name in ('fe80::/10', 'fd00::/8', '::/0', '2000::/3', '2a00::/12', '2a00::/129', '1.10.16.0/20', '2a00::/32 }'):
            assert check(networks('2a00:1234::/32', name), '6').returncode == 1, name
        whole = networks('1.10.16.0/20', '1.19.0.0/16')
        for text in ('', whole[:-30], whole.split('{"type"')[0], networks('1.10.16.0/20', records=2), networks(), networks('1.10.16.0/20', more='<html>\n'),
                     whole + whole, networks('1.10.16.0/20') + 'x\n'):
            assert check(text).returncode == 1, text
        (lab.lab/'drop-home').mkdir()
        for kind, text in (('4', networks('203.0.112.0/23')), ('6', networks('2a00:1234::/32'))):
            (lab.lab/'drop-home'/kind).write_text(check(text, kind).stdout)
        (lab.lab/'drop-home/at').write_text(f'{int(time.time())}\n')
        assert out(tv, 22) and provider.connect(name='other', address=WAN, port=5000, source=PEER, limit=2) == 'open'
        lab.apply(guard='b')
        assert (lab.lab/'drop').read_text() == '1 1 1797953204\n'
        assert not out(tv, 22) and not out(desk, 7000) and out(tv, 445, DESK) and tv.pings(address=LAN)
        assert provider.connect(name='bad', address=WAN, port=5000, source=PEER, limit=1) != 'open' and counted()['ip', 'bad'] >= 3
        (lab.lab/'drop-home/4').write_text(check(networks('198.51.100.0/24')).stdout[:-3])	# Cut off
        lab.apply(guard='bf')
        assert not out(tv, 22)
        sp.run(['sh', lab.lab/'uf-drop', 'load'], check=True)
        assert not out(tv, 22)
        (lab.lab/'drop-home/4').write_text(check(networks('198.51.100.0/24')).stdout)
        sp.run(['sh', lab.lab/'uf-drop', 'load'], check=True)
        assert out(tv, 22)

        # The service: once a day, not twice in an hour, and nothing before the clock is right.
        for name, body in (('uclient-fetch', f'echo "$*" >> {lab.lab}/asked; for last; do :; done; cat {lab.lab}/net/${{last##*_}}'), ('sleep', 'exec /bin/sleep .1'), ('logger', f'echo "$*" >> {lab.lab}/said')):
            (lab.lab/'net'/name).write_text(f'#!/bin/sh\n{body}\n')
            (lab.lab/'net'/name).chmod(0o755)
        (lab.lab/'net/v4.json').write_text(networks('203.0.113.0/24'))
        (lab.lab/'net/v6.json').write_text('<html>Busy</html>')
        (lab.lab/'drop-home/at').unlink()
        asked = lambda: len((lab.lab/'asked').read_text().splitlines()) if (lab.lab/'asked').exists() else 0
        def served(seconds=2):
            with sp.Popen(['sh', lab.lab/'uf-drop', 'keep']) as keeper:
                time.sleep(seconds)
                keeper.terminate()
        served()
        assert asked() == 0
        (lab.lab/'drop-clock').touch()
        served()
        assert asked() == 2 and out(tv, 22)
        served()
        assert asked() == 2
        (lab.lab/'net/v6.json').write_text(networks('2a00:1234::/32'))
        (lab.lab/'drop.next').unlink()
        served()
        assert asked() == 4 and not out(tv, 22) and (lab.lab/'drop').read_text() == '1 1 1797953204\n'
        (lab.lab/'drop.next').unlink()
        served()
        assert asked() == 4
        for file in ('v4.json', 'v6.json'):
            (lab.lab/'net'/file).write_text('')
        (lab.lab/'drop-home/at').write_text(f'{int(time.time())-90000}\n')
        served()
        assert asked() == 5 and not out(tv, 22) and int((lab.lab/'drop.next').read_text()) < time.time()+310
        # No room for it in flash: no rest of it stays there, and the next try is tomorrow.
        for file, text in (('v4.json', networks('203.0.113.0/24')), ('v6.json', networks('2a00:1234::/32'))):
            (lab.lab/'net'/file).write_text(text)
        (lab.lab/'net/cat').write_text('#!/bin/sh\ncase "$1" in */drop.[46]) echo half; exit 1 ;; esac\nexec /bin/cat "$@"\n')
        (lab.lab/'net/cat').chmod(0o755)
        (lab.lab/'drop.next').unlink()
        served()
        assert asked() == 7 and not (lab.lab/'drop-home/new').exists() and not out(tv, 22)
        assert int((lab.lab/'drop.next').read_text()) > time.time()+80000 and 'No space' in (lab.lab/'said').read_text()
        served()
        assert asked() == 7
        # Nobody could renew it for a month.
        (lab.lab/'drop-home/at').write_text(f'{int(time.time())-31*86400}\n')
        sp.run(['sh', lab.lab/'uf-drop', 'load'], check=True)
        assert out(tv, 22) and (lab.lab/'drop').read_text() == '0 0 0\n'
        lab.apply(guard='')
        assert 'elements' not in sp.check_output(['nft', 'list', 'set', 'ip', 'uf_guard', 'bad'], text=True)
        print('Nobody reaches a dangerous network, and nobody from there an open port. A list that is damaged or too broad does not count.')

        # Who pretends to be the router.
        desk.ears()
        assert desk.pings(address=LAN)
        right = desk.neighbor(address=LAN).split()[4]
        for kind in ('dhcp', 'dhcp6', 'router', 'redirect'):
            tv.false(kind=kind)
        tv.claim(address=LAN, to=DESK)
        assert desk.news() == [] and desk.neighbor(address=LAN).split()[4] == right
        # The same for the networks of the guests and the smart home.
        for other in '192.168.56.1', '192.168.59.1':
            tv.claim(address=other, to=DESK)
        assert desk.news() == [] and counted()['bridge', 'posing'] == 7
        tv.claim(address=TV, to=DESK)
        assert desk.news() == ['0806']
        kept = counted()
        lab.apply(guard='none')
        assert ('bridge', 'posing') not in counted() and counted()['ip', 'ports'] == kept['ip', 'ports'] > 0
        for kind in ('dhcp', 'dhcp6', 'router', 'redirect'):
            tv.false(kind=kind)
        tv.claim(address=LAN, to=DESK)
        news = desk.news()
        # Linux takes no other address within a second after the last one.
        time.sleep(1.1)
        tv.claim(address=LAN, to=DESK)
        desk.news()
        got = news, desk.neighbor(address=LAN).split()[4]
        assert got == (['0800', '86dd', '86dd', '86dd', '0806'], MACS['tv']), got
        assert out(tv, 445) and out(tv, 25)
        print('Nobody can pretend to be the router. Without the protections all of it gets through.')

        # The other choices load too, together and alone, whatever was there before.
        for letters in ('abdfgilpstux', 'g', 't', 'x', 'u', 'none', ''):
            lab.apply(guard=letters)
            text = sp.check_output(['nft', '-s', 'list', 'chain', 'ip', 'uf_guard', 'aid'], text=True)
            wanted = {name for letter, name in (('g', 'pptp'), ('t', 'tftp'), ('x', 'ftp')) if letter in (letters or 'g')}
            assert set(re.findall('ct helper set "([a-z]+)"', text)) == wanted, (letters, text)
            text = sp.check_output(['nft', '-s', 'list', 'chain', 'ip', 'uf_guard', 'route'], text=True)
            assert ('ct status expected drop' in text) == (not wanted) and out(tv, 7000) == ('a' not in letters), letters

        # Rules that the kernel refuses leave the ones before in place.
        lab.apply(guard='', dns='')
        state = (lab.lab/'guard').read_text()
        (lab.lab/'kept.guard').write_text('adflp\n')
        (lab.lab/'kept.dns').write_text('nonsense\n')
        assert sp.run(['sh', lab.lab/'uf-lan'], stderr=sp.DEVNULL).returncode == 1
        assert (lab.lab/'guard').read_text() == state and 'could not be changed' in (lab.lab/'said').read_text()
        lab.refresh()
        assert out(tv, 7000) and not out(tv, 445)
        print('Rules that do not load change nothing, and say so.')

        # A flash that stops to answer in the middle takes no protection away.
        lab.apply(guard='abdfgilps', dns='1.1.1.1', known=MACS['tv'].replace(':', ''))
        rules = lambda: sp.check_output(['nft', '-s', 'list', 'table', 'ip', 'uf_guard'], text=True)
        state, whole = (lab.lab/'guard').read_text(), rules()
        assert 'strangers' in whole and out(tv, 7000)
        for name in ('guard', 'known', 'devices', 'dns'):
            (lab.lab/'mute').write_text(name)
            assert sp.run(['sh', lab.lab/'uf-lan']).returncode == 1, name
            for file in ('mute', 'deaf'):
                (lab.lab/file).unlink()
            assert ((lab.lab/'guard').read_text(), rules()) == (state, whole), name
        assert out(tv, 7000)
        print('A flash that does not answer leaves the protections as they were.')


if __name__ == '__main__':
    start(main, __file__, Prying)
