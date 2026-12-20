#!/usr/bin/env python3
"""Compare UF-WIFI boot paths on the PC. No target access, loading or emulation."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile

from check_map import BACKUP, DESC, FIELD, PUBLIC, descriptor_base, require, stock_kernel

BASE = 0x80000000
SLOTS = (0x80000, 0x1030000)
GPON = ('gpon_init', 'gpon_resetState_set', 'gpon_resetDoneState_get')
GPIO = ('gpio_mode_set', 'gpio_state_set', 'gpio_databit_set')
MODE = 'ponmac_mode_set'
# SDK field identifier for WSDS_DIG_00 bit 4, distinct from its paired value at bit 5.
FRC_125M_EN = 0x3e1


def word(b, pos):
    require(0 <= pos <= len(b)-4 and not pos % 4, 'Invalid kernel offset')
    return struct.unpack_from('>I', b, pos)[0]


def unique(items, label):
    matches = list(items)
    require(len(matches) == 1, 'Missing or ambiguous '+label)
    return matches[0]


def references(b, value):
    pattern = re.escape(struct.pack('>I', value))
    return (m.start() for m in re.finditer(pattern, b) if not m.start() % 4)


def symbol(b, name):
    # UF-WIFI Linux 3.18 stores big-endian (value, name) export pairs.
    string = b'\0'+name.encode('ascii')+b'\0'
    offsets = (m.start()+1 for m in re.finditer(re.escape(string), b))
    return unique((addr for off in offsets for ref in references(b, BASE+off)
                   if ref >= 4 and 0 < (addr := word(b, ref-4)-BASE) < min(off, 0x1000000)
                   and not addr % 4), name)


def call(target):
    require(0 < target < 1 << 26 and not target % 4, 'Bad target')
    return 0x0c000000 | (target >> 2)


def callee(b, pos):
    instr = word(b, pos)
    require(instr >> 26 == 3, 'Expected direct MIPS call')
    return (instr & 0x03ffffff) << 2


def branch(b, pos, opcode):
    w = word(b, pos)
    require(w >> 16 == opcode, 'Unexpected branch')
    return pos+4+4*struct.unpack_from('>h', b, pos+2)[0]


def expect(b, pos, *words):
    for i, value in enumerate(words):
        require(word(b, pos+4*i) == value, 'Different UF-WIFI instruction sequence')


def confirm_fields(b):
    table = descriptor_base(b)
    # This SDK uses register identifier 0x4c for descriptor zero.
    for index, offset, fields in (
        (0x04c, 0x108, [(0x109,10,1), (0x10f,0,3)]),
        (0x12d, 0x40030, [(0x3da,11,1), (0x3db,10,1), (0x3dd,8,1),
                          (0x3de,7,1), (0x3df,6,1), (0x3e0,5,1), (FRC_125M_EN,4,1),
                          (0x3e2,3,1), (0x3e3,2,1), (0x3e4,1,1), (0x3e5,0,1)]),
        (0x12f, 0x40038, [(0x3e8,10,1)]),
        (0x130, 0x4003c, [(0x3f0,4,3)]),
        (0x145, 0x40090, [(0x40d,12,1), (0x40e,11,1), (0x411,8,1), (0x412,6,2),
                          (0x413,5,1), (0x414,3,2), (0x415,2,1)]),
        (0x14a, 0x400a4, [(0x41b,16,1), (0x41c,15,1), (0x41d,14,1), (0x41e,13,1),
                          (0x41f,12,1), (0x422,5,1)]),
        (0x6da, 0x23288, [(0x3a1,0,24)]),
        (0x1c5, 0x40e54, [(0x614,13,1)]),
        (0x4e3, 0x70000c, [(0x930,8,1), (0x931,0,1)]),
        (0x649, 0x40508, [(0xbf4,13,1), (0xbf5,12,1)])):
        reg, n, step, first, last, ptr = DESC.unpack_from(b, table+(index-0x4c)*DESC.size)
        pos = ptr-BASE
        require(reg == offset and not (step or first or last) and 0 < n <= 32 and
                0 <= pos <= len(b)-n*FIELD.size, 'Unknown field layout')
        raw = b[pos:pos+n*FIELD.size]
        tags = list(FIELD.iter_unpack(raw))
        require(all(tags.count(f) == 1 for f in fields), 'Unexpected field identifier')
    # SDS_CFG is a three-word array. Match the exact field used by the DAL.
    reg, n, step, first, last, ptr = DESC.unpack_from(b, table+(0xf5-0x4c)*DESC.size)
    require((reg,n,step,first,last) == (0x270,4,0x200000,0,2<<16)
            and 0 <= ptr-BASE <= len(b)-n*FIELD.size, 'Unexpected SDS_CFG layout')
    fields = list(FIELD.iter_unpack(b[ptr-BASE:ptr-BASE+n*FIELD.size]))
    require(fields.count((0x33f,0,5)) == 1, 'Unexpected SDS_CFG mode field')
    # IO_GPIO_EN precedes the anchor. It is a packed one-bit array, unlike SDS_CFG.
    gpio = table+(0x13-0x4c)*DESC.size
    require(gpio >= 0, 'Missing IO_GPIO_EN descriptor')
    reg,n,step,first,last,ptr = DESC.unpack_from(b,gpio)
    require((reg,n,step,first,last) == (0x38,1,1<<16,95<<16,0)
            and 0 <= ptr-BASE <= len(b)-FIELD.size and
            FIELD.unpack_from(b,ptr-BASE) == (0x67,0,1), 'Unexpected IO_GPIO_EN layout')


def check_control_mapping(b, dal, array_write):
    """Compare Linux bank 0 addressing with the factory GPIO helpers."""
    mode, state, data = (dal[name] for name in GPIO)
    expect(b, state+0x30, 0x00803021)  # pin in array index 2
    expect(b, state+0x4c, 0x24040013, 0x2405ffff, call(array_write), 0x24070067)
    readers = []
    for entry, offset in ((mode,0x3308),(data,0x330c)):
        # GPIO bank number, branch for bank zero and address in the delay slot.
        expect(b, entry+0x68, 0x00041142, 0x10580016, 0x24180002, 0x14580017, 0x3c12b800)
        require(branch(b,entry+0x74,0x1458) == entry+0xd4, 'Wrong GPIO bank')
        expect(b, entry+0xd4, 0x08000000 | ((entry+0x80)>>2), 0x26520000 | offset)
        expect(b, entry+0x80, 0x02402021)
        readers.append(callee(b,entry+0x84))
        expect(b, entry+0x90, 0x3210001f, 0x8fb80010, 0x24020001, 0x02021004)
    require(readers[0] == readers[1], 'Inconsistent GPIO bank readers')
    expect(b, readers[0]+0x10, 0x8c860000)
    expect(b, readers[0]+0x28, 0xaca60000)


def check_lane_controls(b, entry, start, write):
    """Match digital page accesses on either side of the GPON selector change."""
    # TXDIS delay and burst control are referenced while the selector is off.
    # The interface and burst output references follow the GPON selection.
    for pos, reg, field in (
            (entry+0x150,0x12f,0x3e8), (entry+0x170,0x130,0x3f0),
            (start+0x80,0x14a,0x41b), (start+0x9c,0x14a,0x41b),
            (start+0xb8,0x14a,0x41c), (start+0xd4,0x14a,0x41c),
            (start+0xf0,0x145,0x40d)):
        expect(b, pos, 0x24040000+reg, 0x24050000+field, 0x27a6002c, call(write))


def check_mode_select(b, entry, start, array_write):
    """Both paths select off before GPON, using the same lane and field."""
    expect(b, entry+0x7c, 0x2411001f)  # s1 = 31, preserved across calls
    expect(b, entry+0x128, 0x27b8002c, 0xafb80010, 0x240400f5, 0x2821,
           0x2406ffff, 0x2407033f, call(array_write), 0xafb1002c)
    off_error = branch(b, entry+0x148, 0x1440)
    expect(b, start-72, 0x27b8002c, 0xafb80010, 0x240400f5, 0x24180008,
           0x2821, 0x2406ffff, 0x2407033f, call(array_write), 0xafb8002c)
    error = branch(b, start-36, 0x1440)
    require(entry <= error < entry+0x7c and entry+0x148 < start-72 and
            off_error == error == branch(b, start+20, 0x1440),
            'Unexpected mode selection failure path')


def check_lane_poll(b, wait, us, rd, wr):
    """Check the read-error, early positive, final positive and exhausted paths."""
    expect(b, wait-8, 0x8021, 0x241103e8, call(us), 0x240400c8, 0x240401c5,
           0x24050614, call(rd), 0x27a6002c)
    error = branch(b, wait+24, 0x1440)
    expect(b, wait+28, 0x8fb8002c)
    positive = branch(b, wait+32, 0x1700)
    # The increment is in the branch delay slot, including on the taken path.
    expect(b, wait+36, 0x26100001)
    require(branch(b, wait+40, 0x1611) == wait, 'Unexpected SerDes polling loop')
    expect(b, positive, 0x241803e8)
    last = branch(b, positive+4, 0x1218)
    require(last == positive+40, 'Unexpected last-poll path')
    # The delay slot stores zero into the field helper's argument slot.
    expect(b, positive+12, 0x2404012d, 0x24050000 | FRC_125M_EN, 0x27a6002c, call(wr), 0xafa0002c)
    require(branch(b, positive+32, 0x1440) == error, 'Unexpected error path')
    # On timeout the first half of the final argument is in the non-taken
    # loop branch's delay slot. The jump's delay slot supplies the low half.
    # The late-positive and early-success paths construct the same argument.
    common = last+4
    expect(b, wait+44, 0x3c1800fd, 0x08000000 | (common >> 2), 0x3718a000)
    expect(b, positive+8, 0x3c1800fd)
    expect(b, positive+36, 0x3c1800fd, 0x3718a000)
    # The PON_INBW_LBOUND helper's result survives to the return. An
    # exhausted poll does not give this function a distinct timeout error.
    expect(b, common, 0x240406da, 0x240503a1, 0x27a6002c, call(wr), 0xafb8002c,
           0x08000000 | ((error+4) >> 2), 0x8fbf0044)
    expect(b, error, 0x8fbf0044, 0x8fb30040, 0x8fb2003c, 0x8fb10038,
           0x8fb00034, 0x03e00008, 0x27bd0048)


def scan(b):
    confirm_fields(b)
    api = {name: symbol(b, 'rtk_'+name) for name in GPON + GPIO + (MODE,)}
    rd, wr, ms, us = (symbol(b, name) for name in
                      ('reg_field_read', 'reg_field_write', 'osal_time_mdelay', 'osal_time_udelay'))
    # Mode selection must succeed before the GPON init call site.
    site = unique(references(b, call(api['gpon_init'])), 'GPON caller')
    expect(b, site-44, call(api[MODE]), 0x2021)
    require(branch(b, site-36, 0x1440) == site+16, 'Mode failure path')
    require(branch(b, site-24, 0x1300) == site, 'GPON entry path')

    # Recover operation slots from their public API wrappers, then disambiguate
    # the actual dispatch vector from a flat, address-sorted list of symbols.
    slots = {}
    for name, offset in api.items():
        expect(b, offset+8, 0x8f180004)
        load = word(b, offset+12)
        require(load >> 16 in (0x8f18, 0x8f19), 'Unexpected DAL dispatch')
        slots[name] = load & 0xffff
    tag = unique(references(b, 0x24050931), 'soft reset field')
    setter = tag-0x3c
    # The setter saves the original argument and passes that same slot
    # to reg_field_write. Confirm the range check and lack of inversion.
    expect(b, setter+20, 0xafa40018)
    require(branch(b, setter+24, 0x1078) == setter+44, 'Unexpected initialization guard')
    expect(b, setter+44, 0x2c840002, 0x1080fffb, 0x24020001)
    expect(b, tag-4, 0x240404e3, 0x24050931, call(wr), 0x27a60018)
    vectors = (p-slots[GPON[1]] for p in references(b, BASE+setter))
    vector = unique((v for v in vectors if v > 0 and
                     word(b, v+slots[GPON[0]]) > BASE and
                     word(b, word(b, v+slots[GPON[0]])-BASE+32) == call(setter)), 'DAL vector')
    dal = {name: word(b, vector+slot)-BASE for name, slot in slots.items()}
    init, reset, done = (dal[name] for name in GPON)
    expect(b, done+0x30, 0x240404e3, call(rd), 0x24050930)
    expect(b, init+28, 0x24040001, call(reset))
    expect(b, init+48, call(reset), 0x2021)
    require(branch(b, init+40, 0x1440) == branch(b, init+56, 0x1440) > init+108,
            'Reset failure path')
    expect(b, init+60, 0x3410ffff)
    expect(b, init+96, call(done), 0x27a4001c, 0x1040fff8, 0x2610ffff)
    expect(b, init+76, 0x8fb8001c, 0x13110011, 0, 0x1200000d)

    array_write = symbol(b, 'reg_array_field_write')
    check_control_mapping(b, dal, array_write)
    mode = dal[MODE]
    path = branch(b, mode+0x90, 0x1240)
    alternate = branch(b, path+8, 0x1458)
    common = path+0x20
    require(branch(b, alternate+8, 0x1040) == common, 'Different GPIO branch')
    require(branch(b, path+24, 0x1440) < path, 'Unexpected mode error path')
    for i, name in enumerate(GPIO):
        expect(b, common+i*20, 0x24040004, call(dal[name]), (0x24050001,0x24050001,0x2821)[i])
        require(branch(b,common+i*20+12,0x1440) == branch(b,path+24,0x1440),
                'Unexpected GPIO error path')
    # Both revisions contain a switch reset field and SerDes timing calls.
    for target, delta in ((path+16, 0x460), (alternate, 0x474)):
        entry = callee(b, target)
        start = entry + delta
        check_mode_select(b, entry, start, array_write)
        check_lane_controls(b, entry, start, wr)
        for off, field in ((0,0x10f), (0x5c,0x109), (0x24,0xbf4), (0x40,0xbf5)):
            reg = 0x4c if field < 0x200 else 0x649
            expect(b, start+off, 0x24040000+reg, 0x24050000+field, 0x27a6002c, call(wr))
        for off in (0x1c, 0x78):
            expect(b, start+off, call(ms), 0x2404000a)
        check_lane_poll(b, start+0x17c, us, rd, wr)
    return ('PON mode before MAC | 2 SerDes paths select SDS0 off then GPON | '
            'poll 1-999 positive clears 125 MHz override, poll 1000 skips it | '
            'no separate timeout return from the lane helper | '
            'switch reset | GPIO 4 | MAC reset and poll')


def inspect_module(archive, *, trace=False, optical_files=None):
    def read_member(member):
        p = subprocess.run(['7z','x','-so',str(archive),member],
                           capture_output=True, timeout=15, check=True)
        return p.stdout
    raw = read_member('etc/scripts/insert_europa.sh')
    if optical_files is not None:
        from optics_metadata import selection
        print('4.11.1 script selection for archived filenames:', selection(raw,optical_files))
    script = raw.replace(b'\\\n', b' ')
    rows = [l for l in script.splitlines() if l.strip().startswith(b'insmod ')]
    row = unique(rows, 'Europa module invocation')
    names = (b'I2C_PORT',b'INTR_PIN',b'TXDIS_PIN',b'TXPWR_PIN')
    for name, value in zip(names,(0,8,2,4)):
        require(re.findall(rb'(?:^|\s)'+name+rb'=(\S+)',row) == [str(value).encode()],
                'Unexpected Europa pin assignment')
    module = read_member('lib/modules/europa_drv.ko')
    require(module.startswith(b'\x7fELF\x01\x02') and all(b'\0'+s+b'\0' in module for s in
            names+(b'rtk_gpio_databit_set',b'rtk_i2c_read')), 'Europa module mismatch')
    if trace:
        from check_europa import inspect_object
        print(inspect_object(module))
        if b'/lib/modules/europa_drv_8290.ko' in script:
            print('Alternate module:',inspect_object(read_member('lib/modules/europa_drv_8290.ko')))
    return 'Europa script and module parameters confirmed (I2C 0, INT 8, TXDIS 2, TXPWR 4)'


def check_files(stock=False, trace=False, metadata=False):
    optical_files = None
    if metadata:
        from optics_metadata import inspect_backup
        require(stock and trace, 'Use --stock and --europa with --optics-metadata')
        optical_files = inspect_backup(BACKUP)
    print('Public v4.11.1', scan(PUBLIC.read_bytes()))
    print(inspect_module(PUBLIC.with_name('onu.squashfs'),trace=trace, optical_files=optical_files))
    if not stock:
        return
    require(BACKUP.stat().st_size == 32 << 20, 'Wrong NOR length')
    with BACKUP.open('rb') as f:
        first = stock_kernel(f, SLOTS[0])
        require(first == stock_kernel(f, SLOTS[1]), 'Kernel slots differ')
        print('Stock v4.0.4 k0/k1', scan(first))
        # Only read the factory SquashFS, no writable config or calibration.
        size = 0xbb0000
        f.seek(SLOTS[0]+0x400000)
        data = f.read(size)
        f.seek(SLOTS[1]+0x400000)
        require(data == f.read(size) and data[:4] == b'hsqs', 'Rootfs slots differ')
        length = struct.unpack_from('<Q',data,40)[0]
        require(96 < length <= size, 'SquashFS length')
        with tempfile.TemporaryDirectory(dir=PUBLIC.parent) as tmp:
            archive = Path(tmp)/'root.squashfs'
            archive.write_bytes(data[:length])
            print(inspect_module(archive,trace=trace))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--stock',action='store_true',help='Compare both archived kernel and rootfs slots')
    parser.add_argument('--europa',action='store_true',help='Compare compiled GPIO helper paths using readelf')
    parser.add_argument('--optics-metadata',action='store_true',
                        help='Compare JFFS2 driver filenames in the local backup with the 4.11.1 script')
    opts=parser.parse_args()
    check_files(opts.stock,opts.europa,opts.optics_metadata)
