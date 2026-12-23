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
    'UF-WIFI-RAM.uImage', 'UF-WIFI.dtb', 'SHA256SUMS', 'offline.py', 'gpon/exemplo-servico.json',
    'gpon/exemplo-olt.json', 'gpon/exemplo-onu.txt', 'gpon/exemplo-wan.txt', 'gpon/exemplo-recuperacao.json',
    'gpon/exemplo-recuperacao-wan.json', 'omci_profile.py', 'gpon/exemplo-perfil-omci.json',
    'gpon/exemplo-sequencia-omci.json',
    'measurements.py', 'gpon/exemplo-medicoes.json',
    'gpon/exemplo-protecao.json',
    'bench_records.py', 'gpon/exemplo-amostras.json', 'gpon/exemplo-retorno.json',
    'gpon/exemplo-lan.json',
    'queue_routes.py', 'gpon/exemplo-filas.json',
    'omci_descriptors.py', 'gpon/exemplo-descritores.json',
    'traffic_report.py', 'gpon/exemplo-trafego.json',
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
        echo "sh onu-id offline | verify | diagnostico | conferir | boot-ram | preparar | perfil [auto|bench] | bancada | status | optics | vlan | channel | irq-test | set [serial|mac] | salvar | test | rx-tx | restore"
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
                        ['python3', '-B', '-c', 'from console import CleanDisplay, select_port, boot; assert callable(boot.require_idle)'],
                        ['sh', 'onu-id', 'offline', '--arvore', 'openwrt/UF-WIFI.dtb'],
                        ['sh', 'onu-id', 'offline', '--amostras', 'openwrt/gpon/exemplo-amostras.json'],
                        ['sh', 'onu-id', 'offline', '--retorno', 'openwrt/gpon/exemplo-retorno.json'],
                        ['sh', 'onu-id', 'offline', '--matriz-lan', 'openwrt/gpon/exemplo-lan.json'],
                        ['sh', 'onu-id', 'offline', '--perfil-omci', 'openwrt/gpon/exemplo-perfil-omci.json'],
                        ['sh', 'onu-id', 'offline', '--sequencia-omci', 'openwrt/gpon/exemplo-sequencia-omci.json'],
                        ['sh', 'onu-id', 'offline', '--medicoes', 'openwrt/gpon/exemplo-medicoes.json'],
                        ['sh', 'onu-id', 'offline', '--protecao', 'openwrt/gpon/exemplo-protecao.json'],
                        ['sh', 'onu-id', 'offline', '--trafego', 'openwrt/gpon/exemplo-trafego.json'],
                        ['sh', 'onu-id', 'offline', '--comparar', 'openwrt/gpon/exemplo-servico.json'],
                        ['sh', 'onu-id', 'offline', '--recuperacao', 'openwrt/gpon/exemplo-recuperacao.json'],
                        ['sh', 'onu-id', 'offline', '--recuperacao', 'openwrt/gpon/exemplo-recuperacao-wan.json'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/gpon/exemplo-olt.json',
                         '--onu', 'openwrt/gpon/exemplo-onu.txt'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/gpon/exemplo-olt.json',
                         '--onu', 'openwrt/gpon/exemplo-onu.txt', '--filas', 'openwrt/gpon/exemplo-filas.json',
                         '--descritores-omci', 'openwrt/gpon/exemplo-descritores.json'],
                        ['sh', 'onu-id', 'offline', '--descritores-omci', 'openwrt/gpon/exemplo-descritores.json'],
                        ['sh', 'onu-id', 'offline', '--olt', 'openwrt/gpon/exemplo-olt.json',
                         '--onu', 'openwrt/gpon/exemplo-onu.txt', '--wan', 'openwrt/gpon/exemplo-wan.txt'],
                        ['sh', 'onu-id', 'verify'], ['sh', 'onu-id', 'channel', '--help'],
                        ['sh', 'onu-id', 'diagnostico', '--help'],
                        ['sh', 'onu-id', 'conferir', '--help'],
                        ['sh', 'onu-id', 'perfil', '--help'],
                        ['sh', 'onu-id', 'optics', '--help'],
                        ['python3', '-B', '-c', 'import sys; sys.path.insert(0,"openwrt/gpon"); import persistent']):
            subprocess.run(command, cwd=directory/name, check=True)
        archive.replace(dest)
    print(dest.name, hashlib.sha256(dest.read_bytes()).hexdigest())


if __name__ == '__main__':
    main()
