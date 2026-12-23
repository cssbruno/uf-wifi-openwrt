#!/usr/bin/env python3
"""V3 lab firmware. Fixed GPON reads, GPIO reservations and no raw regmap dumps."""
import argparse
from datetime import datetime
import subprocess
import sys
import time

import board_check
import link_check
import monitor
from monitor import FILE, TREE, verify
import serial_test as serial
from verify import check, read_tree, reserved_mask


def mask_line(tree=TREE):
    """The kernel's confirmation for the lines this device tree reserves."""
    return b'UF-WIFI GPIO mask confirmed 0x%08x' % reserved_mask(read_tree(tree.read_bytes()))


MASK = mask_line()


def runtime(cmd, tree=TREE):
    board_check.inspect(cmd, tree)
    expected = mask_line(tree)
    log = cmd("dmesg | grep 'UF-WIFI GPIO mask'")
    check(log.count(expected) == 1 and b'mismatch' not in log, 'Kernel did not confirm the reserved lines')
    check(b'UF-WIFI GPON monitor ready' in cmd("dmesg | grep 'GPON monitor ready'"), 'Driver absent')
    # Test existence only. Never open registers, GPIO, I2C or pinmux-select.
    missing = ('/sys/kernel/debug/regmap/*/registers', '/sys/kernel/debug/pinctrl/*/pinmux-select',
               '/dev/i2c-*', '/dev/gpiochip*', '/sys/class/gpio/export', '/dev/mem')
    for path in missing:
        response = cmd('for f in '+path+'; do if test -e "$f"; then echo PRESENT; fi; done; echo END_CHECK')
        check(response.splitlines()[-1:] == [b'END_CHECK'] and b'PRESENT' not in response.splitlines(),
              'Unexpected device or interface '+path)
    check(b'1' in cmd('uci -q get wireless.radio0.disabled').splitlines(),'Check Wi-Fi status')
    print(f'v3 confirmed GPIO mask {int(expected[-8:], 16):#x}. No direct access interfaces found. Radio disabled.')


def diagnose(cmd, ubus, ethernet, save, init_check=False):
    runtime(cmd)
    if ubus == 'load':
        serial.load_service(cmd)
    if init_check:
        serial.verify_service(cmd)
    start = datetime.now().astimezone().isoformat(timespec='seconds')
    t0 = time.monotonic()
    samples, elapsed = [], []
    for i in range(3):
        if i:
            time.sleep(1)
        d = serial.decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
        if init_check:
            d['sds0_mode'] = serial.startup(cmd, d)
        samples.append(d)
        elapsed.append(round((time.monotonic()-t0)*1000))
    if ubus:
        serial.check_service(cmd, {k:v for k,v in samples[-1].items() if k != 'sds0_mode'})
    code, result = serial.diagnosis(samples)
    if len({s['link_mask'] for s in samples}) == 1:
        copper = [f'lan{i+1}' for i in range(4) if samples[-1]['link_mask'] & (1<<i)]
        print('LAN ports with a link in all three samples', ', '.join(copper) or 'none')
    else:
        print('The link mask changed during the test.')
    print(result)
    if code == 2:
        print("Optical status unavailable. Keep fiber disconnected from the UF-WIFI.")
    extra = {}
    try:
        if ethernet:
            extra['ethernet'] = {'verified': False}
            link_check.test_link(cmd, sample=extra['ethernet'])
    finally:
        # A failed ping or a counter reset must not discard the optical
        # samples. Ethernet and optical results remain independent.
        if save:
            print('Private file', serial.save_report(samples, elapsed, bool(ubus), start,
                                                      file=FILE, version='v3', **extra))
    return code


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('action', choices=('verify','boot-ram','status'),
                   help='Check local files, boot from an idle U-Boot prompt, or query a running image')
    p.add_argument('--ubus', choices=('load','check'),
                   help='Start the RAM-only status service, or compare it with driver readings')
    p.add_argument('--ethernet', action='store_true',
                   help='Check a direct link on UF_NIC and send three local IPv6 pings')
    p.add_argument('--save', action='store_true',
                   help='Save the parsed samples in private/reports/')
    p.add_argument('--init-check', action='store_true',
                   help='Also check SerDes lane 0 mode and cross-check reset flags without writing')
    opts=p.parse_args()
    if opts.action != 'status' and (opts.ubus or opts.ethernet or opts.save or opts.init_check):
        p.error('Use the additional options only with status')
    data = verify()
    print('Verified the v3 RAM image with the passive monitor and native pon0 driver.',flush=True)
    if opts.action=='boot-ram':
        monitor.load(data)
    if opts.action=='status':
        with serial.console() as cmd:
            return diagnose(cmd, opts.ubus, opts.ethernet, opts.save, opts.init_check)
    return 0


if __name__=='__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error) if isinstance(error,ValueError) else 'Local operation failed. Check the serial connection and the bench files.')
