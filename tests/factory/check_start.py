"""Compare rtl8290_start.h with the factory laser module, access by access.

The module is read as data and interpreted on the PC against a chip in
memory. The same made-up calibration then goes through test_start.c. Every
write that changes a register must agree in order and value, and every wait
must be at least as long. No real calibration is read.

Example, from the project folder:

    python3 -B openwrt/gpon/check_start.py --archive-root ..
"""
import argparse
import hashlib
from pathlib import Path
import random
import struct
import subprocess
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, TESTS

from mips_interp import BASE, Interp, MASK, signed
from test_shared import calibration_types

HERE = GPON
MODULES = {
    '4.11.1': ('europa-public-8290.ko',
               '550740cc7f46e6f6bb062dca7416f04daf8dec11e8d1a36432622be5d9606986'),
    '4.0.4': ('europa-stock.ko',
              'f425cbb94ed6d58563a97429ce9047251c3d2df29b98fa08a33cd340b79ba646'),
}
SETTINGS, STATUS = 0x54, 0x55
# Measurements only: channel selection, dark current, supply threshold.
MEASURED = {(SETTINGS, 0x12), (SETTINGS, 0x6f)}
READY = {0x83: 0xc0, 0x01: 0x80, 0x82: 0x04, 0x1e: 0x80, 0x1d: 0x35, 0x90: 0x82, 0x91: 0x90,
         0x05: 0xc0, 0x06: 1, 0x08: 0xe0, 0x09: 1, 0x0b: 0x90, 0x0c: 3, 0x0d: 4, 0x0e: 0x98,
         0x0f: 1, 0x14: 0x80}


class Module:
    """A relocatable big-endian MIPS object, laid out in memory."""

    def __init__(self, data):
        def u(fmt, at):
            return struct.unpack_from('>'+fmt, data, at)

        at, = u('I', 32)
        entry, count, _ = u('HHH', 46)
        sections = [u('10I', at+i*entry) for i in range(count)]
        self.symbol, self.external, where, image, symbols = {}, {}, {}, bytearray(), []
        for i, s in enumerate(sections):
            if s[2] & 2 and s[1] in (1, 8):
                image += bytes(-len(image) % 16)
                where[i] = BASE+len(image)
                image += data[s[4]:s[4]+s[5]] if s[1] == 1 else bytes(s[5])
        for s in sections:
            for k in range(s[5]//16 if s[1] == 2 else 0):
                name, value, _, _, _, index = u('IIIBBH', s[4]+16*k)
                start = sections[s[6]][4]+name
                name = data[start:data.index(b'\0', start)].decode()
                if not index and name:
                    value = self.external.setdefault(name, 0xc0000000+16*len(self.external))
                elif index in where:
                    value += where[index]
                symbols.append(value)
                if name:
                    self.symbol[name] = value

        def word(address, value=None):
            if value is None:
                return struct.unpack_from('>I', image, address-BASE)[0]
            return struct.pack_into('>I', image, address-BASE, value & MASK)

        for s in sections:
            if s[1] != 9 or s[7] not in where:
                continue
            high = []
            for k in range(s[5]//8):
                offset, info = u('II', s[4]+8*k)
                spot, value, kind = where[s[7]]+offset, symbols[info >> 8], info & 255
                old = word(spot)
                if kind == 2:
                    word(spot, old+value)
                elif kind == 4:
                    word(spot, old & 0xfc000000 | (((old & 0x3ffffff) << 2)+value) >> 2 & 0x3ffffff)
                elif kind == 5:
                    high.append((spot, value))
                elif kind == 6:
                    low = signed(old, 16)
                    for top, target in high:
                        full = ((word(top) & 0xffff) << 16)+low+target
                        word(top, word(top) & 0xffff0000 | (full+0x8000) >> 16 & 0xffff)
                    high = []
                    word(spot, old & 0xffff0000 | (low+value) & 0xffff)
                elif kind:
                    raise ValueError(f'Relocation {kind} not known')
        self.image = bytes(image)


def factory(data, profile, status):
    """Accesses of the start-up and of both loop modes."""
    module, log, chip = Module(data), [], {(STATUS, k): v for k, v in status.items()}
    cpu, count = Interp(module.image), {0x1d: 0, 0x02: 0}

    def write(r):
        chip[r[5], r[6]] = r[7] & 255
        log.append(('W', r[5], r[6], r[7] & 255))
        return 0

    def read(r):
        value = chip.get((r[5], r[6]), 0)
        # The same noise as in test_start.c. Two samples of 14 are far off.
        if (r[5], r[6]) == (STATUS, 0x1d):
            value = 37*count[0x1d] % 251
        elif (r[5], r[6]) == (STATUS, 0x02):
            value += 0 if count[0x02] % 7 else 20
        if r[5] == STATUS and r[6] in count:
            count[r[6]] += 1
        cpu.store(r[7], value, 4)
        return 0

    def wait(r):
        log.append(('D', r[4]))
        return 0

    def copy(r):
        for i in range(r[6]):
            cpu.memory[r[4]+i] = cpu.byte(r[5]+i)
        return r[4]

    def fill(r):
        for i in range(r[6]):
            cpu.memory[r[4]+i] = r[5] & 255
        return r[4]

    def divide(r):
        quotient, rest = divmod(cpu.load(r[4], 8), r[5])
        cpu.store(r[4], quotient, 8)
        return rest

    known = {'rtk_i2c_write': write, 'rtk_i2c_read': read, '__udelay': wait, 'memcpy': copy,
             'memset': fill, '__div64_32': divide}
    for name, at in module.external.items():
        cpu.hooks[at] = known.get(name, lambda r: 0)
    for i, value in enumerate(profile):
        cpu.memory[module.symbol['flash_data']+i] = value
    cpu.memory[module.symbol['flash_update']] = 1
    for name, value in {'I2C_PORT': 0, 'TXDIS_PIN': 2, 'TXPWR_PIN': 4, 'PON_MODE': 1}.items():
        if name in module.symbol:
            cpu.memory[module.symbol[name]] = value
    for mark, name in (('load', 'apollo_init'), ('load', 'europa_init'),
                       ('steering', 'rtl8290_steering_mode_set'),
                       ('integration', 'rtl8290_integration_mode_set')):
        if name in module.symbol:
            log.append(('F', mark))
            cpu.call(module.symbol[name], limit=20000000)
    # The last start-up step switches the light signal on. The program of
    # the 8051 follows and stays out.
    first = next(i for i, e in enumerate(log) if e[:3] == ('W', STATUS, 0x9b))
    last = next(i for i, e in enumerate(log) if e == ('F', 'steering'))
    return log[:first]+log[last:]


def driver(binary, profile, status):
    data = bytes(profile)+b''.join(bytes(p) for p in status.items())
    lines = subprocess.run([binary, 'trace'], input=data, check=True, stdout=subprocess.PIPE,
                           timeout=20).stdout.decode().split('\n')
    log = []
    for line in filter(None, lines):
        kind, *rest = line.split()
        if kind == 'W':
            log.append(('W', *(int(v, 16) for v in rest)))
        elif kind == 'D':
            log.append(('D', int(rest[0])))
        elif kind == 'F':
            log.append(('F', rest[0]))
        elif rest[0] != '0':
            raise ValueError(f'The driver stopped: {line}')
    return [e for e in log if e != ('F', 'start')]


def essence(log):
    """Writes that change something, with the wait before each."""
    seen, out, waited, measuring, dark = {}, [], 0, False, False
    for event in log:
        if event[0] == 'D':
            # The converter settles for 128 us per sample.
            waited += 0 if measuring or event[1] == 128 else event[1]
        elif event[0] == 'F':
            if event[1] != 'load':
                out.append((event, waited))
                waited = 0
        else:
            _, dev, reg, value = event
            page = (dev == 0x50 and reg >= 0x80) or (dev == 0x51 and reg >= 0x60)
            measuring = (dev, reg) in MEASURED
            # Setting 0x30 bit 7 connects the converter to the photodiode,
            # and the next write takes it off again.
            if (dev, reg) == (SETTINGS, 0x30) and (value == 0x80 or dark):
                measuring, dark = True, not dark
            if measuring or page:
                continue
            if seen.get((dev, reg)) != value:
                out.append((event, waited))
                waited = 0
            seen[dev, reg] = value
    return out


def compare(theirs, ours):
    if [e for e, _ in theirs] != [e for e, _ in ours]:
        at = next((i for i, (a, b) in enumerate(zip(theirs, ours)) if a[0] != b[0]),
                  min(len(theirs), len(ours)))
        raise ValueError(f'Different at write {at}: {theirs[at-1:at+3]} and {ours[at-1:at+3]}')
    for (event, a), (_, b) in zip(theirs, ours):
        if b < a:
            raise ValueError(f'Shorter wait before {event}: {b} us, factory {a} us')


def cases():
    """Random profiles, with the start values that the driver would mask."""
    for seed in range(8):
        rnd = random.Random(seed)
        profile = bytearray(rnd.randrange(1, 255) for _ in range(1600))
        profile[512] = 125
        profile[513+0x53] |= 4
        profile[513+0x54] = profile[513+0x54] & 0xb0 | 1
        profile[513+0x5e] &= ~4
        # The factory loads these three twice, the second time from here.
        for reg, at in ((0x3a, 1346), (0x3b, 1347), (0x3d, 1348)):
            profile[513+reg] = profile[at]
        profile[1385] = seed
        if seed % 3 == 0:
            profile[1386] = profile[1387] = 0
        kelvin = (298, 233, 383, 301, 260, 340, 273, 320)[seed]
        status = {**READY, 0x02: kelvin >> 1, 0x03: (kelvin & 1) << 7, 0x1f: seed & 3,
                  0x21: 5 if seed & 4 else 0x30, 0x20: 3 if seed & 2 else 0x30}
        yield profile, status


def main():
    parser = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    parser.add_argument('--archive-root', type=Path, required=True,
                        help='Local workspace with the archived factory modules in work/gpon')
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        calibration_types(folder)
        binary = folder/'start'
        subprocess.run(['cc', *INCLUDES, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-I', folder,
                        *INCLUDES, TESTS/'driver/test_start.c', '-o', binary], check=True, timeout=60)
        for version, (name, digest) in MODULES.items():
            data = (args.archive_root/'work/gpon'/name).read_bytes()
            if hashlib.sha256(data).hexdigest() != digest:
                raise ValueError(f'{name} is not the module of firmware {version}')
            writes = 0
            for profile, status in cases():
                theirs = essence(factory(data, profile, status))
                ours = essence(driver(binary, profile, status))
                compare(theirs, ours)
                writes += len(ours)
            print(f'Firmware {version}: {writes} register changes of 8 start-ups agree, '
                  f'with waits of the same length or longer.')


if __name__ == '__main__':
    main()
