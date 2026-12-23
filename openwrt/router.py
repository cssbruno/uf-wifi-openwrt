"""Build and check the separate RAM-only IPv4 router. Never produce a bank image."""
import argparse
import lzma
from pathlib import Path
import re
import stat
import struct
import subprocess
from tempfile import TemporaryDirectory
import zlib

import candidate
import image
from verify import check, get_initramfs, read_cpio, verify_rootfs, verify_tree

HERE = image.HERE
ROOT = candidate.ROOT.parent/'router'
FILENAME = 'UF-WIFI-ROUTER-RAM.uImage'
NAME = b'UF-WIFI ROUTER RAM ONLY'
CONFIG = 'd7c136c8c90e30ba9fbffe138e49c7faff5527785d299afccbcf41320a53edb6'
NFT = {
    'usr/sbin/nft': 'd6f3227f3799e6a8a9a6f9941a4aaac66b26df27dcc01a75d325c0a89cd40549',
    'usr/lib/libnftables.so.1': 'libnftables.so.1.1.0',
    'usr/lib/libnftables.so.1.1.0': 'f73575cc65778b8d12f7bfe2561b0e9bc30d2ba7992d7c770e23e7e630cff5c6',
    'usr/lib/libnftnl.so.11': 'libnftnl.so.11.7.0',
    'usr/lib/libnftnl.so.11.7.0': '8f76494695b8d2d10749359b3cff2fbf538b56be3f44ff1f304b341f468c58b9',
    'usr/lib/libmnl.so.0': 'libmnl.so.0.2.0',
    'usr/lib/libmnl.so.0.2.0': 'a3307659607a49e2c0861f55ee54856bbc33b6063f8614fdb9629660e9fd95a2',
    'usr/lib/libjansson.so.4': 'libjansson.so.4.14.0',
    'usr/lib/libjansson.so.4.14.0': '5f7bb5386a1f49f0d49ac24d04dd44505c3a100bc3bebb2d5bf3730bc6f5ea0f',
}


def check_config(data):
    check(image.sha(data) == CONFIG, 'Unexpected router kernel configuration')
    for symbol in ('NF_TABLES_IPV4', 'NFT_CT', 'NFT_MASQ', 'NF_NAT', 'NF_CONNTRACK'):
        check(f'CONFIG_{symbol}=y'.encode() in data.splitlines(), symbol)


def replace(text, before, after):
    check(text.count(before) == 1, 'Unexpected router template')
    return text.replace(before, after)


def overlay():
    # Keep the original LuCI dispatcher, token checks, procd service and
    # IPoE state machine. Only this profile advertises LAN sharing.
    init = (HERE/'luci/init').read_text()
    init = replace(init, '# Standalone wired management network. Do not offer a gateway or DNS.',
                   "mkdir -p /tmp/uf-router || return 1\n"
                   "    printf '3\\n6\\n' > /tmp/uf-router/options || return 1\n"
                   "    chmod 755 /tmp/uf-router && chmod 644 /tmp/uf-router/options || return 1")
    init = replace(init, ',255.255.255.0,1h', ',255.255.255.0,2m')
    init = replace(init, '--dhcp-option=3 --dhcp-option=6',
                   '--dhcp-optsfile=/tmp/uf-router/options --pid-file=/tmp/uf-router/dnsmasq.pid')
    view = (HERE/'luci/ipoe.ut').read_text()
    view = replace(view, 'O IPv4 pertence à ONU. A LAN e o Wi-Fi continuam isolados da PON.',
                   'Modo roteador em RAM. Iniciar o DHCP compartilha o IPv4 da ONU por NAT com a LAN '
                   'e o Wi-Fi em modo AP. Renove o DHCP dos clientes após conectar ou desconectar.')
    view = replace(view, '>Iniciar DHCP<', '>Iniciar DHCP e compartilhar<')
    view = replace(view, '>Aguardar O5 e iniciar DHCP<', '>Aguardar O5 e compartilhar por DHCP<')
    with TemporaryDirectory() as work:
        source = Path(work)/'uf-ipoe'
        source.write_bytes((HERE/'gpon/uf-ipoe').read_bytes())
        subprocess.run(['patch', '--silent', '--batch', '--fuzz=0', source,
                        HERE/'gpon/router-ipoe.patch'], cwd=work, check=True)
        script = source.read_bytes()
    return {
        'usr/bin/uf-ipoe': (0o755, script),
        'usr/libexec/uf-router': (0o644, (HERE/'gpon/uf-router').read_bytes()),
        'etc/init.d/uf-luci': (0o755, init.encode()),
        'usr/share/ucode/luci/template/ipoe.ut': (0o644, view.encode()),
    }


def check_files(files):
    verify_rootfs(files)
    candidate.check_ipoe_runtime(files)
    custom = overlay()
    for name, (mode, body) in custom.items():
        check(files[name][:2] == (stat.S_IFREG | mode, body), 'Router overlay '+name)
    for name, digest in NFT.items():
        mode, body, _ = files[name]
        if digest.startswith('lib'):
            check(stat.S_ISLNK(mode) and body.rstrip(b'\0') == digest.encode(), 'Library link '+name)
        else:
            check(stat.S_ISREG(mode) and image.sha(body) == digest, 'Router payload '+name)
    check(files['usr/sbin/nft'][0] & 0o111 and 'bin/chmod' in files, 'Router tools')
    for name, digest in (('usr/bin/uf-lease', candidate.LEASE_SHA256),
                         ('usr/sbin/px5g', candidate.PX5G_SHA256)):
        check(files[name][0] & 0o111 and image.sha(files[name][1]) == digest, name)
    with candidate.candidate_sources():
        for name, source in {**candidate.LOCAL, **candidate.IPOE_LUCI}.items():
            if name not in custom:
                check(files[name][1] == (HERE/'luci'/source).read_bytes(), name)
    for path in ('etc/config/network', 'usr/share/uf-wifi/network'):
        check(files[path][1] == (HERE/'network').read_bytes(), path)
    check(files['etc/rc.local'][1] == (HERE/'gpon/rc.local').read_bytes(), 'Passive WAN')
    check(files['etc/config/wireless'][1] == (HERE/'wifi/wireless').read_bytes(), 'Radio defaults')
    policy = files['etc/sysctl.d/10-default.conf'][1].splitlines()
    for key in (b'net.ipv4.ip_forward', b'net.ipv6.conf.default.forwarding', b'net.ipv6.conf.all.forwarding'):
        check([v for v in policy if v.startswith(key+b'=')] == [key+b'=0'], 'Global forwarding')


def header(payload):
    fields = (0x27051956, 0, 1797619815, len(payload), image.LOAD, image.LOAD,
              zlib.crc32(payload), 5, 5, 2, 0, NAME)
    raw = image.HEADER.pack(*fields)
    return raw[:4] + struct.pack('>I', zlib.crc32(raw)) + raw[8:]


def check_router(blob, dtb):
    # No 4 MiB bank target. Still reserve the original decompression gap
    # and check the final kernel, appended tree and staging ranges.
    check(len(blob) <= 6 * 1024**2 and image.LOAD+len(blob)+6*1024**2 < image.STAGING,
          'Router RAM range')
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
    print(f'RAM-only router CRC32 {zlib.crc32(blob):08x}, {len(blob)} bytes, '
          f'Linux {len(kernel)} bytes, {len(files)} entries')
    return kernel, files


def build(linux, source_dtb, output):
    wrapper = (linux/'arch/mips/boot/vmlinuz.bin').read_bytes()
    dtb = source_dtb.read_bytes()
    elf = linux/'vmlinuz'
    sections = subprocess.check_output(['readelf', '-SW', elf], text=True)
    match = re.search(r'\.appended_dtb\s+NOBITS\s+([0-9a-f]+)', sections)
    check(int.from_bytes(elf.read_bytes()[24:28], 'big') == image.LOAD and match
          and int(match[1], 16) == image.LOAD+len(wrapper), 'zboot entry and DTB')
    blob = header(wrapper+dtb) + wrapper + dtb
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
    (output/image.TREE.name).write_bytes(dtb)
    (output/'SHA256SUMS').write_bytes(sums(blob, dtb))


def sums(blob, dtb):
    return f'{image.sha(blob)}  {FILENAME}\n{image.sha(dtb)}  {image.TREE.name}\n'.encode()


def verified_files(folder=ROOT):
    blob, dtb = (folder/FILENAME).read_bytes(), (folder/image.TREE.name).read_bytes()
    check((folder/'SHA256SUMS').read_bytes() == sums(blob, dtb), 'Router SHA256')
    return check_router(blob, dtb)[1]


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
