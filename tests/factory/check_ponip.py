#!/usr/bin/env python3
"""Compare rtl9607c_ponip.c with the archived factory kernel v4.11.1.

Three factory routines run on the PC (mips_interp.py): the start of the
transmit scheduler, the start of the packet buffer and the change to GPON
mode. Every bit they write in these blocks must read the same after ours.
Ours is the real driver file, on the register model of test_ponip.c.

Not covered: the settings of port 5, because the routines behind them need
state that only a running kernel has. They follow the listings.
"""
import argparse
import ctypes
import hashlib
from pathlib import Path
import subprocess
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, TESTS

from check_map import DESC, PUBLIC, require
from check_mac import Factory
from test_shared import ponip_code

# All addresses below belong to this one image.
IMAGE = '95c3fd92843f2b4963fc37636387d2e5d7029ea92afbe10db2867cc2ffd1af09'
SCHEDULER, BUFFERS, MODE = 0x8023d9e4, 0x802582f0, 0x8023f648
CHIP_STATE, MODULE_READY, VERSION = 0x84a6bed0, 0x84a6c014, 0x80250340
BUFFER_PTRS = {0x81bc2058: 0x04200000, 0x81bc205c: 0x04400000}
CAPABILITIES, PON_PORT = 0x81b5737c, 5
# The only intended difference: the factory opens the stream of OMCI here,
# ours keeps it closed until the owner of the channel opens it.
OPEN_REG, OPEN_BIT = 0xf02188+4*3, 1 << 31


def bits_written(image, garbage):
    """The registers of one factory start, with arrays spread over their words."""
    f = Factory(image)
    chip, port = 0x90006000, 0x90007000
    for at, value in {CHIP_STATE: chip, chip+24: CAPABILITIES, chip+20: port, port+344: PON_PORT,
                      **BUFFER_PTRS}.items():
        f.store(at, value, 4)
    f.hooks[VERSION] = f.chip
    f.fill, written, regs = garbage, {}, {}
    layout = {}
    for number in range(0x4c, 0x4c+2500):
        reg, count, bits = DESC.unpack_from(image, f.table+(number-0x4c)*DESC.size)[:3]
        if reg >> 20 == 0xf and count < 64:
            layout[reg] = bits >> 16

    def put(reg, low, width, value):
        mask = (1 << width)-1 << low
        written[reg] = written.get(reg, 0) | mask
        regs[reg] = regs.get(reg, 0) & ~mask | value << low & mask

    for entry, ready, args in ((SCHEDULER, 0, ()), (BUFFERS, 1, (0, 128, 128)), (MODE, 1, (0,))):
        f.store(MODULE_READY, ready, 4)
        f.regs, f.log = {0x40030: 0x30, 0x40e54: 0x2000}, []
        f.call(entry, *args)
        require(f.log, f'Factory routine {entry:#x} did nothing')
        for kind, reg, *rest in f.log:
            if kind == 'field' and (reg >> 20 == 0xf or entry == SCHEDULER and reg in (0x405c4, 0x11144)):
                put(reg, *rest)
            elif kind == 'array' and reg in layout:
                index, value = rest[1:]
                (low, width), value = value if isinstance(value, tuple) else ((0, 32), value)
                per_word = 32//layout[reg]
                put(reg+index//per_word*4, index % per_word*layout[reg]+low, width, value)
    return written, regs


def ours(garbage):
    here = TESTS/'driver'
    with tempfile.TemporaryDirectory() as tmp:
        ponip_code(Path(tmp))
        library = Path(tmp)/'ponip.so'
        subprocess.run(['cc', *INCLUDES, '-shared', '-fPIC', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-DUF_TRACE',
                        '-Wno-unused-function', f'-I{tmp}', *INCLUDES, here/'test_ponip.c', '-o', library], check=True)
        out = (ctypes.c_uint*4096)()
        count = ctypes.CDLL(str(library)).trace(garbage, out)
    require(count, 'Our start failed')
    return dict(zip(out[:count:2], out[1:count:2]))


def check(image):
    require(hashlib.sha256(image).hexdigest() == IMAGE, 'Unknown kernel image')
    bits = 0
    for garbage in (0, 0x5a5a5a5a, 0xa5a5a5a5):
        written, factory = bits_written(image, garbage)
        mine = ours(garbage)
        require(factory[OPEN_REG] & OPEN_BIT and not mine[OPEN_REG] & OPEN_BIT, 'Stream of OMCI')
        written[OPEN_REG] &= ~OPEN_BIT
        differ = {hex(reg): (hex(mask), hex(factory[reg] & mask), hex(mine.get(reg, garbage) & mask))
                  for reg, mask in sorted(written.items()) if (factory[reg] ^ mine.get(reg, garbage)) & mask}
        require(not differ, f'Packet buffer differs (bits, factory, ours): {differ}')
        bits = sum(mask.bit_count() for mask in written.values())
    return f'{len(written)} words, {bits} bits written by the factory agree'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive-root', type=Path, help='Local workspace with the work/ archives')
    root = parser.parse_args().archive_root
    public = root/'work/uf-wifi-build/public-kernel.bin' if root else PUBLIC
    print('Public v4.11.1:', check(public.read_bytes()))
