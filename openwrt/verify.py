#!/usr/bin/env python3
"""Offline checks for this UF-WIFI serial diagnostic. No build tree required."""
import hashlib
import json
import lzma
import posixpath
import stat
import struct

MODEL = b'Ubiquiti UFiber WiFi (UF-WIFI) GPON monitor v3 RAM'
GPIO = '/soc/gpio-controller@3300'
# Pin the bench tree including the switch's interrupt resource.
TREE_SHA256 = '165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c'
MIB = 1 << 20


def check(ok, message):
    if not ok:
        raise ValueError(message)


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


def verify_tree(dtb):
    check_tree(read_tree(dtb))
    check(hashlib.sha256(dtb).hexdigest() == TREE_SHA256, "Board tree differs from the bench reference")


def check_tree(dt):
    check(dt['/'].get('model') == MODEL + bytes(1), 'Model')
    check(dt[GPIO].get('gpio-reserved-ranges') == struct.pack('>4I', 0, 5, 8, 2), 'Reserved GPIOs')
    check(dt[GPIO].get('ubnt,uf-wifi-check-gpio-mask') == b'', 'GPIO mask check missing')
    check(dt['/']['compatible'] == b'ubnt,uf-wifi\0realtek,rtl9607c-soc\0', "board")
    check(dt['/memory@0']['reg'] == struct.pack('>II', 0, 256*MIB), "RAM limit")
    check(dt['/aliases']['serial0'] == b'/soc/uart@2000\0', "UART mapping")
    check(dt['/chosen']['stdout-path'] == b'serial0:115200n8\0', "UART mode")
    check(dt['/chosen']['bootargs'] == b'earlycon console=ttyS0,115200n8 loglevel=7\0', "bootargs")
    sw = '/ethernet-switch@1b000000'
    check(dt[sw].get('ubnt,gpon-read-only') == b'', 'Monitor disabled')
    check(dt[sw].get('interrupt-parent') == dt['/interrupt-controller@1fbc0000']['phandle']
          and dt[sw].get('interrupts') == struct.pack('>III', 0, 15, 4)
          and dt[sw].get('interrupt-names') == b'switch\0', 'Switch IRQ route')
    check(dt[sw]['reg'].hex() == '1b00000001000000', 'Switch map')
    check(sw+'/ethernet-ports/port@5' not in dt, 'Unexpected PON interface')
    for path in ('/soc/spi@1200', '/soc/spi@1a400', '/soc/ecc@1a600',
                 '/pcie@18b20000', '/pcie@18b00000', '/phy@18b21000', '/phy@18b01000',
                 sw+'/i2c@b4', sw+'/i2c@b8'):
        active = path in ('/pcie@18b20000', '/phy@18b21000')
        check(dt[path].get('status') == (b'okay\0' if active else b'disabled\0'), path)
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


def verify_rootfs(files):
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
    check(b"option device 'br-lan'\n option proto 'static'\n option ipaddr '192.168.58.1'" in
          files['etc/config/network'][1], 'Management LAN')
    for path in ('www/cgi-bin/luci', 'usr/sbin/uhttpd', 'usr/sbin/px5g', 'usr/sbin/dnsmasq',
                 'sbin/rpcd', 'etc/rc.d/S12rpcd', 'etc/rc.d/S96uf-luci', 'usr/libexec/uf-luci', 'usr/libexec/uf-vlans'):
        mode, body = resolve(path)
        check(mode & 0o111 and body, 'LuCI executable '+path)
    check(b"-s 192.168.58.1:443" in files['usr/libexec/uf-luci'][1] and
          b" --port=0 " in files['etc/init.d/uf-luci'][1] and
          b"--interface=br-lan" in files['etc/init.d/uf-luci'][1], 'Local HTTPS and LAN leases')
    login = files['etc/config/rpcd']
    check(login[0] & 0o777 == 0o600 and login[1].count(b"config login") == 1 and
          b"option password '$6$" in login[1], 'Hashed LuCI login')
    check(not any(name.endswith(('.key', '.pem', '/slid')) or name.startswith('tmp/')
                  for name in files), 'Private data in image')
    check([path for path in files if path.startswith('www/cgi-bin/')] == ['www/cgi-bin/luci'],
          'Unexpected web endpoint')
    check(b'custom-ram-test' in resolve('etc/os-release')[1], 'custom build identifier')
    forbidden = {'sysupgrade','mtd','mount_root','fw_setenv','dropbear','sshd','telnetd',
                 'odhcpd','flashcp','flash_erase'}
    check(b'uci_load()' in files['lib/config/uci.sh'][1], 'UCI shell helpers')
    for section in ('device', 'iface', 'station', 'vlan'):
        schema = f'usr/share/schema/wireless.wifi-{section}.json'
        check(json.loads(files[schema][1])['properties'], 'Wi-Fi schema '+section)
    for module in ('fs', 'ubus', 'uloop'):
        path = f'usr/lib/ucode/{module}.so'
        check(resolve(path)[1].startswith(b'\x7fELF'), path)
    for path in ('usr/sbin/hostapd', 'usr/sbin/wpa_supplicant'):
        mode, target, _ = files[path]
        check(stat.S_ISLNK(mode) and target.rstrip(b'\0') == b'wpad', 'wpad link '+path)
    for path in ('sbin/ip', 'usr/bin/ucode', 'usr/sbin/wpad', 'usr/bin/jsonfilter', 'usr/bin/cmp', 'bin/mktemp',
                 'bin/mv', 'bin/rmdir', 'bin/rm', 'bin/sed', 'sbin/wifi', 'usr/sbin/iw', 'usr/bin/hexdump', 'usr/bin/phy-status',
                 'etc/rc.d/S19wpad', 'usr/bin/uf-ap', 'lib/netifd/wireless/mac80211.sh'):
        mode, content = resolve(path)
        check(stat.S_ISREG(mode) and mode & 0o111 and content, 'executable '+path)
    for path in files:
        check(posixpath.basename(path) not in forbidden and not path.endswith('.ko'), path)
