#!/usr/bin/env python3
"""Compare UF-WIFI boot paths on the PC. No target access, loading or emulation."""
import argparse
from pathlib import Path
import re
import struct
import subprocess
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

from check_map import BACKUP, DESC, FIELD, PUBLIC, descriptor_base, require, stock_kernel

BASE = 0x80000000
SLOTS = (0x80000, 0x1030000)
GPON = ('gpon_init', 'gpon_resetState_set', 'gpon_resetDoneState_get')
PLOAM = ('gpon_dsPloam_get', 'gpon_usAutoPloam_set')
ACK = 'gpon_usPloam_set'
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
        (0x12f, 0x40038, [(0x3e7,11,1), (0x3e8,10,1), (0x3e9,9,1), (0x3ea,8,1)]),
        (0x130, 0x4003c, [(0x3f0,4,3)]),
        (0x145, 0x40090, [(0x40b,14,1), (0x40c,13,1), (0x40d,12,1), (0x40e,11,1),
                          (0x40f,10,1), (0x410,9,1), (0x411,8,1), (0x412,6,2),
                          (0x413,5,1), (0x414,3,2), (0x415,2,1)]),
        (0x14a, 0x400a4, [(0x41b,16,1), (0x41c,15,1), (0x41d,14,1), (0x41e,13,1),
                          (0x41f,12,1), (0x422,5,1)]),
        (0x15a, 0x400e4, [(0x44c,1,1), (0x44d,0,1)]),
        (0x6da, 0x23288, [(0x3a1,0,24)]),
        (0x1c5, 0x40e54, [(0x614,13,1)]),
        (0x4e3, 0x70000c, [(0x930,8,1), (0x931,0,1)]),
        (0x4f4, 0x701080, [(0x977,5,1), (0x978,4,1), (0x979,0,1)]),
        (0x4f6, 0x7010c0, [(0x97b,15,1), (0x97c,14,1), (0x97d,13,1),
                            (0x97e,8,2), (0x97f,0,5)]),
        (0x4f7, 0x7010c4, [(0x980,0,12)]),
        (0x4f8, 0x7010cc, [(0x981,0,12)]),
        (0x4f9, 0x701100, [(0x982,15,1), (0x983,14,1), (0x984,13,1),
                            (0x985,8,2), (0x986,0,7)]),
        (0x4fa, 0x701104, [(0x987,0,12)]),
        (0x4fb, 0x70110c, [(0x988,0,12)]),
        (0x52a, 0x703010, [(0x9d0,15,1), (0x9d1,14,1)]),
        (0x52b, 0x703014, [(0x9d2,0,30)]),
        (0x52c, 0x703020, [(0x9d3,15,1), (0x9d4,14,1), (0x9d5,7,1), (0x9d6,0,3)]),
        (0x52d, 0x703024, [(0x9d7,0,16)]),
        (0x546, 0x705008, [(0xa04,7,1), (0xa05,5,1), (0xa06,2,1)]),
        (0x552, 0x7050c0, [(0xa1f,8,3), (0xa21,4,1), (0xa22,0,1)]),
        (0x55a, 0x705200, [(0xa2e,1,1), (0xa2f,0,1)]),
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
    for index, offset, tag, width in ((0x523, 0x701400, 0x9c4, 5),
                                      (0x575, 0x706400, 0xa66, 12)):
        reg,n,step,first,last,ptr = DESC.unpack_from(b, table+(index-0x4c)*DESC.size)
        pos = ptr-BASE
        require((reg,n,step,first,last) == (offset,2,32<<16,127<<16,0)
                and 0 <= pos <= len(b)-2*FIELD.size, 'Unexpected GEM table shape')
        require(list(FIELD.iter_unpack(b[pos:pos+2*FIELD.size])) ==
                [(0,width,32-width), (tag,0,width)], 'Unexpected GEM table field')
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
    # Match the actual argument slots, including the store in each delay slot.
    expect(b, entry+0x160, 0xafa0002c)  # REG_EN_PDOWN_BEN
    expect(b, entry+0x16c, 0x24180002)  # delay code, units unknown
    expect(b, entry+0x180, 0xafb8002c)
    expect(b, start+0x13c, 0x2404015a, 0x2405044d, 0x27a6002c, call(write), 0xafa0002c)
    error = branch(b, start+20, 0x1440)
    for pos in (entry+0x164, entry+0x184, start+0x150):
        require(branch(b, pos, 0x1440) == error, 'Different burst setting failure path')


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


def check_ploam_layout(b, dal):
    """Check word order, downstream acknowledgement and the automatic SN template."""
    table = descriptor_base(b)
    for index, offset, tag in ((0x4f5, 0x7010a0, 0x97a), (0x553, 0x7050e0, 0xa23)):
        reg, n, step, first, last, ptr = DESC.unpack_from(b, table+(index-0x4c)*DESC.size)
        pos = ptr-BASE
        require((reg, n, step, first, last) == (offset, 2, 0x200000, 7 << 16, 0)
                and 0 <= pos <= len(b)-2*FIELD.size, 'Unexpected PLOAM data array')
        require(list(FIELD.iter_unpack(b[pos:pos+2*FIELD.size])) == [(0,16,16), (tag,0,16)],
                'Unexpected PLOAM data width')

    down, up = (dal[name] for name in PLOAM)
    write = call(symbol(b, 'reg_write'))
    # The empty bit gates the read. The preceding dequeue level does not.
    expect(b, down+0x3c, 0x240404f4, 0x24050977, call(symbol(b,'reg_field_read')),
           0x27a60020, 0x14400028, 0x8fb80020, 0x13000008)
    # Six reads of consecutive data fields. Each iteration stores the
    # high byte first and the low byte in the loop branch's delay slot.
    expect(b, down+0x38, 0x00808021)
    expect(b, down+0x78, 0x00008821, 0x24120006, 0x27b8001c, 0x02203021,
           0xafb80010, 0x240404f5, 0x2405ffff, call(symbol(b,'reg_array_field_read')),
           0x2407097a, 0x14400014, 0x26310001, 0x8fb8001c, 0x26100002,
           0x00181202, 0xa202fffe, 0x1632fff2, 0xa218ffff)
    # Two complete control writes with the same stack slot. The stores
    # in the delay slots supply zero, then one. A failed low skips high.
    expect(b, down+0xbc, 0x240404f4, 0x27a50018, write, 0xafa00018,
           0x14400008, 0x24180001, 0x240404f4, 0x27a50018, write, 0xafb80018)
    # The automatic upstream PLOAM path forms the inverse word from
    # two unsigned bytes and advances the source pointer by two.
    expect(b, up+0x40, 0x00a08021)
    expect(b, up+0xc8, 0x00008821, 0x24120006, 0x92180000, 0x92020001,
           0x02203021, 0x0018c200, 0x0302c025, 0x24040553, 0x2405ffff,
           0x27a70018, call(symbol(b,'reg_array_write')), 0xafb80018,
           0x1440ffdf, 0x26310001, 0x1632fff3, 0x26100002)
    check_auto_serial(b, up)
    check_ack(b, dal[ACK])
    check_keys(b)
    check_reports(b)


def check_ack(b, entry):
    # Identify the upstream ACK builder by the message ID and layout,
    # independently of the downstream message and the assigned ONU ID.
    api = symbol(b, 'rtk_'+ACK)
    site = unique((p for p in references(b, call(api))
                   if word(b, p-0x90) == 0x24030009), 'upstream ACK caller')
    expect(b, site-0xa0, 0x24a50002, 0x27a4003d, 0x24060007, 0xa3a30038,
           0x24030009, 0xafa0003c, 0xa3a30039, 0xa3b8003a, 0xa3b8003c,
           0xa3a2003b, 0xafa00040, call(symbol(b, 'memcpy')), 0xa3a00044)
    expect(b, site-4, 0x24040001, call(api), 0x27a50038)
    # Select urgent queue, set ENQ low, check urgent FULL, write the
    # six high-byte-first words and set ENQ high using the same image.
    put = call(symbol(b, 'reg_write'))
    field = call(callee(b, entry+0x6c))
    expect(b, entry+0x5c, 0x24040552, 0x24050a1f, 0x02603021, 0x02403821,
           field, 0xafb80010, 0x14400027, 0x24110a21, 0x24040552,
           0x24050a22, 0x02603021, 0x02403821, field, 0xafa00010,
           0x1440001f, 0x24040552, put, 0x02402821, 0x1440001b,
           0x24040552, 0x02202821, call(symbol(b, 'reg_field_read')),
           0x27a60018, 0x14400016, 0x8fb80018, 0x13000016)
    expect(b, entry+0x11c, 0x00008821, 0x24140006, 0x92180000, 0x92020001,
           0x02203021, 0x0018c200, 0x0302c025, 0x24040553, 0x2405ffff,
           0x27a70018, call(symbol(b, 'reg_array_write')), 0xafb80018,
           0x1440fff1, 0x26310001, 0x1634fff3, 0x26100002,
           0x24180001, 0x24040552, 0x24050a22, 0x02603021, 0x02403821,
           field, 0xafb80010, 0x1440ffe6, 0x24040552, put, 0x02402821)


def check_keys(b):
    """Confirm how the factory driver loads the next AES key and its switch time."""
    put, whole = (call(symbol(b, name)) for name in ('reg_field_write', 'reg_write'))
    # Two loaders share this layout. The one for the next key clears bit 14.
    entry = unique((p for p in references(b, 0x240509d1)
                    if word(b, p-4) == 0x2404052a and word(b, p+16) == 0xafa00014), 'next key loader')
    field = call(callee(b, entry+12))
    # Clear bit 15, write, set bit 15, write. The slot bit stays clear.
    for start, value in ((entry+0x20, 0xafa00014), (entry+0x50, 0xafb00014)):
        expect(b, start, 0x27a60014, 0x27a70018, field, value)
        expect(b, start+0x18, 0x2404052a, whole, 0x27a50018)
    # Eight words, high byte first: data, index with the request low, request high.
    expect(b, entry+0x80, 0x24130008, 0x92380000, 0x92220001, 0x27a60018, 0x0018c200,
           0x0302c025, 0x2404052d, 0x240509d7, put, 0xafb80018)
    expect(b, entry+0xb0, 0x2404052c)
    expect(b, entry+0xb8, 0x240509d6, 0xafb00014, field, 0xafa00010, 0x26100001)
    expect(b, entry+0xdc, 0x240509d3, field, 0xafa00014, 0x27a50010)
    expect(b, entry+0xf0, 0x2404052c, whole)
    expect(b, entry+0x10c, 0x240509d3, field, 0xafb20014, 0x27a50010)
    expect(b, entry+0x120, 0x2404052c, whole)
    expect(b, entry+0x12c, 0x2404052c)
    expect(b, entry+0x134, 0x00002821)
    # The wait returns once bit 14 of the same register reads one.
    wait = callee(b, entry+0x138)
    expect(b, entry+0x13c, 0x26310002, 0x1613ffd0)
    expect(b, wait+0x24, 0x8fb80010, 0x33024000, 0x1440000f)
    unique((p for p in references(b, 0x240509d2)
            if word(b, p-4) == 0x2404052b and word(b, p+4) == put), 'key switch time writer')


def check_reports(b):
    """Confirm which error counter the factory driver sends to the OLT."""
    read = call(symbol(b, 'reg_field_read'))
    # The first case of the counter switch reads the block counter whole.
    case = unique((p for p in references(b, 0x2405098d)
                   if word(b, p-8) == 0x240404fe and word(b, p-4) == read), 'BIP block counter')-8
    switch = unique(references(b, BASE+case), 'counter switch')
    unique((p for p in references(b, 0x2405098e)
            if word(b, p-8) == 0x240404ff and BASE+p-8 == word(b, switch+4)), 'BIP bit counter')
    # The report copies case 0, high byte first, then the sequence number.
    site = unique((p for p in references(b, 0x00183402)  # count >> 16
                   if word(b, p+4) == 0x00182a02 and word(b, p+8) == 0x00183e02), 'error report')
    expect(b, site+12, 0xa3a60013, 0xa3a50014, 0xa3b80015, 0xa3a20016, 0xa3a70012)
    expect(b, site+48, 0x24060008)  # Upstream message 8
    expect(b, site+56, 0xa3a60011)
    require(word(b, site-36) == 0x00002021 or word(b, site-36) == 0x00002025,
            'Report does not use counter 0')


def check_auto_serial(b, up):
    # Identify the SN call by its type and packet pointer, independently
    # of any device-specific serial. Other automatic messages differ.
    api = symbol(b, 'rtk_gpon_usAutoPloam_set')
    site = unique((p for p in references(b, call(api))
                   if word(b, p-4) == 0x24040001 and word(b, p+4) == 0x27a50038),
                  'automatic SN call')
    # The 13-byte buffer starts at SP+56. Both length-four copies
    # populate octets 2..9. The caller leaves delay octet 10 at zero.
    copy = call(symbol(b,'memcpy'))
    expect(b, site-0xbc, 0x00002821, 0x00808021, 0x2406000d, call(symbol(b,'memset')),
           0x27a40038, 0x2418ffff, 0x27a4003a, 0x2605000c, 0xa3b80038,
           0x24060004, 0x24180001, copy, 0xa3b80039, 0x27a4003e,
           0x26050010, copy, 0x24060004, 0x92180090)
    expect(b, site-0x44, 0x33180003, 0x37180004)
    expect(b, site-8, 0xa3b80043, 0x24040001, call(api), 0x27a50038)
    # The DAL dispatches type 1 to its automatic serial slot.
    expect(b, up+8, 0x24030001, 0x13030003)
    require(branch(b, up+0x44, 0x1098) == up+0x140, 'Unknown automatic SN branch')
    expect(b, up+0x140, 0x24180006, 0x08000000 | ((up+0x5c) >> 2), 0xafb80010)
    expect(b, up+0x5c, 0x24040552, 0x24050a1f, 0x27a60010)


def check_omcc_route(b):
    """Confirm the 9607 RX branch and management TX metadata without running firmware."""
    rx = symbol(b, 'rtk_gponapp_omci_rx')
    site = unique(references(b, call(rx)), 'OMCI RX callback')
    # 0x96070001 falls through with reason 229 in the branch delay slot.
    # Other 0x9607 variants take the default path, also matching 229.
    expect(b, site-0xac, 0x3c029601, 0x24430002, 0x13030020, 0, 0x24420003,
           0x0302102b, 0x1440000e, 0x3c029603, 0x24420002, 0x13020005,
           0x240300f6, 0x3c029607, 0x24420001, 0x1702000e, 0x240300e5,
           0x8cd80008, 0x7f183d40, 0x13030016, 0x24020001, 0x03e00008, 0)
    expect(b, site-0x3c, 0x8cd80008, 0x240300e5, 0x7f183d40, 0x1703fff3,
           0x24020001, 0x08000000 | ((site-8) >> 2), 0x27bdffe8)
    expect(b, site-12, 0x27bdffe8, 0xafbf0014, 0x8ca400b8, call(rx), 0x8ca50058)

    tx = symbol(b, 'rtk_gponapp_omci_tx')
    sender = callee(b, tx+0x80)
    expect(b, tx+0x7c, 0x02202821, call(sender), 0x8f040008)
    # Zero 20 bytes, set bits 20,21,23 and the 7-bit SID. No L34_KEEP.
    # The port mask is computed at runtime, not a constant from this sequence.
    emit = callee(b, sender+0x20c)
    expect(b, sender+0x1bc, 0x27a40048, 0x00002821, call(symbol(b, 'memset')),
           0x24060014, 0x8fa20054, 0x24180001, 0x8fa30050, 0x8fa5005c, 0x8e2405d8,
           0x7f02a504, 0x7f02ad44, 0x7f02bdc4, 0x7f03ffc4, 0x00b8c004, 0x7c823004,
           0x7f03d404, 0x02002021, 0x24050030, 0x27a60048, 0xafa30050,
           call(emit), 0xafa20054)
    nic = symbol(b, 're8686_send_with_txInfo')
    expect(b, emit+0x3c, 0x2e780641, 0x17000011, 0x00402021)
    expect(b, emit+0x8c, 0x02602821, 0x8e0400b8, 0x02603021, call(symbol(b, 'memcpy')),
           0x02202821, 0x02002021, 0x02402821, 0x8fbf0024, 0x8fb30020,
           0x8fb2001c, 0x8fb10018, 0x8fb00014, 0x24060004,
           0x08000000 | (nic >> 2), 0x27bd0028)
    expect(b, nic+0x210, 0xac450004, 0x8e040008, 0xac440008, 0x8e04000c,
           0xac44000c, 0x8e040010, 0xac440010, 0x0000000f)

    # a2 -> s8. Each GMAC has five logical queues. The per-queue
    # descriptor pointer, head and tail use index times four.
    expect(b, nic+0x4c, 0x00c0f021)
    expect(b, nic+0xe8, 0x001eb080, 0x00022080, 0x00821021, 0x005e1021, 0x00021080)
    expect(b, nic+0x100, 0x0236b021, 0x01021021, 0x8c440000, 0x8ec50098,
           0x8e8200b0, 0x8ed50084)
    upper, lower = word(b, nic+0xe4), word(b, nic+0xfc)
    require(upper >> 16 == 0x3c08 and lower >> 16 == 0x2508, 'Unexpected ring table')
    table = ((upper & 0xffff) << 16) + ((lower & 0xffff) ^ 0x8000) - 0x8000 - BASE
    expect(b, table, 1024, 64, 64, 64, 64)
    # The single-buffer case uses a 20-byte stride. The first word is
    # stored after the four remaining words and a sync barrier.
    expect(b, nic+0x164, 0x8ec4005c, 0x8e890058, 0x00155080, 0x00155900,
           0x014b1021, 0x152000a4, 0x00821021, 0x8e0c0000, 0x3c04b880,
           0x01244825, 0x3c04077e, 0x8e8500b8, 0x01842024, 0x01244825)
    expect(b, nic+0x23c, 0xac450000)
    expect(b, nic+0x278, 0x02f3c021, 0x031ec021, 0x0018c080, 0x0118c021,
           0x8f180000, 0x26b50001, 0x2718ffff, 0x0315a824, 0xaed50084)
    # Poll bit = 1 << (4 - queue). The OMCI call uses index 4.
    expect(b, nic+0x334, 0x24180004, 0x031e3823, 0x24420001, 0x04e0002a,
           0xae220118, 0x28e20004, 0x1440001a, 0x24020001)
    expect(b, nic+0x3c8, 0x00e23804, 0x8f021434, 0x00e23825, 0xaf071434)


def scan(b):
    confirm_fields(b)
    check_omcc_route(b)
    api = {name: symbol(b, 'rtk_'+name) for name in GPON + PLOAM + GPIO + (MODE, ACK)}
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
    check_ploam_layout(b, dal)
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
            'burst power-down enable 0, TXDIS delay code 2, burst force mode 0 | '
            'switch reset | GPIO 4 | MAC reset and poll | T-CONT and GEM tables | '
            'PLOAM 6 high-byte-first words | '
            'RX dequeue edge | automatic SN template | urgent ACK queue | '
            '9607 OMCI RX reason 229, TX 48 bytes, flags 0xb0, NIC index 4 -> poll bit 0, 20-byte stride')


def profile_evidence(ui, server):
    """Verify the stock settings UI only. A compiled option says nothing about OLT acceptance."""
    require(len(ui) <= 2 << 20 and server.startswith(b'\x7fELF\x01\x02'), 'Unexpected web components')
    for field in (b'vendorSelection', b'oltvendor.id'):
        require(server.count(b'\0'+field+b'\0') == 1, 'Missing or ambiguous server feature')
    require(ui.count(b'.features.vendorSelection') == 2 and
            ui.count(b'hasVendorSelection:function(){return this._featureVendorSelection}') == 1 and
            re.search(rb'_featureVendorSelection=\w+\.isDefined\((\w+)\.features\.vendorSelection\)'
                      rb'\?\1\.features\.vendorSelection:!1\b', ui), 'Missing feature flag or default')
    gate = unique(re.finditer(rb'if\(!\w+\.hwInfo\.hasVendorSelection\(\)\)return;', ui),
                  'vendor settings gate')
    require(b'.navigation.addItem(' in ui[gate.end():gate.end()+300] and
            b'name:"gpon"' in ui[gate.end():gate.end()+300], 'Missing GPON navigation guard')
    names = re.findall(rb'(is\w+):function\(\)\{return this\.get\("oltvendor"\)==(\d+)\}', ui)
    require(names == [(b'isUbnt', b'1'), (b'isHuawei', b'2'), (b'isFiberHome', b'3'), (b'isZte', b'4')],
            'Unexpected OLT profile identifiers')
    menu = unique(re.findall(rb'<select name="oltvendor"[^>]*>(.{1,600}?)</select>', ui), 'profile menu')
    require(len(re.findall(rb'<option\b', menu, re.I)) == len(names) and
            re.findall(rb'<option value="(\d+)">Profile \1</option>', menu) == [v for _,v in names],
            'Profile menu mismatch')
    return ('GPON settings require vendorSelection. Four compiled options. '
            'Runtime flag, optical operation and OLT compatibility unknown.')


def inspect_module(archive, *, trace=False, optical_files=None, profiles=False):
    def read_member(member):
        p = subprocess.run(['7z','x','-so',str(archive),member],
                           capture_output=True, timeout=15, check=True)
        return p.stdout
    if profiles:
        print(profile_evidence(read_member('www/require_main.built.js'), read_member('bin/ubnt-webd')))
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


def check_files(stock=False, trace=False, metadata=False, *, profiles=False, archive_root=None):
    public = PUBLIC if archive_root is None else archive_root/'work/uf-wifi-build/public-kernel.bin'
    backup = BACKUP if archive_root is None else archive_root/'private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin'
    optical_files = None
    if metadata:
        from optics_metadata import inspect_backup
        require(stock and trace, 'Use --stock and --europa with --optics-metadata')
        optical_files = inspect_backup(backup)
    print('Public v4.11.1', scan(public.read_bytes()))
    print(inspect_module(public.with_name('onu.squashfs'), trace=trace,
                         optical_files=optical_files, profiles=profiles))
    if not stock:
        return
    require(backup.stat().st_size == 32 << 20, 'Wrong NOR length')
    with backup.open('rb') as f:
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
        with tempfile.TemporaryDirectory() as tmp:
            archive = Path(tmp)/'root.squashfs'
            archive.write_bytes(data[:length])
            print(inspect_module(archive, trace=trace, profiles=profiles))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive-root',type=Path,help='Local workspace containing work/ and private/ archives')
    parser.add_argument('--profiles',action='store_true',help='Verify GPON profile menu and feature checks offline')
    parser.add_argument('--stock',action='store_true',help='Compare both archived kernel and rootfs slots')
    parser.add_argument('--europa',action='store_true',help='Compare compiled GPIO helper paths using readelf')
    parser.add_argument('--optics-metadata',action='store_true',
                        help='Compare JFFS2 driver filenames in the local backup with the 4.11.1 script')
    opts=parser.parse_args()
    check_files(opts.stock,opts.europa,opts.optics_metadata, profiles=opts.profiles, archive_root=opts.archive_root)
