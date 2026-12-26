"""RAM router only. Four isolated networks, no host or physical interfaces."""
from contextlib import contextmanager
import http.client
import os
from pathlib import Path
import select
import shlex
import signal
import socket
import subprocess as sp
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON
from router import verified_files
from test_bridge import dhcp, wait_forwarding
from test_ipoe import LAB, NAME, OPTIONS, info, ip, isolated, network, probe

OPTS = Path('/tmp/uf-router')
FWD = Path('/proc/sys/net/ipv4')
GW = '192.168.58.1'
DNS = '203.0.113.53'
PEER = '203.0.113.7'
PROVIDER = '198.51.100.1'
PUBLIC = '198.51.100.20'


def listener(address):
    sock = socket.socket(type=socket.SOCK_DGRAM)
    sock.settimeout(.5)
    sock.bind((address, 19070))
    return sock


def local_only(sock):
    # Require a control datagram first, so a broken listener cannot pass.
    data, source = sock.recvfrom(128)
    assert data == b'lan' and source[0] == GW
    assert not select.select([sock], [], [], .5)[0], 'Unsolicited delivery from the provider'


def inbound(server, client):
    # Only our private, already configured provider namespace may originate
    # these test datagrams. Both recipients are dedicated test listeners.
    with listener(PUBLIC) as wan, socket.socket(type=socket.SOCK_DGRAM) as control:
        control.bind((GW, 0))
        for address in (client, PUBLIC):
            control.sendto(b'lan', (address, 19070))
        sp.run(['nsenter', f'--net=/proc/{server}/ns/net', sys.executable, '-B',
                __file__, 'provider', client], check=True, timeout=4)
        local_only(wan)


def provider(client):
    assert {n for _, n in socket.if_nameindex()} == {'lo', 'olt0', 'olt0.600'}
    assert client.startswith('192.168.58.') and 100 <= int(client.split('.')[-1]) <= 249
    ip('route', 'add', client+'/32', 'via', PUBLIC, 'dev', 'olt0.600')
    with socket.socket(type=socket.SOCK_DGRAM) as sender:
        sender.bind((PROVIDER, 0))
        for address in (client, PUBLIC):
            sender.sendto(b'provider', (address, 19070))


def read(stream, timeout=12):
    assert select.select([stream], [], [], timeout)[0], 'Timed out waiting for test peer'
    line = stream.readline().strip()
    assert line, 'Test peer exited'
    return line


def downstream():
    isolated(sys.argv[2])
    print('idle', flush=True)
    assert read(sys.stdin) == 'start'
    ip('link', 'set', 'lo', 'up')
    ip('link', 'set', 'client0', 'up')
    link, = info('link', 'show', 'dev', 'client0')
    mac = bytes.fromhex(link['address'].replace(':', ''))
    print('ready', flush=True)
    address = None
    receiver = None
    for seq, line in enumerate(sys.stdin, 1):
        action, *servers = line.split()
        if action in ('lease', 'down'):
            lease = dhcp('client0', mac, 300+seq, servers=servers)
            assert not address or lease == address
            address = lease
            ip('-4', 'addr', 'replace', address+'/24', 'dev', 'client0')
            if receiver is None:
                receiver = listener(address)
            if action == 'down':
                pass
            elif servers:
                ip('route', 'replace', 'default', 'via', GW, 'dev', 'client0')
                # Use the actual resolver verified in the DHCP reply, never
                # the parent namespace's shared /etc/resolv.conf.
                result = sp.check_output(['/qemu-mips-static', '-L', LAB, LAB/'busybox',
                                          'nslookup', '-type=A', NAME, servers[0]], timeout=6)
                assert PEER.encode() in result, result
                conn = http.client.HTTPConnection(PEER, timeout=4)
                try:
                    conn.request('GET', '/ok', headers={'Host': NAME})
                    response = conn.getresponse()
                    # The provider accepts only the WAN IPv4 as TCP source.
                    assert response.status == 200 and response.read() == b'virtual upstream\n'
                finally:
                    conn.close()
            elif info('-4', 'route', 'show', 'default'):
                ip('route', 'del', 'default')
        elif action == 'again':
            assert dhcp('client0', mac, 300+seq, again=address) == address
        elif action == 'listen':
            local_only(receiver)
        elif action in ('blocked', 'outside', 'fixed'):
            # A stale client keeps its default through the outage. Also try
            # a source outside the LAN while the grant is up, then a device
            # with an address of its own below the pool.
            assert info('-4', 'route', 'show', 'default')
            other = '192.168.58.10' if action == 'fixed' else '10.58.58.200'
            if action != 'blocked':
                ip('addr', 'add', other+'/24', 'dev', 'client0')
            with socket.socket() as sock:
                sock.settimeout(.7)
                sock.bind((address if action == 'blocked' else other, 0))
                assert (sock.connect_ex((PEER, 80)) == 0) == (action == 'fixed')
            if action != 'blocked':
                ip('addr', 'del', other+'/24', 'dev', 'client0')
        else:
            raise ValueError(action)
        print(address, flush=True)
    if receiver:
        receiver.close()


@contextmanager
def client(port):
    with sp.Popen(['unshare', '--net', sys.executable, '-B', __file__, 'client',
                   os.readlink('/proc/self/ns/net')], stdin=sp.PIPE, stdout=sp.PIPE, text=True) as peer:
        try:
            assert read(peer.stdout) == 'idle'
            ip('link', 'add', port, 'type', 'veth', 'peer', 'name', 'client0')
            ip('link', 'set', 'client0', 'netns', str(peer.pid))
            ip('link', 'set', port, 'master', 'br-lan')
            ip('link', 'set', port, 'up')
            print('start', file=peer.stdin, flush=True)
            assert read(peer.stdout) == 'ready'
            wait_forwarding(port)

            def request(*args):
                print(*args, file=peer.stdin, flush=True)
                return read(peer.stdout)

            yield request
        finally:
            peer.terminate()
            peer.wait(timeout=4)


@contextmanager
def leases():
    init = verified_files()['etc/init.d/uf-luci'][1].decode().replace('\\\n', ' ')
    args = shlex.split(next(s for s in init.splitlines() if 'command /usr/sbin/dnsmasq' in s))
    assert args[2:6] == ['/usr/sbin/dnsmasq', '-k', '-C', '/dev/null']
    OPTS.mkdir(exist_ok=True)
    (OPTS/'options').write_text('3\n6\n58,15\n')
    # The disposable user namespace has no service accounts. Debug mode
    # keeps dnsmasq in the foreground and leaves PID publication to us.
    with sp.Popen(['dnsmasq', '--no-daemon', *args[4:], '--log-facility=-',
                   '--no-ping', '--no-hosts', '--no-resolv']) as server:
        try:
            (OPTS/'dnsmasq.pid').write_text(str(server.pid)+'\n')
            time.sleep(.25)
            assert server.poll() is None and int((OPTS/'dnsmasq.pid').read_text()) == server.pid
            yield
        finally:
            server.terminate()
            server.wait(timeout=4)


def nft(*args):
    return sp.check_output(['nft', *args], timeout=5, text=True)


def flags(dev, sharing, kept=()):
    """"kept" are the name servers that the LAN keeps between two sessions."""
    assert int((FWD/'ip_forward').read_text()) == 0
    for iface in ('br-lan', dev):
        assert int((FWD/'conf'/iface/'forwarding').read_text()) == int(sharing)
    assert ('table ip uf_ipoe' in nft('list', 'tables').splitlines()) == sharing
    if not sharing:
        first = '3,192.168.58.1\n6,' + ','.join(kept) if kept else '3\n6'
        assert (OPTS/'options').read_text() == first + '\n58,15\n'


def trial(vid, env, server):
    dev = 'pon0' if vid == 'untagged' else 'pon0.'+vid
    template = (EXAMPLES/'onu.status').read_text().split('untagged=')[0]
    service = '0' if vid == 'untagged' else vid
    (LAB/'services').write_text(service)
    template += 'untagged=1 vlans=-\n' if service == '0' else f'untagged=0 vlans={vid}\n'

    def grant(n):
        binding = LAB/'pon0/onu_binding'
        pending = binding.with_suffix('.next')
        pending.write_text(template.replace('generation=9', f'generation={n}') if n else 'binding=unavailable\n')
        (LAB/'generation').write_text(str(n)+'\n')
        pending.replace(binding)

    grant(9)
    ip('link', 'add', 'br-lan', 'type', 'bridge')
    try:
        ip('addr', 'add', GW+'/24', 'dev', 'br-lan')
        ip('link', 'set', 'br-lan', 'up')
        (LAB/'br-lan/bridge').mkdir(parents=True, exist_ok=True)
        (LAB/'br-lan/ifindex').write_text(str(socket.if_nametoindex('br-lan'))+'\n')
        if vid == '303':
            # A restart forgets every lease. The clients still hold theirs.
            with client('lan1') as lan:
                with leases():
                    lan('lease')
                Path('/tmp/uf.leases').unlink()
                with leases():
                    lan('again')
                print('Restarted DHCP server confirmed the address of a returning client.', flush=True)
        with client('lan1') as lan, client('ap0') as ap, leases():
            flags(dev, False)
            station = lan('lease')
            ap('lease')
            command = [LAB/'callback', 'watch', 'auto']
            if vid == '600':
                # Table ownership is exclusive. Never modify or delete
                # an existing table or turn forwarding on after failure.
                nft('add', 'table', 'ip', 'uf_ipoe')
                old = nft('list', 'table', 'ip', 'uf_ipoe')
                refusal = sp.run(command, env=env, capture_output=True, timeout=18)
                assert refusal.returncode == 1 and b'Could not share' in refusal.stderr, refusal
                assert nft('list', 'table', 'ip', 'uf_ipoe') == old
                nft('delete', 'table', 'ip', 'uf_ipoe')
                flags(dev, False)
                grant(0)
                command = [LAB/'callback', 'await', 'auto']
            with sp.Popen(command, env=env, stdout=sp.PIPE, text=True) as owner:
                def online(*servers):
                    result = read(owner.stdout, 20)
                    assert result.endswith('installed on '+dev+'.'), result
                    flags(dev, True)
                    probe(env)
                    for request in (lan, ap):
                        request('lease', *servers)
                    print(f'Verified {dev} DHCP, NAT, routed DNS and HTTP from LAN and AP.', flush=True)

                try:
                    if vid == '600':
                        assert read(owner.stdout, 20).endswith('Waiting for the first GPON grant.')
                        flags(dev, False)
                        lan('lease')
                        ap('lease')
                        grant(9)
                    online(DNS)
                    lan('outside')
                    lan('fixed')
                    if vid == '600':
                        inbound(server, station)
                        lan('listen')
                        print('Verified inbound isolation for the ONU and the LAN station.', flush=True)
                        owner.send_signal(signal.SIGSTOP)
                        _, status = os.waitpid(owner.pid, os.WUNTRACED)
                        assert os.WIFSTOPPED(status)
                        try:
                            time.sleep(11)
                            assert 'elements =' not in nft('list', 'set', 'ip', 'uf_ipoe', 'live')
                            probe(env)
                            lan('blocked')
                            ap('blocked')
                        finally:
                            owner.send_signal(signal.SIGCONT)
                        print('Stalled owner cut off both clients while the ONU still reached the peer.', flush=True)
                        OPTIONS.write_text('3,198.51.100.3\n6,203.0.113.54,203.0.113.53\n')
                        os.kill(server, signal.SIGHUP)
                        time.sleep(.25)
                        os.kill(int((LAB/'client').read_text()), signal.SIGUSR1)
                        online('203.0.113.54', DNS)
                    grant(0)
                    assert read(owner.stdout).endswith('Waiting for a newer GPON grant.')
                    servers = ('203.0.113.54', DNS) if vid == '600' else (DNS,)
                    flags(dev, False, servers)
                    # Also after a renewal in the outage.
                    for request in (lan, ap):
                        request('blocked')
                        request('down', *servers)
                        request('blocked')
                    grant(10)
                    online(*servers)
                    if vid == '303':
                        # A changed local DHCP policy must end sharing even
                        # if the upstream lease and grant have not changed.
                        (OPTS/'options').write_text('3\n6\n58,15\n')
                        assert owner.wait(timeout=8) == 1
                        print('Changed LAN DHCP policy stopped sharing.', flush=True)
                    else:
                        owner.terminate()
                        assert owner.wait(timeout=8) == 0
                    flags(dev, False)
                    assert not info('-4', 'route', 'show', 'default')
                    assert not info('-4', 'addr', 'show', 'dev', dev)
                    assert not Path('/tmp/uf-ipoe').exists()
                    lan('lease')
                    ap('lease')
                    print(f'Verified {dev} withdrawal, fresh grant and return to management DHCP.', flush=True)
                finally:
                    if owner.poll() is None:
                        owner.terminate()
    finally:
        ip('link', 'del', 'br-lan')


if __name__ == '__main__':
    assert os.environ.get('UF_ROUTER') == '1'
    if len(sys.argv) == 3 and sys.argv[1] == 'client':
        downstream()
    elif len(sys.argv) == 3 and sys.argv[1] == 'provider':
        provider(sys.argv[2])
    else:
        isolated(os.environ.get('UF_PARENT_NET'))
        assert not nft('list', 'tables')
        (FWD/'ip_forward').write_text('0\n')
        for vid in ('600', 'untagged', '303'):
            isolated(os.environ.get('UF_PARENT_NET'))
            network(vid, router_trial=trial)
