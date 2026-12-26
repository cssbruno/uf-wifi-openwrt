# SPDX-License-Identifier: GPL-2.0-only
"""The guest network against the kernel of this computer: what guests reach, what
reaches them, and when their access ends.

The scripts come from the fiber image. A computer on the LAN, two guests, the
provider and the router have a private network each. Needs nft, ip, unshare and
dnsmasq, but no root, image or hardware. The Wi-Fi itself, which also keeps
guests from talking directly, is part of the test on the virtual board.
"""
import errno
import json
from pathlib import Path
import select
import shutil
import socket
import struct
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common  # noqa: F401, for the path of the sources
import test_lists
from test_flows import DEV, LAN, PEER, WAN, Peer, ip, nft, sysctl, until
from test_lists import FILES, GAME, GATE, MACS, Box, Lab, fast, ruleset

DESK, GUEST, OTHER, HOME = '192.168.58.50', '192.168.59.120', '192.168.59.130', '192.168.59.1'
MACS.update(guest='02:00:00:00:00:1a', other='02:00:00:00:00:1b')
ON = '''wireless.radio0=wifi-device
wireless.radio0.disabled='0'
wireless.guest=wifi-iface
wireless.guest.device='radio0'
wireless.guest.mode='ap'
wireless.guest.network='guest'
wireless.guest.isolate='1'
'''


class Guests(Lab):
    """The router of the other tests, with the script that looks after the guest network."""
    def __init__(self, folder):
        super().__init__(folder)
        script = FILES['usr/libexec/uf-wifi'][1].decode()
        for old, new in (('/tmp/uf-wifi', f'{folder}/wifi'), ('/tmp/uf-router', str(folder)), ('/tmp/uf-start', f'{folder}/start'),
                         ('/tmp/dhcp.guests', f'{folder}/dhcp.guests'), ('/etc/config/network', f'{folder}/network'),
                         ('/tmp/uf-extra/mix', f'{folder}/mix'), ('/usr/libexec/uf-lan', f'sh {folder}/mixed'), ('/sys/class/net', f'{folder}/net'),
                         ('PATH=/usr/sbin', f'PATH={folder}/tools:/usr/sbin')):
            assert old in script, old
            script = script.replace(old, new)
        (folder/'uf-wifi').write_text(script)
        (folder/'start').write_text('Wi-Fi: on\n')
        # What uf-lan does with the news of uf-extra.
        (folder/'mixed').write_text(f'''new=$(cat {folder}/mix); sed -i "/^mix /d; 1s/.*/$new.9-9/" {folder}/lan; echo "mix $new" >> {folder}/lan\n''')
        net = folder/'net/br-guest'
        tools = {
            'uci': f'cat {folder}/uci', 'logger': f'echo "$3" >> {folder}/said',
            # In place of netifd, which also adds the radio's second network to the bridge.
            'ubus': f'''[ "$1 $2" = "call network.interface" ] || exit 0
echo "$3" >> {folder}/orders
if [ "$3" = up ]; then
    ip link add br-guest type bridge forward_delay 0
    [ ! -e {folder}/ipv6 ] && echo 1 > /proc/sys/net/ipv6/conf/br-guest/disable_ipv6
    ip addr add {HOME}/24 dev br-guest; ip link set br-guest up
    for port in phy0-ap1 phy0-ap2; do ip link set $port master br-guest; bridge link set dev $port isolated on; done
    mkdir -p {net}/bridge; ip -o link show br-guest | cut -d: -f1 > {net}/ifindex
else
    ip link del br-guest; rm -r {net}
fi''',
            # In the foreground it stays the user that it is here, and writes no pid.
            'dnsmasq': f'''"{shutil.which("dnsmasq") or "/usr/sbin/dnsmasq"}" "$@" --no-daemon > {folder}/dnsmasq.log 2>&1 < /dev/null & echo $! > {folder}/guest.pid; sleep .3''',
        }
        (folder/'tools').mkdir()
        for name, body in tools.items():
            (folder/'tools'/name).write_text('#!/bin/sh\n'+body+'\n')
            (folder/'tools'/name).chmod(0o755)
        self.wifi('')

    def wifi(self, text):
        """The settings of this moment, and the next look at them."""
        (self.lab/'uci').write_text(text)
        done = sp.run(['sh', self.lab/'uf-wifi', 'apply'], capture_output=True, text=True, timeout=20)
        assert (done.returncode, done.stderr) == (0, ''), done
        self.up = (self.lab/'net/br-guest').exists()

    def guard(self):
        text = (self.lab/'uf-wifi').read_text()
        nft(text.split("<<'RULES'\n")[1].split('\nRULES\n')[0])

    def problem(self):
        return (self.lab/'wifi/problem').read_text().strip()

    def look(self):
        self.run('router_look=0; router_due=0; router_refresh && hold')


class Walker(Box):
    def reaches(self, addresses, ports):
        """Try all of it at once: connections, a question to a name server and a ping."""
        socks, found = {}, []
        for address in addresses:
            for port in ports:
                sock = socket.socket()
                sock.setblocking(False)
                try:
                    if sock.connect_ex((address, port)) in (0, errno.EINPROGRESS):
                        socks[sock] = address, port
                except OSError:
                    pass
            for port in (53, 5353):
                self.connect('question', address, port, 'udp')
                self.tell('question', 'question')
        until = time.monotonic()+1
        while socks and (left := until-time.monotonic()) > 0:
            for sock in select.select([], socks, [], left)[1]:
                if not sock.getsockopt(socket.SOL_SOCKET, socket.SO_ERROR):
                    found.append(socks[sock])
                del socks[sock]
        sysctl('ipv4/ping_group_range', '0 0')
        with socket.socket(type=socket.SOCK_DGRAM, proto=socket.IPPROTO_ICMP) as sock:
            for address in addresses:
                if not address.endswith('.255'):
                    sock.sendto(struct.pack('>BBHHH', 8, 0, 0, 1, 1)+b'x'*8, (address, 0))
            sock.settimeout(1)
            try:
                while True:
                    found.append((sock.recvfrom(100)[1][0], 'ping'))
            except OSError:
                pass
        return found


def allowed():
    """The guest bridge is in the rules of the session, and may forward."""
    flag = Path('/proc/sys/net/ipv4/conf/br-guest/forwarding')
    return ('elements' in ruleset().split('set guests')[1].split('}')[0], flag.exists() and flag.read_text() == '1\n')


def shut(box, address, port, limit=1, **more):
    return box.connect(name='try', address=address, port=port, limit=limit, **more) != 'open'


def isolation(lab, desk, guest, other, provider):
    for box in (desk, guest, other):
        for port in (80, 443):
            box.listen(port=port)
        box.listen(port=5353, proto='udp')
    provider.listen(port=7000)
    provider.listen(port=53, proto='udp', address=PEER)
    provider.listen(port=7000, proto='udp', address=PEER)
    # The panel, and whatever else could listen on the router.
    panel = [socket.create_server(('', port), backlog=8) for port in (80, 443)]
    names = socket.socket(type=socket.SOCK_DGRAM)
    names.bind(('', 53))

    def reached():
        """Did anything arrive at the router itself?"""
        found = 0
        for sock, take in ((names, lambda: names.recv(100)), *((server, server.accept) for server in panel)):
            sock.setblocking(False)
            try:
                while take():
                    found += 1
            except BlockingIOError:
                pass
        return found

    lab.keep(forwards=GAME)
    lab.run('lease '+WAN+' 600; router_open && hold')
    assert allowed() == (False, False)
    # Not while the start-up still owns the radio, and not without an order.
    (lab.lab/'start').write_text('Wi-Fi: starting\n')
    lab.wifi(ON)
    assert not lab.up
    (lab.lab/'start').write_text('Wi-Fi: on\n')
    for wrong in (ON+"wireless.guest.disabled='1'\n", ON.replace("disabled='0'", "disabled='1'"), ON.replace("network='guest'", "network='lan'"),
                  ON.replace('wireless.guest=wifi-iface\n', ''), ON.replace("mode='ap'", "mode='sta'"),
                  ON.replace("isolate='1'", "isolate='0'"), ''):
        lab.wifi(wrong)
        assert not lab.up, wrong
    lab.wifi(ON)
    assert lab.up and lab.problem() == ''
    # Up, but the owner of the session has not looked yet.
    assert shut(guest, PEER, 7000)
    lab.refresh()
    assert allowed() == (True, True)

    address, servers = guest.lease()
    assert address.startswith('192.168.59.') and servers == '203.0.113.53', (address, servers)
    assert '3,192.168.59.1\n' in (lab.lab/'options-guest').read_text()

    assert guest.connect(name='web', address=PEER, port=7000) == 'open'
    assert guest.say(name='web', text='one') == f'provider 7000 {WAN} one' and guest.say(name='web', text='two')
    until(lambda: fast(7000, GUEST), 'connection of a guest in the fast path')
    guest.connect(name='stream', address=PEER, port=7000, proto='udp')
    assert guest.say(name='stream', text='three') == f'provider 7000 {WAN} three'
    # Port 53 stays where its limit is counted, see "portal_rules" in uf-extra.
    guest.connect(name='question', address=PEER, port=53, proto='udp')
    for text in 'one', 'two', 'three':
        assert guest.say(name='question', text=text) == f'provider 53 {WAN} {text}'
    assert not fast(53, GUEST)
    assert desk.connect(name='web', address=PEER, port=7000) == 'open' and desk.say(name='web', text='four')
    assert guest.pings(address=PEER)
    print('Guests reach the internet behind the same address, and use the fast path.')

    def closed():
        """Everything that a guest may not reach, and who may not reach a guest."""
        inside = [DESK, LAN, HOME, WAN, OTHER, '192.168.58.255', '192.168.59.255']
        problems = [['guest', *found] for found in guest.reaches(addresses=inside, ports=[80, 443, 5000])]
        problems += [['desk', *found] for found in desk.reaches(addresses=[GUEST, OTHER], ports=[80, 443])]
        problems += [['provider', *found] for found in provider.reaches(addresses=[GUEST, OTHER, HOME], ports=[80, 443])]
        problems += [[name, 'took'] for name, box in (('desk', desk), ('other', other)) if box.took()]
        if reached():
            problems.append(['router', 'took'])
        return problems

    # The provider sends to the addresses of guests directly, and as one of them.
    provider.route(to=f'192.168.59.0/24 via {WAN}')
    provider.route(to='local 192.168.59.77/32 dev lo')
    assert not (found := closed()), found
    assert shut(provider, GUEST, 80, source='192.168.59.77')
    # Through the router to another guest, and as a sender of the LAN.
    guest.route(to=f'{OTHER}/32 via {HOME}')
    guest.route(to='local 192.168.58.77/32 dev lo')
    assert not (found := closed()), found
    assert shut(guest, DESK, 80, source='192.168.58.77') and shut(guest, PEER, 7000, source='192.168.58.77')
    guest.route(to='local 10.1.1.1/32 dev lo')
    assert shut(guest, PEER, 7000, source='10.1.1.1')
    assert desk.pings(address=LAN) and not shut(desk, LAN, 443)
    assert reached()
    print('Guests do not reach the LAN, the router or each other, and nobody reaches them.')

    # Each of the two walls holds alone, and without both this test would see it.
    nft('flush chain ip uf_guest forward')
    assert not (found := closed()), found
    lab.guard()
    for rule in ('iifname br-guest oifname br-lan accept', 'iifname br-lan oifname br-guest accept',
                 'iifname br-guest oifname br-guest accept'):
        nft(f'insert rule ip uf_ipoe route {rule}')
    assert not (found := closed()), found
    nft('flush chain ip uf_guest forward')
    found = closed()
    assert {('guest', DESK, 80), ('desk', GUEST, 80), ('guest', DESK, 'ping'), ('other', 'took')} <= set(map(tuple, found)), found
    lab.guard()
    nft('flush chain ip uf_guest input')
    found = closed()
    assert {('guest', LAN, 443), ('guest', HOME, 443), ('router', 'took')} <= set(map(tuple, found)), found
    lab.guard()
    lab.run('router_close')
    lab.run('lease '+WAN+' 600; router_open && hold')
    assert not (found := closed()), found
    assert allowed() == (True, True)
    names.close()
    for server in panel:
        server.close()
    print('The test notices when a wall is missing.')


def access(lab, desk, guest, other, provider):
    def connected(text):
        return bool(guest.say(name='web', text=text, limit=2))
    def open_again():
        assert guest.connect(name='web', address=PEER, port=7000) == 'open' and connected('a') and connected('b')
        until(lambda: fast(7000, GUEST), 'guest in the fast path')
    open_again()
    # The fast path does not outlive the network, nor the order to turn it off.
    before = len(provider.took())
    lab.wifi(ON+"wireless.guest.disabled='1'\n")
    assert not lab.up and not (lab.lab/'guest.pid').exists()
    lab.refresh()
    assert allowed() == (False, False) and not connected('late')
    provider.took()
    provider.push(text='down')
    assert not guest.hears(name='web', text='down', limit=1)
    assert desk.say(name='web', text='desk', limit=2) or desk.connect(name='web', address=PEER, port=7000) == 'open'
    lab.wifi(ON)
    lab.refresh()
    open_again()

    # A guest network that is not what it should be loses its access. The LAN keeps its own.
    def refused(change, back):
        change()
        lab.look()
        assert allowed() == (False, False) and shut(guest, PEER, 7000) and not connected('x')
        assert desk.connect(name='web', address=PEER, port=7000) == 'open' and desk.say(name='web', text='mine')
        back()
        lab.look()
        assert allowed() == (True, True)
        open_again()
    refused(lambda: nft('delete table ip uf_guest'), lab.guard)
    refused(lambda: ip('addr', 'add', '10.9.9.1/24', 'dev', 'br-guest'), lambda: ip('addr', 'del', '10.9.9.1/24', 'dev', 'br-guest'))
    refused(lambda: sysctl('ipv6/conf/br-guest/disable_ipv6', 0), lambda: sysctl('ipv6/conf/br-guest/disable_ipv6', 1))
    refused(lambda: lab.run('gateway=192.168.59.7'), lambda: lab.run('gateway='))
    print('A guest network that is off, or not as it should be, has no access. The LAN goes on.')

    # Pauses go by the device, on whatever network it is.
    lab.apply(devices='02000000001a:::1:')
    provider.took()
    assert not connected('held') and shut(guest, PEER, 7000) and not provider.took()
    provider.push(text='down')
    assert not guest.hears(name='web', text='down', limit=1)
    assert other.connect(name='web', address=PEER, port=7000) == 'open'
    lab.apply(devices='')
    open_again()
    print('A pause also counts for a guest.')

    # A provider with the addresses of the guests comes first.
    ip('addr', 'add', '192.168.59.200/24', 'dev', 'pon0')
    lab.wifi(ON)
    assert not lab.up and lab.problem() == 'clash'
    ip('addr', 'del', '192.168.59.200/24', 'dev', 'pon0')
    # Only for a while, counted from the order and not from the clock. No time, no network.
    timed = ON+"wireless.guest.timed='4'\n"
    now = float(Path('/proc/uptime').read_text().split()[0])
    for until_when, up in ((None, False), (int(now)-1, False), ('x', False), (int(now)+3600, True), (int(now)-1, False)):
        if until_when is not None:
            (lab.lab/'wifi/until').write_text(f'{until_when}\n')
        lab.wifi(timed)
        assert lab.up == up, until_when
    # With a LAN port of theirs the network stays, and only the radio leaves it.
    (lab.lab/'network').write_text("config device\n option name 'br-guest'\n list ports 'lan3'\n")
    net = lab.lab/'net'
    def brif(*names):
        # The script reads who is in the bridge here.
        shutil.rmtree(net/'br-guest/brif', True)
        (net/'br-guest/brif').mkdir()
        for name in ('phy0-ap1', 'phy0-ap2'):
            (net/name/'master').parent.mkdir(exist_ok=True)
            (net/name/'master').unlink(missing_ok=True)
            if name in names:
                (net/name/'master').touch()
                (net/'br-guest/brif'/name).touch()
    (lab.lab/'wifi/until').write_text(f'{int(now)+3600}\n')
    lab.wifi(timed)
    brif('phy0-ap1', 'phy0-ap2')
    lab.refresh()
    open_again()
    (lab.lab/'wifi/until').write_text(f'{int(now)-1}\n')
    lab.wifi(timed)
    lab.refresh()
    masters = lambda: [json.loads(sp.check_output(['ip', '-j', 'link', 'show', f'phy0-ap{i}']))[0].get('master') for i in (1, 2)]
    assert lab.up and masters() == [None, None], masters()
    assert not fast(7000, GUEST) and not connected('late'), ruleset()
    assert shut(guest, PEER, 7000) and shut(guest, HOME, 443) and shut(guest, DESK, 80)
    # Meanwhile another network took one of the names.
    ip('link', 'add', 'br-test', 'type', 'bridge')
    ip('link', 'set', 'phy0-ap2', 'master', 'br-test')
    brif()
    (net/'phy0-ap2/master').touch()
    (lab.lab/'wifi/until').write_text(f'{int(now)+3600}\n')
    lab.wifi(timed)
    assert masters() == ['br-guest', 'br-test'], masters()
    ip('link', 'del', 'br-test')
    ip('link', 'set', 'phy0-ap2', 'master', 'br-guest')
    lab.refresh()
    until(lambda: guest.connect(name='web', address=PEER, port=7000, limit=1) == 'open', 'guest after the pause', 10)
    (lab.lab/'network').unlink()
    lab.wifi('')
    print('A clash of addresses and the end of its time close the guest network.')

    # The end of the permission, without any help from its owner.
    lab.wifi(ON)
    lab.refresh()
    open_again()
    lab.run('lease '+WAN+' 9; nft flush set ip uf_ipoe live; router_due=0; router_refresh')
    until(lambda: 'flowtable' not in ruleset(), 'end of the permission', 30)
    provider.took()
    assert not connected('late') and shut(guest, PEER, 7000) and not provider.took()
    provider.push(text='late too')
    assert not guest.hears(name='web', text='late too', limit=1)
    lab.run('router_close')
    assert Path('/proc/sys/net/ipv4/conf/br-guest/forwarding').read_text() == '0\n'
    assert shut(guest, PEER, 7000) and '58,15' in (lab.lab/'options-guest').read_text()
    lab.wifi('')
    assert not lab.up
    print('The permission of the session ends the access of guests too.')


def main():
    assert socket.if_nameindex() == [(1, 'lo')], 'Expected a private network'
    ip('link', 'set', 'lo', 'up')
    sysctl('ipv4/ip_forward', 0)
    ip('link', 'add', 'br-lan', 'type', 'bridge', 'forward_delay', '0')
    ip('addr', 'add', LAN+'/24', 'dev', 'br-lan')
    ip('link', 'set', 'br-lan', 'up')
    desk, guest, other, provider = (Peer(name, links, __file__) for name, links in (
        ('desk', ('lan1', 'port')), ('guest', ('phy0-ap1', 'port')), ('other', ('phy0-ap2', 'port')), ('provider', ('pon0', 'olt0'))))
    ip('link', 'add', 'lan2', 'type', 'dummy')
    for port in ('lan1', 'lan2'):
        ip('link', 'set', port, 'master', 'br-lan')
    ip('link', 'add', 'link', 'pon0', 'name', DEV, 'type', 'vlan', 'id', '600')
    ip('link', 'set', DEV, 'up')
    desk.route(to=f'default via {LAN}')
    for box in (guest, other):
        box.route(to=f'default via {HOME}')
    with TemporaryDirectory() as folder:
        lab = Guests(Path(folder))
        lab.router.address(WAN)
        lab.guard()
        isolation(lab, desk, guest, other, provider)
        access(lab, desk, guest, other, provider)


if __name__ == '__main__':
    role = sys.argv[1] if len(sys.argv) > 1 else ''
    if role in ('desk', 'guest', 'other', 'provider'):
        assert sys.stdin.readline() == 'go\n'
        if role == 'provider':
            ip('link', 'set', 'olt0', 'up')
            ip('link', 'add', 'link', 'olt0', 'name', 'olt0.600', 'type', 'vlan', 'id', '600')
            Walker(role, 'olt0.600', [GATE+'/24', PEER+'/32']).serve()
        else:
            Walker(role, 'port', [{'desk': DESK, 'guest': GUEST, 'other': OTHER}[role]+'/24'], MACS[role]).serve()
    elif role == 'private':
        main()
    else:
        for tool in ('nft', 'ip', 'bridge', 'unshare', 'dnsmasq'):
            if not shutil.which(tool):
                raise SystemExit(f'The test of the guest network needs {tool}')
        raise SystemExit(sp.call(['unshare', '--user', '--map-root-user', '--net', '--mount', '--pid', '--fork',
                                  '--kill-child', '--mount-proc', sys.executable, '-B', __file__, 'private']))
