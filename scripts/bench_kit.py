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
    'UF-WIFI-RAM.uImage', 'UF-WIFI.dtb', 'SHA256SUMS', 'offline.py', 'examples/service.json',
    'examples/olt.json', 'examples/onu.status', 'examples/wan.status', 'examples/recovery.json',
    'examples/recovery-wan.json', 'omci_profile.py', 'examples/omci-profile.json',
    'examples/omci-sequence.json',
    'measurements.py', 'examples/measurements.json',
    'examples/protection.json',
    'bench_records.py', 'examples/samples.json', 'examples/return.json',
    'examples/lan.json',
    'queue_routes.py', 'examples/queues.json',
    'omci_descriptors.py', 'examples/descriptors.json',
    'traffic_report.py', 'examples/traffic.json',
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
    offline)
        shift
        exec python3 -B openwrt/offline.py "$@" ;;
    verify|boot-ram)
        [ "$#" -eq 1 ] || exit 2
        exec python3 -B openwrt/gpon/guarded.py "$1" ;;
    -h|--help|'')
        echo "sh onu-id offline | verify | diagnose | check | boot-ram | prepare | profile [auto|bench] | bench | status | optics | vlan | channel | irq-test | set [serial|mac] | save | test | rx-tx | restore"
        exit 0 ;;
esac
exec python3 -B openwrt/gpon/native_id.py "$@"
"""


def kit_files():
    """Return the exact archive contents without creating or replacing a file."""
    files = {'openwrt/'+name: (ROOT/'openwrt'/name).read_bytes() for name in FILES}
    crc = zlib.crc32(files['openwrt/UF-WIFI-RAM.uImage'])
    name = f'UF-WIFI-RAM-{crc:08x}'
    files['onu-id'] = LAUNCHER
    files['console.py'] = (ROOT/'scripts/console.py').read_bytes()
    files['README.md'] = (ROOT/'docs/bench/BENCH-GUIDE.md').read_bytes()
    files['ROADMAP.md'] = (ROOT/'docs/planning/ROADMAP.md').read_bytes()
    files['SHA256SUMS'] = ''.join(
        f'{hashlib.sha256(data).hexdigest()}  {path}\n' for path, data in sorted(files.items())
    ).encode()
    return name, files


def main():
    name, files = kit_files()
    dest = ROOT/'work'/(name+'.zip')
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
                        ['python3', '-B', '-c', 'from console import CleanDisplay, select_port, boot; assert callable(boot.require_idle)'],
                        ['sh', 'onu-id', 'offline', '--tree', 'openwrt/UF-WIFI.dtb'],
                        ['sh', 'onu-id', 'offline', '--samples', 'openwrt/examples/samples.json'],
                        ['sh', 'onu-id', 'offline', '--bench-return', 'openwrt/examples/return.json'],
                        ['sh', 'onu-id', 'offline', '--lan-matrix', 'openwrt/examples/lan.json'],
                        ['sh', 'onu-id', 'offline', '--omci-profile', 'openwrt/examples/omci-profile.json'],
                        ['sh', 'onu-id', 'offline', '--omci-sequence', 'openwrt/examples/omci-sequence.json'],
                        ['sh', 'onu-id', 'offline', '--measurements', 'openwrt/examples/measurements.json'],
                        ['sh', 'onu-id', 'offline', '--protection', 'openwrt/examples/protection.json'],
                        ['sh', 'onu-id', 'offline', '--traffic', 'openwrt/examples/traffic.json'],
                        ['sh', 'onu-id', 'offline', '--compare', 'openwrt/examples/service.json'],
                        ['sh', 'onu-id', 'offline', '--recovery', 'openwrt/examples/recovery.json'],
                        ['sh', 'onu-id', 'offline', '--recovery', 'openwrt/examples/recovery-wan.json'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/examples/olt.json',
                         '--onu', 'openwrt/examples/onu.status'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/examples/olt.json',
                         '--onu', 'openwrt/examples/onu.status', '--queues', 'openwrt/examples/queues.json',
                         '--omci-descriptors', 'openwrt/examples/descriptors.json'],
                        ['sh', 'onu-id', 'offline', '--omci-descriptors', 'openwrt/examples/descriptors.json'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/examples/olt.json',
                         '--onu', 'openwrt/examples/onu.status', '--wan', 'openwrt/examples/wan.status'],
                        ['sh', 'onu-id', 'verify'], ['sh', 'onu-id', 'channel', '--help'],
                        ['sh', 'onu-id', 'diagnose', '--help'],
                        ['sh', 'onu-id', 'check', '--help'],
                        ['sh', 'onu-id', 'profile', '--help'],
                        ['sh', 'onu-id', 'optics', '--help'],
                        ['python3', '-B', '-c', 'import sys; sys.path.insert(0,"openwrt/gpon"); import persistent']):
            subprocess.run(command, cwd=directory/name, check=True)
        archive.replace(dest)
    with dest.open('rb') as archive:
        print(dest.name, hashlib.file_digest(archive, 'sha256').hexdigest())


if __name__ == '__main__':
    main()
