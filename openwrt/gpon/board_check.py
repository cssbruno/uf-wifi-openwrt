#!/usr/bin/env python3
"""Check the running monitor's DT and kernel pin ownership, never GPIO levels."""
import hashlib
import re

from monitor import TREE
from verify import check, read_tree

PINS = (0, 1, 2, 3, 4, 8, 9, 40)
INITRD = ('linux,initrd-start', 'linux,initrd-end')


def compare_nodes(expected, live):
    check(set(expected) == set(live), 'Device tree node sets differ')
    selected = dict(live['/chosen'])
    extras = set(selected) - set(expected['/chosen'])
    if extras:
        check(extras == set(INITRD) and all(len(selected[k]) == 4 for k in INITRD),
              'Unexpected properties in /chosen')
        start, end = (int.from_bytes(selected.pop(k), 'big') for k in INITRD)
        check(start <= end, 'Reversed initrd address range')
    check(dict(live, **{'/chosen': selected}) == expected, 'Board properties differ')
    return len(extras)


def check_fdt(cmd, tree=TREE):
    # Volatile, bounded copy of the live FDT only. No raw data in output.
    answer = cmd("""hexdump -v -n 16384 -e '16/1 "%02x" "\\n"' /sys/firmware/fdt""", 10)
    rows = [r.strip() for r in answer.splitlines() if re.fullmatch(rb'(?:[0-9a-f]{2}){1,16}', r.strip())]
    blob = bytes.fromhex(b''.join(rows).decode())
    check(40 <= len(blob) <= 16384, 'Unexpected FDT size')
    digest = hashlib.sha256(blob).hexdigest().encode()
    check(digest+b'  /sys/firmware/fdt' in cmd('sha256sum /sys/firmware/fdt').splitlines(),
          'Truncated or inconsistent FDT')
    reference = tree.read_bytes()
    # This monitor has a single empty reservation terminator.
    check(blob[8:12] == reference[8:12] == (56).to_bytes(4,'big') and
          blob[16:32] == reference[16:32] and blob[40:56] == reference[40:56] == bytes(16),
          'FDT header or memory reservations differ')
    live = read_tree(blob)
    return len(live), compare_nodes(read_tree(reference), live)


def check_owners(data):
    owners = {}
    for line in data.splitlines():
        if not line.startswith(b'pin '):
            continue
        m = re.fullmatch(rb'pin (\d+) \(PIN\1\): (.+)', line)
        check(m, 'Unexpected pinctrl response')
        pin = int(m[1])
        check(pin in PINS and pin not in owners, 'Unexpected or duplicate pin')
        owners[pin] = m[2]
    check(set(owners) == set(PINS), 'Incomplete pin reservation list')
    check(re.fullmatch(rb'GPIO 1800331c\.gpio-controller:\d+', owners[40]),
          'Radio GPIO reference missing')
    for pin in PINS[:-1]:
        check(owners[pin] == b'UNCLAIMED', f'Pin {pin} is already reserved')


def check_pon(cmd):
    # Check the binding and flags without fetching an address or serial.
    response = cmd('p=/sys/class/net/pon0; test -f $p/onu_identity && test -f $p/onu_status && '
                   'test -f $p/onu_test && test -f $p/onu_preflight && test ! -e $p/master && '
                   'echo "PON $(readlink $p/device/driver) $(cat $p/flags) $(cat $p/operstate)"')
    rows = [line for line in response.splitlines() if line.startswith(b'PON ')]
    check(len(rows) == 1, 'Missing native pon0 controls or unexpected master')
    match = re.fullmatch(rb'PON [^ ]+/rtl960x-switch 0x([0-9a-fA-F]+) down', rows[0])
    check(match and not int(match[1], 16) & 1, 'Expected the native, administratively down pon0')


def inspect(cmd, tree=TREE):
    count, extra = check_fdt(cmd, tree)
    print(f'Verified {count} nodes and {extra} extra initrd properties in /chosen.')
    pinlist = '|'.join(map(str, PINS))
    check_owners(cmd(f"grep -E '^pin ({pinlist}) ' /sys/kernel/debug/pinctrl/*/pinmux-pins"))
    for port in ('b4','b8'):
        result = cmd('cat /proc/device-tree/ethernet-switch@1b000000/i2c@'+port+'/status; echo')
        check(result.splitlines().count(b'disabled\x00') == 1, 'Unexpected I2C status')
    check_pon(cmd)
    print('Device tree I2C controllers disabled. Native pon0 down and unbridged. Pinctrl reports no active consumers on pins 0, 1, 2, 3, 4, 8 or 9.')
    print('Pin ownership does not establish voltage, output power or physical laser inhibition.')
