#!/usr/bin/env python3
"""UF-WIFI rev A passive monitor. Building and verifying never open a serial port."""
import argparse
from pathlib import Path
import os
import re
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / 'ap'))
import boot
import image
from verify import check, get_initramfs, read_cpio, read_tree

NAME = b'UF-WIFI GPON MONITOR V2 RAM'
FILE = HERE / 'UF-WIFI-GPON-monitor-RAM.uImage'
TREE = HERE / 'UF-WIFI-GPON-monitor.dtb'
WORK = HERE.parents[1] / 'work/gpon'


def validate(data, tree, *, name=NAME, board=b'Ubiquiti UFiber WiFi (UF-WIFI) GPON monitor v2 RAM'):
    check(len(data) <= 4 * 1024 * 1024, 'Unexpected staging size')
    raw = image.check_image(data, tree, expected_name=name)
    dt = read_tree(tree)
    sw = '/ethernet-switch@1b000000'
    check(dt['/']['model'] == board+b'\0', 'Model')
    check(dt[sw]['ubnt,gpon-read-only'] == b'', 'Monitor disabled')
    check(dt[sw]['reg'].hex() == '1b00000001000000', 'Switch map')
    check(sw+'/ethernet-ports/port@5' not in dt, 'Unexpected PON interface')
    conf = zlib.decompress(raw[raw.index(b'IKCFG_ST\x1f\x8b')+8:],31).decode().splitlines()
    for option in ('RTL9607C_GPON_MONITOR','DEBUG_FS','NET_DSA_RTL960X'):
        check('CONFIG_'+option+'=y' in conf, option)
    check(b'UF-WIFI GPON monitor ready' in raw and b'uf_gtc\0' in raw, 'Driver not linked')
    check(b'rst_done=%u soft_rst=%u\n' in raw, 'Missing reset fields')
    if name != NAME:
        check(name == b'UF-WIFI GPON MONITOR V3 RAM', 'Unexpected monitor variant')
        check(b'UF-WIFI GPIO mask confirmed 0x%08x' in raw, 'Missing GPIO guard')
        check(b'pinmux-select\0' not in raw, 'Pinmux override present')
        for option in ('GPIO_SYSFS', 'GPIO_CDEV', 'I2C_CHARDEV'):
            check('# CONFIG_'+option+' is not set' in conf, option)
    files = read_cpio(get_initramfs(raw))
    mode, cli, _ = files['usr/bin/uf-gpon']
    check(cli == (HERE / 'uf-gpon').read_bytes() and mode & 0o111, 'CLI')
    check(all(b'uf-gpon' not in body for path, (_,body,_) in files.items()
              if path.startswith(('etc/rc.d/', 'etc/init.d/'))), 'Automatic read')
    return data


def verify():
    data, tree = FILE.read_bytes(), TREE.read_bytes()
    lines = f'{image.sha(data)}  {FILE.name}\n{image.sha(tree)}  {TREE.name}\n'
    check((HERE/'SHA256SUMS').read_text() == lines, 'SHA256 mismatch')
    return validate(data, tree)


def load(data, file=FILE):
    port = boot.serial_device()
    check(re.fullmatch('/dev/ttyUSB[0-9]+', str(port)), 'Unexpected serial device')
    check(subprocess.run(['fuser','-s',port]).returncode == 1, 'Port in use')
    os.umask(0o077)
    with boot.serial_port(port, transmit=True) as fd, boot.new_log(boot.LOG_DIR) as log:
        print('Private boot log',log.name,flush=True)
        console = boot.Console(fd,log)
        console.identify()
        check(file.read_bytes() == data, 'Image changed')
        console.send(file)
        console.verify(data)
        console.boot(monitor=True if file == FILE else 'v3')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('action', choices=['build','recheck','verify','boot-ram'])
    opts = parser.parse_args()
    if opts.action in ('build','recheck'):
        out = HERE if opts.action == 'build' else WORK/'recheck'
        image.build(linux=image.WORK/'linux-gpon', source_dtb=WORK/'gpon.dtb',
                    image_path=out/FILE.name, tree_path=out/TREE.name, name=NAME)
        if opts.action == 'recheck':
            for f in (FILE,TREE,HERE/'SHA256SUMS'):
                check((out/f.name).read_bytes()==f.read_bytes(), 'Rebuild differs: '+f.name)
            print('Byte-identical rebuild')
    data = verify()
    print('UF-WIFI GPON monitor: verified, RAM only, no optical activation.',flush=True)
    if opts.action == 'boot-ram':
        load(data)


if __name__ == '__main__':
    main()
