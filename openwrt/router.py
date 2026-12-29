"""Build and check the base of the installed images.

It has no flash and no laser. The tests on the PC start it. It never goes to a router.
"""
import argparse
from contextlib import contextmanager
import json
import lzma
from pathlib import Path
import re
import stat
import struct
import subprocess
from tempfile import TemporaryDirectory
from threading import RLock
import zlib

import image
import shared
from verify import check, get_initramfs, read_cpio, verify_rootfs, verify_tree

HERE = image.HERE
ROOT = HERE.parent/'work/uf-wifi-build/router'
FILENAME = 'UF-WIFI-ROUTER-TEST.uImage'
LABEL = 'Router for the tests'
NAME = b'UF-WIFI ROUTER TEST ONLY'
CONFIG = '24c70291d82b8ee7e0c15725b18aa104de7ba7a2229eee197f726cce99f985bc'
NFT = {
    'usr/sbin/nft': 'b1d5b70abffda16bd9a439a84a065d24976e7b8b8300a4b5a9ef529d5c6c075b',
    'usr/lib/libnftables.so.1': 'libnftables.so.1.1.0',
    'usr/lib/libnftables.so.1.1.0': '9b8b9ee872a8a3c43d21b6e5d88622349b715f52418012cf5e769aa8208206ba',
    'usr/lib/libnftnl.so.11': 'libnftnl.so.11.7.0',
    'usr/lib/libnftnl.so.11.7.0': '2950478fbd465ffb5036475aa28b053524a7ba7fed2587a2f574ae7fd9b5eaaa',
    'usr/lib/libmnl.so.0': 'libmnl.so.0.2.0',
    'usr/lib/libmnl.so.0.2.0': '99a796d71287d1f5f89b632215460f42e7ac84e6b14a302b8034d998c42acbb9',
    'usr/lib/libjansson.so.4': 'libjansson.so.4.14.0',
    'usr/lib/libjansson.so.4.14.0': '8e0b6f233831d4f4a7db182c7025be5010ed333d7e344658162a81a9407abbf7',
}
# Client only. Both files come from the pinned OpenWrt root filesystem.
PPP = {
    'usr/sbin/pppd': '076ea1fe52de6f94a9663b49c89af57765a731f5f4cc6112cea11df687b648ba',
    'usr/lib/pppd/2.5.2/pppoe.so': '8897e32a673eccb96984914a9230ca0ceff5839c29682885f7451ad0342e5db6',
}

# A router forwards nearly every frame. Merging TCP frames on arrival would
# only make the CPU check, split and copy them again, because no port here can
# split or sum in hardware. eth0 carries the LAN ports with the tag of the
# switch, which nothing can merge. netifd reads these defaults from board.json,
# by exact name. The radio takes up to four networks, or a link to another router.
PORTS = ('eth0', 'lan1', 'lan2', 'lan3', 'lan4', 'phy0-ap0', 'phy0-ap1', 'phy0-ap2', 'phy0-ap3', 'phy0-sta0')
DEVICES = {'network_device': {port: {'gro': False} for port in PORTS}}
BOARD = {'model': {'id': 'ubnt,uf-wifi', 'name': 'Ubiquiti UFiber WiFi'}, **DEVICES}

# Failsafe is off in these images, but this step would still wait a second
# for a key that only selects a debug level.
FAILSAFE = 'lib/preinit/30_failsafe_wait'
# After each start procd runs the same script with "running" and drops the
# answer. Leave before the script loads its libraries.
RC, LIBRARIES = 'etc/rc.common', '. $IPKG_INSTROOT/lib/functions.sh\n'
RC_SHA256 = 'd9a8797b638a9aca0d57260bffa3d59988e2956f9284b341bf5eb5a1da0047e2'
RUNNING = '[ "$2" = running ] && [ "$PPID" = 1 ] && exit 0\n'


# OpenWrt counts bytes and packets per connection. Nothing in these images reads
# the counts, and a 32-bit CPU takes a lock for each of them.
CONNTRACK, ACCOUNTING = 'etc/sysctl.d/11-nf-conntrack.conf', b'net.netfilter.nf_conntrack_acct'
# For 256 MiB of RAM the kernel chooses 4096 connections. One computer with file
# sharing can hold that many for hours, and then no device opens a new one.
# Four times as many take about 5 MiB once they are in use.
ROOM = b'net.netfilter.nf_conntrack_buckets=16384\nnet.netfilter.nf_conntrack_max=16384\n'


def limits(body):
    check(body.splitlines().count(ACCOUNTING+b'=1') == 1 and body.endswith(b'\n') and
          b'nf_conntrack_max' not in body and b'nf_conntrack_buckets' not in body, 'Unexpected connection tracking defaults')
    return body.replace(ACCOUNTING+b'=1', ACCOUNTING+b'=0') + ROOM


# A gateway can point to another one for a single address with an ICMP redirect.
# The supervisor takes such a route to a name server for a fault and hangs up.
DEFAULTS = 'etc/sysctl.d/10-default.conf'
STEADY = b'net.ipv4.conf.all.accept_redirects=0\nnet.ipv4.conf.default.accept_redirects=0\n'


def steady(body):
    check(b'accept_redirects' not in body and body.endswith(b'\n'), 'Unexpected network defaults')
    return body + STEADY


SHARING = ('NF_TABLES_IPV4', 'NFT_CT', 'NFT_MASQ', 'NF_NAT', 'NF_CONNTRACK', 'NF_FLOW_TABLE_INET', 'NFT_FLOW_OFFLOAD', 'PPP', 'PPPOE', 'SCHED_SMT',
           'JUMP_LABEL', 'CC_OPTIMIZE_FOR_PERFORMANCE')
PROTECTIONS = ('FORTIFY_SOURCE', 'HARDENED_USERCOPY', 'LIST_HARDENED', 'SCHED_STACK_END_CHECK', 'SLAB_BUCKETS', 'SLAB_FREELIST_HARDENED', 'SLAB_FREELIST_RANDOM')
# These cost instructions on every frame or system call. DEBUG_SECTION_MISMATCH
# keeps small functions out of line in the whole kernel, and HIGHMEM looks up a
# mapping on every DMA buffer. All the RAM of this board is directly mapped.
COSTLY = ('DEBUG_SECTION_MISMATCH', 'HIGHMEM', 'AUDIT', 'BRIDGE_NETFILTER', 'CGROUPS', 'DEBUG_NET', 'FTRACE', 'KPROBES', 'PERF_EVENTS', 'PREEMPT',
          'PROVE_LOCKING', 'PSI', 'SCHEDSTATS', 'SLUB_STATS')


def check_options(lines, more=()):
    for symbol in (*SHARING, *PROTECTIONS, *more):
        check(f'CONFIG_{symbol}=y'.encode() in lines, symbol)
    # Check every assignment, including modules and duplicate definitions.
    assigned = {line.partition(b'=')[0] for line in lines if line.startswith(b'CONFIG_') and b'=' in line}
    for symbol in COSTLY:
        check(f'CONFIG_{symbol}'.encode() not in assigned, symbol)


def check_config(data):
    check_options(data.splitlines())
    check(image.sha(data) == CONFIG, 'Unexpected router kernel configuration')


def replace(text, before, after):
    check(text.count(before) == 1, 'Unexpected router template')
    return text.replace(before, after)


def quicken(files):
    """Remove waits from the start-up files of the root filesystem, for rootfs.py."""
    del files[FAILSAFE]
    kind, body, mode = files[RC]
    files[RC] = kind, replace(body.decode(), LIBRARIES, RUNNING+LIBRARIES).encode(), mode


# The fiber image does this in the supervised process, including on respawn.
LEASE_SETUP = """mkdir -p /tmp/uf-router || return 1
    # A restart during a session keeps what the session offers.
    [ -s /tmp/uf-router/options ] ||
        printf '3\\n6\\n58,15\\n' > /tmp/uf-router/options || return 1
    chmod 755 /tmp/uf-router && chmod 644 /tmp/uf-router/options || return 1"""


def overlay():
    # Keep the original LuCI dispatcher, token checks, procd service and
    # IPoE state machine. Only this profile advertises LAN sharing.
    init = (HERE/'luci/init').read_text()
    init = replace(init, '# Standalone wired management network. Do not offer a gateway or DNS.', LEASE_SETUP)
    init = replace(init, '192.168.58.149,255.255.255.0,1h', '192.168.58.249,255.255.255.0,2m')
    # procd gives a service up after five quick failures. Without the page or
    # the addresses there is no way in, so let it try forever.
    check(init.count('respawn 300 5 5') == 3, 'Panel services')
    init = init.replace('respawn 300 5 5', 'respawn 300 5 0')
    # The leases live in RAM and clients renew every minute. Confirm the
    # addresses they still hold after a restart, and spare the log.
    init = replace(init, '--dhcp-option=3 --dhcp-option=6',
                   '--dhcp-optsfile=/tmp/uf-router/options --pid-file=/tmp/uf-router/dnsmasq.pid '
                   '--dhcp-authoritative --quiet-dhcp')
    view = (HERE/'luci/ipoe.ut').read_text()
    view = replace(view, 'The IPv4 address belongs to the ONU. The LAN and Wi-Fi stay isolated from the PON.',
                   'Router mode in RAM. Starting the connection shares the ONU IPv4 address through NAT with the LAN '
                   'and Wi-Fi in AP mode. Renew DHCP on the clients after connecting or disconnecting.')
    view = replace(view, '>Start DHCP<', '>Connect and share<')
    view = replace(view, '>Wait for O5 and start DHCP<', '>Wait for O5, connect and share<')
    with TemporaryDirectory() as work:
        source = Path(work)/'uf-ipoe'
        source.write_bytes((HERE/'gpon/uf-ipoe').read_bytes())
        subprocess.run(['patch', '--silent', '--batch', '--fuzz=0', source,
                        HERE/'gpon/router-ipoe.patch'], cwd=work, check=True)
        script = source.read_bytes()
    return {
        'usr/bin/uf-ipoe': (0o755, script),
        'usr/libexec/uf-router': (0o644, (HERE/'gpon/uf-router').read_bytes()),
        'usr/libexec/uf-ppp': (0o644, (HERE/'gpon/uf-ppp').read_bytes()),
        'etc/init.d/uf-luci': (0o755, init.encode()),
        'usr/share/ucode/luci/template/ipoe.ut': (0o644, view.encode()),
    }


def check_files(files):
    verify_rootfs(files)
    shared.check_ipoe_runtime(files)
    custom = overlay()
    for name, (mode, body) in custom.items():
        check(files[name][:2] == (stat.S_IFREG | mode, body), 'Router overlay '+name)
    for name, digest in {**NFT, **PPP}.items():
        mode, body, _ = files[name]
        if digest.startswith('lib'):
            check(stat.S_ISLNK(mode) and body.rstrip(b'\0') == digest.encode(), 'Library link '+name)
        else:
            check(stat.S_ISREG(mode) and image.sha(body) == digest, 'Router payload '+name)
    check(files['usr/sbin/nft'][0] & 0o111 and files['usr/sbin/pppd'][0] & 0o111 and
          {'bin/chmod', 'usr/bin/mkfifo', 'usr/bin/pgrep', 'usr/bin/taskset'} <= files.keys(), 'Router tools')
    for name, digest in (('usr/bin/uf-lease', shared.LEASE_SHA256),
                         ('usr/sbin/px5g', shared.PX5G_SHA256)):
        check(files[name][0] & 0o111 and image.sha(files[name][1]) == digest, name)
    with shared.local_sources():
        for name, source in {**shared.LOCAL, **shared.IPOE_LUCI}.items():
            if name not in custom:
                check(files[name][1] == (HERE/'luci'/source).read_bytes(), name)
    network = (HERE/'network').read_bytes()
    for path in ('etc/config/network', 'usr/share/uf-wifi/network'):
        check(files[path][1] == network, path)
    check(files['etc/rc.local'][1] == (HERE/'gpon/rc.local').read_bytes(), 'Passive WAN')
    check(files['etc/config/wireless'][1] == (HERE/'wifi/wireless').read_bytes(), 'Radio defaults')
    board = json.loads(files['etc/board.json'][1])
    check(board['network_device'] == DEVICES['network_device'], 'Merging of received frames')
    check(files[DEFAULTS][1].endswith(STEADY), 'Redirects')
    policy = files[DEFAULTS][1].splitlines()
    for key in (b'net.ipv4.ip_forward', b'net.ipv6.conf.default.forwarding', b'net.ipv6.conf.all.forwarding'):
        check([v for v in policy if v.startswith(key+b'=')] == [key+b'=0'], 'Global forwarding')
    tracking = files[CONNTRACK][1].splitlines()
    check([v for v in tracking if v.startswith(ACCOUNTING+b'=')] == [ACCOUNTING+b'=0'], 'Connection accounting')
    check(files[CONNTRACK][1].endswith(ROOM), 'Connection table')
    # The kernel's own default would keep an idle connection for five days.
    check(b'net.netfilter.nf_conntrack_tcp_timeout_established=7440' in tracking, 'Connection timeout')
    check(FAILSAFE not in files and image.sha(files[RC][1]) == RC_SHA256, 'Start-up waits')


def header(payload):
    fields = (0x27051956, 0, 1797619815, len(payload), image.LOAD, image.LOAD,
              zlib.crc32(payload), 5, 5, 2, 0, NAME)
    raw = image.HEADER.pack(*fields)
    return raw[:4] + struct.pack('>I', zlib.crc32(raw)) + raw[8:]


def check_router(blob, dtb):
    # No 4 MiB bank target. Still reserve the original decompression gap
    # and check the final kernel, appended tree and staging ranges.
    check(len(blob) <= 6 * 1024**2 and image.LOAD+len(blob)+6*1024**2 < image.STAGING,
          'Router size')
    payload = blob[image.HEADER.size:]
    check(header(payload) == blob[:image.HEADER.size] and payload.endswith(dtb), 'Router header or DTB')
    verify_tree(dtb)
    wrapper = payload[:-len(dtb)]
    offset = wrapper.index(bytes.fromhex('fd377a585a0000016922de36'))
    decoder = lzma.LZMADecompressor(lzma.FORMAT_XZ, memlimit=160*1024**2)
    kernel = decoder.decompress(wrapper[offset:], max_length=image.LOAD-image.KERNEL)
    tail = decoder.unused_data
    check(decoder.eof and 4 <= len(tail) < 20 and tail[:4] == struct.pack('<I', len(kernel))
          and not any(tail[4:]) and len(kernel) % 32 == 0 and len(dtb) < 1024**2
          and image.KERNEL+len(kernel)+len(dtb) < image.LOAD, 'Router decompression range')
    check_config(zlib.decompress(kernel[kernel.index(b'IKCFG_ST\x1f\x8b')+8:], 31))
    check(all(tag in kernel for tag in (b'UF-WIFI GPON monitor ready', b'onu_handoffs\0',
          b'controller_state_code=unavailable', b'handoffs=v1 generation=%u\0')), 'Passive ONU')
    files = read_cpio(get_initramfs(kernel))
    check_files(files)
    print(f'{LABEL} CRC32 {zlib.crc32(blob):08x}, {len(blob)} bytes, '
          f'Linux {len(kernel)} bytes, {len(files)} entries')
    return kernel, files


def build(linux, source_dtb, output):
    wrapper = (linux/'arch/mips/boot/vmlinuz.bin').read_bytes()
    dtb = source_dtb.read_bytes()
    elf = linux/'vmlinuz'
    sections = subprocess.check_output(['readelf', '-SW', elf], text=True)
    match = re.search(r'\.appended_dtb\s+NOBITS\s+([0-9a-f]+)', sections)
    check(image.zboot_entry(elf) == image.LOAD and match
          and int(match[1], 16) == image.LOAD+len(wrapper), 'zboot entry and DTB')
    payload = wrapper + dtb
    blob = header(payload) + payload
    raw, _ = check_router(blob, dtb)
    check(raw == (linux/'arch/mips/boot/compressed/vmlinux.bin').read_bytes(), 'Linux mismatch')
    symbols = {p[2]: int(p[0], 16) for line in (linux/'System.map').read_text().splitlines()
               if len(p := line.split()) == 3 and p[2] in ('_text', '__appended_dtb', '_end', 'kernel_entry')}
    command = (linux/'arch/mips/boot/compressed/.head.o.cmd').read_text()
    entry = int(re.search(r'KERNEL_ENTRY=(0x[0-9a-f]+)', command)[1], 16) & 0xffffffff
    check(symbols['_text'] == image.KERNEL and symbols['__appended_dtb'] == image.KERNEL+len(raw)
          and symbols['_end'] < image.LOAD and entry == symbols['kernel_entry'], 'Router symbols')
    output.mkdir()
    (output/FILENAME).write_bytes(blob)
    (output/image.TREE).write_bytes(dtb)
    (output/'SHA256SUMS').write_bytes(sums(blob, dtb))


def sums(blob, dtb):
    return f'{image.sha(blob)}  {FILENAME}\n{image.sha(dtb)}  {image.TREE}\n'.encode()


def verified_contents(folder=ROOT):
    """Keep the exact bytes checked, even if a new build replaces the files."""
    blob, dtb = (folder/FILENAME).read_bytes(), (folder/image.TREE).read_bytes()
    check((folder/'SHA256SUMS').read_bytes() == sums(blob, dtb), 'Router SHA256')
    return blob, check_router(blob, dtb)[1]


def verified_files(folder=ROOT):
    return verified_contents(folder)[1]


BASE_PROFILE = dict(NAME=NAME, FILENAME=FILENAME, LABEL=LABEL, check_config=check_config,
                    verify_tree=verify_tree, check_files=check_files, check_router=check_router)


_profile_lock = RLock()


@contextmanager
def profile(overrides):
    """Run a build or a check, then restore the calling profile even on failure."""
    with _profile_lock:
        current = globals()
        previous = {name: current[name] for name in BASE_PROFILE}
        current.update({name: overrides.get(name, default) for name, default in BASE_PROFILE.items()})
        try:
            yield
        finally:
            current.update(previous)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--config', type=Path)
    action.add_argument('--build', type=Path, nargs=3, metavar=('LINUX', 'DTB', 'OUTPUT'))
    args = parser.parse_args()
    if args.config:
        check_config(args.config.read_bytes())
    elif args.build:
        build(*args.build)
    else:
        verified_files()
