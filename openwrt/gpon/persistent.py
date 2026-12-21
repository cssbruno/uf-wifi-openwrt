"""Persistent ONU profile for the verified UF-WIFI dual-bank layout only.

Two 64 KiB blocks outside the firmware payloads, in the reserved tail of
r1. Keep identifiers in memory, never in arguments, boot variables or logs.
"""
from contextlib import redirect_stdout
import os
import re
import shutil
import struct
import subprocess
import zlib

import native_id
import guarded
import serial_test
import watch_boot
from monitor import boot
from verify import check

MAGIC = b'UFONUP1\x00'
UNIT = 0x10000
OFFSETS = (0x1fa0000, 0x1fb0000)
EMPTY = b'\xff' * UNIT
BASE = 0x94000000
STAGE = 0x82000000
READBACK = 0x82500000
MESSAGE = 'Não foi possível confirmar o perfil persistente. Confira a placa antes de repetir.'


def payload(sn, mac, mode):
    check(mode in native_id.PROFILES, MESSAGE)
    if sn:
        check(re.fullmatch(native_id.FIELDS['serial'][1], sn), MESSAGE)
        sn = sn[:4] + sn[4:].upper()
    if mac:
        check(re.fullmatch(native_id.FIELDS['mac'][1], mac) and mac != '00:00:00:00:00:00', MESSAGE)
        mac = mac.lower()
    if sn and mac:
        action = 'both ' + sn + ' ' + mac
    elif sn:
        action = 'serial ' + sn
    elif mac:
        action = 'mac ' + mac
    else:
        action = 'restore'
    return mode, action.encode('ascii')


def record(generation, profile):
    mode, action = profile
    check(0 < generation <= 0xffffffff and mode in native_id.PROFILES and len(action) <= 35, MESSAGE)
    prefix = struct.pack('>8sIBB46s', MAGIC, generation, int(mode == 'bench'), len(action), action)
    return (prefix + struct.pack('>I', zlib.crc32(prefix))).ljust(UNIT, b'\xff')


def parse(raw, slot):
    if raw == b'\xff' * 64:
        return 0, None
    check(len(raw) == 64, MESSAGE)
    magic, seq, bench, size, data, crc = struct.unpack('>8sIBB46sI', raw)
    check(magic == MAGIC and seq > 0 and (seq - 1) % 2 == slot and bench <= 1 and
          0 < size <= 35 and not any(data[size:]) and zlib.crc32(raw[:60]) == crc, MESSAGE)
    fields = data[:size].decode('ascii').split(' ')
    check(fields[0] in ('restore', 'serial', 'mac', 'both'), MESSAGE)
    mode = 'bench' if bench else 'auto'
    if fields[0] == 'restore' and len(fields) == 1:
        result = payload('', '', mode)
    elif fields[0] == 'serial' and len(fields) == 2:
        result = payload(fields[1], '', mode)
    elif fields[0] == 'mac' and len(fields) == 2:
        result = payload('', fields[1], mode)
    elif fields[0] == 'both' and len(fields) == 3:
        result = payload(fields[1], fields[2], mode)
    else:
        raise ValueError(MESSAGE)
    check(result[1] == data[:size], MESSAGE)
    return seq, result


def generation_at_boot(cmd):
    meta = native_id.checked(cmd('cat /sys/class/net/pon0/onu_storage' + native_id.RC))
    matches = [m for line in meta if (m := re.fullmatch(
        rb'profile_v1 state=(empty|loaded|fallback|invalid) generation=([0-9]{1,10})', line))]
    check(len(matches) == 1, 'Esta imagem não tem suporte a perfis persistentes.')
    state, gen = matches[0].groups()
    check(state in (b'empty', b'loaded') and (state == b'empty') == (int(gen) == 0) and
          int(gen) <= 0xffffffff,
          'Armazenamento inconsistente. O perfil anterior foi preservado.')
    return int(gen)


def read_current(cmd):
    before = native_id.status(cmd)
    check(before[2:] == ('1f', '0', '0'), 'A via GPON precisa estar inativa.')
    gen = generation_at_boot(cmd)
    lines = native_id.checked(cmd('cat /sys/class/net/pon0/onu_identity' + native_id.RC))
    pairs = [line.split() for line in lines if re.fullmatch(
        rb'(?:-|[a-zA-Z0-9]{4}[0-9A-F]{8}) (?:[0-9a-f]{2}:){5}[0-9a-f]{2}', line)]
    check(len(pairs) == 1, MESSAGE)
    sn, mac = (v.decode('ascii') for v in pairs[0])
    check((sn == '-') == (before[0] == 'unset'), MESSAGE)
    mode = native_id.profile(cmd)
    check(native_id.status(cmd) == before, MESSAGE)
    return gen, payload('' if sn == '-' else sn, '' if before[1] == 'random' else mac, mode)


def checked(c, query, timeout=12):
    reply = c.query(query, timeout)
    check(not re.search(rb'error|fail|unknown command|usage:|timeout|cannot|invalid|denied|protected|unsupported|abort|mismatch|not (?:found|initialized)', reply, re.I), MESSAGE)
    return reply


def read_crc(c, addr, n):
    row = checked(c, f'crc32 {addr:x} {n:x}', 35)
    hits = re.findall(rb'==> ([0-9a-f]{8})\r?\n', row.lower())
    check(len(hits) == 1, MESSAGE)
    return int(hits[0], 16)


def match_crc(c, addr, n, expected):
    check(read_crc(c, addr, n) == expected, MESSAGE)


def check_firmware_regions(c, active=1):
    # Accept only the complete factory pair or the verified single-image layout.
    # Never accept a partially cleared bank or independently mix fingerprints.
    check(active in (0, 1), MESSAGE)
    inactive_offset = 0x1030000 if active == 0 else 0x80000
    pair = (read_crc(c, BASE + inactive_offset, 0x400000),
            read_crc(c, BASE + 0x1430000, 0x600000))
    if active == 1 and pair == (0x8fb1687d, 0x53700705):
        return
    check(pair == (0x7d5b6975, 0xa3963336), MESSAGE)
    match_crc(c, BASE + 0x480000, 0x600000, 0xa3963336)


def match_layout(c, image):
    c.identify()
    choice = checked(c, 'printenv sw_active sw_commit sw_tryactive').replace(b'\r', b'').splitlines()[1:-1]
    candidates = [i for i in (0, 1) if choice == [
        f'sw_active={i}'.encode(), f'sw_commit={i}'.encode(), b'sw_tryactive=2']]
    check(len(candidates) == 1, 'Seleção de boot incompatível.')
    active = candidates[0]
    for keys, values in (
            ('img0_kernel img1_kernel', ('94080000', '95030000')),
            ('fl_kernel1 fl_kernel2 fl_kernel1_sz fl_kernel2_sz', ('80000','1030000','400000','400000')),
            ('fl_rootfs1 fl_rootfs2 fl_rootfs1_sz fl_rootfs2_sz', ('480000','1430000','bb0000','bb0000'))):
        reply = checked(c, 'printenv ' + keys).replace(b'\r', b'').splitlines()[1:-1]
        check(reply == [f'{k}={v}'.encode() for k, v in zip(keys.split(), values)], 'Banco incompatível.')
    checked(c, 'sf probe 0')
    # These are fixed firmware fingerprints. Neither the boot environment
    # nor the customer's configuration is part of either region.
    match_crc(c, BASE, 0x40000, 0x9a932ef4)
    check_firmware_regions(c, active)
    match_crc(c, BASE + (0x80000, 0x1030000)[active], len(image), zlib.crc32(image))
    for guard in (0x1f90000, 0x1fc0000):
        match_crc(c, BASE + guard, UNIT, zlib.crc32(EMPTY))
    return active


def read_slot(c, slot):
    offset = OFFSETS[slot]
    checked(c, f'sf read {READBACK:x} {offset:x} {UNIT:x}')
    # Only the two designated record headers are examined. Require an
    # exact address on every row and check both copies of the whole block.
    # The ASCII column can itself contain words such as "fail".
    lines = c.query(f'md.b {READBACK:x} 40').replace(b'\r', b'').splitlines()[1:-1]
    check(len(lines) == 4, MESSAGE)
    raw = bytearray()
    for index, line in enumerate(lines):
        fields = line.split()
        check(len(fields) >= 17 and fields[0].lower() == f'{READBACK+16*index:x}:'.encode() and
              all(re.fullmatch(rb'[a-fA-F0-9]{2}', b) for b in fields[1:17]), MESSAGE)
        raw.extend(int(v, 16) for v in fields[1:17])
    crc = zlib.crc32(bytes(raw).ljust(UNIT, b'\xff'))
    match_crc(c, READBACK, UNIT, crc)
    match_crc(c, BASE + offset, UNIT, crc)
    return parse(bytes(raw), slot)


def transfer(c, data):
    # The YMODEM sender sees an anonymous descriptor, never an identity.
    check(len(data) == UNIT and c.log.name == os.devnull, MESSAGE)
    fd = os.memfd_create('uf-profile')
    try:
        check(os.write(fd, data) == UNIT, MESSAGE)
        os.lseek(fd, 0, os.SEEK_SET)
        check(b'loady - load binary file over serial line (ymodem mode)' in
              c.query('help loady').splitlines(), MESSAGE)
        check(os.write(c.fd, b'loady 82000000\r') == 15, MESSAGE)
        reply = c.receive(1.3)
        check(b'Ready for binary (ymodem) download to 0x82000000 at 115200 bps' in reply
              and boot.PROMPT not in reply, MESSAGE)
        subprocess.run(['sb', '-b', '-k', f'/proc/self/fd/{fd}'], pass_fds=(fd,),
                       stdin=c.fd, stdout=c.fd, stderr=subprocess.DEVNULL, check=True, timeout=90)
        check(c.receive(8, boot.PROMPT).endswith(boot.PROMPT), MESSAGE)
    finally:
        os.close(fd)
    match_crc(c, STAGE, UNIT, zlib.crc32(data))


def install(c, generation, profile):
    slots = [read_slot(c, i) for i in range(2)]
    last, previous = max(slots, key=lambda item: item[0])
    check(last == generation, 'O perfil mudou durante a operação.')
    check(OFFSETS == (0x1fa0000, 0x1fb0000) and UNIT == 0x10000, MESSAGE)
    if profile == payload('', '', 'auto'):
        if last:
            # Clear the older copy first so a power cut cannot revive it.
            transfer(c, EMPTY)
            for i in (last % 2, 1 - last % 2):
                if slots[i][0]:
                    checked(c, f'sf update {STAGE:x} {OFFSETS[i]:x} {UNIT:x}', 60)
                    check(read_slot(c, i) == (0, None), MESSAGE)
        return 0
    if previous == profile:
        return generation
    slot = last % 2
    check(slots[slot][0] < last or last == 0, MESSAGE)
    data = record(last + 1, profile)
    transfer(c, data)
    offset = OFFSETS[slot]
    # There is no free-form offset, erase or environment write operation.
    checked(c, f'sf update {STAGE:x} {offset:x} {UNIT:x}', 60)
    check(read_slot(c, slot) == (last + 1, profile), MESSAGE)
    check(b'Total of 65536 byte' in checked(c, 'cmp.b 82000000 82500000 10000'), MESSAGE)
    check(read_slot(c, 1-slot) == slots[1-slot], MESSAGE)
    return last + 1


def restart(c, active=1):
    check(active in (0, 1), MESSAGE)
    check(os.write(c.fd, b'reset\r') == 6, MESSAGE)
    output = bytearray()
    for _ in range(90):
        output.extend(c.receive(1))
        if b'Please press Enter' in output or (b'U-Boot 2011.12.NA' in output and output.endswith(boot.PROMPT)):
            break
    # The console prompt appears while procd is still bringing up the LAN.
    # Wait for the late kernel messages to finish before issuing commands.
    output.extend(c.receive(10))
    for _ in range(4):
        tail = c.receive(1)
        if not tail:
            break
        output.extend(tail)
    else:
        raise ValueError(MESSAGE)
    check(all(m in output for m in (b'U-Boot 2011.12.NA', b'Hit any key to stop autoboot',
          b'Booting kernel from Legacy Image at '+(b'94080000', b'95030000')[active], b'Linux version 6.18.68',
          b'UF-WIFI GPON monitor ready', b'Please press Enter')), MESSAGE)
    check(not any(m in output for m in (b'Kernel panic', b'WARNING: CPU:', b'BUG: ', b'Oops:')), MESSAGE)


def save():
    check(shutil.which('sb') and hasattr(os, 'memfd_create'), 'Instale lrzsz no PC Linux.')
    with redirect_stdout(None):
        image = guarded.verify()
        with serial_test.console(transport=True) as (cmd, c):
            guarded.runtime(cmd)
            gen, profile = read_current(cmd)
            idle = cmd('test ! -e /root/.uf-id && test ! -e /sys/class/net/phy0-ap0 && test ! -e /sys/class/net/phy0-sta0 && test ! -e /sys/class/net/pon0/master && echo UF_IDLE')
            check(b'UF_IDLE' in idle.splitlines(), 'A placa está em uso. Perfil não gravado.')
            check(os.write(c.fd, b'reboot\r') == 7, MESSAGE)
            check(watch_boot.listen(c, 75, True) == 0, MESSAGE)
            check(os.write(c.fd, b'\r') == 1 and c.receive(3, boot.PROMPT).endswith(boot.PROMPT), MESSAGE)
            active = match_layout(c, image)
            new = install(c, gen, profile)
            restart(c, active)
            cmd('', 8)
            guarded.runtime(cmd)
            check(read_current(cmd) == (new, profile), MESSAGE)
    return new
