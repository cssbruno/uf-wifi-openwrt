#!/usr/bin/env python3
"""V3 lab firmware. Fixed GPON reads, GPIO reservations and no raw regmap dumps."""
import argparse
from datetime import datetime
import struct
import subprocess
import sys
import time

import board_check
import link_check
import monitor
from monitor import HERE, WORK, image, read_tree
import serial_test as serial
from verify import check

OUT = HERE/'v3'
BUILD = WORK/'v3'
NAME = b'UF-WIFI GPON MONITOR V3 RAM'
MODEL = b'Ubiquiti UFiber WiFi (UF-WIFI) GPON monitor v3 RAM'
FILE = OUT/'UF-WIFI-GPON-v3-RAM.uImage'
TREE = OUT/'UF-WIFI-GPON-v3.dtb'
MASK = b'UF-WIFI GPIO mask confirmed 0x0000031f'
GPIO = '/soc/gpio-controller@3300'


def check_tree(dt):
    expected = read_tree(monitor.TREE.read_bytes())
    expected['/']['model'] = MODEL+b'\0'
    expected[GPIO]['gpio-reserved-ranges'] = struct.pack('>4I',0,5,8,2)
    expected[GPIO]['ubnt,uf-wifi-check-gpio-mask'] = b''
    check(dt == expected, 'Expected only v3 GPIO reservations and board identity')


def verify():
    data, tree = FILE.read_bytes(), TREE.read_bytes()
    lines = f'{image.sha(data)}  {FILE.name}\n{image.sha(tree)}  {TREE.name}\n'
    check((OUT/'SHA256SUMS').read_text()==lines,'v3 digest mismatch')
    check_tree(read_tree(tree))
    return monitor.validate(data, tree, name=NAME, board=MODEL)


def runtime(cmd):
    board_check.inspect(cmd, TREE)
    log = cmd("dmesg | grep 'UF-WIFI GPIO mask'")
    check(log.count(MASK) == 1 and b'mismatch' not in log, 'Kernel did not confirm the reserved lines')
    check(b'UF-WIFI GPON monitor ready' in cmd("dmesg | grep 'GPON monitor ready'"), 'Driver absent')
    # Test existence only. Never open registers, GPIO, I2C or pinmux-select.
    missing = ('/sys/kernel/debug/regmap/*/registers', '/sys/kernel/debug/pinctrl/*/pinmux-select',
               '/dev/i2c-*', '/dev/gpiochip*', '/sys/class/gpio/export', '/dev/mem')
    for path in missing:
        response = cmd('for f in '+path+'; do if test -e "$f"; then echo PRESENT; fi; done; echo END_CHECK')
        check(response.splitlines()[-1:] == [b'END_CHECK'] and b'PRESENT' not in response.splitlines(),
              'Unexpected device or interface '+path)
    check(b'1' in cmd('uci -q get wireless.radio0.disabled').splitlines(),'Check Wi-Fi status')
    print('v3. Máscara GPIO 0x31f confirmada. Acessos diretos testados ausentes. Rádio desativado.')


def diagnose(cmd, ubus, ethernet, save):
    runtime(cmd)
    if ubus == 'load':
        serial.load_service(cmd)
    start = datetime.now().astimezone().isoformat(timespec='seconds')
    t0 = time.monotonic()
    samples, elapsed = [], []
    for i in range(3):
        if i:
            time.sleep(1)
        d = serial.decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
        samples.append(d)
        elapsed.append(round((time.monotonic()-t0)*1000))
    if ubus:
        serial.check_service(cmd, samples[-1])
    if save:
        print('Arquivo privado', serial.save_report(samples,elapsed,bool(ubus),start,file=FILE,version='v3'))
    code, result = serial.diagnosis(samples)
    if len({s['link_mask'] for s in samples}) == 1:
        copper = [f'lan{i+1}' for i in range(4) if samples[-1]['link_mask'] & (1<<i)]
        print('LANs com sinal nas três amostras', ', '.join(copper) or 'nenhuma')
    else:
        print('A máscara de enlace mudou durante o teste.')
    print(result)
    if ethernet:
        link_check.test_link(cmd)
    return code


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action',choices=('build','recheck','verify','boot-ram','status'))
    p.add_argument('--ubus',choices=('load','check'))
    p.add_argument('--ethernet',action='store_true')
    p.add_argument('--save',action='store_true')
    opts=p.parse_args()
    if opts.action != 'status' and (opts.ubus or opts.ethernet or opts.save):
        p.error('Use the additional options only with status')
    if opts.action in ('build','recheck'):
        out = OUT if opts.action=='build' else BUILD/'recheck'
        image.build(linux=image.WORK/'linux-guarded',source_dtb=BUILD/'guarded.dtb',
                    image_path=out/FILE.name,tree_path=out/TREE.name,name=NAME)
        for f in (FILE,TREE,OUT/'SHA256SUMS'):
            check((out/f.name).read_bytes()==f.read_bytes(),'Build differs: '+f.name)
    data = verify()
    print('v3 verificada para a RAM. Monitor passivo.',flush=True)
    if opts.action=='boot-ram':
        monitor.load(data,file=FILE)
    if opts.action=='status':
        with serial.console(model=MODEL) as cmd:
            return diagnose(cmd, opts.ubus, opts.ethernet, opts.save)
    return 0


if __name__=='__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error) if isinstance(error,ValueError) else 'Falha na operação local. Verifique a serial e os arquivos da bancada.')
