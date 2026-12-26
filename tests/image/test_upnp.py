# SPDX-License-Identifier: GPL-2.0-only
"""uf-upnp and what uf-lists makes of its list, against the kernel of this computer.

Devices at home ask for ports the way consoles and programs do, and in every
way that the program must refuse. The provider then tries the ports. Needs nft,
ip, unshare and a C compiler, but no root, image or hardware.
"""
import os
from pathlib import Path
import random
import re
import shutil
import socket
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT, address_sanitizer

from test_lists import DESK, GATE, MACS, TV, Box, Lab, fast, home, start
from test_flows import LAN, WAN, ip, until

IP, COMMON = ('urn:schemas-upnp-org:service:'+name+':1' for name in ('WANIPConnection', 'WANCommonInterfaceConfig'))
PORT = 49152
KINDS = ('upnp:rootdevice', 'urn:schemas-upnp-org:device:InternetGatewayDevice:1', 'urn:schemas-upnp-org:device:WANDevice:1',
         'urn:schemas-upnp-org:device:WANConnectionDevice:1', COMMON, IP)


class Asking(Box):
    def exchange(self, text, source=None, limit=5, raw=False):
        """One request as it is, and the whole answer."""
        with socket.socket() as sock:
            sock.settimeout(limit)
            if source:
                sock.bind((source, 0))
            got = b''
            try:
                sock.connect((LAN, PORT))
                for part in text if isinstance(text, list) else [text]:
                    sock.sendall(part.encode('latin-1'))
                    time.sleep(.02 if isinstance(text, list) else 0)
                while data := sock.recv(65536):
                    got += data
            except OSError as error:
                return type(error).__name__ if not got else got.decode()
        return got.decode()

    def get(self, path, host=f'{LAN}:{PORT}'):
        return self.exchange(f'GET {path} HTTP/1.1\r\nHost: {host}\r\n\r\n')

    def post(self, action, fields, service=IP, path='/ip', host=f'{LAN}:{PORT}', header=None, source=None):
        body = ''.join(f'<{name}>{value}</{name}>' for name, value in fields.items())
        body = ('<?xml version="1.0"?><s:Envelope xmlns:s="http://schemas.xmlsoap.org/soap/envelope/"><s:Body>'
                f'<u:{action} xmlns:u="{service}">{body}</u:{action}></s:Body></s:Envelope>')
        header = f'SOAPAction: "{service}#{action}"\r\n' if header is None else header
        return self.exchange(f'POST {path} HTTP/1.1\r\nHost: {host}\r\nContent-Type: text/xml\r\nContent-Length: {len(body)}\r\n{header}\r\n{body}', source)

    def ask(self, outside, inside=None, client=None, protocol='TCP', lease=0, more=None, source=None):
        fields = {'NewRemoteHost': '', 'NewExternalPort': outside, 'NewProtocol': protocol, 'NewInternalPort': inside or outside,
                  'NewInternalClient': client or source or (DESK if self.name == 'desk' else TV), 'NewEnabled': 1,
                  'NewPortMappingDescription': 'A game', 'NewLeaseDuration': lease, **(more or {})}
        return result(self.post('AddPortMapping', {name: value for name, value in fields.items() if value is not None}, source=source))

    def drop(self, outside, protocol='TCP'):
        return result(self.post('DeletePortMapping', {'NewRemoteHost': '', 'NewExternalPort': outside, 'NewProtocol': protocol}))

    def search(self, kind, man='"ssdp:discover"', limit=.5, to='239.255.255.250'):
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            sock.setsockopt(socket.IPPROTO_IP, socket.IP_MULTICAST_IF, socket.inet_aton(DESK if self.name == 'desk' else TV if self.name == 'tv' else GATE))
            sock.settimeout(limit)
            sock.sendto(f'M-SEARCH * HTTP/1.1\r\nHOST: 239.255.255.250:1900\r\nMAN: {man}\r\nMX: 1\r\nST: {kind}\r\n\r\n'.encode(), (to, 1900))
            got = []
            try:
                while True:
                    got.append(sock.recv(2048).decode())
            except OSError:
                return got

    def addresses(self, count):
        for number in range(count):
            ip('addr', 'add', f'192.168.58.{200+number}/24', 'dev', self.link)

    def noise(self, seed, count):
        """Damaged requests. Whether each one got an answer does not matter."""
        rng = random.Random(seed)
        body = ('<NewRemoteHost></NewRemoteHost><NewExternalPort>4000</NewExternalPort><NewProtocol>TCP</NewProtocol><NewInternalPort>4000'
                f'</NewInternalPort><NewInternalClient>{TV}</NewInternalClient><NewEnabled>1</NewEnabled><NewPortMappingDescription>x'
                '</NewPortMappingDescription><NewLeaseDuration>0</NewLeaseDuration>')
        whole = f'POST /ip HTTP/1.1\r\nHost: {LAN}:{PORT}\r\nSOAPAction: "{IP}#AddPortMapping"\r\nContent-Length: {len(body)}\r\n\r\n{body}'
        find = f'M-SEARCH * HTTP/1.1\r\nMAN: "ssdp:discover"\r\nST: {IP}\r\n\r\n'
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            for _ in range(count):
                for text in (whole, find):
                    data = bytearray(text.encode())
                    for _ in range(rng.randrange(1, 6)):
                        at = rng.randrange(len(data))
                        what = rng.randrange(4)
                        if what == 0:
                            data[at] = rng.choice(b'\0\r\n<>/":#*9\xff')
                        elif what == 1:
                            del data[at:at+rng.randrange(1, 40)]
                        elif what == 2:
                            data[at:at] = data[at:at+rng.randrange(1, 60)]
                        else:
                            data[at:at] = bytes(rng.choice(b'<>\r\n\0A9 ') for _ in range(1)) * rng.choice((1, 70, 300, 5000))
                        data = data or bytearray(b'x')
                    if text is find:
                        sock.sendto(bytes(data[:1400]), (LAN, 1900))
                        continue
                    with socket.socket() as tcp:
                        tcp.settimeout(1)
                        try:
                            tcp.connect((LAN, PORT))
                            tcp.sendall(data)
                            tcp.shutdown(socket.SHUT_WR)
                            while tcp.recv(65536):
                                pass
                        except OSError:
                            pass

    def hold(self, count):
        """Connections that say nothing."""
        self.idle = []
        for _ in range(count):
            sock = socket.socket()
            sock.settimeout(1)
            try:
                sock.connect((LAN, PORT))
                self.idle.append(sock)
            except OSError:
                pass

    def release(self):
        for sock in self.idle:
            sock.close()


def result(text):
    """0, or the number of the error."""
    if text.startswith('HTTP/1.1 200 OK\r\n'):
        return 0
    code = re.search('<errorCode>([0-9]+)</errorCode>', text)
    assert code and text.startswith('HTTP/1.1 500 '), text
    return int(code[1])


def field(text, name):
    return re.search(f'<{name}>(.*?)</{name}>', text)[1]


class Service:
    """The program with the checks of the compiler, as the init script starts it."""
    def __init__(self, folder, build):
        self.folder, self.program = folder, folder/'uf-upnp'
        sp.run([*build, '-std=gnu11', '-o', self.program, OPENWRT/'fiber/uf-upnp.c'], check=True)
        self.begin()

    def begin(self):
        (self.folder/'upnp').write_text('')
        self.process = sp.Popen([self.program, 'br-lan', LAN, self.folder], stderr=sp.PIPE, text=True, env={**os.environ, 'ASAN_OPTIONS': 'detect_leaks=0'})
        until(lambda: self.list() is not None, 'first list')

    def list(self):
        lines = (self.folder/'upnp').read_text().splitlines()
        return lines[1:-1] if len(lines) > 1 and lines[-1] == 'end '+lines[0] else None

    def end(self):
        assert self.process.poll() is None, self.process.communicate()
        self.process.terminate()
        said = self.process.communicate(timeout=10)[1]
        assert self.process.returncode == 0 and not said, said


def refusals(service, desk, tv, provider):
    # What a console looks for, and only who asks properly gets it.
    for kind in KINDS:
        got = desk.search(kind=kind)
        assert len(got) == 1 and f'\r\nST: {kind}\r\n' in got[0] and f'\r\nLOCATION: http://{LAN}:{PORT}/root.xml\r\n' in got[0], (kind, got)
    assert len(desk.search(kind='ssdp:all')) == 6 and len(tv.search(kind=IP, to=LAN)) == 1
    assert desk.search(kind='urn:other') == desk.search(kind=IP, man='"other"') == provider.search(kind=IP, to=WAN) == []
    root = desk.get(path='/root.xml')
    assert root.startswith('HTTP/1.1 200 OK\r\n') and IP in root and '<controlURL>/ip</controlURL>' in root
    for path, there in (('/root.xml', IP), ('/ip.xml', 'AddPortMapping'), ('/common.xml', 'GetCommonLinkProperties')):
        text = desk.get(path=path)
        head, body = text.split('\r\n\r\n', 1)
        assert there in body and f'Content-Length: {len(body)}' in head, path
        # Every tag that opens also closes, in the right order.
        open_tags = []
        for close, name, alone in re.findall('<(/?)([A-Za-z:]+)[^>]*?(/?)>', body):
            if close:
                assert open_tags.pop() == name, path
            elif not alone:
                open_tags.append(name)
        assert not open_tags, path
    assert desk.get(path='/other').startswith('HTTP/1.1 404 ')

    # Only for itself, only high ports, and nothing that should stay at home.
    assert desk.ask(outside=4000) == 0 and service.list() == ['tcp 4000 50 4000']
    assert desk.ask(outside=4001, client=TV) == 606 and desk.ask(outside=4001, client=LAN) == 606 and desk.ask(outside=4001, client='8.8.8.8') == 606
    for port in (1, 22, 80, 443, 1023, 1900, 3389, 5900, 5555):
        assert desk.ask(outside=port, inside=4001) == 606 and desk.ask(outside=4001, inside=port) == 606, port
    for wrong in ({'outside': 70000}, {'outside': -1}, {'outside': '4001 '+'x'*40}, {'outside': '0x10'}, {'outside': '4001;'}, {'outside': '99999999999999999999'}, {'outside': '9999999999'}, {'outside': 2**32+4001}, {'outside': 4001, 'lease': 2**32},
                  {'outside': 4001, 'inside': 65536}, {'outside': 4001, 'protocol': 'tcp'}, {'outside': 4001, 'protocol': 'ICMP'},
                  {'outside': 4001, 'client': 'desk'}, {'outside': 4001, 'client': '1.2.3'}, {'outside': 4001, 'lease': 'x'},
                  {'outside': 4001, 'more': {'NewProtocol': None}}, {'outside': 4001, 'more': {'NewInternalClient': None}}):
        assert desk.ask(**wrong) == 402, wrong
    assert desk.ask(outside=4001, more={'NewRemoteHost': GATE}) == 726 and desk.ask(outside=0, inside=4001) == 716
    assert tv.ask(outside=4000) == 718 and tv.drop(outside=4000) == 606 and tv.drop(outside=4002) == 714
    assert desk.ask(outside=6000) == desk.ask(outside=6005) == 718 and desk.ask(outside=6006) == 0 and desk.drop(outside=6006) == 0
    assert service.list() == ['tcp 4000 50 4000']
    # A web page cannot send the header, and comes with a name of its own.
    fields = {'NewExternalPort': 4001, 'NewProtocol': 'TCP', 'NewInternalPort': 4001, 'NewInternalClient': DESK}
    for bad in ({'header': ''}, {'host': 'evil.example'}, {'host': f'evil.example:{PORT}'}, {'host': LAN}, {'path': '/'}):
        assert re.match('HTTP/1.1 40[34] ', desk.post(action='AddPortMapping', fields=fields, **bad)), bad
    assert result(desk.post(action='Nonsense', fields={})) == result(desk.post(action='AddPortMapping', fields=fields, service=COMMON)) == 401
    assert desk.exchange(text='PUT /ip HTTP/1.1\r\n'+f'Host: {LAN}:{PORT}\r\n\r\n').startswith('HTTP/1.1 501 ')
    assert service.list() == ['tcp 4000 50 4000']

    # What is there can be read, and the text of a device cannot do harm.
    assert desk.ask(outside=4000, inside=4100, lease=3600, more={'NewPortMappingDescription': 'a"&amp;b\'$(x) ok'}) == 0
    entry = desk.post(action='GetGenericPortMappingEntry', fields={'NewPortMappingIndex': 0})
    assert [field(entry, 'New'+name) for name in ('ExternalPort', 'Protocol', 'InternalPort', 'InternalClient')] == ['4000', 'TCP', '4100', DESK]
    assert field(entry, 'NewPortMappingDescription') == 'aampb(x) ok' and 3500 < int(field(entry, 'NewLeaseDuration')) <= 3600
    assert result(desk.post(action='GetGenericPortMappingEntry', fields={'NewPortMappingIndex': 1})) == 713
    assert field(tv.post(action='GetSpecificPortMappingEntry', fields={'NewExternalPort': 4000, 'NewProtocol': 'TCP'}), 'NewInternalPort') == '4100'
    assert field(desk.post(action='GetStatusInfo', fields={}), 'NewConnectionStatus') in ('Connected', 'Disconnected')
    assert field(desk.post(action='GetCommonLinkProperties', fields={}, service=COMMON, path='/common'), 'NewWANAccessType') == 'Ethernet'
    assert desk.drop(outside=4000) == 0 and service.list() == []
    print('A device gets high ports for itself only. Web pages and every other wish are refused.')

    # Nobody takes all of it, and nobody blocks the others.
    codes = [desk.ask(outside=10000+n, protocol='UDP') for n in range(17)]
    assert codes == [0]*16 + [501] and tv.ask(outside=4000) == 0
    tv.addresses(count=3)
    codes = [tv.ask(outside=20000+n, source=f'192.168.58.{200+n//8}') for n in range(24)]
    assert codes == [0]*15 + [501]*9 and len(service.list()) == 32
    for line in service.list():
        proto, outside, host, _ = line.split()
        (desk if host == '50' else tv).post(action='DeletePortMapping', fields={'NewExternalPort': outside, 'NewProtocol': proto.upper()}, source=f'192.168.58.{host}')
    assert service.list() == []
    tv.hold(count=20)
    assert desk.ask(outside=4000) == 0 and desk.drop(outside=4000) == 0
    tv.release()
    # One request in many pieces, and a lease that ends.
    assert desk.ask(outside=4000, lease=1) == 0
    text = f'GET /root.xml HTTP/1.1\r\nHost: {LAN}:{PORT}\r\n\r\n'
    assert desk.exchange(text=[text[i:i+9] for i in range(0, len(text), 9)]).startswith('HTTP/1.1 200 OK')
    until(lambda: service.list() == [], 'end of the lease', 30)
    print('16 ports for a device, 32 in all, each with an end. Who says nothing does not block the others.')


def openings(lab, service, desk, tv, provider):
    """From the wish of a device to the connection from outside."""
    closed = lambda port: provider.connect(name='try', address=WAN, port=port, limit=1) != 'open'
    desk.listen(port=4100)
    tv.listen(port=4000)
    desk.listen(port=4200, proto='udp')
    lab.keep(forwards='t:6000:6005:101:6000:', guard='fgilpsu')
    lab.run('lease '+WAN+' 600; router_open && hold')
    assert field(desk.post(action='GetExternalIPAddress', fields={}), 'NewExternalIPAddress') in (WAN, '')
    assert closed(4000)
    assert desk.ask(outside=4000, inside=4100) == 0
    lab.refresh()
    assert provider.connect(name='game', address=WAN, port=4000) == 'open'
    for text in ('one', 'two', 'three'):
        assert provider.say(name='game', text=text) == f'desk 4100 {GATE} {text}'
    until(lambda: fast(4000), 'requested port in the fast path')
    assert desk.ask(outside=4200, protocol='UDP') == 0
    lab.refresh()
    provider.connect(name='voice', address=WAN, port=4200, proto='udp')
    assert provider.say(name='voice', text='hello') == f'desk 4200 {GATE} hello' and provider.say(name='game', text='still')
    # The rule of the owner wins, also when it comes later.
    lab.apply(forwards='t:4000:4000:101:4000:')
    assert provider.connect(name='tv', address=WAN, port=4000) == 'open' and provider.say(name='tv', text='x') == f'tv 4000 {GATE} x'
    assert provider.say(name='game', text='over', limit=1) is None
    lab.apply(forwards='')
    assert provider.connect(name='game', address=WAN, port=4000) == 'open' and provider.say(name='game', text='back') == f'desk 4100 {GATE} back'
    assert desk.drop(outside=4000) == 0
    lab.refresh()
    assert closed(4000) and provider.say(name='game', text='gone', limit=1) is None and provider.say(name='voice', text='stays')

    # The port of the router's own VPN is taken, whoever came first.
    own = (lab.lab/'lan').read_text()
    aimed = lambda: sp.check_output(['nft', '-s', 'list', 'chain', 'ip', 'uf_ipoe', 'aim'], text=True).count('dport 4200')
    assert aimed() == 1
    (lab.lab/'lan').write_text('vpn\ndoor 4200\n')
    lab.refresh()
    assert aimed() == 0 and desk.ask(outside=4201, protocol='UDP') == 0 and desk.ask(outside=4200, protocol='TCP') == 0
    assert desk.drop(outside=4200, protocol='UDP') == 0 and desk.ask(outside=4200, protocol='UDP') == 718
    (lab.lab/'lan').write_text(own)
    assert desk.drop(outside=4201, protocol='UDP') == desk.drop(outside=4200) == desk.ask(outside=4200, protocol='UDP') == 0
    lab.refresh()
    assert aimed() == 1
    provider.connect(name='voice', address=WAN, port=4200, proto='udp')
    assert provider.say(name='voice', text='hello') == f'desk 4200 {GATE} hello'

    # Half a list, and one that the program would never write, open nothing.
    good = (lab.lab/'upnp').read_text()
    aim = lambda: sp.check_output(['nft', '-s', 'list', 'chain', 'ip', 'uf_ipoe', 'aim'], text=True).count('dnat to')
    assert aim() == 1
    for bad in ('7\ntcp 4000 50 4100\n', '8\ntcp 4000 50 4100\nend 7\n', '9\ntcp 80 50 4100\nend 9\n', '10\ntcp 4000 1 4100\nend 10\n', '11\ntcp 4000 50 80\nend 11\n',
                '12\ntcp 4000 50 4100; accept\nend 12\n', '13\nicmp 4000 50 4100\nend 13\n', '14\ntcp 4000 $(x) 4100\nend 14\n', '15\ntcp 04000 50 4100\nend 15\n',
                '16\n' + ''.join(f'tcp {5000+n} 50 4100\n' for n in range(33)) + 'end 16\n', '', '\n', '\0\0\0'):
        (lab.lab/'upnp').write_text(bad)
        lab.refresh()
        assert aim() == 0 and closed(4000), bad
    (lab.lab/'upnp').write_text(good)
    lab.refresh()
    assert aim() == 1 and provider.say(name='voice', text='again')
    # Without the choice there is no list, and the change of the choice takes the ports away.
    (lab.lab/'upnp').rename(lab.lab/'aside')
    lab.apply(guard='fgilps')
    assert aim() == 0
    (lab.lab/'aside').rename(lab.lab/'upnp')
    lab.apply(guard='fgilpsu')
    assert aim() == 1
    # A new holder of the address does not inherit its ports.
    desk.renew()
    until(lambda: service.list() == [], 'end with another device', 30)
    lab.refresh()
    assert aim() == 0
    print('Requested ports open within a refresh, use the fast path and end with the device. The rules of the owner come first.')


class Changing(Asking):
    def renew(self):
        ip('link', 'set', self.link, 'address', '02:00:00:00:00:0f')
        ip('neigh', 'flush', 'dev', self.link)
        ip('route', 'replace', 'default', 'via', LAN)
        self.pings(LAN)


def full_memory(desk, build):
    """A list that did not fit in /tmp is written as soon as there is room."""
    with TemporaryDirectory() as folder:
        sp.run(['mount', '-t', 'tmpfs', '-o', 'size=64k', 'none', folder], check=True)
        try:
            with TemporaryDirectory() as elsewhere:
                program = Path(elsewhere)/'uf-upnp'
                sp.run([*build, '-std=gnu11', '-o', program, OPENWRT/'fiber/uf-upnp.c'], check=True)
                table = Path(folder)/'upnp'
                table.write_text('')
                with open(Path(folder)/'filler', 'wb', buffering=0) as filler:
                    try:
                        while filler.write(b'x'*4096):
                            pass
                    except OSError:
                        pass
                process = sp.Popen([program, 'br-lan', LAN, folder], stderr=sp.PIPE, text=True)
                try:
                    until(lambda: desk.search(kind=IP), 'answer with a full memory')
                    assert desk.ask(outside=4000) == 0 and table.read_text() == ''
                    (Path(folder)/'filler').unlink()
                    until(lambda: 'tcp 4000 50 4000' in table.read_text(), 'list after the memory was full', 30)
                finally:
                    process.terminate()
                    said = process.communicate(timeout=10)[1]
                assert said.count('was not written') == 1, said
        finally:
            sp.run(['umount', folder], check=True)
    print('A list that did not fit is written when there is room again.')


def main():
    desk, tv, provider = home(__file__)
    builds = [('cc', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error')]
    if address_sanitizer():
        builds.append((address_sanitizer(), '-O1', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all'))
    with TemporaryDirectory() as folder:
        lab = Lab(Path(folder))
        lab.router.address(WAN)
        (lab.lab/'lan').write_text('1\n')
        lab.keep(forwards='t:6000:6005:101:6000:')
        service = Service(lab.lab, builds[-1])
        refusals(service, desk, tv, provider)
        for seed in range(4):
            tv.noise(seed=seed, count=150)
        assert service.process.poll() is None and desk.search(kind=IP)
        assert all(re.fullmatch('(tcp|udp) [0-9]+ (50|101) [0-9]+', line) for line in service.list())
        assert len(desk.get(path='/root.xml')) > 1000
        service.end()
        assert service.list() == []
        print('1200 damaged requests changed nothing that a good one could not.')
        service = Service(lab.lab, builds[0])
        openings(lab, service, desk, tv, provider)
        service.end()
    full_memory(desk, builds[0])


if __name__ == '__main__':
    start(main, __file__, Changing)
