"""Isolated candidate test. The O5 and grant attributes are simulated.
Two disposable Linux networks exchange tagged DHCP, DNS and HTTP packets.
"""
import http.client
import http.server
import json
import os
from pathlib import Path
import select
import signal
import socket
import subprocess as sp
import sys
import time

from mips_tools import extract_tools

LAB = Path('/tmp/ipoe-test')
IFACE = 'pon0.600'
NAME = 'internet.uf.test'
OPTIONS = Path('/tmp/lab.options')
DEFAULTS = '3,198.51.100.1\n6,203.0.113.53\n'


def ip(*args):
    sp.run(['/usr/bin/ip', *args], timeout=4, check=True)


def info(*args):
    return json.loads(sp.check_output(['/usr/bin/ip', '-j', *args], timeout=4))


def isolated(parent):
    if not parent or parent == os.readlink('/proc/self/ns/net') or socket.if_nameindex() != [(1, 'lo')]:
        raise SystemExit('Use scripts/test.sh --candidate --ipoe in a private namespace')


class Endpoint(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path != '/ok' or self.client_address[0] != '198.51.100.20':
            self.send_error(403)
            return
        self.send_response(200)
        self.end_headers()
        self.wfile.write(b'virtual upstream\n')

    def log_message(self, *args):
        pass


def upstream():
    isolated(sys.argv[2])
    print('isolated', flush=True)
    assert sys.stdin.readline() == 'configure\n'
    ip('link', 'set', 'lo', 'up')
    # The receiving raw DHCP socket needs an already completed checksum.
    sp.run(['ethtool', '-K', 'olt0', 'tx', 'off'], check=True, stdout=sp.DEVNULL)
    ip('link', 'set', 'olt0', 'up')
    ip('link', 'add', 'link', 'olt0', 'name', 'olt0.600', 'type', 'vlan', 'id', '600')
    ip('link', 'set', 'olt0.600', 'up')
    ip('addr', 'add', '198.51.100.1/24', 'dev', 'olt0.600')
    for address in ('198.51.100.3', '203.0.113.53', '203.0.113.54', '203.0.113.7'):
        ip('addr', 'add', address+'/32', 'dev', 'olt0.600')
    OPTIONS.write_text(DEFAULTS)
    command = ['dnsmasq', '--no-daemon', '--no-hosts', '--no-resolv', '--conf-file=/dev/null',
               '--no-ping', '--interface=olt0.600', '--except-interface=lo', '--bind-interfaces',
               '--dhcp-range=198.51.100.20,198.51.100.20,255.255.255.0,2m',
               '--dhcp-optsfile='+str(OPTIONS),
               '--dhcp-leasefile=/tmp/lab.leases', '--address=/'+NAME+'/203.0.113.7']
    with sp.Popen(command, stdout=sp.DEVNULL) as dns, http.server.HTTPServer(('203.0.113.7', 80), Endpoint) as server:
        try:
            time.sleep(.25)
            assert dns.poll() is None
            print('ready', dns.pid, flush=True)
            server.serve_forever()
        finally:
            dns.terminate()


def prepare():
    LAB.mkdir()
    extract_tools(LAB, candidate=True)
    for folder in ('pon0', IFACE):
        (LAB/folder).mkdir()
    ip('link', 'set', 'pon0', 'up')
    ip('link', 'add', 'link', 'pon0', 'name', IFACE, 'type', 'vlan', 'id', '600')
    for folder in ('pon0', IFACE):
        (LAB/folder/'ifindex').write_text(str(socket.if_nametoindex(folder)))
    (LAB/IFACE/'iflink').write_text(str(socket.if_nametoindex('pon0')))
    (LAB/'vlans').write_text('pon0.600 | 600 | pon0\n')
    (LAB/'mounts').write_text('tmpfs / tmpfs rw 0 0\n')
    (LAB/'forward').write_text('0\n')
    (LAB/'generation').write_text('9\n')
    (LAB/'pon0/onu_guard').write_text('guard=running last=none phase=0 trips=0\n')
    Path('/tmp/resolv.conf.d').mkdir()
    Path('/tmp/resolv.conf.d/resolv.conf.auto').touch()
    Path('/tmp/resolv.conf').symlink_to('/tmp/resolv.conf.d/resolv.conf.auto')
    # The virtual kernel has no ONU attributes. Model only the grant,
    # sampling real Linux link state and address counts on every read.
    shim = r'''
cat() {
    if [ "$1" != "$pon/onu_wan" ]; then /usr/bin/cat "$@"; return; fi
    up=0
    if /usr/bin/ip -o link show dev pon0.600 | grep -q 'LOWER_UP'; then up=1; fi
    n=$(/usr/bin/ip -o -4 addr show dev pon0.600 | wc -l)
    generation=$(/usr/bin/cat /tmp/ipoe-test/generation)
    allowed=1
    if [ "$generation" = 0 ]; then allowed=0; fi
    echo "wan=v2 vid=600 ifindex=$idx generation=$generation allowed=$allowed up=$up carrier=$up ipv4=$n stale=0"
}
'''
    program = (LAB/'uf-ipoe').read_text()
    for name, replacement in [('/sys/class/net', ''), ('/proc/net/vlan/config', '/vlans'),
                              ('/proc/mounts', '/mounts'), ('/proc/mtd', '/mtd'),
                              ('/proc/sys/net/ipv4/ip_forward', '/forward'),
                              ('/usr/bin/uf-ipoe', '/callback')]:
        program = program.replace(name, str(LAB)+replacement)
    (LAB/'run').write_text(program.replace('set -efu', shim+'\nset -efu'))
    # qemu-user needs a host shebang to reenter MIPS for DHCP callbacks.
    applets = ('udhcpc', 'ip', 'awk', 'ln', 'readlink', 'mktemp', 'grep')
    for name, applet in [('callback', 'ash '+str(LAB/'run')), *((n, n) for n in applets)]:
        wrapper = LAB/name
        trace = ''
        if name == 'udhcpc':
            trace = f'echo $$ > {LAB}/client\necho "$UF_IPOE_RUN" >> {LAB}/sessions\n'
        if name == 'callback':
            trace = f'echo "$1" >> {LAB}/events\n'
        wrapper.write_text(f'#!/bin/sh\n{trace}exec /qemu-mips-static -L {LAB} {LAB}/busybox {applet} "$@"\n')
        wrapper.chmod(0o700)
    return dict(os.environ, PATH=str(LAB)+':/usr/bin:/bin')


def stopped(waiting=False):
    assert not info('-4', 'route', 'show', 'default')
    assert not info('-4', 'addr', 'show', 'dev', IFACE)
    assert 'UP' not in info('link', 'show', 'dev', IFACE)[0]['flags']
    assert os.readlink('/tmp/resolv.conf') == '/tmp/resolv.conf.d/resolv.conf.auto'
    lock = Path('/tmp/uf-ipoe')
    if waiting:
        assert lock.is_dir() and not list(lock.iterdir())
    else:
        assert not lock.exists()


def offers(env):
    folder = Path('/tmp/uf-ipoe/session.12345678')
    folder.mkdir(parents=True)
    event = folder/'event'
    args = dict(env, UF_IPOE_RUN=str(folder), interface=IFACE, ip='198.51.100.20',
                subnet='255.255.255.0', lease='100', router='198.51.100.1', dns='203.0.113.53 203.0.113.54')
    for action in ('bound', 'renew'):
        sp.run([LAB/'callback', action], env=args, check=True, timeout=5)
        expiry, data = event.read_text().strip().split(' ', 1)
        assert int(expiry) > time.clock_gettime(time.CLOCK_BOOTTIME)
        assert data == '198.51.100.20/24 198.51.100.1 203.0.113.53 203.0.113.54'
    for key, value in (('ip', '127.0.0.1'), ('ip', '198.51.100.0'), ('ip', '198.51.100.255'),
                       ('ip', '192.168.58.2'), ('ip', '198.51.100.999'), ('lease', '0'),
                       ('subnet', '255.0.255.0'), ('subnet', '0.0.0.0'), ('router', '198.51.100.20'),
                       ('router', '203.0.113.2'), ('dns', ''), ('dns', '192.168.58.1'),
                       ('dns', '203.0.113.53 bad')):
        sp.run([LAB/'callback', 'bound'], env=dict(args, **{key:value}), check=True, timeout=5)
        assert event.read_text() == 'invalid\n', key
    sp.run([LAB/'callback', 'deconfig'], env=args, check=True, timeout=5)
    assert event.read_text() == 'clear\n'
    event.unlink()
    folder.rmdir()
    folder.parent.rmdir()
    print('Validated bound, renew, deconfig and 13 invalid lease options.')


def probe(env):
    reply = sp.run(['/qemu-mips-static', '-L', LAB, LAB/'busybox', 'nslookup', '-type=A', NAME],
                   capture_output=True, env=env, timeout=6)
    assert reply.returncode == 0 and b'203.0.113.7' in reply.stdout, reply
    assert socket.gethostbyname(NAME) == '203.0.113.7'
    conn = http.client.HTTPConnection(NAME, timeout=4)
    try:
        conn.request('GET', '/ok')
        response = conn.getresponse()
        assert response.status == 200 and response.read() == b'virtual upstream\n'
    finally:
        conn.close()


def watch_test(env, good, server):
    command = [LAB/'callback', 'watch', '600']
    binding = LAB/'pon0/onu_binding'
    sessions = LAB/'sessions'

    def grant(n, template=good, wan=None):
        row = template.replace('generation=9', f'generation={n}') if n else 'binding=unavailable\n'
        for name, text in ((binding, row), (LAB/'generation', f'{n if wan is None else wan}\n')):
            pending = name.with_suffix('.new')
            pending.write_text(text)
            pending.replace(name)

    def message(owner, expected):
        assert select.select([owner.stdout], [], [], 20)[0], expected
        assert owner.stdout.readline().strip() == 'uf-ipoe: ' + expected
        assert owner.poll() is None

    def online(owner, gateway='198.51.100.1', servers=('203.0.113.53',)):
        message(owner, 'IPv4 lease, default route and DNS installed on pon0.600.')
        assert Path('/tmp/resolv.conf').read_text() == ''.join(f'nameserver {ip}\n' for ip in servers)
        for destination in ('203.0.113.7', *servers):
            route, = info('-4', 'route', 'get', destination)
            assert (route['dev'], route['gateway'], route['prefsrc']) == (IFACE, gateway, '198.51.100.20')
        probe(env)

    def reconnect(owner, old):
        stale = sp.run([LAB/'callback', 'deconfig'], env=dict(env, UF_IPOE_RUN=old, interface=IFACE),
                       capture_output=True, timeout=4)
        assert stale.returncode == 1
        for n in (8, 9):
            grant(n)
            time.sleep(1.6)
            assert owner.poll() is None and sessions.read_text().splitlines() == [old]
            stopped(waiting=True)
        blocked = sp.run(command, env=env, capture_output=True, timeout=8)
        assert blocked.returncode == 1 and b'Another IPoE session' in blocked.stderr
        grant(10)
        online(owner)
        # A DHCP renewal can replace both routes and resolvers
        # without any change in the GPON grant or DHCP process.
        pid = int((LAB/'client').read_text())
        (LAB/'events').write_text('')
        OPTIONS.write_text('3,198.51.100.3\n6,203.0.113.54,203.0.113.53\n')
        os.kill(server, signal.SIGHUP)
        probe(env)
        os.kill(pid, signal.SIGUSR1)
        online(owner, '198.51.100.3', ('203.0.113.54', '203.0.113.53'))
        assert (LAB/'events').read_text().splitlines() == ['renew']
        assert int((LAB/'client').read_text()) == pid
        OPTIONS.write_text(DEFAULTS)
        os.kill(server, signal.SIGHUP)
        # Fast cutover without a visible unbound interval.
        grant(11)
        message(owner, 'Waiting for a newer GPON grant.')
        online(owner)
        names = sessions.read_text().splitlines()
        assert len(names) == len(set(names)) == 3
        assert all(not Path(name).exists() for name in names[:-1])
        grant(0)
        message(owner, 'Waiting for a newer GPON grant.')
        stopped(waiting=True)
        owner.terminate()
        assert owner.wait(timeout=6) == 0

    def conflict(owner, old, reason):
        if reason == 'route':
            ip('route', 'add', 'default', 'dev', 'lo', 'metric', '50')
        elif reason == 'resolver':
            resolver.write_text('nameserver 192.0.2.1\n')
        elif reason == 'interface':
            (LAB/IFACE/'ifindex').write_text('99999')
        elif reason == 'vlan':
            grant(10, good.replace('600', '601'))
        elif reason == 'encryption':
            grant(10, good.replace('criptografado=0', 'criptografado=?'))
        elif reason == 'generation':
            grant(10, wan=9)
        elif reason == 'overflow':
            grant(1 << 32)
        elif reason == 'guard':
            guard.write_text('guard=idle last=signal phase=5 trips=1\n')
            grant(10)
        assert owner.wait(timeout=8) == 1
        assert sessions.read_text().splitlines() == [old]
        if reason == 'route':
            other, = info('-4', 'route', 'show', 'default')
            assert other['dev'] == 'lo' and other['metric'] == 50
            ip('route', 'del', 'default', 'dev', 'lo', 'metric', '50')
        elif reason == 'resolver':
            assert resolver.read_text() == 'nameserver 192.0.2.1\n'
            resolver.write_text('')
        elif reason == 'interface':
            (LAB/IFACE/'ifindex').write_text(str(socket.if_nametoindex(IFACE)))

    grant(0)
    refused = sp.run(command, env=env, capture_output=True, timeout=8)
    assert refused.returncode == 1 and b'Requires a live O5' in refused.stderr
    stopped()
    resolver = Path('/tmp/resolv.conf.d/resolv.conf.auto')
    guard = LAB/'pon0/onu_guard'
    running = guard.read_text()
    for reason in ('reconnect', 'dhcp', 'route', 'resolver', 'interface', 'vlan',
                   'encryption', 'generation', 'overflow', 'guard'):
        guard.write_text(running)
        sessions.write_text('')
        grant(9)
        with sp.Popen(command, env=env, stdout=sp.PIPE, text=True) as owner:
            try:
                online(owner)
                old, = sessions.read_text().splitlines()
                if reason == 'dhcp':
                    # A stopped client on an unchanged grant is a local failure.
                    os.kill(int((LAB/'client').read_text()), signal.SIGTERM)
                    assert owner.wait(timeout=8) == 1
                    assert sessions.read_text().splitlines() == [old]
                else:
                    grant(0)
                    message(owner, 'Waiting for a newer GPON grant.')
                    stopped(waiting=True)
                    assert not Path(old).exists()
                    if reason == 'reconnect':
                        reconnect(owner, old)
                    else:
                        conflict(owner, old, reason)
                stopped()
            finally:
                if owner.poll() is None:
                    owner.terminate()
    guard.write_text(running)
    print('MIPS watch: reconnect, gateway and DNS renewal, fast cutover, stale grants and callbacks, '
          'lock, stop and conflict checks passed.')


def client(server):
    env = prepare()
    offers(env)
    cmd = [LAB/'callback', 'run', '600']
    binding = LAB/'pon0/onu_binding'
    good = Path('gpon/exemplo-onu.txt').read_text()
    for row in ('binding=unavailable\n', good.replace('estado=5', 'estado=4'),
                good.replace('600', '601'), good.replace('generation=9', 'generation=8'),
                good.replace('criptografado=0', 'criptografado=?')):
        binding.write_text(row)
        result = sp.run(cmd, env=env, capture_output=True, timeout=8)
        assert result.returncode == 1 and (b'Requires a live O5' in result.stderr or
                                            b'Expected an idle' in result.stderr), result
        stopped()
    binding.write_text(good)
    for name, bad in (('pon0/onu_guard', 'guard=idle last=signal phase=5 trips=1\n'),
                      ('pon0/onu_guard', None), ('forward', '1\n'),
                      ('vlans', 'pon0.600 | 600 | another\n')):
        path = LAB/name
        saved = path.read_bytes()
        if bad is None:
            path.unlink()
        else:
            path.write_text(bad)
        try:
            refused = sp.run(cmd, env=env, capture_output=True, timeout=8)
            assert refused.returncode == 1 and b'Expected an idle' in refused.stderr, (name, refused)
            stopped()
        finally:
            path.write_bytes(saved)
    ip('route', 'add', 'default', 'dev', 'lo', 'metric', '50')
    refused = sp.run(cmd, env=env, capture_output=True, timeout=6)
    assert refused.returncode == 1 and b'Expected an idle' in refused.stderr
    assert info('-4', 'route', 'show', 'default')[0]['dev'] == 'lo'
    ip('route', 'del', 'default', 'dev', 'lo', 'metric', '50')
    stopped()
    for reason in ('revoke', 'route', 'gateway', 'resolver', 'address', 'stop'):
        (LAB/'events').write_text('')
        binding.write_text(good)
        with sp.Popen(cmd, env=env) as owner:
            try:
                for _ in range(140):
                    assert owner.poll() is None, 'Client stopped before obtaining an address'
                    if Path('/tmp/resolv.conf').read_text().strip() == 'nameserver 203.0.113.53':
                        break
                    time.sleep(.1)
                else:
                    raise AssertionError('No DHCP lease')
                route, = info('-4', 'route', 'get', '203.0.113.7')
                assert (route['dev'], route['gateway'], route['prefsrc']) == (IFACE, '198.51.100.1', '198.51.100.20')
                if reason == 'revoke':
                    # BusyBox renews on SIGUSR1. Wait until the callback has
                    # been consumed and confirm the original owner is alive.
                    os.kill(int((LAB/'client').read_text()), signal.SIGUSR1)
                    for _ in range(60):
                        if 'renew' in (LAB/'events').read_text().splitlines():
                            break
                        time.sleep(.1)
                    else:
                        raise AssertionError('MIPS client did not renew the lease')
                    time.sleep(2)
                    assert owner.poll() is None
                probe(env)
                if reason == 'revoke':
                    binding.write_text(good.replace('generation=9', 'generation=10'))
                elif reason == 'route':
                    ip('route', 'add', 'default', 'dev', 'lo', 'metric', '50')
                elif reason == 'gateway':
                    ip('route', 'replace', 'default', 'via', '198.51.100.3', 'dev', IFACE, 'metric', '600')
                elif reason == 'resolver':
                    Path('/tmp/resolv.conf').write_text('nameserver 203.0.113.54\n')
                elif reason == 'address':
                    # Do not count a transient missing route as detection of a
                    # changed address. Resume only after restoring the gateway.
                    owner.send_signal(signal.SIGSTOP)
                    _, status = os.waitpid(owner.pid, os.WUNTRACED)
                    assert os.WIFSTOPPED(status)
                    try:
                        ip('addr', 'del', '198.51.100.20/24', 'dev', IFACE)
                        ip('addr', 'add', '198.51.100.21/24', 'dev', IFACE)
                        ip('route', 'replace', 'default', 'via', '198.51.100.1', 'dev', IFACE, 'metric', '600')
                        route, = info('-4', 'route', 'get', '203.0.113.7')
                        assert (route['dev'], route['gateway'], route['prefsrc']) == (
                            IFACE, '198.51.100.1', '198.51.100.21')
                    finally:
                        owner.send_signal(signal.SIGCONT)
                else:
                    owner.terminate()
                assert owner.wait(timeout=6) == (0 if reason == 'stop' else 1)
                if reason == 'route':
                    other, = info('-4', 'route', 'show', 'default')
                    assert other['dev'] == 'lo' and other['metric'] == 50
                    ip('route', 'del', 'default', 'dev', 'lo', 'metric', '50')
                if reason == 'address':
                    # The supervisor must leave an address it did not install alone.
                    other, = info('-4', 'addr', 'show', 'dev', IFACE)
                    assert [a['local'] for a in other['addr_info']] == ['198.51.100.21']
                    ip('addr', 'del', '198.51.100.21/24', 'dev', IFACE)
                stopped()
            finally:
                if owner.poll() is None:
                    owner.terminate()
    print('MIPS IPoE: 9 rejected startup states, 6 leases, renewal, DNS, HTTP, revocation, '
          'route conflict, gateway, resolver and address changes and shutdown verified.')
    watch_test(env, good, server)


def main():
    isolated(os.environ.get('UF_PARENT_NET'))
    assert os.environ.get('UF_CANDIDATE') == '1'
    with sp.Popen(['unshare', '--net', sys.executable, '-B', __file__, 'upstream', os.readlink('/proc/self/ns/net')],
                  stdin=sp.PIPE, stdout=sp.PIPE, text=True, start_new_session=True) as peer:
        try:
            assert peer.stdout.readline() == 'isolated\n'
            ip('link', 'add', 'pon0', 'type', 'veth', 'peer', 'name', 'olt0')
            ip('link', 'set', 'olt0', 'netns', str(peer.pid))
            peer.stdin.write('configure\n')
            peer.stdin.flush()
            status, server = peer.stdout.readline().split()
            assert status == 'ready' and int(server) > 1
            client(int(server))
        finally:
            if peer.poll() is None:
                os.killpg(peer.pid, 15)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == 'upstream':
        upstream()
    else:
        main()
