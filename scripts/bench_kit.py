#!/usr/bin/env python3
"""Assemble the RAM bench kit from an explicit list and verify the extracted copy."""
import hashlib
from pathlib import Path
import subprocess
import tempfile
import zipfile
import zlib

ROOT = Path(__file__).resolve().parents[1]
FILES = (
    'UF-WIFI-RAM.uImage', 'UF-WIFI.dtb', 'SHA256SUMS',
    'luci/package.py', 'luci/menu', 'luci/init', 'luci/https', 'luci/ufgpon.uc',
    'luci/header.ut', 'luci/sysauth.ut', 'luci/gpon.ut', 'luci/uf.css', 'luci/vlans',
    'luci/csrftoken.ut', 'luci/error500.ut', 'luci/error404.ut',
    'boot.py', 'capture.py', 'image.py', 'verify.py', 'network', 'uf-id', 'uf-check',
    'wifi/uf-ap', 'wifi/radio.sha256', 'wifi/wireless',
    'gpon/board_check.py', 'gpon/guarded.py', 'gpon/link_check.py', 'gpon/monitor.py',
    'gpon/native_id.py', 'gpon/serial_test.py', 'gpon/reset.sha256',
    'gpon/uf-gpon', 'gpon/ufiber.uc', 'gpon/persistent.py', 'gpon/watch_boot.py', 'gpon/rc.local',
)
LAUNCHER = b"""#!/bin/sh
set -eu
cd "$(dirname "$0")"
case "${1:-}" in
    verify|boot-ram)
        [ "$#" -eq 1 ] || exit 2
        exec python3 -B openwrt/gpon/guarded.py "$1" ;;
    -h|--help|'')
        echo "sh onu-id verify | boot-ram | preparar | perfil [auto|bench] | bancada | status | vlan | channel | irq-test | set [serial|mac] | salvar | test | rx-tx | restore"
        exit 0 ;;
esac
exec python3 -B openwrt/gpon/native_id.py "$@"
"""


def main():
    files = {'openwrt/'+name: (ROOT/'openwrt'/name).read_bytes() for name in FILES}
    crc = zlib.crc32(files['openwrt/UF-WIFI-RAM.uImage'])
    name = f'UF-WIFI-RAM-{crc:08x}'
    files['onu-id'] = LAUNCHER
    files['LEIA-ME.md'] = (ROOT/'openwrt/gpon/BANCADA.md').read_bytes()
    files['SHA256SUMS'] = ''.join(
        f'{hashlib.sha256(data).hexdigest()}  {path}\n' for path, data in sorted(files.items())
    ).encode()
    dest = ROOT/'openwrt'/(name+'.zip')
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        directory = Path(tmp)
        archive = directory/dest.name
        with zipfile.ZipFile(archive, 'w') as out:
            for path, data in sorted(files.items()):
                entry = zipfile.ZipInfo(name+'/'+path)
                entry.create_system = 3
                entry.external_attr = (0o100755 if path == 'onu-id' else 0o100644) << 16
                out.writestr(entry, data, compress_type=zipfile.ZIP_DEFLATED)
        with zipfile.ZipFile(archive) as result:
            result.extractall(directory)
        for command in (['sha256sum', '--check', '--quiet', 'SHA256SUMS'],
                        ['sh', 'onu-id', 'verify'], ['sh', 'onu-id', 'channel', '--help'],
                        ['sh', 'onu-id', 'perfil', '--help'],
                        ['python3', '-B', '-c', 'import sys; sys.path.insert(0,"openwrt/gpon"); import persistent']):
            subprocess.run(command, cwd=directory/name, check=True)
        archive.replace(dest)
    print(dest.name, hashlib.sha256(dest.read_bytes()).hexdigest())


if __name__ == '__main__':
    main()
