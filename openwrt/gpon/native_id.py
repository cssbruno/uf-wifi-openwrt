#!/usr/bin/env python3
"""Use the native UF-WIFI RAM driver over a verified, private USB console."""
import argparse
from contextlib import redirect_stdout, suppress
import getpass
import os
import re
import shutil
import subprocess
import sys
import time
import warnings
import zlib

import guarded
import serial_test as serial
import image
from bench_records import BITS
from verify import check

FIELDS = {
    'serial': (b'Assigned GPON serial (hidden): ', r'[A-Za-z0-9]{4}[0-9A-Fa-f]{8}'),
    'mac': (b'Assigned pon0 MAC (hidden): ', r'[0-9A-Fa-f][02468aAcCeE](?::[0-9A-Fa-f]{2}){5}'),
}
STATUS = re.compile(
    rb'rtl9607c-onu-v1 serial=(configured|unset) mac=(configured|random) '
    rb'mode=0x([01][0-9a-f]) rst_done=([01]) soft_rst=([01]) '
    rb'driver_tx=disabled registration=unsupported')
SUCCESS = b'Native ONU settings verified in RAM. Driver TX disabled. Registration not attempted.'
TEST = b'RAM test passed. Simulated O1-O5, signal loss, recovery and timeout. No optical registration.'
LOOP = b'loopback=software tx_frames=3 rx_frames=3 tx_bytes=3092 rx_bytes=3092 optical_tx=0'
CHANNEL_FIELDS = ('los', 'lof', 'lom', 'fec', 'rx_crc', 'tx_checks', 'us_fec',
                  'normal_empty', 'urgent_empty', 'suppression')
CHANNEL = re.compile(rb'channel=sampled state=([0-9]{1,2}) superframe=([0-9]{1,10})'
                     + b''.join(b' '+key.encode()+rb'=([01])' for key in CHANNEL_FIELDS))
RC = '; echo UF_NATIVE_RC=$?'
PROFILE = '/sys/class/net/pon0/onu_profile'
PROFILES = {'auto': 'Auto', 'bench': 'Bench only'}
IRQ = re.compile(rb'irq=([1-9][0-9]*) level_high=1 mask=0x0 link_pending=[01] '
                 rb'link_tests=([0-9]+) gpon_routed=0')


def checked(reply):
    # Never print untrusted UART data, even when a prompt times out.
    lines = reply.splitlines()
    codes = [line for line in lines if line.startswith(b'UF_NATIVE_RC=')]
    check(codes == [b'UF_NATIVE_RC=0'] and lines[-1] == codes[0],
          'The board did not confirm the operation. Check the driver status and address conflicts.')
    return lines[:-1]


def status(cmd):
    lines = checked(cmd('uf-gpon identity status'+RC))
    matches = [m for line in lines if (m := STATUS.fullmatch(line))]
    check(len(matches) == 1, 'Expected exactly one native driver status.')
    return tuple(v.decode('ascii') for v in matches[0].groups())


OPTICS = {
    b'matched': 'Two copies verified in RAM',
    b'missing': 'Copy missing',
    b'invalid': 'Integrity failure',
    b'mismatch': 'Copies differ',
    b'unsupported': 'Unsupported format',
    b'unavailable': 'Reading unavailable',
}


def read_optics(cmd):
    line = 'uf-gpon optics'+RC
    rows = checked(cmd(line))
    if rows[:1] == [line.encode()]:
        rows = rows[1:]
    message = 'Invalid response from the optical reader.'
    check(len(rows) == 1, message)
    match = re.fullmatch(rb'europa_v1 state=([a-z]+) calibration=unverified', rows[0])
    check(match and match[1] in OPTICS, message)
    return match[1]


def optics_report(cmd):
    return OPTICS[read_optics(cmd)]+'. Optical calibration not validated.'


def confirm_kernel(cmd, digest):
    line = 'sha256sum /sys/kernel/notes'+RC
    rows = checked(cmd(line))
    if rows[:1] == [line.encode()]:
        rows = rows[1:]
    check(rows == [digest.encode()+b'  /sys/kernel/notes'],
          'The identifier of the running kernel does not match the RAM kit.')


def idle_sample(cmd):
    before = status(cmd)
    check(before[2:] == ('1f', '0', '0'), 'The check requires the lane off and the MAC inactive.')
    line = 'cat /sys/class/net/pon0/onu_preflight'+RC
    rows = checked(cmd(line))
    if rows[:1] == [line.encode()]:
        rows = rows[1:]
    check(len(rows) == 4 and
          rows[0] == ('serial=%s mac=%s lane=off mode=0x1f reset=unconfirmed' % before[:2]).encode() and
          rows[2] == b'controller_state_code=unavailable' and
          rows[3] == b'clock_lock=unverified physical_tx=unknown driver_tx=disabled registration=unsupported',
          'Readings do not match a lane that is off.')
    bits = re.fullmatch(rb'clock_stop=([01]) override125=([01]) burst_override=([01])', rows[1])
    check(bits, 'Invalid reading of the digital controls.')
    check(read_optics(cmd) == b'matched', 'The driver did not confirm the two copies of the optical profile.')
    check(status(cmd) == before, 'The driver state changed during the reading.')
    return before, tuple(map(int, bits.groups()))


def boot_marker(cmd):
    line = 'cat /proc/sys/kernel/random/boot_id'+RC
    rows = checked(cmd(line))
    if rows[:1] == [line.encode()]:
        rows = rows[1:]
    check(len(rows) == 1 and re.fullmatch(
        rb'[0-9a-f]{8}-[0-9a-f]{4}-4[0-9a-f]{3}-[89ab][0-9a-f]{3}-[0-9a-f]{12}', rows[0]),
        'Boot reference unavailable.')
    return rows[0]


def confirm_board(cmd, digest, crc, *, report=False):
    """Read an idle board only. Leave active link tests to bench."""
    confirm_kernel(cmd, digest)
    if report:
        marker = boot_marker(cmd)
    with redirect_stdout(None):
        guarded.runtime(cmd)
    serial.verify_service(cmd)
    samples = [idle_sample(cmd)]
    for _ in range(2):
        time.sleep(1)
        samples.append(idle_sample(cmd))
        check(samples[-1] == samples[0], 'The controller changed between the three samples.')
    if report:
        check(boot_marker(cmd) == marker, 'The board restarted during the check.')
    confirm_kernel(cmd, digest)
    if report:
        # Save only validated fields. The boot UUID and identity flags stay in memory.
        readings = [
            dict(profile='matched', mode='0x'+state[2], rst_done=int(state[3]),
                 soft_rst=int(state[4]), **dict(zip(BITS, bits))) for state, bits in samples
        ]
        record = dict(format='v1', source='bench', crc32=f'{crc:08x}',
                      kernel_before=digest, kernel_after=digest, same_boot=True,
                      samples=readings, luci=None)
        print('Private file ·', serial.save_private(record, 'gpon-samples-'))
        print('LuCI comparison pending. Copy the panel readings into a copy of the file.')
    stop, clk, burst = samples[0][1]
    print(f'[x] Kernel identifier matches the RAM image {crc:08x}.')
    print('[x] Device tree, kernel protections and optical profile checked.')
    print('[x] Three equal samples. Lane off. Reset not confirmed.')
    print(f'clock_stop={stop} override125={clk} burst_override={burst}')
    print('Power, synchronization and OLT registration still have no physical validation.')


def parse_vlans(line):
    message = 'Invalid VLAN sample.'
    number = rb'(?:0|[1-9][0-9]{0,9})'
    m = re.fullmatch(rb'live=([01]) untagged=('+number+rb') other=('+number+
                     rb')((?: [1-9][0-9]{0,3}=[1-9][0-9]{0,9}){0,8})',line)
    check(m, message)
    live, untagged, other = map(int,m.groups()[:3])
    tags = {}
    for item in m[4].split():
        vid, count = map(int,item.split(b'='))
        check(vid <= 4083 and vid not in tags, message)
        tags[vid] = count
    check(max(untagged,other,*tags.values()) <= 0xffffffff and
          (live or not (untagged or other or tags)),message)
    return bool(live), untagged, other, tags


def vlan_report(cmd):
    # Linux reports the local interface independently from frames observed
    # by the GPON data handler. A static configuration is never a detection.
    rows = checked(cmd('cat /proc/net/vlan/config'+RC))
    local = [int(v[1]) for row in rows if (v := re.fullmatch(
             rb'pon0\.600\s*\|\s*([0-9]+)\s*\|\s*pon0\s*', row))]
    prefix = 'WAN configured on VLAN 600.' if local == [600] else 'Local VLAN 600 not confirmed.'
    rows = checked(cmd('cat /sys/class/net/pon0/onu_vlans'+RC))
    samples = [row for row in rows if row.startswith(b'live=')]
    check(len(samples)==1, 'The driver did not confirm the detector.')
    live, untagged, other, tags = parse_vlans(samples[0])
    if not live:
        return prefix+' Automatic detection is waiting for GPON service.'
    parts = [f'VLAN {vid} ({count})' for vid,count in sorted(tags.items())]
    if untagged:
        parts.append(f'no ID ({untagged})')
    if other:
        parts.append(f'other tags ({other})')
    if not parts:
        return prefix+' Waiting for frames.'
    return prefix+' Frames received on '+', '.join(parts)+'.'


def profile(cmd, mode=None):
    """Read or change only the session policy. Old kernels have no selector."""
    query = f'if test -f {PROFILE}; then cat {PROFILE}; else echo legacy; fi'+RC

    def read():
        rows = checked(cmd(query))
        # BusyBox ash wraps long UART echoes at the current terminal width.
        if len(rows) > 1 and b''.join(rows[:-1]) == query.encode():
            rows = rows[-1:]
        check(len(rows) == 1 and rows[0] in (b'auto', b'bench', b'legacy'),
              'The driver did not confirm the OLT profile.')
        return rows[0].decode()

    check(mode is None or mode in PROFILES, 'Invalid OLT profile.')
    current = read()
    if mode is None:
        return current
    check(current != 'legacy', 'Load the new image in RAM to use Auto mode.')
    if current != mode:
        checked(cmd(f'echo {mode} > {PROFILE}'+RC))
        check(read() == mode, 'Mode change not confirmed. Check the profile.')
    return mode


def set_profile(cmd, mode=None):
    before = status(cmd)
    if mode is not None:
        check(before[2:] == ('1f', '0', '0'), 'Change the mode while the GPON lane is inactive.')
    actual = profile(cmd, mode)
    check(status(cmd) == before, 'The board state changed during the operation.')
    return actual


def link_irq(cmd, action):
    query = 'uf-gpon '+action+RC
    rows = checked(cmd(query))
    if rows[:1] == [query.encode()]:
        rows = rows[1:]
    hit = len(rows) == 1 and IRQ.fullmatch(rows[0])
    check(hit, 'Switch IRQ unavailable, armed or shared. Check the current bench image.')
    irq, count = map(int, hit.groups())
    check(irq < 65536 and count < 1 << 32, 'Malformed switch IRQ report.')
    return irq, count


def read_channel(cmd):
    line = 'cat /sys/class/net/pon0/onu_channel'+RC
    rows = checked(cmd(line))
    if rows[:1] == [line.encode()]:
        rows = rows[1:]
    if rows == [b'channel=unavailable']:
        return None
    match = len(rows) == 1 and CHANNEL.fullmatch(rows[0])
    check(match, 'Missing or invalid GTC snapshot. Check the running RAM build.')
    sample = dict(zip(('state', 'frame', *CHANNEL_FIELDS), map(int, match.groups())))
    check(sample['state'] < 16 and sample['frame'] < 1 << 30, 'Invalid GTC state or counter.')
    check(not sample['tx_checks'] or (sample['suppression'] and sample['rx_crc']
          and not any(sample[k] for k in ('los', 'lof', 'lom'))), 'Conflicting GTC flags.')
    return sample


def channel(cmd, before):
    """Sample current controller status only, without opening either queue."""
    samples = [read_channel(cmd)]
    if samples[0] is not None:
        check(before[2:] == ('08', '1', '0'), 'Lane and GTC state disagree.')
        for _ in range(2):
            time.sleep(0.25)
            samples.append(read_channel(cmd))
    check(status(cmd) == before, 'Lane or identity status changed during the GTC check.')
    if samples[0] is None:
        print(f'GTC unavailable. Lane 0x{before[2]}, rst_done={before[3]}, soft_rst={before[4]}.')
        print('No controller data available. The driver did not send optical traffic.')
        raise SystemExit(2)
    check(all(samples), 'GTC status disappeared during sampling.')
    frames = [s['frame'] for s in samples]
    steps = [(b-a) % (1 << 30) for a, b in zip(frames, frames[1:])]
    check(max(steps) < 1 << 29, 'GTC counter reversed or jumped unexpectedly.')
    print('GTC states', *(s['state'] for s in samples), '| superframe increments', *steps)
    for key in CHANNEL_FIELDS:
        print(key, *(s[key] for s in samples))
    print('Queue flags and counters cannot confirm optical transmission or OLT registration.')
    if (not all(steps) or any(not s['tx_checks'] for s in samples) or
            any(s['state'] != samples[0]['state'] for s in samples)):
        raise SystemExit(2)


def normalize_field(key, value):
    if key == 'serial':
        if re.fullmatch('[0-9a-fA-F]{16}', value):
            vendor = bytes.fromhex(value[:8])
            check(vendor.isalnum(), 'Check the first eight digits of the serial.')
            value = vendor.decode('ascii') + value[8:]
        if re.fullmatch('[A-Za-z0-9]{4}[- ][0-9A-Fa-f]{8}', value):
            value = value[:4] + value[5:]
    elif key == 'mac':
        if re.fullmatch('[0-9a-fA-F]{12}', value):
            value = ':'.join(value[i:i+2] for i in range(0, 12, 2))
        elif ':' not in value:
            value = value.replace('-', ':')
    check(key in FIELDS and re.fullmatch(FIELDS[key][1], value)
          and value != '00:00:00:00:00:00', 'Check the serial or the unicast MAC. No data was sent.')
    return value


def read_fields(field, supplied=None):
    check(field in (*FIELDS, 'both'), 'Invalid field.')
    values = []
    with warnings.catch_warnings():
        warnings.simplefilter('error', getpass.GetPassWarning)
        for key, (prompt, _) in FIELDS.items():
            if field not in ('both', key):
                continue
            value = (getpass.getpass(prompt.decode('ascii')) if supplied is None
                     else supplied.get(key, ''))
            values.append((prompt, normalize_field(key, value)))
    return values


def set_fields(cmd, field, supplied=None):
    # Collect and validate BOTH values before starting the remote command.
    # Wait for each exact hidden prompt, sending no identifiers as shell arguments.
    values = read_fields(field, supplied)
    line = 'uf-gpon identity set '+field+RC
    try:
        for prompt, value in values:
            cmd(line, until=prompt)
            time.sleep(0.08)  # Allow ash to enter silent read on the UART.
            line = value
    except (KeyboardInterrupt, ValueError):
        # Cancel a pending read with an invalid empty field. Never retry
        # a value after losing a prompt or an acknowledgement.
        with suppress(OSError, ValueError):
            cmd('')
        raise
    return checked(cmd(line))


def operate(cmd, action, field='both', *, supplied=None):
    before = status(cmd)
    if action == 'status':
        return before
    if action == 'bench':
        check(before[2:] == ('1f', '0', '0'), 'The test requires the GPON lane to be off.')
        for step in ('irq-test', 'rx-tx', 'test'):
            if step == 'test' and before[0] != 'configured':
                print('No serial set. The registration simulation was skipped.')
                continue
            check(operate(cmd, step) == before, 'The driver state changed during the test.')
        print('Switch interrupt and local frames checked. Fiber and OLT not tested.')
        return before
    if action == 'irq-test':
        check(before[2:] == ('1f', '0', '0'), 'The switch test requires an idle GPON lane.')
        irq, count = link_irq(cmd, 'irq-status')
        check(link_irq(cmd, 'irq-test') == (irq, count+1), 'Missing switch link interrupt.')
        check(link_irq(cmd, 'irq-status') == (irq, count+1) and status(cmd) == before,
              'IRQ counter or controller status changed after the link test.')
        print(f'Switch IRQ {irq} verified from a LAN link event. Mask restored. No optical test.')
        return before
    if action == 'channel':
        channel(cmd, before)
        return before
    if action == 'rx-tx':
        check(before[2:] == ('1f', '0', '0'), 'The local test requires an idle GPON lane.')
        line = 'cat /sys/class/net/pon0/onu_loopback'
        reply = cmd(line+RC)
        check(LOOP in reply.splitlines(),
              'RX/TX test unavailable or failed. The matching RX/TX RAM build must be running.')
        check(checked(reply).count(LOOP) == 1 and status(cmd) == before,
              'Inconsistent RX/TX result. Check the board.')
        print('Local Ethernet loopback passed. TX 3 frames / 3092 bytes, RX 3 frames / 3092 bytes.')
        print('The test stayed inside the driver. No optical packets were sent or received.')
        return before
    if action == 'test':
        check(before[0] == 'configured', 'Set an assigned serial before testing.')
        check(TEST in checked(cmd('uf-gpon identity test'+RC)), 'No protocol test confirmation.')
        check(status(cmd) == before, 'Driver status changed during the RAM test.')
        print(TEST.decode())
        return before
    check(action in ('set', 'restore'), 'Invalid action.')
    check(before[2:] == ('1f', '0', '0'), 'Driver is not idle. No edit sent.')
    lines = (set_fields(cmd, field, supplied) if action == 'set'
             else checked(cmd('uf-gpon identity restore'+RC)))
    check(SUCCESS in lines, 'Missing driver readback. Check the current status.')
    after = status(cmd)
    check(after[2:] == before[2:], 'Lane or reset status changed. Check the current session.')
    if action == 'restore':
        check(after[:2] == ('unset', 'random'), 'Restoration unconfirmed.')
    elif field == 'mac':
        check(after[0] == before[0], 'Unexpected change to serial status.')
    else:
        check(after[0] == 'configured', 'Serial status unconfirmed.')
        if field == 'serial':
            check(after[1] == before[1], 'Unexpected change to MAC status.')
    print(SUCCESS.decode())
    return after


def host_check():
    """Check the local kit and the selected device node without opening the UART."""
    with redirect_stdout(None):
        data = guarded.verify()
    print(f'[x] RAM image and device tree checked. CRC32 {zlib.crc32(data):08x}')
    tools = {name: shutil.which(name) for name in ('fuser', 'sb')}
    for name, found in tools.items():
        print('[x]' if found else '[ ]', name, 'available' if found else 'missing')
    try:
        port = serial.boot.serial_device()
    except (OSError, ValueError, RuntimeError):
        print('[ ] Check the adapter and the UF_SERIAL path in /dev/serial/by-id/.')
        return 2
    print('[x] Adapter selected at', port)
    if not os.access(port, os.R_OK | os.W_OK):
        print('[ ] No read and write permission. See the USB section of the guide.')
        return 2
    print('[x] Read and write permission')
    if not tools['fuser']:
        print('[ ] Could not check whether the port is in use.')
        return 2
    try:
        serial.boot.require_idle(port, tools['fuser'])
    except ValueError as error:
        print('[ ]', error)
        return 2
    print('[x] fuser found no use of the port')
    return 0 if tools['sb'] else 2


def main():
    p = argparse.ArgumentParser(description=__doc__, epilog=(
        'Keep fiber disconnected. Use the technician-assigned four vendor characters plus eight '
        'hex digits and six colon-separated unicast MAC pairs. Run save to persist edits.'))
    actions = p.add_subparsers(dest='action', required=True)
    actions.add_parser('diagnose', help='Check the kit and the USB adapter without opening the serial port')
    confirm = actions.add_parser('check', help='Compare the running kernel and three board readings with the kit')
    confirm.add_argument('--report', action='store_true',
                         help='Check that the board did not restart and save the samples in private/reports/')
    actions.add_parser('prepare', help='Open LuCI on the UF-WIFI over the LAN')
    actions.add_parser('save', help='Write the current profile to the second bank, restart and check it')
    mode = actions.add_parser('profile', help='Show or change the OLT mode for this RAM session')
    mode.add_argument('mode', nargs='?', choices=tuple(PROFILES))
    actions.add_parser('status', help='Check the driver without showing identifiers')
    actions.add_parser('optics', help='Check the two copies of the factory optical profile')
    actions.add_parser('vlan', help='Show the WAN VLAN and the passive detection of received traffic')
    actions.add_parser('channel', help='Read the GTC counter, alarms and upstream queue flags over USB')
    actions.add_parser('irq-test', help='Check the switch interrupt path using a LAN link event')
    actions.add_parser('bench', help='Test the LAN interrupt and local frames without changing the profile')
    edit = actions.add_parser('set', help='Prompt privately for one or both identifiers',
                              description=p.epilog)
    edit.add_argument('field', nargs='?', choices=['both', *FIELDS], default='both')
    actions.add_parser('restore', help='Remove the session data. Use profile auto and save to erase both copies.')
    actions.add_parser('test', help='Check assignment and ranging in memory, with no transmission')
    actions.add_parser('rx-tx', help='Run one local Ethernet and VLAN loopback test without optical traffic')
    args = p.parse_args()
    if args.action == 'diagnose':
        print('PC check. The serial port stays closed.')
        raise SystemExit(host_check())
    if args.action == 'check':
        with redirect_stdout(None):
            data, kernel = image.verified_image()
        digest = image.sha(image.kernel_notes(kernel))
        with serial.console() as cmd:
            confirm_board(cmd, digest, zlib.crc32(data), report=args.report)
        return
    if args.action == 'prepare':
        import webbrowser
        url = 'https://192.168.58.1/cgi-bin/luci/admin/network/gpon'
        print('UF-WIFI LuCI over the LAN —', url)
        webbrowser.open(url, new=2)
        return
    if args.action == 'save':
        import persistent
        print('Keep power and USB connected and the fiber disconnected. Writing and restarting…', flush=True)
        try:
            gen = persistent.save()
        except (Exception, SystemExit):
            sys.exit(persistent.MESSAGE)
        print('Profile saved and checked after the restart.' if gen else
              'Data removed. Auto mode confirmed after the restart.')
        return
    print('Checking the OpenWrt image and UF-WIFI over USB…', flush=True)
    with redirect_stdout(None):
        guarded.verify()
    with serial.console() as cmd:
        if args.action == 'vlan':
            print(vlan_report(cmd))
            return
        with redirect_stdout(None):
            guarded.runtime(cmd)
        if args.action == 'optics':
            print(optics_report(cmd))
            return
        print('Native pon0 verified. Keep fiber disconnected. Use save to persist edits.', flush=True)
        if args.action == 'profile':
            actual = set_profile(cmd, args.mode)
            check(actual in PROFILES, 'This RAM image is older than the Auto option.')
            print(f'OLT profile in RAM — {PROFILES[actual]}. The command does not turn on the optics.')
            return
        sn, mac, mode, done, reset = operate(cmd, args.action, getattr(args, 'field', 'both'))
        if args.action == 'status':
            import persistent
            if b'UF_STORAGE' in cmd('test -f /sys/class/net/pon0/onu_storage && echo UF_STORAGE').splitlines():
                gen = persistent.generation_at_boot(cmd)
                print(f'Profile loaded at boot — version {gen}.' if gen else 'No saved profile at boot.')
            if b'UF_VLANS' in cmd('test -f /sys/class/net/pon0/onu_vlans && echo UF_VLANS').splitlines():
                print(vlan_report(cmd))
    print(f'GPON serial {sn} | pon0 MAC {mac} | lane 0x{mode} | rst_done={done} soft_rst={reset}')
    print('Native OpenWrt driver. Optical registration is not available yet.')


if __name__ == '__main__':
    try:
        main()
    except ValueError as e:
        sys.exit(str(e))
    except (EOFError, KeyboardInterrupt, OSError, getpass.GetPassWarning, subprocess.SubprocessError):
        sys.exit('No confirmation. Check the private terminal, USB adapter and board status.')
