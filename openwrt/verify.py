#!/usr/bin/env python3
"""Offline checks for this UF-WIFI serial diagnostic. No build tree required."""
import hashlib
import json
import lzma
import posixpath
import stat
import struct
import sys
import zlib
from pathlib import Path

HERE = Path(__file__).resolve().parent
MIB = 1 << 20


def check(ok, message):
    if not ok:
        raise ValueError(message)


def unpack_uimage(data):
    check(77 < len(data) < 8*MIB, "image length")
    magic, hcrc, _, size, load, entry, dcrc, os_id, arch, kind, comp, name = (
        struct.unpack_from(">7I4B32s", data))
    check(magic == 0x27051956, "legacy uImage magic")
    check(zlib.crc32(data[:4]+bytes(4)+data[8:64]) == hcrc, "header CRC")
    check((os_id, arch, kind, comp) == (5, 5, 2, 3), "not Linux/MIPS/kernel/LZMA")
    check(name.rstrip(b'\0') == b'UF-WIFI RAM TEST ONLY', "image name")
    body = data[64:]
    check(len(body) == size, "payload length")
    check(zlib.crc32(body) == dcrc, "payload CRC")
    length = int.from_bytes(body[5:13], "little")
    check(0 < length < 8*MIB, "LZMA length")
    decoder = lzma.LZMADecompressor(lzma.FORMAT_ALONE, memlimit=32*MIB)
    raw = decoder.decompress(body, max_length=8*MIB)
    check(decoder.eof and not decoder.unused_data and len(raw) == length, "LZMA stream")
    check(load == 0x80100000 and load < entry < load+length and not entry%4, "addresses")
    return raw, load, entry


def read_tree(blob):
    magic, size, start, strings, _, ver, _, _, nstr, nstruct = struct.unpack_from(">10I", blob)
    check((magic, size, ver) == (0xd00dfeed, len(blob), 17), "DTB header")
    check(start+nstruct <= strings and strings+nstr <= size, "DTB bounds")
    stream = blob[start:start+nstruct]
    names = blob[strings:strings+nstr]
    stack, tree, pos = [], {}, 0
    while pos < nstruct:
        token, = struct.unpack_from(">I", stream, pos)
        pos += 4
        if token == 1:
            end = stream.index(0, pos)
            stack.append(stream[pos:end].decode())
            path = "/".join(stack) or "/"
            check(path not in tree, "duplicate DT node")
            tree[path] = {}
            pos = (end+4) & ~3
        elif token == 2:
            check(stack, "unmatched DT node")
            stack.pop()
        elif token == 3:
            length, off = struct.unpack_from(">II", stream, pos)
            pos += 8
            key = names[off:names.index(0, off)].decode()
            check(pos+length <= nstruct, "DT property size")
            tree["/".join(stack) or "/"][key] = stream[pos:pos+length]
            pos = (pos+length+3) & ~3
        elif token == 9:
            check(not stack, "unclosed DT node")
            return tree
        else:
            check(token == 4, "DT token")
    raise ValueError("missing DT end")


def verify_tree(dtb, ap=False):
    dt = read_tree(dtb)
    check(dt['/']['compatible'] == b'ubnt,uf-wifi\0realtek,rtl9607c-soc\0', "board")
    check(dt['/memory@0']['reg'] == struct.pack('>II', 0, (256 if ap else 128)*MIB), "RAM limit")
    check(dt['/aliases']['serial0'] == b'/soc/uart@2000\0', "UART mapping")
    check(dt['/chosen']['stdout-path'] == b'serial0:115200n8\0', "UART mode")
    check(dt['/chosen']['bootargs'] == b'earlycon console=ttyS0,115200n8 loglevel=7\0', "bootargs")
    sw = '/ethernet-switch@1b000000'
    for path in ('/soc/spi@1200', '/soc/spi@1a400', '/soc/ecc@1a600',
                 '/pcie@18b20000', '/pcie@18b00000', '/phy@18b21000', '/phy@18b01000',
                 sw+'/i2c@b4', sw+'/i2c@b8'):
        active = ap and path in ('/pcie@18b20000', '/phy@18b21000')
        check(dt[path].get('status') == (b'okay\0' if active else b'disabled\0'), path)
    if ap:
        gpio1 = dt['/soc/gpio-controller@331c']['phandle']
        check(dt['/pcie@18b20000'].get('reset-gpios') == gpio1 + struct.pack('>II', 8, 1),
              'MT7603 reset must be GPIO 40 active low')
        check(dt['/phy@18b21000']['compatible'] == b'realtek,rtl9607c-revA-gen2x1-pcie-phy\0', 'Rev A PHY')
    for i in range(4):
        port = dt[f'{sw}/ethernet-ports/port@{i}']
        check(port['label'] == f'lan{i+1}\0'.encode(), "LAN label")
        check(port['phy-handle'] == dt[f'{sw}/mdio/ethernet-phy@{i}']['phandle'], "PHY handle")


def get_initramfs(kernel):
    offset = 0
    while True:
        offset = kernel.find(b'\xfd7zXZ\0', offset)
        if offset < 0:
            raise ValueError('no embedded XZ initramfs')
        dec = lzma.LZMADecompressor(lzma.FORMAT_XZ, memlimit=32*MIB)
        try:
            buf = dec.decompress(kernel[offset:], max_length=16*MIB)
            if dec.eof and buf.startswith(b'070701') and dec.check == lzma.CHECK_CRC32:
                return buf
        except lzma.LZMAError:
            pass
        offset += 6


def read_cpio(buf):
    files, pos = {}, 0
    while True:
        check(buf[pos:pos+6] == b'070701', 'newc header')
        fields = [int(buf[x:x+8], 16) for x in range(pos+6, pos+110, 8)]
        mode, length, n = fields[1], fields[6], fields[11]
        pos += 110
        check(n > 1 and buf[pos+n-1:pos+n] == b'\0', 'cpio name')
        name = buf[pos:pos+n-1].decode()
        pos = (pos+n+3) & ~3
        if name == 'TRAILER!!!':
            check(not length and not any(buf[pos:]), 'cpio trailer')
            return files
        check(name not in files and pos+length <= len(buf), 'cpio entry')
        check(posixpath.normpath('/'+name) == '/'+name and name[0] != '/', 'cpio path')
        files[name] = (mode, buf[pos:pos+length], fields[9:11])
        pos = (pos+length+3) & ~3


def verify_rootfs(files, ap=False):
    def resolve(name):
        for _ in range(12):
            mode, content, _ = files[name]
            if not stat.S_ISLNK(mode):
                return mode, content
            name = posixpath.normpath(posixpath.join(posixpath.dirname(name), content.rstrip(b'\x00').decode())).lstrip('/')
        raise ValueError("symlink loop")
    for path in ('init bin/sh bin/cp bin/mkdir bin/mount bin/login bin/ubus sbin/init '
                 'sbin/switch_root sbin/procd sbin/ubusd sbin/netifd sbin/askfirst sbin/uci '
                 'etc/preinit etc/rc.d/S10boot etc/rc.d/S20network usr/libexec/login.sh '
                 'usr/bin/uf-check lib/ld-musl-mips-sf.so.1').split():
        mode, content = resolve(path)
        check(stat.S_ISREG(mode) and mode & 0o111 and content, 'executable '+path)
    for path, (mode, content, _) in files.items():
        if stat.S_ISREG(mode) and content.startswith(b'\x7fELF'):
            check(content[4:6] == b'\x01\x02' and content[18:20] == b'\x00\x08', 'MIPS BE '+path)
        if stat.S_ISLNK(mode) and path.startswith(('bin/', 'sbin/', 'usr/', 'lib/', 'etc/rc.d/')):
            resolve(path)
    check(stat.S_ISCHR(files['dev/console'][0]) and files['dev/console'][2] == [5, 1], 'console')
    check(b'ttyS0::askfirst:/usr/libexec/login.sh' in files['etc/inittab'][1], 'serial shell')
    check(b"option proto 'none'" in files['etc/config/network'][1], 'LAN protocol')
    check(b'custom-ram-test' in resolve('etc/os-release')[1], 'custom build identifier')
    forbidden = {'sysupgrade','mtd','mount_root','fw_setenv','dropbear','sshd','telnetd',
                 'uhttpd','dnsmasq','odhcpd','hostapd','wpad','flashcp','flash_erase'}
    if ap:
        forbidden -= {'hostapd', 'wpad'}
        check(b'uci_load()' in files['lib/config/uci.sh'][1], 'UCI shell helpers')
        for section in ('device', 'iface', 'station', 'vlan'):
            schema = f'usr/share/schema/wireless.wifi-{section}.json'
            check(json.loads(files[schema][1])['properties'], 'Wi-Fi schema '+section)
        for path in ('usr/sbin/hostapd', 'sbin/wifi', 'usr/sbin/iw', 'usr/bin/hexdump', 'usr/bin/phy-status',
                     'etc/rc.d/S19wpad', 'usr/bin/uf-ap', 'lib/netifd/wireless/mac80211.sh'):
            mode, content = resolve(path)
            check(stat.S_ISREG(mode) and mode & 0o111 and content, 'executable '+path)
    for path in files:
        check(posixpath.basename(path) not in forbidden and not path.endswith('.ko'), path)


def verify(directory):
    entries = (directory/'SHA256SUMS').read_text().splitlines()
    expected = {path: digest for digest, path in (line.split() for line in entries)}
    data = (directory/'UF-WIFI-RAM-ONLY.uImage').read_bytes()
    dtb = (directory/'UF-WIFI.dtb').read_bytes()
    for name, blob in [('UF-WIFI-RAM-ONLY.uImage', data), ('UF-WIFI.dtb', dtb)]:
        check(hashlib.sha256(blob).hexdigest() == expected[name], 'SHA256 '+name)
    payload, load, entry = unpack_uimage(data)
    check(payload.endswith(dtb) and entry < load+len(payload)-len(dtb), 'appended DTB')
    verify_tree(dtb)
    kernel = payload[:-len(dtb)]
    start = kernel.index(b'IKCFG_ST\x1f\x8b')+8
    embedded = zlib.decompress(kernel[start:], 31)
    check(embedded == (HERE/'kernel.config').read_bytes(), 'embedded kernel configuration')
    for opt in ('# CONFIG_MTD is not set', '# CONFIG_MODULES is not set', '# CONFIG_DEVMEM is not set',
                '# CONFIG_CFG80211 is not set', 'CONFIG_RTL960X=y', 'CONFIG_MIPS_RAW_APPENDED_DTB=y',
                'CONFIG_MIPS_CMDLINE_FROM_DTB=y', 'CONFIG_SERIAL_8250_CONSOLE=y', 'CONFIG_RD_XZ=y',
                'CONFIG_NET_DSA_RTL960X=y', 'CONFIG_NET_RTL960X_GMAC=y'):
        check(opt.encode() in embedded.splitlines(), opt)
    files = read_cpio(get_initramfs(kernel))
    verify_rootfs(files)
    print(f"PASS offline only | {len(data)} bytes | {len(payload)} expanded | {len(files)} cpio entries")
    print(f"Kernel load {load:#x}, entry {entry:#x}, appended DTB {load+len(kernel):#x}")
    print("No physical boot or flash check performed.")


if __name__ == '__main__':
    try:
        verify(Path(sys.argv[1]) if len(sys.argv) == 2 else HERE)
    except (ValueError, OSError, KeyError, struct.error, lzma.LZMAError, zlib.error) as exc:
        sys.exit(f'FAIL: {exc}')
