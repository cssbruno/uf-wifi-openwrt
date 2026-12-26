"""Run only inside tests/run.sh --bridge. Hardware interfaces stay outside."""
from concurrent.futures import ThreadPoolExecutor
import json
from itertools import combinations, permutations
import os
from pathlib import Path
import select
import shlex
import socket
import struct
import subprocess
import tempfile
import threading
import time
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import ROOT

import image
from mips_tools import extract_tools


def links():
    return json.loads(subprocess.check_output(['ip', '-j', 'link', 'show'], timeout=5))


def address():
    devices = {dev['ifname']:dev for dev in links()}
    if set(devices) != {'lo','br-lan'} or 'UP' not in devices['br-lan']['flags']:
        raise RuntimeError('Unexpected interfaces in the guest')
    return devices['br-lan']['address']


def exercise(lab):
    root = lab/'guest'
    root.mkdir()
    extract_tools(root)
    for directory in ('var/run', 'root', 'sys/class/net/br-lan/bridge', 'proc',
                      'etc/config', 'usr/share/uf-wifi'):
        (lab/directory).mkdir(parents=True)
    for i in range(1,5):
        port = lab/f'sys/class/net/lan{i}'
        port.mkdir()
        (port/'carrier').write_text('0\n')
    for name in ('etc/config/wireless','usr/share/uf-wifi/wireless'):
        (lab/name).write_bytes((image.WIFI/'wireless').read_bytes())
    (lab/'proc/mounts').write_text('tmpfs / tmpfs rw 0 0\n')

    # Model only the board filesystem. BusyBox ip makes the actual change
    # in this private network. Inject the kernel's new address for readback.
    program = (image.HERE/'uf-id').read_text()
    for prefix in ('/sys/', '/usr/', '/etc/', '/var/', '/proc/', '/root/'):
        program = program.replace(prefix, str(lab)+prefix)
    shim = r"""
ip() {
    "$QEMU" -L "$GUEST" "$GUEST/busybox" ip "$@" || return 1
    /usr/bin/ip -o link show dev br-lan |
        awk '{for(i=1;i<NF;i++) if ($i=="link/ether") print $(i+1)}' > "$net/br-lan/address"
}
"""
    program = program.replace('set -eu',shim+'set -eu')
    qemu = os.environ['UF_QEMU_MIPS']
    cmd = [qemu,'-L',root,root/'busybox','ash','-c',program,'uf-id']
    env = dict(os.environ, QEMU=qemu, GUEST=str(root))

    def run(action, value=''):
        (lab/'sys/class/net/br-lan/address').write_text(address()+'\n')
        result = subprocess.run([*cmd,action,'lan-mac'],env=env,input=value+'\n',
                                text=True,capture_output=True,timeout=5)
        if result.returncode:
            raise RuntimeError(result.stderr)

    original = address()
    for _ in range(2):
        previous = address()
        chosen = '02:' + os.urandom(5).hex(':')
        run('set',chosen)
        if address() != chosen or address() == previous:
            raise RuntimeError('Bridge override did not match')
    run('clear')
    if address() != original:
        raise RuntimeError('Bridge restoration did not match')
    print('Verified two MAC changes and restoration on a running isolated Linux bridge.')


def ip(*args):
    subprocess.run(['ip', *args], check=True, timeout=5)


def wait_forwarding(port):
    # veth carrier notifications can arrive after RTM_NEWLINK has returned.
    # Wait for the bridge to forward before sending the first unique frame.
    limit = time.monotonic() + 3
    while True:
        link, = json.loads(subprocess.check_output(
            ['ip', '-j', '-d', 'link', 'show', 'dev', port], timeout=5))
        state = link['linkinfo']['info_slave_data']['state']
        if 'LOWER_UP' in link['flags'] and state == 'forwarding':
            return
        if time.monotonic() >= limit:
            raise RuntimeError(f'{port} did not recover: {state}, {link["flags"]}')
        time.sleep(.02)


def link_stats(active):
    rows = json.loads(subprocess.check_output(['ip', '-j', '-s', 'link', 'show'], timeout=5))
    up = {r['ifname'] for r in rows if r.get('master') == 'br-lan' and 'UP' in r['flags']}
    assert up == set(active), (up, active)
    return {row['ifname']: row['stats64'] for row in rows}


def check_stats(before, after, endpoints, packets, octets):
    # Count the actual test frames at the receiving sockets. Kernel counters
    # also include other EtherTypes, so they are independent lower bounds.
    for name in endpoints:
        for direction in ('rx', 'tx'):
            a, b = before[name][direction], after[name][direction]
            for key, minimum in (('packets', packets), ('bytes', octets)):
                assert b[key] - a[key] >= minimum, (name, direction, key, a, b)
            for key in ('errors', 'dropped'):
                assert b[key] == a[key], (name, direction, key, a, b)


def dhcp(dev, mac, xid, expect=True, *, servers=(), again=None):
    """One DHCP exchange on a virtual peer in the private network.
    "again" is what a returning phone sends: a request for its old address."""
    packet = struct.pack('!BBBBIHH16x6s202x4s', 1, 1, 6, 0, xid, 0, 0x8000, mac, b'\x63\x82\x53\x63')
    # The bridge and peers share this single test namespace. A UDP socket
    # would select the bridge's own address before the client has a lease.
    header = struct.pack('!BBHHHBBHII', 0x45, 0, 328, xid, 0, 64, 17, 0, 0, 0xffffffff)
    total = sum(struct.unpack('!10H', header))
    while total > 65535:
        total = (total >> 16) + (total & 65535)
    header = header[:10] + struct.pack('!H', total ^ 65535) + header[12:]
    prefix = b'\xff'*6 + mac + b'\x08\x00' + header + struct.pack('!4H', 68, 67, 308, 0)
    with socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x0800)) as client:
        client.bind((dev, 0))
        client.settimeout(2 if expect else .25)
        options = b'\x32\x04' + socket.inet_aton(again) if again else b''
        offer = socket.inet_aton(again) if again else None
        for request, reply in ((3, 5),) if again else ((1, 2), (3, 5)):
            payload = packet + bytes((53, 1, request)) + options + b'\x37\x03\x01\x03\x06\xff'
            client.send(prefix + payload.ljust(300, b'\0'))
            try:
                wire = client.recv(1600)
            except TimeoutError:
                if not expect:
                    return
                raise RuntimeError(f'No DHCP reply on {dev}')
            assert expect and wire[14] == 0x45 and wire[23] == 17
            assert wire[26:30] == socket.inet_aton('192.168.58.1')
            assert struct.unpack('!HH', wire[34:38]) == (67, 68)
            data = wire[42:]
            assert data[:3] == b'\x02\x01\x06' and data[4:8] == packet[4:8] and data[28:34] == mac
            assert data[236:240] == packet[236:] and data[16:19] == b'\xc0\xa8\x3a' and 100 <= data[19] <= 249
            fields = {}
            i = 240
            while data[i] != 255:
                key = data[i]
                i += 1
                if key:
                    size = data[i]
                    fields[key] = data[i+1:i+1+size]
                    i += size + 1
            assert fields[53] == bytes([reply]) and fields[54] == wire[26:30]
            if servers:
                assert fields.get(3) == wire[26:30], fields
                assert fields.get(6) == b''.join(socket.inet_aton(ip) for ip in servers), fields
            else:
                assert 3 not in fields and 6 not in fields, fields
            if request == 1:
                offer = data[16:20]
                options = b'\x32\x04' + offer + b'\x36\x04' + fields[54]
            else:
                assert data[16:20] == offer
        return socket.inet_ntoa(offer)


def recover_ap(lab, peer, mac, lease, check_traffic):
    """Replace the radio and netifd only. Run both commands in MIPS ash."""
    from test_wifi import GUEST, RADIO_STATUS

    root = lab/'guest'
    qemu = os.environ['UF_QEMU_MIPS']
    env = dict(os.environ, LAB=str(lab), ROOT=str(root), QEMU=qemu,
               AP_RESULT=json.dumps(dict(ssid='UFiber-AP', status='ENABLED', freq=2412)))
    profile = lab/'etc/config/wireless'
    template = profile.read_bytes()
    events = lab/'events'
    member = lab/'sys/class/net/br-lan/brif/phy0-ap0'
    member.parent.mkdir()
    # /sys is deliberately absent from the sandbox. Mirror membership in
    # the fixture and separately check the kernel's actual link and traffic.
    services = RADIO_STATUS + GUEST + r"""
wifi() {
    echo "$*" >> "$LAB/events"
    case "$*" in
        'down radio0')
            /usr/bin/ip link set ap0 down
            /usr/bin/ip link set ap0 nomaster
            rmdir "$bridge/phy0-ap0" 2>/dev/null || :
            ;;
        'up radio0')
            /usr/bin/ip link set ap0 master br-lan
            /usr/bin/ip link set ap0 up
            [ "$FAIL_UP" = 0 ] || return 1
            mkdir "$bridge/phy0-ap0"
            printf 'wpa=2\nwpa_pairwise=CCMP\n' > "$ap_conf"
            ;;
        *) return 1 ;;
    esac
}
"""
    def run(name, *args, fail=False):
        program = (root/name).read_text()
        for path in ('/sys/', '/etc/', '/proc/', '/var/', '/usr/', '/root/'):
            program = program.replace(path, str(lab)+path)
        marker = '\nmode=check\n' if name == 'uf-recover' else '\nmode=${1:-check}\n'
        assert program.count(marker) == 1
        program = program.replace(marker, services+marker)
        result = subprocess.run([qemu, '-L', root, root/'busybox', 'ash', '-c', program, name, *args],
                                env=dict(env, FAIL_UP=str(int(fail))), input='bridge_test_key\n' if args else '',
                                text=True, capture_output=True, timeout=15)
        assert 'bridge_test_key' not in result.stdout + result.stderr
        assert result.returncode == (1 if fail else 0), result.stderr
        assert not (lab/'var/run/uf-ap.lock').exists()
        assert not list(profile.parent.glob('.uf-ap.*'))

    def detach(xid):
        ip('link', 'set', 'ap0', 'nomaster')
        member.rmdir()
        assert 'master' not in next(d for d in links() if d['ifname'] == 'ap0')
        dhcp(peer, mac, xid, expect=False)

    run('uf-ap', 'on')
    wait_forwarding('ap0')
    saved = profile.read_bytes()
    assert saved != template
    run('uf-recover')
    assert events.read_text().splitlines() == ['up radio0']
    detach(301)
    run('uf-recover')
    wait_forwarding('ap0')
    assert profile.read_bytes() == saved and dhcp(peer, mac, 302) == lease
    assert events.read_text().splitlines() == ['up radio0', 'down radio0', 'up radio0']
    check_traffic()
    # Lose the acknowledgement after the kernel already rejoined the AP.
    detach(303)
    run('uf-recover', fail=True)
    port = next(d for d in links() if d['ifname'] == 'ap0')
    assert 'master' not in port and 'UP' not in port['flags']
    assert profile.read_bytes() == template and not member.exists()
    assert events.read_text().splitlines()[3:] == ['down radio0', 'up radio0', 'down radio0', 'reload']
    run('uf-recover')
    assert len(events.read_text().splitlines()) == 7
    print('AP recovered bridge membership and DHCP, then rolled back a lost restart acknowledgement.')


def service_test(lab):
    """Use four wired peers and a bridge-side AP stand-in. No radio."""
    ports = [f'lan{i}' for i in range(1, 5)] + ['ap0', 'pon0']
    peers = {}
    for index, name in enumerate(ports):
        dev = f'peer{index}'
        ip('link', 'add', name, 'type', 'veth', 'peer', 'name', dev)
        if name != 'pon0':
            ip('link', 'set', name, 'master', 'br-lan')
        ip('link', 'set', name, 'up')
        ip('link', 'set', dev, 'up')
        peers[name] = dev
    ip('addr', 'add', '192.168.58.1/24', 'dev', 'br-lan')
    devices = {d['ifname']: d for d in links()}
    assert {n for n in devices if devices[n].get('master') == 'br-lan'} == set(ports[:-1])
    macs = {p: bytes.fromhex(devices[d]['address'].replace(':', '')) for p, d in peers.items()}
    receivers = {}
    for port, peer in peers.items():
        channel = socket.socket(socket.AF_PACKET, socket.SOCK_RAW, socket.htons(0x88b5))
        channel.bind((peer, 0))
        receivers[port] = channel

    def flood(port, other):
        # Only this experimental EtherType is admitted to the test sockets.
        frame = b'\xff' * 6 + macs[port] + b'\x88\xb5' + os.urandom(1500)
        if receivers[port].send(frame) != len(frame):
            raise AssertionError('Incomplete test frame')
        targets = {receivers[p] for p in other}
        until = time.monotonic() + 1
        while targets:
            pending = select.select(list(receivers.values()), [], [], max(0, until-time.monotonic()))[0]
            if not pending or time.monotonic() > until:
                raise AssertionError((port, other))
            for sock in pending:
                if sock not in targets or sock.recv(1600) != frame:
                    raise AssertionError('Unexpected flood response')
                targets.remove(sock)
        assert not select.select(list(receivers.values()), [], [], .03)[0]

    def unicast_matrix():
        # Only inside this disposable namespace, after every source has
        # been learned again. Include the AP peer and keep the separate
        # PON socket listening throughout each pair's exchange.
        members = ports[:-1]
        for name in members:
            flood(name, set(members) - {name})
        paths = delivered = 0
        for source in members:
            for target in members:
                if source == target:
                    continue
                paths += 1
                prefix = macs[target] + macs[source] + b'\x88\xb5'
                frames = [prefix + struct.pack('!HH', paths, n) + os.urandom(size - 18)
                          for n, size in enumerate((64, 512, 1514) * 8)]
                for frame in frames:
                    assert receivers[source].send(frame) == len(frame)
                for frame in frames:
                    pending = select.select(list(receivers.values()), [], [], 1)[0]
                    assert pending == [receivers[target]], (source, target, pending)
                    assert pending[0].recv(1600) == frame, (source, target)
                    delivered += 1
                assert not select.select(list(receivers.values()), [], [], .01)[0]
        assert paths == 20 and delivered == 480
        print(f'Bridge unicast after link recovery: {paths} directed paths, '
              f'{delivered} ordered frames, no copies on other ports or PON.')

    def duplex(left, right, sizes):
        # Both peers transmit before either receive queue is drained.
        # A late copy from a previous run cannot match the new marker.
        marker = time.monotonic_ns()
        directions = [(left, right), (right, left)]
        expected = {}
        for source, target in directions:
            prefix = macs[target] + macs[source] + b'\x88\xb5'
            expected[receivers[target]] = [
                prefix + struct.pack('!QH', marker, seq) + os.urandom(size - 24)
                for seq, size in enumerate(sizes)]
        start = time.monotonic_ns()
        for seq in range(len(sizes)):
            for source, target in directions:
                frame = expected[receivers[target]][seq]
                assert receivers[source].send(frame) == len(frame)
        deadline = start + 2_000_000_000
        counts = {sock: 0 for sock in expected}
        while sum(counts.values()) < 2 * len(sizes):
            remaining = max(0, deadline-time.monotonic_ns()) / 1e9
            pending = select.select(list(receivers.values()), [], [], remaining)[0]
            assert pending, (left, right, 'missing frame')
            for sock in pending:
                assert sock in expected and counts[sock] < len(sizes), (left, right, 'extra copy')
                assert sock.recv(1600) == expected[sock][counts[sock]], (left, right, counts[sock])
                counts[sock] += 1
        end = time.monotonic_ns()
        assert end > start and not select.select(list(receivers.values()), [], [], .01)[0]
        return end, end - start

    def duplex_matrix(phase):
        # A Linux veth reference only. Timings include Python and the
        # scheduler. Exclude frame preparation and the quiet interval.
        for name in ports[:-1]:
            flood(name, set(ports[:-1]) - {name})
        sizes = (64, 512, 1514) * 16
        times = []
        for left, right in combinations(ports[:-1], 2):
            _, elapsed = duplex(left, right, sizes)
            times.append(elapsed)
            print(f'Bridge duplex {phase} {left} {right} frames_each={len(sizes)} '
                  f'payload_each={sum(sizes)-14*len(sizes)} elapsed_ns={elapsed}')
        assert len(times) == 10
        print(f'Bridge duplex {phase}: {len(times)} pairs, {2*len(sizes)*len(times)} ordered frames.')

    def concurrent_matrix(phase, active):
        # One sender per active peer. Bound each burst so that even the
        # busiest socket queues at most 48 test frames before being drained.
        # Leave all sockets open, including the failed link and the PON.
        for port in active:
            flood(port, set(active) - {port})
        sizes = (64, 512, 1514) * 16
        marker = time.monotonic_ns()
        frames = {}
        paths = {}
        for src, dst in permutations(active, 2):
            header = macs[dst] + macs[src] + b'\x88\xb5'
            frames[src, dst] = [header + struct.pack('!QH', marker, i) + os.urandom(size - 24)
                                for i, size in enumerate(sizes)]
            paths[receivers[dst], header] = (src, dst)
        counts = dict.fromkeys(frames, 0)
        barrier = threading.Barrier(len(active), timeout=3)

        def send_burst(src, offset):
            barrier.wait()
            for i in range(offset, offset + 12):
                for dst in active:
                    if dst != src:
                        frame = frames[src, dst][i]
                        assert receivers[src].send(frame) == len(frame)

        with ThreadPoolExecutor(max_workers=len(active)) as pool:
            before = link_stats(active)
            start = time.monotonic_ns()
            for offset in range(0, len(sizes), 12):
                jobs = [pool.submit(send_burst, src, offset) for src in active]
                for job in jobs:
                    job.result(timeout=5)
                deadline = time.monotonic() + 2
                remaining = 12 * len(frames)
                while remaining:
                    ready = select.select(list(receivers.values()), [], [],
                                          max(0, deadline - time.monotonic()))[0]
                    assert ready, (phase, 'missing frames', counts)
                    for sock in ready:
                        frame = sock.recv(1600)
                        path = paths.get((sock, frame[:14]))
                        assert path is not None, (phase, 'unexpected destination or source')
                        index = counts[path]
                        assert index < offset + 12 and frame == frames[path][index], (phase, path, index)
                        counts[path] += 1
                        remaining -= 1
            elapsed = time.monotonic_ns() - start
            assert elapsed > 0 and set(counts.values()) == {len(sizes)}
            assert not select.select(list(receivers.values()), [], [], .03)[0], (phase, 'extra copy')
            after = link_stats(active)
        endpoints = [dev for name in active for dev in (name, peers[name])]
        fanout = len(active) - 1
        check_stats(before, after, endpoints, fanout * len(sizes), fanout * sum(sizes))
        payload = fanout * (sum(sizes) - 14 * len(sizes))
        print(f'Bridge concurrent {phase} paths={len(frames)} frames={sum(counts.values())} '
              f'payload_per_port_each_way={payload} elapsed_ns={elapsed}')

    # Use the image's lease policy with the host-native daemon in Bubblewrap.
    script = (image.HERE/'luci/init').read_text().replace('\\\n', ' ')
    args = shlex.split(next(s for s in script.splitlines() if 'command /usr/sbin/dnsmasq' in s))
    assert args[2:6] == ['/usr/sbin/dnsmasq', '-k', '-C', '/dev/null']
    command = ['dnsmasq', '--no-daemon', '--no-hosts', '--no-resolv', '--no-ping',
               '--log-facility=-', *args[4:]]
    with subprocess.Popen(command) as daemon:
        try:
            time.sleep(.25)
            assert daemon.poll() is None
            members = set(ports[:-1])
            leases = {}
            for port in members:
                wait_forwarding(port)
            duplex_matrix('before')
            concurrent_matrix('before', ports[:-1])
            for i, port in enumerate(ports[:-1]):
                flood(port, members - {port})
                leases[port] = dhcp(peers[port], macs[port], 100+i)
                ip('link', 'set', port, 'down')
                other = ports[(i+1) % 5]
                flood(other, members - {other, port})
                concurrent_matrix('down-' + port, [p for p in ports[:-1] if p != port])
                start = time.monotonic_ns()
                ip('link', 'set', port, 'up')
                wait_forwarding(port)
                forwarded = time.monotonic_ns()
                assert dhcp(peers[port], macs[port], 150+i) == leases[port]
                bound = time.monotonic_ns()
                # The DHCP broadcast has refreshed the source MAC.
                end, _ = duplex(port, other, (1514,))
                print(f'Bridge recovered {port} forwarding_ns={forwarded-start} '
                      f'dhcp_ns={bound-start} duplex_ns={end-start}')
                flood(port, members - {port})
            assert len(set(leases.values())) == 5
            for i, port in enumerate(ports[:-1]):
                assert dhcp(peers[port], macs[port], 200+i) == leases[port]
            unicast_matrix()
            duplex_matrix('after')
            concurrent_matrix('after', ports[:-1])
            recover_ap(lab, peers['ap0'], macs['ap0'], leases['ap0'], unicast_matrix)
            assert dhcp(peers['lan1'], macs['lan1'], 304) == leases['lan1']
            flood('lan1', members - {'lan1', 'ap0'})
            flood('pon0', set())
            dhcp(peers['pon0'], macs['pon0'], 205, expect=False)
            assert daemon.poll() is None
        finally:
            daemon.terminate()
            daemon.wait(5)
            for sock in receivers.values():
                sock.close()
    print('Verified four virtual LAN links, AP bridge peer, DHCP, recovery and PON separation.')


def main():
    parent = os.environ.get('UF_PARENT_NET')
    if (not parent or os.getuid() != 0 or parent == os.readlink('/proc/self/ns/net')
            or [d['ifname'] for d in links()] != ['lo']):
        raise SystemExit('Use bash tests/run.sh --bridge from an unprivileged account.')
    subprocess.run(['ip','link','add','br-lan','type','bridge'],check=True,timeout=5)
    subprocess.run(['ip','link','set','br-lan','up'],check=True,timeout=5)
    with tempfile.TemporaryDirectory() as folder:
        exercise(Path(folder))
        service_test(Path(folder))


if __name__ == '__main__':
    main()
