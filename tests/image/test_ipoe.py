"""The internet client on isolated networks. The O5 and grant attributes are simulated.
Two disposable Linux networks exchange tagged and native DHCP, DNS and HTTP packets.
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

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON
from mips_tools import extract_tools

LAB = Path('/tmp/ipoe-test')
IFACE = 'pon0.600'
NAME = 'internet.uf.test'
LEASE_SECONDS = 120
OPTIONS = Path('/tmp/lab.options')
DEFAULTS = '3,198.51.100.1\n6,203.0.113.53\n'


def ip(*args):
    sp.run(['/usr/bin/ip', *args], timeout=4, check=True)


def info(*args):
    return json.loads(sp.check_output(['/usr/bin/ip', '-j', *args], timeout=4))


def isolated(parent):
    if not parent or parent == os.readlink('/proc/self/ns/net') or socket.if_nameindex() != [(1, 'lo')]:
        raise SystemExit('Use tests/run.sh --ipoe in a private namespace')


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
    vid = sys.argv[3]
    print('isolated', flush=True)
    assert sys.stdin.readline() == 'configure\n'
    ip('link', 'set', 'lo', 'up')
    # The receiving raw DHCP socket needs an already completed checksum.
    sp.run(['ethtool', '-K', 'olt0', 'tx', 'off'], check=True, stdout=sp.DEVNULL)
    ip('link', 'set', 'olt0', 'up')
    dev = 'olt0'
    if vid != 'untagged':
        dev = 'olt0.'+vid
        ip('link', 'add', 'link', 'olt0', 'name', dev, 'type', 'vlan', 'id', vid)
        ip('link', 'set', dev, 'up')
    ip('addr', 'add', '198.51.100.1/24', 'dev', dev)
    for address in ('198.51.100.3', '198.51.100.21', '100.64.0.1', '203.0.113.53', '203.0.113.54', '203.0.113.7'):
        ip('addr', 'add', address+'/32', 'dev', dev)
    OPTIONS.write_text(DEFAULTS)
    command = ['dnsmasq', '--no-daemon', '--no-hosts', '--no-resolv', '--conf-file=/dev/null',
               '--no-ping', '--interface='+dev, '--except-interface=lo', '--bind-interfaces',
               f'--dhcp-range=198.51.100.20,198.51.100.20,255.255.255.0,{LEASE_SECONDS}s',
               '--dhcp-optsfile='+str(OPTIONS),
               '--dhcp-leasefile=/tmp/lab-'+vid+'.leases', '--address=/'+NAME+'/203.0.113.7']
    with sp.Popen(command, stdout=sp.DEVNULL) as dns, http.server.HTTPServer(('203.0.113.7', 80), Endpoint) as server:
        try:
            time.sleep(.25)
            assert dns.poll() is None
            print('ready', dns.pid, flush=True)
            server.serve_forever()
        finally:
            dns.terminate()


def handoffs():
    if (LAB/'override').exists():
        print((LAB/'override').read_text().strip())
        return
    generation = (LAB/'generation').read_text().strip()
    if generation == '0':
        print('handoffs=unavailable')
        return
    links = {row['ifname']:row for row in info('link', 'show')}
    counts = {row['ifname']:len(row['addr_info']) for row in info('-4', 'addr', 'show')}
    fields = ['handoffs=v1', 'generation='+generation]
    for vid in (LAB/'services').read_text().split():
        dev = 'pon0' if vid == '0' else 'pon0.'+vid
        link = links.get(dev, {})
        flags = link.get('flags', [])
        fields.append(':'.join(map(str, (vid, link.get('ifindex', 0), int('UP' in flags),
                                         int('LOWER_UP' in flags), counts.get(dev, 0), 0))))
    print(*fields)


def prepare(vid, *, router=False):
    if not LAB.exists():
        LAB.mkdir()
        extract_tools(LAB, router=router)
        helper = LAB/'uf-lease'
        helper.rename(LAB/'uf-lease.mips')
        # The namespace has no ONU sysfs attributes. Supply only the
        # read-only snapshot here. The diskless guest uses the real reader.
        # This emulator knows no netfilter sockets, so nft stands in for them.
        helper.write_text(f'''#!/bin/sh
if [ "$1" = status ]; then
    if [ -f {LAB}/grant-once ]; then
        cat {LAB}/grant-once && rm {LAB}/grant-once
        exit $?
    fi
    cat {LAB}/pon0/onu_binding {LAB}/pon0/onu_guard || exit 1
    exec /usr/bin/python3 -B /src/tests/image/test_ipoe.py handoffs
fi
case "$1" in
    allow) exec nft "flush set ip uf_ipoe live; add element ip uf_ipoe live {{ $2 timeout $3s }}" ;;
    live)
        sleep 5
        while nft get element ip uf_ipoe live "{{ $2 }}" >/dev/null 2>&1; do sleep 1; done
        exit ;;
esac
exec /qemu-mips-static -L {LAB} {LAB}/uf-lease.mips "$@"
''')
        helper.chmod(0o700)
        Path('/tmp/resolv.conf.d').mkdir()
        Path('/tmp/resolv.conf.d/resolv.conf.auto').touch()
        Path('/tmp/resolv.conf').symlink_to('/tmp/resolv.conf.d/resolv.conf.auto')
    ip('link', 'set', 'pon0', 'up')
    (LAB/'vlans').write_text('')
    for tag in dict.fromkeys(['600', vid]):
        if tag == 'untagged':
            continue
        dev = 'pon0.'+tag
        ip('link', 'add', 'link', 'pon0', 'name', dev, 'type', 'vlan', 'id', tag)
        (LAB/dev).mkdir(exist_ok=True)
        (LAB/dev/'ifindex').write_text(str(socket.if_nametoindex(dev)))
        (LAB/dev/'iflink').write_text(str(socket.if_nametoindex('pon0')))
        with (LAB/'vlans').open('a') as table:
            print(f'{dev} | {tag} | pon0', file=table)
    (LAB/'pon0').mkdir(exist_ok=True)
    (LAB/'pon0/ifindex').write_text(str(socket.if_nametoindex('pon0')))
    (LAB/'services').write_text('0 202 303 600 4083')
    (LAB/'mounts').write_text('tmpfs / tmpfs rw 0 0\n')
    (LAB/'forward').write_text('0\n')
    (LAB/'generation').write_text('9\n')
    (LAB/'pon0/onu_guard').write_text('guard=running last=none phase=0 trips=0\n')
    # The virtual kernel has no ONU attributes. Model only the grant,
    # sampling real Linux link state and address counts on every read.
    program = (LAB/'uf-ipoe').read_text()
    if router:
        program = program.replace('/usr/libexec/uf-router', str(LAB/'uf-router'))
    for name, replacement in [('/sys/class/net', ''), ('/proc/net/vlan/config', '/vlans'),
                              ('/proc/mounts', '/mounts'), ('/proc/mtd', '/mtd'),
                              ('/proc/sys/net/ipv4/ip_forward', '/forward'),
                              ('/usr/bin/uf-ipoe', '/callback')]:
        if not (router and name == '/proc/sys/net/ipv4/ip_forward'):
            program = program.replace(name, str(LAB)+replacement)
    (LAB/'run').write_text(program)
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
        assert list(lock.iterdir()) == [lock/'state']
        assert (lock/'state').read_text().endswith(' mode=watch phase=waiting\n')
    else:
        assert not lock.exists()


def offers(env):
    folder = Path('/tmp/uf-ipoe/session.12345678')
    folder.mkdir(parents=True)
    (folder/'device').write_text(IFACE+'\n')
    event = folder/'event'
    args = dict(env, UF_IPOE_RUN=str(folder), interface=IFACE, ip='198.51.100.20',
                subnet='255.255.255.0', lease='100', router='198.51.100.1', dns='203.0.113.53 203.0.113.54')
    for action in ('bound', 'renew'):
        sp.run([LAB/'callback', action], env=args, check=True, timeout=5)
        expiry, data = event.read_text().strip().split(' ', 1)
        assert int(expiry) > time.clock_gettime(time.CLOCK_BOOTTIME)
        assert data == '198.51.100.20/24 198.51.100.1 203.0.113.53 203.0.113.54'
    saved = event.read_bytes()
    for action in ('renew', 'deconfig'):
        for other in ('pon0', 'pon0.303'):
            wrong = sp.run([LAB/'callback', action], env=dict(args, interface=other),
                           capture_output=True, timeout=5)
            assert wrong.returncode == 1 and event.read_bytes() == saved
    for key, value in (('ip', '127.0.0.1'), ('ip', '198.51.100.0'), ('ip', '198.51.100.255'),
                       ('ip', '192.168.58.2'), ('ip', '198.51.100.999'), ('lease', '0'),
                       ('subnet', '255.0.255.0'), ('subnet', '0.0.0.0'), ('router', '198.51.100.20'),
                       ('router', '198.51.100.0')):
        event.write_bytes(saved)
        sp.run([LAB/'callback', 'bound'], env=dict(args, **{key:value}), check=True, timeout=5)
        assert event.read_text() == 'invalid\n', key
    for dns, wanted in (('', '1.1.1.1 9.9.9.9'), ('192.168.58.1', '1.1.1.1 9.9.9.9'), ('203.0.113.53 bad', '203.0.113.53'),
                        ('0.0.0.0 203.0.113.54', '203.0.113.54')):
        sp.run([LAB/'callback', 'bound'], env=dict(args, dns=dns), check=True, timeout=5)
        assert event.read_text().split()[3:] == wanted.split(), dns
    sp.run([LAB/'callback', 'deconfig'], env=args, check=True, timeout=5)
    assert event.read_text() == 'clear\n'
    event.unlink()
    (folder/'device').unlink()
    folder.rmdir()
    folder.parent.rmdir()
    print('Validated bound, renew, deconfig, four wrong-interface callbacks, 10 invalid lease options and four bad lists of name servers.')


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


def progress_report():
    state = Path('/tmp/uf-ipoe/state')
    return (state.read_text().strip() if state.exists() else 'no supervisor state',
            (LAB/'events').read_text().splitlines()[-6:])


def wait_phase(owner, expected, timeout=8):
    deadline = time.monotonic() + timeout
    state = Path('/tmp/uf-ipoe/state')
    index = socket.if_nametoindex(IFACE)
    while time.monotonic() < deadline:
        assert owner.poll() is None, (expected, owner.returncode, progress_report())
        if state.exists() and state.read_text() == (
                f'ipoe=v1 generation=9 vid=600 index={index} mode=watch phase={expected}\n'):
            return
        time.sleep(.1)
    raise AssertionError((expected, progress_report()))


def verify_paths():
    """Exercise the delivered checker independently with two resolvers."""
    index = str(socket.if_nametoindex(IFACE))
    args = [IFACE, index, '198.51.100.20/24', '198.51.100.1', '198.51.100.1', '203.0.113.53']

    def check(expected, values):
        outcome = sp.run([LAB/'uf-lease', *values], timeout=6, capture_output=True)
        assert outcome.returncode == expected, (values, outcome)
        assert not outcome.stdout and not outcome.stderr

    check(0, args)
    check(0, [*args[:4], '198.51.100.3', '203.0.113.54'])
    for position, value, expected in (
            (0, 'br-lan', 2), (0, 'pon0.4084', 2), (1, '01', 2),
            (1, str(int(index)+1), 1), (2, '198.51.100.21/24', 1),
            (2, '198.51.100.20/25', 1), (2, '198.51.100.20/33', 2),
            (3, '198.51.100.3', 1), (3, '203.0.113.2', 1), (5, 'invalid', 2)):
        invalid = args.copy()
        invalid[position] = value
        check(expected, invalid)
    # Keep the primary resolver and the default route intact. The secondary
    # resolver follows a different gateway on the very same interface.
    ip('route', 'add', '203.0.113.53/32', 'via', '198.51.100.3', 'dev', IFACE)
    try:
        check(0, args[:-1])
        check(1, args)
    finally:
        ip('route', 'del', '203.0.113.53/32', 'via', '198.51.100.3', 'dev', IFACE)
    check(0, args)


def no_lease():
    assert not info('-4', 'addr', 'show', 'dev', IFACE)
    assert not info('-4', 'route', 'show', 'default')
    assert os.readlink('/tmp/resolv.conf') == '/tmp/resolv.conf.d/resolv.conf.auto'
    assert not Path('/tmp/resolv.conf').read_text()


def expire_lease(env, owner, server, pid, deadline):
    """Keep O5 and the link up while a real two-minute DHCP lease expires."""
    events = LAB/'events'
    events.write_text('')
    os.kill(server, signal.SIGSTOP)
    try:
        # No client signal, synthetic callbacks or clock changes. The old
        # address has to disappear before the next discovery cycle fails.
        wait_phase(owner, 'discover', timeout=LEASE_SECONDS + 10)
        assert events.read_text().splitlines() == ['deconfig']
        no_lease()
        wait_phase(owner, 'retry', timeout=24)
        assert events.read_text().splitlines() == ['deconfig', 'leasefail']
        no_lease()
        # BusyBox may deconfigure early. Keep the server silent through
        # the full lease lifetime, measured from observed installation.
        time.sleep(max(0, deadline - time.monotonic()))
        assert owner.poll() is None and time.monotonic() >= deadline
        no_lease()
    finally:
        os.kill(server, signal.SIGCONT)
    wait_phase(owner, 'active', timeout=32)
    assert events.read_text().splitlines() == ['deconfig', 'leasefail', 'bound']
    assert (LAB/'client').read_text() == pid
    probe(env)
    print('MIPS watch: expired lease cleared and DNS and HTTP restored on the same grant and client.')


def late_server(env, server):
    """Withhold all DHCP replies through a complete acquisition cycle."""
    sessions = LAB/'sessions'
    for mode in ('run', 'watch'):
        sessions.write_text('')
        (LAB/'events').write_text('')
        os.kill(server, signal.SIGSTOP)
        with sp.Popen([LAB/'callback', mode, '600'], env=env, stdout=sp.PIPE, text=True) as owner:
            try:
                if mode == 'run':
                    assert owner.wait(timeout=25) == 1
                    assert 'leasefail' in (LAB/'events').read_text().splitlines()
                else:
                    wait_phase(owner, 'discover')
                    wait_phase(owner, 'retry', timeout=24)
                    assert 'leasefail' in (LAB/'events').read_text().splitlines()
                    no_lease()
                    pid = (LAB/'client').read_text()
                    os.kill(server, signal.SIGCONT)
                    wait_phase(owner, 'active', timeout=32)
                    deadline = time.monotonic() + LEASE_SECONDS
                    assert (LAB/'client').read_text() == pid
                    probe(env)
                    # Freeze only this supervisor while testing the checker
                    # directly. The subsequent live test exercises teardown.
                    owner.send_signal(signal.SIGSTOP)
                    _, status = os.waitpid(owner.pid, os.WUNTRACED)
                    assert os.WIFSTOPPED(status)
                    try:
                        verify_paths()
                    finally:
                        owner.send_signal(signal.SIGCONT)
                    expire_lease(env, owner, server, pid, deadline)
                    owner.terminate()
                    assert owner.wait(timeout=8) == 0
                assert len(sessions.read_text().splitlines()) == 1
                stopped()
            finally:
                os.kill(server, signal.SIGCONT)
                if owner.poll() is None:
                    owner.terminate()
    print('MIPS late provider: run exited, watch acquired on the same O5 grant and DHCP process.')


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
        assert select.select([owner.stdout], [], [], 20)[0], (expected, reason, progress_report())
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
        for n, row in ((8, good), (9, good), (10, good.replace('encrypted=0', 'encrypted=?'))):
            grant(n, row)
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
        # A lone address, a pair, and a gateway outside a usual network.
        for mask, length, gateway in (('255.255.255.255', 32, '100.64.0.1'), ('255.255.255.254', 31, '198.51.100.21'),
                                      ('255.255.255.0', 24, '100.64.0.1')):
            OPTIONS.write_text(f'1,{mask}\n3,{gateway}\n6,203.0.113.53\n')
            os.kill(server, signal.SIGHUP)
            probe(env)
            os.kill(pid, signal.SIGUSR1)
            online(owner, gateway)
            address, = info('-4', 'addr', 'show', 'dev', IFACE)[0]['addr_info']
            assert (address['local'], address['prefixlen']) == ('198.51.100.20', length)
            time.sleep(4)
            assert owner.poll() is None and int((LAB/'client').read_text()) == pid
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
        elif reason == 'pending-vlan':
            grant(10, good.replace('600', '601').replace('encrypted=0', 'encrypted=?'))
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
                   'pending-vlan', 'generation', 'overflow', 'guard'):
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


def first_grant(env, good):
    """No DHCP client or network change until the first stable authorization."""
    binding = LAB/'pon0/onu_binding'
    guard = LAB/'pon0/onu_guard'
    generation = LAB/'generation'
    sessions = LAB/'sessions'
    state = Path('/tmp/uf-ipoe/state')
    running = guard.read_text()
    waiting = dict(env, UF_IPOE_GENERATION='0')
    for case in ('stop', 'blocked', 'ambiguous', 'absent', 'resolver', 'online', 'restart'):
        binding.write_text('binding=unavailable\n')
        generation.write_text('0\n')
        sessions.write_text('')
        guard.write_text(running.replace('running', 'idle'))
        if case == 'restart':
            guard.write_text(running)
            generation.write_text('9\n')
            binding.write_text(good.replace('encrypted=0', 'encrypted=?'))
        choice = 'auto' if case == 'ambiguous' else '600'
        cmd = [LAB/'callback', 'await', choice]
        with sp.Popen(cmd, env=waiting, stdout=sp.PIPE, stderr=sp.PIPE, text=True) as owner:
            try:
                assert select.select([owner.stdout], [], [], 12)[0], case
                assert owner.stdout.readline().endswith('Waiting for the first GPON grant.\n'), case
                assert state.read_text() == f'ipoe=pending request={choice}\n'
                no_lease()
                assert not sessions.read_text()
                if case == 'stop':
                    other = sp.run(cmd, env=waiting, capture_output=True, timeout=8)
                    assert other.returncode == 1 and b'Another IPoE session' in other.stderr
                elif case == 'blocked':
                    guard.write_text(running.replace('running', 'blocked'))
                elif case == 'resolver':
                    Path('/tmp/resolv.conf').write_text('nameserver 192.0.2.1\n')
                else:
                    guard.write_text(running)
                    generation.write_text('9\n')
                    if case in ('online', 'restart'):
                        binding.write_text(good.replace('encrypted=0', 'encrypted=?'))
                        # Give exactly one complete, eligible observation,
                        # then revert to an unknown encryption state. The
                        # next stable grant must still reach the same owner.
                        sample = sp.check_output([LAB/'uf-lease', 'status'], env=env, text=True, timeout=6)
                        assert sample.count('encrypted=?') == 1
                        once = LAB/'grant-once'
                        temp = once.with_suffix('.new')
                        temp.write_text(sample.replace('encrypted=?', 'encrypted=0'))
                        temp.replace(once)
                        time.sleep(3)
                        assert not once.exists() and state.read_text() == 'ipoe=pending request=600\n'
                        no_lease()
                        assert owner.poll() is None and not sessions.read_text()
                    binding.write_text(good.replace('600', '601') if case == 'absent' else good)
                if case in ('online', 'restart'):
                    assert select.select([owner.stdout], [], [], 25)[0], progress_report()
                    assert owner.stdout.readline().endswith('installed on pon0.600.\n')
                    assert state.read_text().endswith(' mode=watch phase=active\n')
                    assert len(sessions.read_text().splitlines()) == 1
                    probe(env)
                elif case != 'stop':
                    assert owner.wait(timeout=10) == 1
                    assert not sessions.read_text()
                    if case == 'resolver':
                        assert Path('/tmp/resolv.conf').read_text() == 'nameserver 192.0.2.1\n'
                        Path('/tmp/resolv.conf').write_text('')
            finally:
                if owner.poll() is None:
                    owner.terminate()
                    assert owner.wait(timeout=15) == 0, owner.stderr.read()
        stopped()
    guard.write_text(running)
    binding.write_text(good)
    generation.write_text('9\n')
    print('Verified passive first grant, cancellation, ambiguity, guard, resolver, transient grant, '
          'encryption and DHCP.', flush=True)


def client(env, server):
    offers(env)
    cmd = [LAB/'callback', 'run', '600']
    binding = LAB/'pon0/onu_binding'
    good = (EXAMPLES/'onu.status').read_text()
    for row in ('binding=unavailable\n', good.replace('state=5', 'state=4'),
                good.replace('600', '601'), good.replace('generation=9', 'generation=8'),
                good.replace('encrypted=0', 'encrypted=?'),
                good.replace('onu_id=42', 'onu_id=254'), good.replace('tcont=', 'other='),
                good.replace('epoch=2', 'epoch=18446744073709551616')):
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
    first_grant(env, good)
    late_server(env, server)
    # A conflicting route already present at the time of the DHCP ACK
    # must prevent publication of the lease and survive cleanup.
    ip('route', 'add', '203.0.113.53/32', 'dev', 'lo')
    try:
        refused = sp.run(cmd, env=env, capture_output=True, timeout=18)
        assert refused.returncode == 1 and b'DNS route is inconsistent' in refused.stderr, refused
        assert b'lease, default route and DNS installed' not in refused.stdout
        assert info('-4', 'route', 'show', '203.0.113.53/32')[0]['dev'] == 'lo'
        stopped()
    finally:
        ip('route', 'del', '203.0.113.53/32', 'dev', 'lo')
    for reason in ('revoke', 'route', 'gateway', 'resolver', 'address', 'dns-route', 'stop'):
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
                elif reason == 'dns-route':
                    # The sole default, resolver file and address are unchanged.
                    ip('route', 'add', '203.0.113.53/32', 'dev', 'lo')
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
                if reason == 'dns-route':
                    assert info('-4', 'route', 'show', '203.0.113.53/32')[0]['dev'] == 'lo'
                    ip('route', 'del', '203.0.113.53/32', 'dev', 'lo')
                if reason == 'address':
                    # The supervisor must leave an address it did not install alone.
                    other, = info('-4', 'addr', 'show', 'dev', IFACE)
                    assert [a['local'] for a in other['addr_info']] == ['198.51.100.21']
                    ip('addr', 'del', '198.51.100.21/24', 'dev', IFACE)
                stopped()
            finally:
                if owner.poll() is None:
                    owner.terminate()
    print('MIPS IPoE: rejected invalid startup states, 7 leases, renewal, DNS, HTTP, revocation, '
          'route conflict, gateway, DNS diversion, resolver and address changes and shutdown verified.')
    watch_test(env, good, server)


def reconcile_learned(env, dev, index, waiting):
    """Run the packaged worker once, after an auto-learned VLAN disappeared from the sample."""
    assert not info('-4', 'addr', 'show', 'dev', dev)
    run = LAB/'worker'
    if waiting:
        run.mkdir()
        (run/'managed').write_text(f'303:{index}\n')
    for link in (dev, IFACE):
        assert 'UP' not in info('link', 'show', 'dev', link)[0]['flags']
        (LAB/link/'flags').write_text('0x1002\n')
    (LAB/'pon0/onu_vlans').write_text('live=0 untagged=0 other=0\n')
    worker = (LAB/'uf-vlans').read_text().replace('/sys/class/net', str(LAB))
    worker = worker.replace('/proc/net/vlan/config', str(LAB/'vlans')).replace('/tmp/uf-luci', str(run))
    done = sp.run(['/qemu-mips-static', '-L', LAB, LAB/'busybox', 'ash', '-c', worker, 'uf-vlans', 'once'],
                  env=env, timeout=8)
    # It says that the list is not in effect while it keeps the VLAN of a waiting client.
    assert done.returncode == int(waiting)
    assert (run/'managed').read_text().strip() == (f'303:{index}' if waiting else '')
    assert (dev in dict(socket.if_nameindex()).values()) == waiting
    if waiting:
        assert not (run/'active').exists()
    else:
        assert (run/'active').read_text().strip() == '600'


def alternate(env, vid):
    dev = 'pon0' if vid == 'untagged' else 'pon0.'+vid
    binding = LAB/'pon0/onu_binding'
    good = (EXAMPLES/'onu.status').read_text()
    single = good.split('untagged=')[0] + ('untagged=1 vlans=-\n' if vid == 'untagged'
                                         else f'untagged=0 vlans={vid}\n')
    service = '0' if vid == 'untagged' else vid
    original = socket.if_nametoindex(dev)

    def refused(request):
        result = sp.run([LAB/'callback', 'run', request], env=env, capture_output=True, timeout=8)
        assert result.returncode == 1 and not (LAB/'sessions').read_text(), (request, result)
        stopped()

    (LAB/'sessions').write_text('')
    binding.write_text(good)
    wrong = sp.run([LAB/'callback', 'run', vid], env=dict(env, UF_IPOE_GENERATION='8'),
                   capture_output=True, timeout=8)
    assert wrong.returncode == 1 and b'generation changed before startup' in wrong.stderr
    assert not (LAB/'sessions').read_text()
    for request in ('auto', '0', '-1', '0303', '4084', '4094', '4095', '1.1', '601', '303 600'):
        refused(request)
    binding.write_text(single)
    (LAB/'services').write_text(service)
    refused('600')
    refused('303' if vid == 'untagged' else 'untagged')
    state = f'handoffs=v1 generation=9 {service}:{original}:'
    for invalid in ('handoffs=unavailable', state+'0:0:0:1', state+'1:1:1:0',
                    state+'0:0:0:0 600:0:0:0:0:0', state.replace('generation=9', 'generation=8')+'0:0:0:0'):
        (LAB/'override').write_text(invalid)
        refused(vid)
    (LAB/'override').unlink()
    for request in (vid, 'auto'):
        explicit = request == vid
        (LAB/'generation').write_text('9\n')
        binding.write_text(good if explicit else single)
        (LAB/'services').write_text('0 202 303 600 4083' if explicit else service)
        pinned = dict(env, UF_IPOE_GENERATION='9')
        with sp.Popen([LAB/'callback', 'watch', request], env=pinned, stdout=sp.PIPE, stderr=sp.PIPE, text=True) as owner:
            try:
                assert select.select([owner.stdout], [], [], 20)[0]
                installed = owner.stdout.readline().strip()
                assert installed.endswith('installed on '+dev+'.'), (request, installed, owner.poll())
                route, = info('-4', 'route', 'get', '203.0.113.7')
                assert (route['dev'], route['gateway'], route['prefsrc']) == (dev, '198.51.100.1', '198.51.100.20')
                assert 'UP' not in info('link', 'show', 'dev', IFACE)[0]['flags']
                probe(env)
                if explicit:
                    if vid == '303':
                        binding.write_text('binding=unavailable\n')
                        assert select.select([owner.stdout], [], [], 15)[0]
                        assert owner.stdout.readline().strip().endswith('Waiting for a newer GPON grant.')
                        reconcile_learned(env, dev, original, waiting=True)
                        (LAB/'generation').write_text('10\n')
                        binding.write_text(good.replace('generation=9', 'generation=10'))
                        assert select.select([owner.stdout], [], [], 20)[0]
                        assert owner.stdout.readline().strip().endswith('installed on '+dev+'.')
                        assert socket.if_nametoindex(dev) == original
                        probe(env)
                    owner.terminate()
                    assert owner.wait(timeout=8) == 0
                else:
                    # Replacing an unambiguous grant with a different one
                    # must never transfer the running client to that service.
                    binding.write_text(good.replace('generation=9', 'generation=10').split('untagged=')[0]+
                                       'untagged=0 vlans=600\n')
                    assert owner.wait(timeout=8) == 1
                    assert 'GPON handoff changed.' in owner.stderr.read()
            finally:
                if owner.poll() is None:
                    owner.terminate()
        stopped()
        assert socket.if_nametoindex(dev) == original and not info('-4', 'addr', 'show', 'dev', dev)
        assert 'UP' in info('link', 'show', 'dev', 'pon0')[0]['flags']
    if vid == '303':
        reconcile_learned(env, dev, original, waiting=False)
        print('Learned VLAN retained through withdrawal, reauthorized, then retired after shutdown.')
    assert len((LAB/'sessions').read_text().splitlines()) == (3 if vid == '303' else 2)
    print(f'MIPS {dev}: explicit and automatic selection, DNS, HTTP, cleanup and refusal to switch verified.')


def peer_line(stream, timeout=12):
    """A partial line must not extend the deadline or hide an early exit."""
    deadline = time.monotonic() + timeout
    line = bytearray()
    while len(line) < 4096:
        remaining = deadline - time.monotonic()
        if remaining <= 0 or not select.select([stream], [], [], remaining)[0]:
            raise TimeoutError('Timed out waiting for test peer')
        byte = os.read(stream.fileno(), 1)
        if not byte:
            raise EOFError('Test peer exited')
        if byte == b'\n':
            return line.decode().strip()
        line.extend(byte)
    raise ValueError('Overlong line from test peer')


def network(vid, *, router_trial=None):
    with sp.Popen(['unshare', '--net', sys.executable, '-B', __file__, 'upstream', os.readlink('/proc/self/ns/net'), vid],
                  stdin=sp.PIPE, stdout=sp.PIPE, text=True, start_new_session=True) as peer:
        try:
            assert peer_line(peer.stdout) == 'isolated'
            ip('link', 'add', 'pon0', 'type', 'veth', 'peer', 'name', 'olt0')
            ip('link', 'set', 'olt0', 'netns', str(peer.pid))
            peer.stdin.write('configure\n')
            peer.stdin.flush()
            status, server = peer_line(peer.stdout).split()
            assert status == 'ready' and int(server) > 1
            env = prepare(vid, router=router_trial is not None)
            if router_trial:
                router_trial(vid, env, int(server))
            elif vid == '600':
                client(env, int(server))
            else:
                alternate(env, vid)
        finally:
            if peer.poll() is None:
                os.killpg(peer.pid, 15)
                peer.wait(timeout=5)
            # Destruction of the peer namespace deletes both veth ends
            # asynchronously. Do not race that deletion with a second one.
            for _ in range(100):
                if socket.if_nameindex() == [(1, 'lo')]:
                    break
                time.sleep(.05)
            assert socket.if_nameindex() == [(1, 'lo')]


if __name__ == '__main__':
    if len(sys.argv) == 4 and sys.argv[1] == 'upstream':
        upstream()
    elif sys.argv[1:] == ['handoffs']:
        handoffs()
    else:
        for vid in ('303', '4083', 'untagged', '600'):
            isolated(os.environ.get('UF_PARENT_NET'))
            network(vid)
