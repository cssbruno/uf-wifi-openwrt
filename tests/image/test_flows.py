# SPDX-License-Identifier: GPL-2.0-only
"""Hundreds of connections through the router's own rules, in three private networks.

The rules, the fast path and their removal come from uf-router, run by the shell
of this computer and by its kernel. The LAN stations, the provider and the grant
are simulated. Needs nft, ip and unshare, but no root, image or hardware.
"""
from collections import Counter
import fcntl
import itertools
import json
import os
from pathlib import Path
import resource
import selectors
import shutil
import socket
import struct
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import termios
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

LAN = '192.168.58.1'
STATIONS = [f'192.168.58.{n}' for n in (100, 101, 102, 249)]
WAN, NEXT = '198.51.100.20', '198.51.100.21'
PEER, OTHER = '203.0.113.7', '203.0.113.8'
SERVICE = 7000
DEV = 'pon0.600'
OFFLOADED = 1 << 14
PROTOCOLS = {'tcp': 6, 'udp': 17}
MANY, NEXT_PORTS = range(20000, 20096), range(21000, 21096)
# Enough for a busy computer. Every wait ends as soon as its condition holds.
PATIENCE = 20


def ip(*args):
    sp.run(['ip', *args], check=True, timeout=10)


def nft(text):
    sp.run(['nft', '-f', '-'], input=text, text=True, check=True, timeout=10)


def sysctl(name, value):
    Path('/proc/sys/net', name).write_text(f'{value}\n')


def kind(proto):
    return socket.SOCK_STREAM if proto == 'tcp' else socket.SOCK_DGRAM


class Agent:
    """One endpoint. Answers a JSON request per line on standard input."""
    def __init__(self):
        resource.setrlimit(resource.RLIMIT_NOFILE, (4096, resource.getrlimit(resource.RLIMIT_NOFILE)[1]))
        self.events = selectors.DefaultSelector()

    def turn(self, timeout):
        for key, _ in self.events.select(timeout):
            key.data(key.fileobj)

    def wait(self, condition, limit):
        end = time.monotonic()+limit
        while not condition() and time.monotonic() < end:
            self.turn(min(.05, max(0, end-time.monotonic())))
        return condition()

    def quiet(self, limit=PATIENCE):
        """The other side has confirmed all the data sent over TCP."""
        return self.wait(lambda: not any(
            struct.unpack('i', fcntl.ioctl(sock, termios.TIOCOUTQ, bytes(4)))[0] for sock in self.streams()), limit)

    def serve(self):
        asked = []
        self.events.register(sys.stdin, selectors.EVENT_READ, lambda stream: asked.append(stream.readline()))
        print('ready', flush=True)
        while True:
            self.turn(None)
            while asked:
                line = asked.pop()
                if not line:
                    return
                name, args = json.loads(line)
                print(json.dumps(getattr(self, name)(**args)), flush=True)


class Provider(Agent):
    """Echoes every line with the source address that arrived here."""
    def __init__(self):
        super().__init__()
        ip('link', 'set', 'lo', 'up')
        ip('link', 'set', 'olt0', 'up')
        ip('link', 'add', 'link', 'olt0', 'name', 'olt0.600', 'type', 'vlan', 'id', '600')
        ip('link', 'set', 'olt0.600', 'up')
        for address in ('198.51.100.1/24', PEER+'/32', OTHER+'/32'):
            ip('addr', 'add', address, 'dev', 'olt0.600')
        self.heard = []     # [proto, source, port, destination, station's line]
        self.peers = {}     # the same first four fields -> function that sends there
        for address, proto in itertools.product((PEER, OTHER), PROTOCOLS):
            sock = socket.socket(type=kind(proto))
            sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
            sock.bind((address, SERVICE))
            sock.setblocking(False)
            if proto == 'tcp':
                sock.listen(1024)
            self.events.register(sock, selectors.EVENT_READ, self.accept if proto == 'tcp' else self.datagram)
        # Everything that is not translated to a leased address is a leak.
        nft(f'''table ip wire {{
            counter sent {{ }}
            counter stale {{ }}
            counter leaked {{ }}
            set leased {{ type ipv4_addr; elements = {{ {WAN} }}; }}
            chain in {{
                type filter hook prerouting priority -300;
                iifname != "olt0.600" accept
                # Without its rules the router itself refuses what the provider
                # still sends, with a reset or ICMP. Count data only.
                meta l4proto udp counter name sent
                tcp flags psh counter name sent
                ip saddr @leased accept
                ip saddr {{ {WAN}, {NEXT} }} counter name stale accept
                counter name leaked
            }}
        }}''')

    def note(self, key, line, send):
        self.heard.append([*key, line.decode()])
        self.peers[key] = send
        send(line+f' {key[1]} {key[2]}\n'.encode())

    def datagram(self, sock):
        line, source = sock.recvfrom(2048)
        self.note(('udp', *source, sock.getsockname()[0]), line.strip(),
                  lambda data: sock.sendto(data, source))

    def accept(self, server):
        sock, source = server.accept()
        sock.setblocking(False)
        key = ('tcp', *source, sock.getsockname()[0])
        rest = b''

        def readable(_):
            nonlocal rest
            try:
                data = sock.recv(65536)
            except ConnectionError:
                data = b''
            if not data:
                self.events.unregister(sock)
                if self.peers.get(key) == sock.send:
                    del self.peers[key]
                sock.close()
                return
            *lines, rest = (rest+data).split(b'\n')
            for line in lines:
                self.note(key, line, sock.send)
        self.events.register(sock, selectors.EVENT_READ, readable)

    def push(self, text, protos=tuple(PROTOCOLS)):
        """Send first, as a server with news does. The station did not ask."""
        chosen = [send for key, send in self.peers.items() if key[0] in protos]
        for i, send in enumerate(chosen):
            send(f'{text}\n'.encode())
            if i % 64 == 63:
                time.sleep(.005)
        return len(chosen)

    def strange(self, text):
        """Another host tries every port that the router has open for PEER."""
        with socket.socket(type=socket.SOCK_DGRAM) as sock:
            sock.bind((OTHER, SERVICE+1))
            ports = [(key[1], key[2]) for key in self.peers if key[0] == 'udp']
            for i, target in enumerate(ports):
                sock.sendto(text.encode()+b'\n', target)
                if i % 64 == 63:
                    time.sleep(.005)
        return len(ports)

    def streams(self):
        return [send.__self__ for key, send in self.peers.items() if key[0] == 'tcp']

    def take(self):
        heard, self.heard = self.heard, []
        return heard

    def forget(self):
        self.heard.clear()
        self.peers.clear()

    def lease(self, address):
        nft(f'flush set ip wire leased; add element ip wire leased {{ {address} }}')

    def wire(self):
        dump = json.loads(sp.check_output(['nft', '-j', 'list', 'counters'], timeout=10))
        return {row['counter']['name']: row['counter']['packets']
                for row in dump['nftables'] if 'counter' in row}


class Flow:
    def __init__(self, proto, station, port, peer):
        self.sock = socket.socket(type=kind(proto))
        self.sock.setblocking(False)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind((station, port))
        self.sock.connect_ex((peer, SERVICE))
        self.name = f'{proto}/{station}/{port}/{peer}'
        self.rest = b''
        self.lines = []


class Stations(Agent):
    """The LAN side, with one socket per connection and a known source port."""
    def __init__(self):
        super().__init__()
        ip('link', 'set', 'lo', 'up')
        ip('link', 'set', 'client0', 'up')
        for address in STATIONS:
            ip('addr', 'add', address+'/24', 'dev', 'client0')
        ip('route', 'add', 'default', 'via', LAN)
        # Repeated runs reuse the low ports on purpose.
        sysctl('ipv4/ip_unprivileged_port_start', 0)
        self.groups = {}
        self.ended = set()

    def end(self, flow):
        if flow.name not in self.ended:
            self.ended.add(flow.name)
            self.events.unregister(flow.sock)

    def collect(self, flow):
        try:
            data = flow.sock.recv(65536)
            ended = not data
        except BlockingIOError:
            return
        except OSError:
            data, ended = b'', True
        if ended:
            self.end(flow)
            return
        *lines, flow.rest = (flow.rest+data).split(b'\n')
        flow.lines += [line.decode() for line in lines]

    def streams(self):
        return [flow.sock for flows in self.groups.values() for flow in flows
                if flow.name.startswith('tcp') and flow.name not in self.ended]

    def open(self, group, protos, stations, ports, peers, limit=PATIENCE):
        """Returns how many connections exist. A datagram socket always does."""
        flows = [Flow(*key) for key in itertools.product(protos, stations, ports, peers)]
        self.groups[group] = flows
        for flow in flows:
            self.events.register(flow.sock, selectors.EVENT_READ, lambda _, flow=flow: self.collect(flow))

        def connected():
            count = 0
            for flow in flows:
                try:
                    flow.sock.getpeername()
                    count += flow.name not in self.ended
                except OSError:
                    pass
            return count
        self.wait(lambda: connected() == len(flows), limit)
        return connected()

    def talk(self, group, text, limit=PATIENCE, batch=64):
        """One line per connection. Returns name -> source seen by the peer."""
        flows = [flow for flow in self.groups[group] if flow.name not in self.ended]
        result = {}
        for start in range(0, len(flows), batch):
            part = flows[start:start+batch]
            waiting = {}
            for flow in part:
                line = f'{text} {flow.name}'
                try:
                    flow.sock.send(line.encode()+b'\n')
                    waiting[flow.name] = flow, line
                except BlockingIOError:
                    pass    # Not connected yet.
                except OSError:
                    self.end(flow)

            def answered():
                for name, (flow, line) in list(waiting.items()):
                    for got in flow.lines:
                        if got.startswith(line+' '):
                            address, port = got[len(line)+1:].split()
                            result[name] = [address, int(port)]
                            del waiting[name]
                            break
                return not waiting
            self.wait(answered, limit)
        return result

    def got(self, group, text, count, limit=PATIENCE):
        """How many connections received this line from the other side."""
        flows = self.groups[group]
        self.wait(lambda: sum(text in flow.lines for flow in flows) >= count, limit)
        return sum(text in flow.lines for flow in flows)

    def foreign(self, group):
        """Every echoed line must carry the name of its own connection."""
        return [line for flow in self.groups[group] for line in flow.lines
                if '/' in line and flow.name not in line.split()]

    def over(self, group, count, limit=PATIENCE):
        names = {flow.name for flow in self.groups[group]}
        self.wait(lambda: len(names & self.ended) >= count, limit)
        return len(names & self.ended)

    def close(self, group, reset=False):
        for flow in self.groups.pop(group):
            if reset:
                flow.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER, struct.pack('ii', 1, 0))
            if flow.name not in self.ended:
                self.events.unregister(flow.sock)
            self.ended.discard(flow.name)
            flow.sock.close()


def attributes(data):
    result = {}
    while len(data) >= 4:
        size, name = struct.unpack_from('=HH', data)
        result[name & 0x3fff] = data[4:size]
        data = data[(size+3) & ~3:]
    return result


def connections():
    """The router's connection table, read from the kernel."""
    rows = []
    with socket.socket(socket.AF_NETLINK, socket.SOCK_RAW, 12) as sock:
        sock.settimeout(PATIENCE)
        sock.sendto(struct.pack('=IHHIIBBH', 20, 1 << 8 | 1, 0x301, 1, 0, socket.AF_INET, 0, 0), (0, 0))
        while True:
            data = sock.recv(1 << 18)
            while data:
                size, message = struct.unpack_from('=IH', data)
                if message == 3:
                    return rows
                assert message != 2, 'The kernel refused to list its connections'
                fields = attributes(data[20:size])
                data = data[(size+3) & ~3:]
                sides = []
                for side in (1, 2):
                    parts = attributes(fields[side])
                    addresses, ports = attributes(parts[1]), attributes(parts[2])
                    if ports[1][0] in PROTOCOLS.values():
                        sides.append((socket.inet_ntoa(addresses[1]), *struct.unpack('>H', ports[2]),
                                      socket.inet_ntoa(addresses[2]), *struct.unpack('>H', ports[3])))
                if sides:
                    rows.append(({6: 'tcp', 17: 'udp'}[ports[1][0]], *sides, struct.unpack('>I', fields[3])[0]))


def until(condition, what, limit=PATIENCE):
    end = time.monotonic()+limit
    while not condition():
        assert time.monotonic() < end, 'Timed out: '+what
        time.sleep(.1)


class Peer:
    def __init__(self, role, links, script=__file__):
        self.process = sp.Popen(['unshare', '--net', sys.executable, '-B', script, role],
                                stdin=sp.PIPE, stdout=sp.PIPE, text=True)
        parent = os.readlink('/proc/self/ns/net')
        until(lambda: os.readlink(f'/proc/{self.process.pid}/ns/net') != parent, 'private network of '+role)
        near, far = links
        ip('link', 'add', near, 'type', 'veth', 'peer', 'name', far, 'netns', str(self.process.pid))
        ip('link', 'set', near, 'up')
        print('go', file=self.process.stdin, flush=True)
        assert self.process.stdout.readline() == 'ready\n', role+' did not start'

    def __getattr__(self, name):
        def request(**args):
            print(json.dumps([name, args]), file=self.process.stdin, flush=True)
            line = self.process.stdout.readline()
            assert line, 'A test peer stopped'
            return json.loads(line)
        return request


# The functions that uf-ipoe supplies, for a grant and lease that hold.
OWNER = r'''
set -u
. "$SOURCE"
router_opts=$LAB
# Do not touch the threads of this computer.
router_radio() { :; }
net=$LAB/net
dns1=203.0.113.53 dns2= dev=$DEV wan=$DEV held=1
same_link() { [ "$(cat "$net/$dev/ifindex")" = "$wan_idx" ]; }
check_service() { same_link; }
pause=0
lease_current() { sleep "$pause"; ip -4 addr show dev "$dev" | grep -q "inet $address/"; }
wan_idx=$(cat "$net/$dev/ifindex")
lease() {
    address=$1
    read -r now _ < /proc/uptime
    expires=$((${now%%.*} + $2))
}
hold() {
    # Longer than one refresh, for a step of the test. In one transaction,
    # so that the process that watches the set never finds it empty.
    printf 'flush set ip uf_ipoe live\nadd element ip uf_ipoe live { "%s" timeout 900s }\n' "$wan" | nft -f -
}
while read -r line; do
    code=0
    eval "$line" </dev/null || code=$?
    echo "$code"
done
'''


class Router:
    """The supervisor's shell functions, kept alive between the steps."""
    def __init__(self, lab, source=GPON/'uf-router', ports=('lan1',)):
        self.lab = lab
        for name in ('br-lan', 'pon0', DEV, *ports):
            (lab/'net'/name).mkdir(parents=True)
            (lab/'net'/name/'ifindex').write_text(f'{socket.if_nametoindex(name)}\n')
        for path in ('br-lan/bridge', *(f'br-lan/brif/{port}' for port in ports)):
            (lab/'net'/path).mkdir(parents=True)
        # Only the name and the pid of the LAN daemon matter here.
        daemon = lab/'dnsmasq'
        daemon.write_text('#!/bin/sh\ntrap : HUP\nwhile :; do sleep 60 & wait; done\n')
        daemon.chmod(0o700)
        self.daemon = sp.Popen([daemon])
        (lab/'dnsmasq.pid').write_text(f'{self.daemon.pid}\n')
        until(lambda: Path(f'/proc/{self.daemon.pid}/comm').read_text() == 'dnsmasq\n', 'LAN daemon')
        (lab/'options').write_text('3\n6\n58,15\n')
        sp.run(['cc', '-std=c11', '-O2', '-o', lab/'uf-lease', GPON/'uf-lease.c'], check=True)
        self.shell = sp.Popen(['sh', '-c', OWNER], stdin=sp.PIPE, stdout=sp.PIPE, text=True,
                              env={**os.environ, 'PATH': f'{lab}:{os.environ["PATH"]}', 'SOURCE': str(source),
                                   'LAB': str(lab), 'DEV': DEV})

    def run(self, line):
        print(line, file=self.shell.stdin, flush=True)
        assert self.shell.stdout.readline() == '0\n', 'Router step failed: '+line

    def address(self, new, old=None):
        if old:
            ip('addr', 'del', old+'/24', 'dev', DEV)
        ip('addr', 'add', new+'/24', 'dev', DEV)
        ip('route', 'replace', 'default', 'via', '198.51.100.1', 'dev', DEV)


def slow():
    """Frames that took the forward chain, by direction."""
    dump = json.loads(sp.check_output(['nft', '-j', 'list', 'counters', 'table', 'ip', 'probe'], timeout=10))
    return Counter({row['counter']['name']: row['counter']['packets']
                    for row in dump['nftables'] if 'counter' in row})


def distinct(sources, address):
    """Each connection has a public port of its own at one address."""
    assert {source for source, _ in sources.values()} == {address}, 'Unexpected public address'
    per = Counter((name.split('/')[0], name.split('/')[3], port) for name, (_, port) in sources.items())
    assert max(per.values()) == 1, per.most_common(3)


def of(ports, protos=tuple(PROTOCOLS)):
    """The router's connections from these ports of the stations."""
    return [row for row in connections() if row[0] in protos and row[1][1] in ports]


def fast(count, ports):
    """Exactly this many of them are in the fast path."""
    return lambda: sum(bool(row[3] & OFFLOADED) for row in of(ports)) == count


def timeouts(seconds):
    """Of idle connections, in the fast path and in the connection table."""
    for name in ('nf_flowtable_tcp_timeout', 'nf_flowtable_udp_timeout', 'nf_conntrack_udp_timeout',
                 'nf_conntrack_udp_timeout_stream', 'nf_conntrack_tcp_timeout_close'):
        sysctl('netfilter/'+name, seconds)


def finish(lan, groups, ports, proto):
    """Close connections and wait until the router has forgotten them.

    The kernel keeps even a closed one until its fast entry times out. Each
    entry takes over a shorter time with the next frame. Leave enough of it
    for a busy computer to send the reset before the entry ends."""
    timeouts(4)
    for group in groups:
        lan.talk(group=group, text='last', limit=1, batch=4096)
        lan.close(group=group, reset=True)
    until(lambda: not of(ports, [proto]), 'closed connections forgotten')
    timeouts(120)


def many(router, lan, provider):
    # Four stations use the same source ports, so the router must renumber
    # three of every four connections and still tell all of them apart.
    ports = list(MANY)
    total = len(STATIONS)*len(ports)*2
    asked = dict(group='many', protos=['tcp', 'udp'], stations=STATIONS, ports=ports, peers=[PEER])
    assert lan.open(**asked) == total
    first = lan.talk(group='many', text='first')
    assert len(first) == total, f'Only {len(first)} of {total} connections got their answer'
    distinct(first, WAN)
    renumbered = sum(int(name.split('/')[2]) != port for name, (_, port) in first.items())
    assert renumbered >= total*3//4, renumbered
    table = of(MANY)
    assert len(table) == total
    # The kernel's table and the provider must agree on every translation.
    assert {(p, *a[:2]): b[3] for p, a, b, _ in table} == \
        {(n.split('/')[0], n.split('/')[1], int(n.split('/')[2])): port for n, (_, port) in first.items()}
    # A datagram flow needs its second line, sent after an answer.
    assert lan.talk(group='many', text='second') == first
    until(fast(total, MANY), 'every connection in the fast path')
    before = slow()
    for text in ('third', 'fourth', 'fifth'):
        assert lan.talk(group='many', text=text) == first, 'A connection changed its public port'
    assert provider.push(text='news') == total
    assert lan.got(group='many', text='news', count=total) == total
    used = slow()-before
    # At least 7 frames per connection moved. None may cross the slow path.
    assert not used, f'Frames beside the fast path: {dict(used)}'
    assert not lan.foreign(group='many')
    # The router lets nobody else in through these ports.
    assert provider.strange(text='intruder') == total//2
    assert provider.push(text='control') == total
    assert lan.got(group='many', text='control', count=total) == total
    assert lan.got(group='many', text='intruder', count=1, limit=.3) == 0
    print(f'{total} connections from {len(STATIONS)} stations: distinct ports, no mixed answers, all in the fast path.')
    return total


def reuse(router, lan, provider):
    # The same station, port and server, again and again. A connection that
    # ended in the fast path must not hold up the next one.
    ports = list(range(30000, 30064))
    for turn in range(6):
        group = f'turn{turn}'
        assert lan.open(group=group, protos=['tcp'], stations=STATIONS[:2], ports=ports, peers=[OTHER]) == 128
        for text in 'ab':
            sources = lan.talk(group=group, text=f'{group}{text}')
            assert len(sources) == 128
            distinct(sources, WAN)
        until(fast(128, ports), 'reused ports in the fast path')
        lan.close(group=group, reset=True)
    print('128 source ports opened, reset and opened again six times without a lost connection.')


def expiry(router, lan, provider, total):
    # Seconds instead of minutes, with the same code in the kernel.
    timeouts(3)
    assert len(lan.talk(group='many', text='short')) == total
    until(fast(0, MANY), 'idle connections out of the fast path')
    until(lambda: not of(MANY, ['udp']), 'idle datagram flows forgotten')
    kept = of(MANY, ['tcp'])
    assert len(kept) == total//2, f'{len(kept)} idle TCP connections left'
    # An expired datagram flow is closed from outside. TCP still delivers.
    assert provider.push(text='late', protos=['udp']) == total//2
    before = slow()
    assert provider.push(text='late', protos=['tcp']) == total//2
    assert lan.got(group='many', text='late', count=total//2) == total//2
    assert lan.got(group='many', text='late', count=total//2+1, limit=1) == total//2
    assert (slow()-before)['down'] >= total//2
    timeouts(120)
    provider.forget()
    for text in ('again', 'and again'):
        sources = lan.talk(group='many', text=text)
        assert len(sources) == total
        distinct(sources, WAN)
    until(fast(total, MANY), 'returning connections in the fast path')
    print(f'{total//2} idle datagram flows expired, {total//2} TCP connections survived, and all returned.')


def exhaustion(router, lan, provider):
    # The kernel keeps a source port of 600-1023 inside that range, so 424
    # connections to one server use up every public port there is for it.
    ports = list(range(600, 1024))
    for proto in PROTOCOLS:
        full = dict(protos=[proto], ports=ports)
        assert lan.open(group='full', stations=STATIONS[:1], peers=[OTHER], **full) == len(ports)
        first = lan.talk(group='full', text='full')
        assert len(first) == len(ports)
        distinct(first, WAN)
        assert sorted(port for _, port in first.values()) == ports
        # No port is left. The newcomer must fail and not disturb anyone.
        refused = lan.open(group='extra', stations=STATIONS[1:2], peers=[OTHER], limit=2, **full)
        assert refused == (0 if proto == 'tcp' else len(ports))
        assert lan.talk(group='extra', text='extra', limit=1, batch=len(ports)) == {}
        assert lan.talk(group='full', text='still') == first
        assert not lan.foreign(group='full')
        # The same ports are free for a different server.
        assert lan.open(group='aside', stations=STATIONS[1:2], peers=[PEER], **full) == len(ports)
        aside = lan.talk(group='aside', text='aside')
        assert len(aside) == len(ports)
        distinct(aside, WAN)
        finish(lan, ['extra', 'aside', 'full'], ports, proto)
        provider.forget()
        assert lan.open(group='extra', stations=STATIONS[1:2], peers=[OTHER], **full) == len(ports)
        assert len(lan.talk(group='extra', text='free')) == len(ports)
        lan.close(group='extra', reset=True)
    print('All 424 public ports to one server used: new connections refused, the others unharmed, ports reusable.')


def silent(lan, provider, group, text):
    """Nothing passes in either direction while both sides keep trying."""
    provider.take()
    sent = provider.wire()['sent']
    assert lan.talk(group=group, text=text, limit=1, batch=4096) == {}
    count = provider.push(text=text+' down')
    assert lan.got(group=group, text=text+' down', count=1, limit=1) == 0
    assert not provider.take(), 'A station still reached the provider'
    assert provider.wire()['sent'] == sent, 'The router still forwards frames'
    return count


def withdrawal(router, lan, provider, total):
    provider.forget()
    # The owner hangs. Nobody refreshes the permission, which then ends for
    # connections in the fast path too, with the table still in place.
    router.run('lease '+WAN+' 11; router_due=0; router_refresh')
    began = time.monotonic()
    alive = lan.talk(group='many', text='before')
    assert len(alive) == total
    assert fast(total, MANY)()
    until(lambda: 'flowtable' not in sp.check_output(['nft', 'list', 'ruleset'], text=True, timeout=10),
          'end of the fast path without an owner', 30)
    waited = time.monotonic()-began
    assert waited < 20, waited
    assert 'policy drop' in sp.check_output(['nft', 'list', 'chain', 'ip', 'uf_ipoe', 'route'], text=True, timeout=10)
    assert silent(lan, provider, 'many', 'hung') == total
    print(f'Without its owner the router stopped {total} connections after {waited:.0f} s.')

    # A busy processor may take longer to open than the watch on the owner
    # waits. That must not cost the new session its fast path.
    router.run('router_close')
    lan.close(group='many', reset=True)
    provider.forget()
    router.run('pause=6; lease '+WAN+' 600; router_open && hold; code=$?; pause=0; (exit $code)')
    # New ports: what the provider still repeats belongs to the old ones.
    assert lan.open(group='next', protos=['tcp', 'udp'], stations=STATIONS, ports=list(NEXT_PORTS),
                    peers=[PEER]) == total
    for text in ('back', 'back2'):
        assert len(lan.talk(group='next', text=text)) == total
    until(fast(total, NEXT_PORTS), 'the next session in the fast path')
    # A normal stop, with every connection established and in the fast path.
    # A repeated frame would make the router refuse that connection early.
    assert lan.quiet() and provider.quiet()
    router.run('router_close')
    assert silent(lan, provider, 'next', 'stopped') == total
    assert 'uf_ipoe' not in sp.check_output(['nft', 'list', 'tables'], text=True, timeout=10)
    print(f'A withdrawn route stopped {total} established connections in both directions.')

    # The next lease has a different address. Nothing may use the old one:
    # the server resets the TCP connections, datagram flows carry on.
    router.address(NEXT, WAN)
    provider.lease(address=NEXT)
    provider.forget()
    stale = provider.wire()['stale']
    router.run('lease '+NEXT+' 600; router_open && hold')
    lan.talk(group='next', text='moved', limit=3, batch=4096)
    assert lan.over(group='next', count=total//2) == total//2
    sources = lan.talk(group='next', text='moved again')
    assert len(sources) == total//2 and all(name.startswith('udp') for name in sources)
    distinct(sources, NEXT)
    assert provider.wire()['stale'] == stale == 0, 'A frame left with the previous address'
    assert lan.open(group='new', protos=['tcp'], stations=STATIONS, ports=list(range(40000, 40032)),
                    peers=[PEER]) == 128
    replies = lan.talk(group='new', text='new')
    assert len(replies) == 128, len(replies)
    distinct(replies, NEXT)
    router.run('router_close')
    print('After a new address no frame carried the old one, and connections could start again.')


def main():
    assert socket.if_nameindex() == [(1, 'lo')], 'Expected a private network'
    began = time.monotonic()
    ip('link', 'set', 'lo', 'up')
    sysctl('ipv4/ip_forward', 0)
    ip('link', 'add', 'br-lan', 'type', 'bridge', 'forward_delay', '0')
    ip('addr', 'add', LAN+'/24', 'dev', 'br-lan')
    ip('link', 'set', 'br-lan', 'up')
    lan, provider = Peer('stations', ('lan1', 'client0')), Peer('provider', ('pon0', 'olt0'))
    ip('link', 'set', 'lan1', 'master', 'br-lan')
    ip('link', 'add', 'link', 'pon0', 'name', DEV, 'type', 'vlan', 'id', '600')
    ip('link', 'set', DEV, 'up')
    nft(f'''table ip probe {{
        counter up {{ }}
        counter down {{ }}
        chain forward {{
            type filter hook forward priority -200;
            oifname "{DEV}" counter name up
            iifname "{DEV}" counter name down
        }}
    }}''')
    with TemporaryDirectory() as folder:
        router = Router(Path(folder))
        router.address(WAN)
        router.run('lease '+WAN+' 600; router_open && hold')
        # Let every address resolve before the first burst.
        lan.open(group='warm', protos=['udp'], stations=STATIONS, ports=[9], peers=[PEER, OTHER])
        assert len(lan.talk(group='warm', text='warm')) == 8
        lan.close(group='warm')
        provider.forget()
        timeouts(120)
        total = many(router, lan, provider)
        reuse(router, lan, provider)
        expiry(router, lan, provider, total)
        exhaustion(router, lan, provider)
        withdrawal(router, lan, provider, total)
        assert provider.wire()['leaked'] == 0, 'A LAN address appeared at the provider'
        print(f'Finished in {time.monotonic()-began:.0f} s.')


if __name__ == '__main__':
    if sys.argv[1:] in (['stations'], ['provider']):
        assert sys.stdin.readline() == 'go\n'
        (Stations if sys.argv[1] == 'stations' else Provider)().serve()
    elif sys.argv[1:] == ['private']:
        main()
    else:
        for tool in ('nft', 'ip', 'unshare'):
            if not shutil.which(tool):
                raise SystemExit(f'The connection test needs {tool}')
        # Private users, network, mounts and processes. The kernel ends all
        # of them together, also after a failure.
        raise SystemExit(sp.call(['unshare', '--user', '--map-root-user', '--net', '--mount', '--pid', '--fork',
                                  '--kill-child', '--mount-proc', sys.executable, '-B', __file__, 'private']))
