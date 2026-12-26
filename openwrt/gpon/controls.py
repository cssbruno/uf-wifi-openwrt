#!/usr/bin/env python3
"""Read fixed UF-WIFI control fields. No writes, device identifiers or optical activation."""
import argparse
from datetime import datetime
import hashlib
import json
import os
import re
import subprocess
import sys
import tempfile
import time

import guarded
import replay_reset
import serial_test as serial
from verify import check

CLOCKS = ('oscillator', 'cpu_clk', 'mem_clk', 'lxb_clk')
PAGES = {
    'pin-check': (('mode', 'gpio2', 'gpio4'), ('dir2', 'data2', 'dir4', 'data4')),
    'clock-check': (('mode', 'stop', 'force155', 'value155', 'force_clk', 'value_clk'),
                    ('rstb', 'gpon_rstb', 'ana_rstb', 'inf_rstb', 'rx_rstb', 'tx_rstb', 'txdis_sel'),
                    ('force125', 'value125', 'force_gmii', 'value_gmii', 'ben_cfg_inv')),
    'tx-check': (('mode', 'txdis_oe', 'txdis_inv', 'txdis_force', 'ben_oe', 'ben_inv'),
                 ('txsd_force', 'txsd_inv'),
                 ('ben_force_mode', 'ben_force_value', 'txdis_delay'),
                 ('ben_sync', 'ben_pdown', 'ben_pdown_inv', 'silent_ini'),
                 ('opt_los_force', 'opt_los_value', 'opt_los_inv', 'cdr_los_inv')),
}
TYPES = {'mode': rb'0x(?:1f|08)', 'txdis_force': rb'[0-3]', 'txsd_force': rb'[0-3]',
         'txdis_delay': rb'[0-7]'}


def page(cmd, name, expected_mode):
    layout = PAGES[name]
    reply = cmd('uf-gpon '+name+'; echo UF_PAGE_RC=$?')
    lines = reply.splitlines()
    check([s for s in lines if s.startswith(b'UF_PAGE_RC=')] == [b'UF_PAGE_RC=0'] and
          lines[-1] == b'UF_PAGE_RC=0',
          'Incomplete digital control query')
    rows = [s for s in lines if re.match(rb'^[a-z][a-z0-9_]*=',s)]
    check(len(rows) == len(layout), 'Missing or duplicate control reading')
    result = {}
    for keys,row in zip(layout,rows):
        pattern = b' '.join(k.encode()+b'=('+TYPES.get(k,rb'[01]')+b')' for k in keys)
        match = re.fullmatch(pattern, row)
        check(match, 'Malformed control reading')
        result.update((k,int(v,0)) for k,v in zip(keys,match.groups()))
    check(result.pop('mode') == expected_mode, 'Lane changed during the control check')
    return result


def rates(cmd):
    values = {}
    for name in CLOCKS:
        reply = cmd('cat /sys/kernel/debug/clk/'+name+'/clk_rate')
        rows = [s for s in reply.splitlines() if re.fullmatch(rb'[0-9]+',s)]
        check(len(rows) == 1 and 0 < int(rows[0]) < 1 << 32, 'Missing or invalid clock rate')
        values[name] = int(rows[0])
    return values


def baseline(cmd):
    mac = serial.decode(cmd('uf-gpon ports'), cmd('uf-gpon status'))
    check(mac['version'] == '11110320' and not mac['soft_rst'], 'Unknown or resetting controller')
    check((mac['link_mask'] & 15).bit_count() <= 1, 'Use an isolated bench')
    mode = serial.startup(cmd, mac)
    check(mode in (8,31), 'Unexpected lane assignment')
    fields = ('version','rst_done','soft_rst','active_mask','link_mask','forced_mask')
    return dict(sds0_mode=mode, **{k:mac[k] for k in fields})


def capture(cmd, digital):
    guarded.runtime(cmd)
    serial.verify_service(cmd)
    replay_reset.verify_test(cmd)
    start = baseline(cmd)
    expected = start['sds0_mode']
    samples = []
    for index in range(3):
        if index:
            time.sleep(1)
        sample = dict(linux_hz=rates(cmd), pins=page(cmd,'pin-check',expected))
        if digital:
            sample['clock_control'] = page(cmd,'clock-check',expected)
            sample['tx_control'] = page(cmd,'tx-check',expected)
            # Separate debugfs queries can straddle a clock or pin change.
            for name, section in (('clock-check','clock_control'), ('pin-check','pins')):
                again = page(cmd,name,expected)
                changed = [key for key,value in again.items() if value != sample[section][key]]
                check(not changed, ', '.join(changed)+' changed across the transmitter query')
        check(baseline(cmd) == start, 'MAC, link or mode changed during capture')
        samples.append(sample)

    # A stable bit pattern is not evidence of a stable electrical signal.
    return dict(controller=start, samples=samples, stable=all(s == samples[0] for s in samples),
                reference_clock='unverified', gpon_clock_lock='unverified',
                transmitter_inhibition='unverified')


def save(data, digest, folder=serial.REPORTS):
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    check(not folder.is_symlink() and folder.stat().st_uid == os.getuid() and
          not folder.stat().st_mode & 0o077, 'Expected a private report directory')
    report = dict(data, image_sha256=digest, recorded=datetime.now().astimezone().isoformat(timespec='seconds'))
    # Readers only see a JSON file after the whole report has been written.
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=folder,
                                     prefix='controls-', suffix='.json.tmp') as f:
        json.dump(report,f,indent=2)
        f.write('\n')
        f.flush()
        target = f.name.removesuffix('.tmp')
        os.link(f.name, target)
        return target


def observe_simulation(cmd, record):
    """Keep the physical readings separate from the in-memory transaction."""
    before = capture(cmd, True)
    record(before)
    check(before['stable'], 'Unstable physical baseline. Skipped the memory test.')
    check(not before['samples'][0]['tx_control']['ben_force_mode'],
          'Burst override selected. Keep fiber disconnected. Skipped the memory test.')
    replay_reset.run(cmd)
    after = capture(cmd, True)
    record(after)
    check(after['stable'] and before == after,
          'Physical readings changed during the memory test. Inspect the bench.')
    print('All six physical control samples matched across the CPU-only simulation.')


def describe(result):
    """Summarize digital settings without interpreting the physical laser level."""
    if not result['stable']:
        return 'Controls changed between samples. No single baseline.'
    sample = result['samples'][0]
    if 'tx_control' not in sample:
        return 'No SerDes digital controls sampled.'
    tx = sample['tx_control']
    # Values passed to field helpers by both factory builds, at different
    # stages of initialization. They are not targets for hardware writes.
    factory = {'ben_pdown':0, 'txdis_delay':2, 'ben_force_mode':0}
    differences = [f'{k} read {tx[k]}, factory argument {v}'
                   for k,v in factory.items() if tx[k] != v]
    notes = []
    if result['controller']['sds0_mode'] == 31:
        notes.append('GPON lane 0 is off.')
    if tx['ben_force_mode']:
        notes.append('Burst override selected. Keep fiber disconnected.')
    if tx['opt_los_force']:
        notes.append('Optical loss input is overridden.')
    if differences:
        notes.append('Differences from the factory startup sequence include '+', '.join(differences)+'.')
    else:
        notes.append('Three digital values match factory startup arguments.')
    return ' '.join(notes)


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--digital',action='store_true',help='Also sample the six digital SerDes configuration words')
    p.add_argument('--observe-simulation',action='store_true',
                   help='Compare digital samples before and after the built-in CPU-only initialization test')
    p.add_argument('--save',action='store_true',help='Save only parsed readings to a private local file')
    args = p.parse_args()
    digest = hashlib.sha256(guarded.verify()).hexdigest()
    def record(result):
        print(json.dumps(result, indent=2))
        print(describe(result))
        if args.save:
            print('Private report', save(result,digest))
    with serial.console() as cmd:
        if args.observe_simulation:
            observe_simulation(cmd, record)
        else:
            record(capture(cmd, args.digital))
    print('Clock lock and transmitter inhibition require independent verification. No hardware initialization.')
    return 2


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.SubprocessError) as err:
        sys.exit(str(err) if isinstance(err,ValueError) else 'Check the serial console and local files.')
