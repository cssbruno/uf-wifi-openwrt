"""Build, check and install the image for a router away from the PC.

It dials PPPoE through LAN4, runs the receive-only fiber test and keeps the
owner's settings in two flash blocks. LAN4 goes to a modem in bridge mode.
The image holds the Wi-Fi passphrase, so never publish it. Without an option
this only checks the image on the PC.
"""
import argparse
import os
from pathlib import Path
import re
import stat
import struct
import subprocess
from tempfile import TemporaryDirectory

import image
import shared
import router
from luci import package as luci
from verify import TREE_SHA256, check, read_tree

HERE = image.HERE
ROOT = router.ROOT.parent/'wan'
PRIVATE = HERE.parent/'private/installed'	# The passwords already in use
FILENAME = 'UF-WIFI-WAN.uImage'
NAME = b'UF-WIFI PPPOE ON LAN4 BANK 1'
CONFIG = '954a8d807e0abd1a53600fe9cc940c19f2171506b105c171d15565c917629e3c'
TREE = '02636b8126dfa9fab78cc2e4b591cfdc767171dadf3dd0c1c7b18cf357e817b2'
SETTINGS = 'a3c81d6ceeb5af11333dd93d0af1b9fc3dfa450b3a32d43832adde9c694e9d64'
KEY, LOGIN = 'etc/uf-field/passphrase', 'etc/config/rpcd'
LUCI = 'usr/share/ucode/luci/'
RECEIVER = (b'uf_receive\0', b'receive-laser-blocked\n', b'ignore-los\n',
            b'UF-WIFI receive-only test available, laser blocked, one start per boot')
# The page and supervisor for internet over the PON do not apply here.
REMOVED = ('usr/bin/uf-ipoe', *shared.IPOE_LUCI)
LINKS = {'etc/rc.d/S94uf-saved': '../init.d/uf-saved', 'etc/rc.d/S97uf-field': '../init.d/uf-field',
         'etc/rc.d/S97uf-wan': '../init.d/uf-wan'}
BANNER = '\nUF-WIFI | PPPoE on LAN4 | Receive-only fiber test, laser blocked | Settings kept in flash\n' \
         'uf-check / uf-id status / uf-ap status / uf-gpon diagnose / uf-settings status\n\n'
SPI = '/soc/spi@1200'


def flash_nodes(bank=None, **windows):
    starts = [0x1030000, 0x1a10000, *(at for at, size in windows.values())]
    check(len(set(starts)) == len(starts), 'Duplicate flash window')
    cells = {'#address-cells': struct.pack('>I', 1), '#size-cells': struct.pack('>I', 1)}
    def part(label, at, size, **more):
        return {'label': label, 'reg': struct.pack('>II', at, size), **more}
    return {
        '/flash@0': {'compatible': b'jedec,spi-nor\0', 'reg': bytes(4),
                     'spi-max-frequency': struct.pack('>I', 50000000)},
        '/flash@0/partitions': {'compatible': b'fixed-partitions\0', **cells},
        '/flash@0/partitions/partition@1030000': part(b'uf-bank1\0', 0x1030000, bank) if bank else
            part(b'uf-bank1\0', 0x1030000, 0x10000, **{'read-only': b''}),
        '/flash@0/partitions/partition@1a10000': part(b'uf-settings\0', 0x1a10000, 0x20000),
        **{f'/flash@0/partitions/partition@{at:x}': part(label.encode()+b'\0', at, size) for label, (at, size) in windows.items()},
    }


def take_flash(base, tree, **windows):
    """Check the flash chip with exactly two windows, or these too, and leave it out of both trees.

    With "bank" the first one is that long, and Linux can write to it."""
    check({k[len(SPI):]: tree.pop(k) for k in list(tree) if k.startswith(SPI+'/')} == flash_nodes(**windows), 'Flash windows')
    bus = {k: v for k, v in base[SPI].items() if not k.startswith('pinctrl')}
    check(base[SPI]['status'] == b'disabled\0' and tree.pop(SPI) ==
          {**bus, 'ubnt,boot-pins': base[SPI]['pinctrl-0'], 'status': b'okay\0'}, 'Flash bus')
    del base[SPI]


def check_tree(dtb):
    """The bench tree plus the flash chip."""
    base_blob = image.BOARD.read_bytes()
    check(image.sha(base_blob) == TREE_SHA256, 'Bench tree')
    base, tree = read_tree(base_blob), read_tree(dtb)
    take_flash(base, tree)
    check(tree == base, 'Board tree differs from the bench reference')
    check(image.sha(dtb) == TREE, 'Unexpected flash tree')


def check_flash(lines):
    router.check_options(lines, ('MTD', 'MTD_OF_PARTS', 'MTD_SPI_NOR', 'MTD_SPI_NOR_SWP_KEEP'))
    for symbol in ('MTD_BLOCK', 'MTD_PARTITIONED_MASTER', 'MTD_CMDLINE_PARTS', 'MTD_SPI_NOR_USE_4K_SECTORS',
                   'MTD_SPLIT_FIRMWARE', 'MTD_ROOTFS_ROOT_DEV', 'MTD_MTDRAM'):
        prefix = f'CONFIG_{symbol}='.encode()
        check(not any(line.startswith(prefix) for line in lines), symbol)


def check_config(data):
    check_flash(data.splitlines())
    check(image.sha(data) == CONFIG, 'Unexpected WAN kernel configuration')


def network():
    return router.replace((HERE/'network').read_text(), " list ports 'lan4'\n", '').encode()


def patched(names, patch):
    with TemporaryDirectory() as work:
        for name in names:
            (Path(work)/name).write_bytes((HERE/'luci'/name).read_bytes())
        subprocess.run(['patch', '--silent', '--batch', '--fuzz=0', '-p1', '-i', patch], cwd=work, check=True)
        return {name: (Path(work)/name).read_bytes() for name in names}


def guarded(script, before='[ ! -e /proc/mtd ]'):
    # Those tools expect no flash device. Here there are exactly two.
    return router.replace(script, before, 'uf-settings layout').encode()


def access_point():
    # The new domain applies in milliseconds. Ask for it instead of sleeping.
    script = router.replace(shared.radio_script(), """    iw reg set BR
    sleep 1
""", """    iw reg set BR
    for try in 1 2; do
        iw reg get | grep -q '^country BR:' && break
        [ "$try" = 2 ] || sleep 1
    done
""")
    # LuCI rewrites the profile without the marker line. Report what runs.
    script = router.replace(script, """    grep -qx '# Managed by uf-ap' "$profile" || fail 'Unrecognized wireless profile.'
""", """    if ! grep -qx '# Managed by uf-ap' "$profile"; then
        case "$(uci -q get wireless.radio0.disabled) $(uci -q get wireless.@wifi-iface[0].disabled)" in
            *1*) echo 'Wi-Fi is turned off in the panel.'
                return ;;
        esac
        [ -d "$bridge/phy0-ap0" ] && state=$(ubus call hostapd.phy0-ap0 get_status 2>/dev/null |
            jsonfilter -e '@.status' -e '@.channel') && [ "${state%%[!A-Z]*}" = ENABLED ] ||
            fail 'The access point saved in the panel is not ready.'
        echo "The access point saved in the panel is active on channel ${state##*[!0-9]}."
        return
    fi
""")
    return guarded(script)


def guarded_tools():
    return {
        'usr/bin/uf-ap': (0o755, access_point()),
        'usr/bin/uf-recover': (0o755, guarded(shared.recovery_script())),
        'usr/bin/uf-id': (0o755, guarded((HERE/'uf-id').read_text())),
        'usr/bin/uf-check': (0o755, router.replace(
            (HERE/'uf-check').read_text(), "[ ! -e /proc/mtd ] && echo 'No MTD subsystem'",
            "uf-settings layout && echo 'Flash limited to the known windows'").encode()),
    }


def overlay(base=None):
    """Files that differ from the router profile, without the private ones."""
    def text(name):
        return (HERE/name).read_bytes()
    if base is None:
        base = router.overlay()
    # The same client, with its events delivered to this supervisor.
    ppp = router.replace(base['usr/libexec/uf-ppp'][1].decode(), 'ip-up-script /usr/bin/uf-ipoe',
                         'ip-up-script /usr/libexec/uf-wan')
    page = '/cgi-bin/luci/admin/network/'
    header = router.replace((HERE/'luci/header.ut').read_text(), '<li class="active"><a href="'+page+'gpon">',
                            f'<li><a href="{page}wan">Internet</a></li><li><a href="{page}gpon">')
    header = router.replace(header, 'UF-WIFI · GPON · LuCI', 'UF-WIFI · LuCI')
    login = router.replace((HERE/'luci/sysauth.ut').read_text(), page+'gpon', page+'wan')
    panel = patched(('ufgpon.uc', 'gpon.ut'), HERE/'wan/gpon-panel.patch')
    lan = network()
    return {
        'etc/config/network': (0o644, lan),
        'usr/share/uf-wifi/network': (0o644, lan),
        'etc/banner': (0o644, BANNER.encode()),
        'etc/init.d/uf-luci': base['etc/init.d/uf-luci'],
        'etc/init.d/uf-saved': (0o755, text('wan/init-saved')),
        'etc/init.d/uf-wan': (0o755, text('wan/init')),
        'etc/init.d/uf-field': (0o755, text('field/init')),
        **guarded_tools(),
        'usr/libexec/uf-saved': (0o755, text('wan/uf-saved')),
        'usr/libexec/uf-wan': (0o755, text('wan/uf-wan')),
        'usr/libexec/uf-field': (0o755, text('field/uf-field')),
        'usr/libexec/uf-router': base['usr/libexec/uf-router'],
        'usr/libexec/uf-ppp': (0o644, ppp.encode()),
        'usr/share/luci/menu.d/uf-wan.json': (0o644, text('wan/menu')),
        LUCI+'ufsaved.uc': (0o644, text('wan/ufsaved.uc')),
        LUCI+'controller/ufwan.uc': (0o644, text('wan/ufwan.uc')),
        LUCI+'controller/ufgpon.uc': (0o644, panel['ufgpon.uc']),
        LUCI+'template/wan.ut': (0o644, text('wan/wan.ut')),
        LUCI+'template/gpon.ut': (0o644, panel['gpon.ut']),
        LUCI+'template/themes/bootstrap/header.ut': (0o644, header.encode()),
        LUCI+'template/themes/bootstrap/sysauth.ut': (0o644, login.encode()),
    }


def read_wifi_key(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as f:
        meta = os.fstat(f.fileno())
        check(stat.S_ISREG(meta.st_mode) and meta.st_uid == os.getuid() and
                not (meta.st_mode & 0o077) and meta.st_size < 4096,
                'Check the owner and permissions of the private file.')
        matches = re.findall(rb'^Wi-Fi password  ([A-Za-z0-9_-]{12,63})$', f.read(4096), re.M)
        check(len(matches) == 1, 'Unexpected Wi-Fi passphrase format.')
        return matches[0]


def private_files():
    """Keep the Wi-Fi passphrase and the panel password of the installed image."""
    check((PRIVATE/luci.NOTE).is_file(), 'Missing private/installed/'+luci.NOTE)
    return {KEY: (0o600, read_wifi_key(PRIVATE/'UFiber-AP.txt') + b'\n'), LOGIN: (0o600, luci.auth(PRIVATE).encode())}


def apply(files, tool):
    """Turn the router profile's file list into this one, for rootfs.py."""
    for path in REMOVED:
        del files[path]
    body = tool.read_bytes()
    check(image.sha(body) == SETTINGS, 'Unexpected MIPS settings tool')
    for path, (mode, content) in {**overlay(), **private_files(), 'usr/bin/uf-settings': (0o755, body)}.items():
        files[path] = 'file', content, mode
    for path, target in LINKS.items():
        files[path] = 'slink', target, 0o777


def check_files(files):
    base = router.overlay()
    custom = overlay(base)
    check(not set(REMOVED) & files.keys(), 'Unexpected PON internet page')
    for path, (mode, body) in custom.items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'WAN file '+path)
    for path, target in LINKS.items():
        check(stat.S_ISLNK(files[path][0]) and files[path][1].rstrip(b'\0') == target.encode(), 'Start-up link '+path)
    mode, body, _ = files['usr/bin/uf-settings']
    check(mode == stat.S_IFREG | 0o755 and image.sha(body) == SETTINGS, 'Settings tool')
    for path, (mode, body) in private_files().items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'Installed password '+path)
    check(not any(b'/proc/mtd' in body for path, (mode, body, _) in files.items()
                  if stat.S_ISREG(mode) and body.startswith(b'#!')), 'A script still expects no flash device')
    # Everything else must pass the router profile's own checks. Give them
    # their originals only for the files compared above.
    lan = (HERE/'network').read_bytes()
    original = {**{path: (0o644, lan) for path in ('etc/config/network', 'usr/share/uf-wifi/network')},
                **{path: (0o644, (HERE/'luci'/source).read_bytes()) for path, source in
                   {**luci.LOCAL, **shared.IPOE_LUCI}.items() if path in custom or path in REMOVED},
                **base}
    view = {**files, **{path: (stat.S_IFREG | mode, body, None) for path, (mode, body) in original.items()}}
    PARENT['check_files'](view)


def check_image(blob, dtb):
    kernel, files = PARENT['check_router'](blob, dtb)
    check(all(text in kernel for text in RECEIVER), 'Missing receive test')
    return kernel, files


OWN = {'NAME': NAME, 'FILENAME': FILENAME, 'LABEL': 'WAN image for bank 1', 'check_files': check_files, 'check_config': check_config,
       'verify_tree': check_tree, 'check_router': check_image}
PARENT = router.BASE_PROFILE


def identity():
    return router.profile(OWN)


def build(linux, dtb, output):
    with identity():
        router.build(linux, dtb, output)
    os.chmod(output/FILENAME, 0o600)


def verified_files(folder=ROOT):
    with identity():
        return router.verified_files(folder)


def verified_image(folder=ROOT):
    import bank
    with identity():
        blob, _ = router.verified_contents(folder)
    check(bank.NAME == NAME and len(bank.padded(blob)) <= bank.SIZE, 'Image exceeds the space in bank 1')
    return blob


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--config', type=Path, help=argparse.SUPPRESS)
    action.add_argument('--build', type=Path, nargs=3, metavar=('LINUX', 'DTB', 'OUTPUT'), help=argparse.SUPPRESS)
    action.add_argument('--install', action='store_true', help='Write bank 1 and boot it')
    action.add_argument('--remove', action='store_true', help='Return to bank 0, blank bank 1 and the settings')
    args = parser.parse_args()
    if args.config:
        check_config(args.config.read_bytes())
    elif args.build:
        build(*args.build)
    else:
        blob = None if args.remove else verified_image()
        if args.install or args.remove:
            import bank
            bank.bench(blob, ROOT/FILENAME)


if __name__ == '__main__':
    main()
