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
# RJ45 ports, https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html
LAN_SPEEDS = (10, 100, 1000)
# Pin the bench tree including the switch's interrupt resource.
TREE_SHA256 = '165a7f1f481afd0eafda51b4c2d3cef7c5157bd3b8fd56f674b59fbac6335b9c'
# First line and count of each reserved range. The second set adds the RTL8290
# enable, GPIO 30, and is used only by the --reserved build.
RESERVED = (0, 5, 8, 2)
RESERVED_30 = (*RESERVED, 30, 1)
TREE_30_SHA256 = '34d78bbac27610241ecdd2f582e7d3ee979c3b19bbb1d4d54a6081ad856b255b'
MIB = 1 << 20
INITRD = ('linux,initrd-start', 'linux,initrd-end')


def check(ok, message):
    if not ok:
        raise ValueError(message)


def read_tree(blob):
    check(len(blob) >= 40, "DTB header")
    magic, size, start, strings, _, ver, _, _, nstr, nstruct = struct.unpack_from(">10I", blob)
    check((magic, size, ver) == (0xd00dfeed, len(blob), 17), "DTB header")
    check(start >= 40 and start % 4 == nstruct % 4 == 0 and
          start+nstruct <= strings and strings+nstr <= size, "DTB bounds")
    stream = blob[start:start+nstruct]
    names = blob[strings:strings+nstr]
    stack, tree, pos = [], {}, 0
    parents = set()
    while pos < nstruct:
        token, = struct.unpack_from(">I", stream, pos)
        pos += 4
        if token == 1:
            end = stream.index(0, pos)
            name = stream[pos:end].decode('ascii')
            check('/' not in name and (bool(name) if stack else not name and not tree), "DT node name")
            if stack:
                parents.add("/".join(stack) or "/")
            stack.append(name)
            path = "/".join(stack) or "/"
            check(path not in tree, "duplicate DT node")
            tree[path] = {}
            pos = (end+4) & ~3
        elif token == 2:
            check(stack, "unmatched DT node")
            stack.pop()
        elif token == 3:
            check(stack and pos + 8 <= nstruct, "DT property header")
            path = "/".join(stack) or "/"
            check(path not in parents, "DT property after child")
            length, off = struct.unpack_from(">II", stream, pos)
            pos += 8
            key = names[off:names.index(0, off)].decode('ascii')
            check(key and key not in tree[path], "empty or duplicate DT property")
            check(pos+length <= nstruct, "DT property size")
            tree[path][key] = stream[pos:pos+length]
            pos = (pos+length+3) & ~3
        elif token == 9:
            check(tree and not stack and pos == nstruct, "DT structure end")
            return tree
        else:
            check(token == 4, "DT token")
    raise ValueError("missing DT end")


def tree_differences(expected, live):
    """Name only fields from the reference. Keep captured values and unknown names private."""
    issues = []
    extra = 0
    if live.keys() - expected.keys():
        issues.append('Nós adicionais na árvore')
    for path, properties in expected.items():
        if path not in live:
            issues.append(f'Nó ausente · {path}')
            continue
        actual = live[path]
        added = actual.keys() - properties.keys()
        if added:
            if (path == '/chosen' and added == set(INITRD)
                    and all(len(actual[k]) == 4 for k in INITRD)
                    and actual[INITRD[0]] <= actual[INITRD[1]]):
                extra = 2
            else:
                issues.append(f'Propriedades adicionais ou intervalo de initrd inválido · {path}')
        for key, value in properties.items():
            if actual.get(key) != value:
                issues.append(f'Propriedade ausente ou divergente · {path} · {key}')
    return extra, issues


def compare_fdt(reference, blob):
    """Compare a local flattened tree to the pinned monitor, without a serial dependency."""
    check(56 <= len(blob) <= 16384, 'Unexpected FDT size')
    verify_reference(reference)
    live = read_tree(blob)
    extra, issues = tree_differences(read_tree(reference), live)
    # This monitor has one empty reservation terminator. Size and offsets
    # of the strings block can change when the loader adds initrd bounds.
    if (blob[8:12] != reference[8:12] or blob[16:32] != reference[16:32] or
            blob[40:56] != reference[40:56]):
        issues.append('Cabeçalho ou reservas de memória divergentes')
    return dict(nos=len(live), propriedades=sum(map(len, live.values())),
                propriedades_initrd=extra, bytes_identicos=blob == reference), issues


def reserved_mask(dt):
    """Lines the kernel must report as reserved for this tree."""
    data = dt[GPIO].get('gpio-reserved-ranges', b'')
    check(data and len(data) % 8 == 0, 'Reserved GPIOs')
    return sum(1 << line for start, count in struct.iter_unpack('>II', data)
               for line in range(start, start+count))


def verify_tree(dtb, reserved=RESERVED, digest=TREE_SHA256):
    check_tree(read_tree(dtb), reserved)
    check(hashlib.sha256(dtb).hexdigest() == digest, "Board tree differs from the bench reference")


def verify_reference(dtb):
    """Accept either pinned tree, each only with its own reserved lines."""
    if hashlib.sha256(dtb).hexdigest() == TREE_30_SHA256:
        verify_tree(dtb, RESERVED_30, TREE_30_SHA256)
    else:
        verify_tree(dtb)


def check_soc(dt):
    # The pinned DTS calls this bus /soc despite its nonempty ranges.
    # Validate its translation independently of the dtc naming warning.
    one = struct.pack('>I', 1)
    soc = dt.get('/soc', {})
    check(soc.get('compatible') == b'simple-bus\0' and
          all(n.get(k) == one for n in (dt['/'], soc) for k in ('#address-cells', '#size-cells')),
          'SoC bus geometry')
    size = 0x20000
    check(soc.get('ranges') == struct.pack('>III', 0, 0x18000000, size), 'SoC address translation')
    regions = []
    for path, node in dt.items():
        if not path.startswith('/soc/') or path.count('/') != 2:
            continue
        if '@' not in path and 'reg' not in node:
            continue
        reg = node.get('reg', b'')
        check(reg and len(reg) % 8 == 0, 'SoC register pairs')
        check(path.endswith('@' + format(int.from_bytes(reg[:4], 'big'), 'x')), 'SoC unit address')
        for start, length in struct.iter_unpack('>II', reg):
            check(length and start + length <= size, 'SoC register range')
            regions.append((start, start + length))
    regions.sort()
    check(len(regions) == 23, 'Incomplete SoC register map')
    check(all(a[1] <= b[0] for a, b in zip(regions, regions[1:])), 'Overlapping SoC regions')
    return len(regions)


def check_gmac(dt):
    """Validate the physical conduit in the pinned board tree, before use."""
    def handle(path):
        node = dt.get(path, {})
        token = node.get('phandle')
        check(token and len(token) == 4 and token not in (bytes(4), b'\xff' * 4)
              and sum(n.get('phandle') == token for n in dt.values()) == 1
              and node.get('status', b'okay\0') == b'okay\0', 'Invalid GMAC reference')
        return token

    path = '/soc/ethernet@12000'
    mac = dt.get(path, {})
    gic = '/interrupt-controller@1fbc0000'
    reset = '/soc/reset-controller@600'
    cpu = '/ethernet-switch@1b000000/ethernet-ports/port@9'
    check(mac.get('compatible') == b'realtek,rtl9607c-gmac\0'
          and mac.get('reg') == struct.pack('>II', 0x12000, 0x2000), 'GMAC0 register window')
    check(mac.get('interrupt-parent') == handle(gic) and
          mac.get('interrupts') == struct.pack('>III', 0, 36, 4), 'GMAC0 IRQ route')
    check(mac.get('resets') == handle(reset) + struct.pack('>I', 1) and
          dt[reset].get('compatible') == b'snps,dw-low-reset\0', 'GMAC0 reset')
    check(mac.get('clocks') == handle('/clock-controller') + struct.pack('>I', 2),
          'GMAC0 LXB clock')
    check(dt.get(cpu, {}).get('ethernet') == handle(path)
          and dt[cpu].get('phy-mode') == b'internal\0' and
          dt.get(cpu + '/fixed-link') == {'speed': struct.pack('>I', 1000), 'full-duplex': b''},
          'GMAC0 CPU port')
    for addr in ('14000', '16000'):
        check(dt.get('/soc/ethernet@' + addr, {}).get('status') == b'disabled\0',
              'Unexpected secondary GMAC')


def check_tree(dt, reserved=RESERVED):
    check_soc(dt)
    check_gmac(dt)
    check(dt['/'].get('model') == MODEL + bytes(1), 'Model')
    check(dt[GPIO].get('gpio-reserved-ranges') ==
          struct.pack(f'>{len(reserved)}I', *reserved), 'Reserved GPIOs')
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
    ports = sw + '/ethernet-ports/'
    check({k[len(ports):] for k in dt if k.startswith(ports) and '/' not in k[len(ports):]} ==
          {f'port@{n}' for n in (0, 1, 2, 3, 9)}, 'Unexpected DSA port layout')
    for n in (0, 1, 2, 3, 9):
        check(dt[ports+f'port@{n}']['reg'] == struct.pack('>I', n), 'DSA port index')
    for index, offset in enumerate((0xb4, 0xb8)):
        bus = sw + f'/i2c@{offset:x}'
        check(dt[bus].get('compatible') == b'realtek,rtl9607c-i2c\0' and
              dt[bus].get('reg') == struct.pack('>II', offset, 4) and
              dt[bus].get('realtek,scl') == struct.pack('>I', index) and
              not any(p.startswith(bus + '/') for p in dt), 'Unexpected I2C routing or client')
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
