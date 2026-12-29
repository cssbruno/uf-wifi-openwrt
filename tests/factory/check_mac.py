#!/usr/bin/env python3
"""Compare rtl9607c_mac.h and rtl9607c_serdes.h with the archived factory kernels.

The factory routines are interpreted on the PC (mips_interp.py) and their
register words compared with what the C headers would write. No target access.
"""
import argparse
import ctypes
import errno
from pathlib import Path
import random
import subprocess
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import INCLUDES

from check_init import MODE, SLOTS, call, callee, branch, references, symbol, unique, word
from check_map import BACKUP, DESC, FIELD, PUBLIC, descriptor_base, require, stock_kernel
from mips_interp import BASE, MASK, Interp, signed

# The identifier of the UF-WIFI. The factory reads it as revision 2.
CHIP, REVISION = 0x96071800, 2
STATE, SESSION = 0x90002000, 0x90005000
SETUP = (
    ('losCfg', 1, 1, 0, 0, 0), ('laserTime', 24, 32), ('dsScrambleState', 1), ('dsFecBypass', 0),
    ('dsFecThrd', 0), ('dsPloamOnuIdFilterState', 1), ('dsPloamBcAcceptState', 1),
    ('dsPloamDropCrcState', 1), ('dsPloamNomsg', 11, 1), ('dsBwmapCrcCheckState', 1), ('dsBwmapFilterOnuIdState', 1),
    ('dsPlendStrictMode', 0), ('dsGemPortFrameTimeOut', 16), ('dsGemPortFcsCheckState', 1),
    ('dsEthPti', 1, 1), ('dsOmciPti', 1, 1), ('usScrambleState', 1), ('usBurstPolarity', 1),
    ('usSmalSstartProcState', 1), ('usSuppressLaserState', 0), ('ploamState', 1),
    ('indNrmPloamState', 1), ('dbruState', 1), ('gemUsPtiVector', 0, 1, 0, 1),
    ('dsGemPortBcPassState', 1), ('dsGemPortNonMcPassState', 1), ('ipv4McAddrPtn', 0x1005e),
    ('ipv6McAddrPtn', 0x3333), ('dsGemPortMacFilterMode', 1), ('dsGemPortMacForceMode', 0, 0),
    ('dsGemPortMacForceMode', 1, 0), ('rdi', 0), ('forceLaser', 0), ('extraSnTxTimes', 0),
    ('usPloamCrcGenState', 1), ('usPloamOnuIdFilterState', 1), ('aesKeySwitch', 0))
# Port settings and the frame rate belong to the lane routine, not to these.
LANE_WORDS = {0x20504, 0x1103c, 0x23288}
# The SDK installs its switch flow-control profile here. The UF-WIFI
# retains the LAN thresholds and their selector for the lifetime of the LAN.
FACTORY_FLOW = {0x2d4: (0x4, 0)}
# The SDK leaves both fields untouched. Channel activation requires zero.
STARTUP_CLEAR = {0x701014: 1 << 5, 0x705014: 1 << 11}
WRAPPER = '''
#include <errno.h>
#include <stddef.h>
#include <string.h>
#define UF_MAC_STARTUP
#include "rtl9607c_mac.h"
#include "rtl9607c_serdes.h"
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
int word_at(unsigned i, unsigned *out)
{
	const struct uf_mac_word *w;

	if (i < COUNT(uf_mac_protected))
		w = uf_mac_protected + i;
	else if ((i -= COUNT(uf_mac_protected)) < COUNT(uf_mac_open))
		w = uf_mac_open + i;
	else
		return 0;
	out[0] = w->reg, out[1] = w->mask, out[2] = w->value;
	return 1;
}
static struct { unsigned count, reg[32], value[32]; } sent;
static int allow(void *ctx) { return ctx != &sent; }
static int select_seen(void *ctx, unsigned reg, unsigned *value)
{
	*value = ctx == &sent && reg == sent.reg[sent.count-1] ? sent.value[sent.count-1] : 0;
	return 0;
}
static int record(void *ctx, unsigned reg, unsigned value)
{
	if (ctx != &sent || sent.count == 32)
		return -EIO;
	sent.reg[sent.count] = reg, sent.value[sent.count++] = value;
	return 0;
}
int message_at(unsigned i, unsigned *out)
{
	static const struct uf_mac_ops ops = { .read = select_seen, .write = record, .hold = allow };

	if (!i)
		sent.count = 0;
	if ((!i && uf_mac_messages(&sent, &ops)) || i >= sent.count)
		return 0;
	out[0] = sent.reg[i], out[1] = sent.value[i];
	return 1;
}
int field_at(int last, unsigned i, unsigned *out)
{
	const struct uf_rx_field *f = last ? uf_rx_final : uf_rx_analog;

	if (i >= (last ? COUNT(uf_rx_final) : COUNT(uf_rx_analog)))
		return 0;
	out[0] = f[i].reg, out[1] = f[i].low, out[2] = f[i].width, out[3] = f[i].value;
	return 1;
}
unsigned header(int phase, int extended, int before, int after, const unsigned char *overhead,
		unsigned char *byte)
{
	struct uf_activation a = { .phase = phase, .extended = extended,
				   .preamble_before = before, .preamble_after = after };
	struct uf_mac_burst b;

	memcpy(a.overhead, overhead, 7);
	if (uf_mac_header(&a, &b))
		return 0;
	memcpy(byte, b.byte, 12);
	return b.setup;
}
int delay(int phase, unsigned eqd, unsigned pre, unsigned *out)
{
	struct uf_activation a = { .phase = phase, .eqd_bits = eqd, .pre_delay = pre };

	return uf_mac_delay(&a, out);
}
'''


class Factory(Interp):
    """The register layer of the SDK as a dictionary, by exported name."""

    def __init__(self, image):
        super().__init__(image)
        self.table = descriptor_base(image)
        self.fill, self.regs, self.log = 0, {}, []
        rw = symbol(image, 'reg_field_write')
        here = {symbol(image, name): getattr(self, name) for name in (
            'reg_read', 'reg_write', 'reg_field_read', 'reg_field_write', 'reg_array_read',
            'reg_array_write', 'reg_array_field_read', 'reg_array_field_write', 'memset', 'memcpy')}
        # Two local helpers that edit a word in memory follow the exports.
        here.update({rw+0x498: self.memory_get, rw+0x630: self.memory_put})
        here.update({symbol(image, name): self.sleep for name in ('osal_time_mdelay', 'osal_time_udelay')})
        self.hooks = {BASE+at: hook for at, hook in here.items()}
        # The API reaches the chip code through a pointer to a vector.
        entry = symbol(image, 'rtk_gpon_init')
        pointer = (word(image, entry) << 16)+signed(word(image, entry+4), 16) & MASK
        self.store(pointer, STATE, 4)
        reset, first = (word(image, symbol(image, 'rtk_'+n)+12) & 0xffff
                        for n in ('gpon_resetState_set', 'gpon_init'))
        setter = unique(references(image, 0x24050931), 'soft reset field')-0x3c
        self.vector = unique((p-reset for p in references(image, BASE+setter)
                              if p > reset and word(image, p-reset+first) > BASE and
                              word(image, word(image, p-reset+first)-BASE+32) == call(setter)), 'vector')
        self.store(STATE+4, BASE+self.vector, 4)
        self.init = word(image, self.vector+first)-BASE
        # The flag that the setup routine raises before anything else.
        self.ready = (word(image, setter+8) << 16)+signed(word(image, setter+12), 16) & MASK
        self.store(self.ready, 1, 4)
        self.hooks[BASE+callee(image, self.init+0x1e8)] = self.chip

    def api(self, name):
        return symbol(self.image, 'rtk_'+name)

    def slot(self, name):
        return word(self.image, self.vector+(word(self.image, self.api(name)+12) & 0xffff))-BASE

    def chip(self, r):
        for at, value in ((r[4], CHIP), (r[5], REVISION), (r[6], 0)):
            self.store(at, value, 4)
        return 0

    def sleep(self, r):
        self.log.append(('sleep', r[4]))
        return 0

    def desc(self, number):
        reg, count, _, _, _, at = DESC.unpack_from(self.image, self.table+(number-0x4c)*DESC.size)
        fields = self.image[at-BASE:at-BASE+count*FIELD.size]
        return reg, {tag: (low, width) for tag, low, width in FIELD.iter_unpack(fields)}

    def field(self, r):
        reg, fields = self.desc(r[4])
        return (reg, *fields[r[5]])

    def get(self, reg):
        return self.regs.get(reg, self.fill)

    def put(self, reg, low, width, value):
        mask = (1 << width)-1 << low
        self.regs[reg] = self.get(reg) & ~mask | value << low & mask
        self.log.append(('field', reg, low, width, value))
        return 0

    def reg_read(self, r):
        self.store(r[5], self.get(self.desc(r[4])[0]), 4)
        return 0

    def reg_write(self, r):
        self.regs[self.desc(r[4])[0]] = self.load(r[5], 4)
        self.log.append(('word', self.desc(r[4])[0], self.load(r[5], 4)))
        return 0

    def reg_field_read(self, r):
        reg, low, width = self.field(r)
        self.store(r[6], self.get(reg) >> low & (1 << width)-1, 4)
        return 0

    def reg_field_write(self, r):
        return self.put(*self.field(r), self.load(r[6], 4))

    def memory_get(self, r):
        _, low, width = self.field(r)
        self.store(r[6], self.load(r[7], 4) >> low & (1 << width)-1, 4)
        return 0

    def memory_put(self, r):
        _, low, width = self.field(r)
        mask = (1 << width)-1 << low
        self.store(r[7], self.load(r[7], 4) & ~mask | self.load(r[6], 4) << low & mask, 4)
        return 0

    def element(self, r, value):
        self.log.append(('array', self.desc(r[4])[0], signed(r[5]), signed(r[6]), value))
        return 0

    def reg_array_write(self, r):
        return self.element(r, self.load(r[7], 4))

    def reg_array_field_write(self, r):
        return self.element(r, (self.desc(r[4])[1][r[7]], self.load(self.load(r[29]+16, 4), 4)))

    def reg_array_read(self, r):
        self.store(r[7], 0, 4)
        return 0

    def reg_array_field_read(self, r):
        self.store(self.load(r[29]+16, 4), 0, 4)
        return 0

    def memset(self, r):
        for i in range(r[6]):
            self.store(r[4]+i, r[5] & 255, 1)
        return r[4]

    def memcpy(self, r):
        for i in range(r[6]):
            self.store(r[4]+i, self.byte(r[5]+i), 1)
        return r[4]


def rows(function, size, *args):
    out, i = (ctypes.c_uint*size)(), 0
    while function(*args, i, out):
        yield tuple(out)
        i += 1


def check_settings(f, c):
    """Run the setup over zeros and over ones. What agrees was written."""
    seen = []
    for f.fill in (0, MASK):
        f.regs = {0x70000c: 0x100}
        require(f.call(f.init) == 0, 'The factory setup failed')
        for name, *args in SETUP:
            require(f.call(f.api(f'gpon_{name}_set'), *args) == 0, name)
        seen.append(f.regs)
    f.fill = 0
    factory = {reg: (~(low ^ seen[1][reg]) & MASK, low) for reg, low in seen[0].items()}
    del factory[0x70000c], factory[0x705018]
    ours = {reg: (mask, value) for reg, mask, value in rows(c.word_at, 3)}
    require(not ours.keys() & FACTORY_FLOW.keys(), 'MAC startup changed the LAN flow profile')
    lane = {reg: ours.pop(reg) for reg in LANE_WORDS}
    for reg, extra in STARTUP_CLEAR.items():
        mask, value = factory[reg]
        require(not mask & extra, f'Factory now sets activation field at {reg:#x}')
        require(ours[reg] == (mask | extra, value), f'Unexpected activation setting at {reg:#x}')
        ours[reg] = mask, value
    differ = {hex(reg): (factory.get(reg), ours.get(reg)) for reg in factory.keys() | ours.keys()
              if factory.get(reg) != ours.get(reg)}
    require(not differ, f'MAC settings differ: {differ}')
    return len(factory), lane


def check_messages(f, c):
    """What the MAC sends by itself: slot, words and the order of the writes."""
    wanted = []
    for index, slot, first in ((0, 7, 0xff04), (2, 5, 0xff03)):
        f.log = []
        data = 0x90008000
        for i, value in enumerate((*first.to_bytes(2, 'big'), *(0xaa,)*10)):
            f.store(data+i, value, 1)
        require(f.call(f.api('gpon_usAutoPloam_set'), index, data) == 0, 'Automatic message')
        wanted += [('select', slot << 8)] + [(i, first if not i else 0xaaaa) for i in range(6)]
        wanted += [('select', slot << 8 | 1)]
        seen, word_ = [], 0
        for kind, reg, *rest in f.log:
            if kind == 'array':
                require(reg == 0x7050e0, f'Unexpected array {reg:#x}')
                value = rest[2]
                seen.append((rest[1], value[1] if isinstance(value, tuple) else value))
            else:
                require(reg == 0x7050c0, f'Unexpected register {reg:#x}')
                low, width, value = rest if kind == 'field' else (0, 32, rest[0])
                mask = (1 << width)-1 << low
                word_ = word_ & ~mask | value << low
                seen.append(('select', word_))
        # Only complete selections matter, not the single fields before them.
        final = [s for i, s in enumerate(seen) if s[0] != 'select' or i+1 == len(seen) or seen[i+1][0] != 'select']
        require(final == wanted[-8:], f'Automatic message differs: {seen}')
    ours = [('select' if reg == 0x7050c0 else (reg-0x7050e0)//4, value) for reg, value in rows(c.message_at, 2)]
    require(ours == wanted, f'Messages of ours differ: {ours}')
    return len(wanted)


def check_lane(f, c, lane):
    """The part of the mode routine that revision 2 takes, in its order."""
    mode = f.slot(MODE)
    path = branch(f.image, mode+0x90, 0x1240)
    entry = callee(f.image, branch(f.image, path+8, 0x1458))
    # The routine keeps the state of the chip layer in s2. Its port lookup
    # finds zeros here, so port registers are compared by offset.
    high = next(p for p in range(entry, entry+0x80, 4) if word(f.image, p) >> 16 == 0x3c12)
    low = next(p for p in range(high, high+0x80, 4) if word(f.image, p) >> 16 == 0x2652)
    state = (word(f.image, high) << 16)+signed(word(f.image, low), 16) & MASK
    chip, info = 0x90006000, 0x90007000
    f.store(state+16, chip, 4)
    f.store(chip+24, info, 4)
    frame = 0x90000000-72
    f.store(frame+68, 0xdead0000, 4)
    f.regs, f.log = {0x40030: 0x30, 0x40e54: 0x2000}, []
    require(f.call(entry+0x128, preset={29: frame, 17: 0x1f, 18: state}) == 0, 'Factory lane routine failed')
    log = list(f.log)
    modes = [i for i, l in enumerate(log) if l[0] == 'array' and l[1] == 0x270]
    require([log[i][4] for i in modes] == [((0, 5), 0x1f), ((0, 5), 8)], 'Lane modes')
    analog = [l[1:] for l in log[modes[0]+1:modes[1]]+log[modes[1]+1:modes[1]+2]]
    require(analog == list(rows(c.field_at, 4, 0)), 'Analog lane table differs')
    rest = log[modes[1]+2:]
    require(rest[:2] == [('field', 0x108, 0, 3, 1), ('sleep', 10)], 'Lane reset')
    final = list(rows(c.field_at, 4, 1))
    # The last entry sets the local LOS mask, outside the six shared steps.
    require(final[6:] == [(0x701040, 0, 5, 3)], 'Unexpected lane finish after the shared sequence')
    # The whole-switch reset in between stays out of ours on purpose.
    require([l[1:] for l in rest[2:4]] == final[:2] and rest[4:6] == [('field', 0x108, 10, 1, 1), ('sleep', 10)]
            and [l[1:] for l in rest[6:10]] == final[2:6], 'Lane finish differs')
    rest = rest[10:]
    ports = {0x20004: 0x20504, 0x11028: 0x1103c}
    words = {}
    for l in rest:
        if l[0] == 'array':
            (low, width), value = l[4]
            words[ports[l[1]]] = ((1 << width)-1 << low, value << low)
        elif l[0] == 'field':
            words[l[1]] = ((1 << l[3])-1 << l[2], l[4] << l[2])
    require(words == {**lane, **FACTORY_FLOW, 0x40090: (0x1000, 0x1000), 0x400e4: (1, 0), 0x40030: (0x10, 0)},
            f'Lane hand-over differs: {words}')
    return len(analog)+len(final)-1+len(words)-len(FACTORY_FLOW)


def burst_profiles(overhead, extra):
    """None means no extension. An explicit (0, 0) omits type 3 in both headers."""
    guard, ones, zeros, pattern = overhead[:4]
    prefix = ('10' * 16)[:guard] + '1' * ones + '0' * zeros
    profiles = []
    for size in extra if extra is not None else (None, None):
        n = 72 - len(prefix) if size is None else 8 * size
        if guard > 32 or n < 0 or not ones + zeros + n:
            return None
        wire = prefix + (f'{pattern:08b}' * 125)[:n]
        if n > 1000 or len(wire) % 8 or len(wire) > 1000:
            return None
        octets = int(wire, 2).to_bytes(len(wire) // 8, 'big')
        if len(set(octets[8:])) > 1:
            return None
        literal = octets[:9] + overhead[4:]
        profiles.append((((len(literal) - 4) << 8) | (len(octets) + 3), literal))
    return profiles


def burst_builders(f):
    image = f.image
    # Only the two builders, for O3 and for later states, call the setter.
    sites = list(references(image, call(f.api('gpon_burstOverhead_set'))))
    builders = []
    for site in sites:
        start = next(p for p in range(site, site-0x400, -4) if word(image, p) >> 8 == 0x27bdff)
        builders.append(start)
    require(len(builders) == 2, f'Expected two burst builders, found {len(builders)}')
    for start in builders:
        # The debug print of the module, called right before the setter.
        site = next(p for p in sites if start < p < start+0x400)
        near = [p for p in range(start, site, 4) if word(image, p) >> 26 == 3]
        f.hooks[BASE+callee(image, near[-1])] = lambda r: 0
    # The routine before them unpacks the PLOAM message.
    unpack = min(builders)-0x150
    require(word(image, unpack) >> 8 == 0x27bdff, 'Unpack routine')
    return unpack, sorted(builders)


def burst_orders(count):
    # No extension, explicit zero(s), and either side of the 128-byte limit.
    base = bytes.fromhex('20080896b6ab31')
    for extra in (None, (0, 0), (0, 16), (14, 0), (14, 16), (119, 1), (1, 119), (120, 1), (1, 120)):
        yield base, extra
    # The ninth byte must repeat. An extension must start on a byte boundary.
    for pattern in (0, 0x96):
        yield bytes([32, 32, 8, pattern]) + base[4:], (1, 2)
    for guard in (31, 33):
        yield bytes([guard]) + base[1:], None
        yield bytes([guard]) + base[1:], (1, 1)
    rng = random.Random(1)
    for index in range(count):
        overhead = bytes([rng.choice([0, 7, 8, 16, 24, 31, 32, 33, 40, 255]),
                          rng.choice([0, 8, 16, rng.randrange(256)]),
                          rng.choice([0, 8, rng.randrange(256)]),
                          *(rng.randrange(256) for _ in range(4))])
        extra = rng.choice([0, 1, 2, 5, 50, 100, 240, 255]), rng.choice([0, 1, 3, 18, 60, 255])
        # Preserve direct factory comparisons for the common supported profile.
        if index % 2 == 0:
            overhead = bytes([8 * (index % 5), 0, 0]) + overhead[3:]
            extra = (50, 18) if index % 4 else None
        elif index % 16 == 1:
            overhead = bytes([32, 8, 8]) + overhead[3:]
            extra = (0, 0)
        yield overhead, extra


def check_bursts(f, c, count):
    """Check all three phases against the wire model and comparable SDK outputs separately."""
    if f is not None:
        unpack, builders = burst_builders(f)
    refused = checked = matched = 0
    for overhead, extra in burst_orders(count):
        lengths = extra if extra is not None else (0, 0)
        profiles = burst_profiles(overhead, extra)
        for phase in (3, 4, 5):
            byte = (ctypes.c_ubyte*12)()
            setup = c.header(phase, extra is not None, *lengths, overhead, byte)
            case = f'O{phase} burst {overhead.hex()} {extra}'
            if profiles is None:
                require(setup == 0, f'Unrepresentable {case} accepted')
                refused += 1
                continue
            expected, literal = profiles[phase == 5]
            require(setup == expected and bytes(byte) == literal.ljust(12, b'\0'), f'{case} differs')
            checked += 1
        # The SDK drops type 1/2, rounds guard bits and treats zero as absent.
        if f is None or profiles is None or overhead[0] % 8 or any(overhead[1:3]):
            continue
        for i in range(1500):
            f.store(SESSION+i, 0, 1)
        f.store(SESSION+1464, 1, 4)
        for i, value in enumerate((*overhead[:4], *lengths, *overhead[4:])):
            f.store(SESSION+245+i, value, 1)
        f.call(unpack, SESSION)
        for after, start in enumerate(builders):
            if extra is not None and not extra[after]:
                continue
            f.log, f.regs = [], {}
            f.call(start, SESSION)
            sent = {l[3]: l[4] for l in f.log if l[0] == 'array' and l[1] == 0x705080}
            setup, literal = profiles[after]
            require(f.regs.get(0x705054) == setup and
                    all(i in sent and (sent[i][1] if isinstance(sent[i], tuple) else sent[i]) == b
                        for i, b in enumerate(literal)), f'Factory burst differs for {overhead.hex()} {extra}')
            matched += 1
    return matched, checked, refused


def check_delays(f, c, count):
    """Check register fields and refusals, comparing valid words to the SDK when supplied."""
    if f is not None:
        setter = f.slot('gpon_eqd_set')
    rng = random.Random(2)
    matched = refused = 0
    # The register holds seven whole frames plus a fraction of the eighth.
    limit = 8 * 155520 - 37120
    eqd = [0, 1, 71652, 118399, 118400, 227172, 1206000, limit - 1, limit, 0xffffffff]
    pre = [0, 7, 4710, 4711, 4712, 4713, 4714, 4715, 65535, 1 << 24, (1 << 24) + 4714]
    eqd.extend(rng.randrange(limit) for _ in range(4 * count))
    pre.extend(rng.randrange(1 << 16) for _ in range(4 * count))
    for phase, samples in ((3, pre), (4, pre), (5, eqd)):
        for sample in samples:
            value = sample if phase == 5 else sample << 8
            out = ctypes.c_uint(0xffffffff)
            err = c.delay(phase, sample if phase == 5 else 0, sample if phase != 5 else 0,
                          ctypes.byref(out))
            if value >= limit:
                require(err == -errno.ERANGE and out.value == 0xffffffff,
                        f'O{phase} out-of-range delay {value} was not refused cleanly')
                refused += 1
                continue
            frames, bits = divmod(value + 37120, 155520)
            require(not err and out.value == (frames << 24 | bits), f'O{phase} delay {value} misencoded')
            if f is not None:
                f.regs = {0x705040: 0x9132}
                require(not f.call(setter, value, 0) and f.regs.get(0x705044) == out.value,
                        f'O{phase} factory delay {value} differs')
            matched += 1
    return matched, refused


def check_kernel(image, c, count):
    f = Factory(image)
    settings, lane = check_settings(f, c)
    fields = check_lane(f, c, lane)
    messages = check_messages(f, c)
    matched, checked, refused = check_bursts(f, c, count)
    delays, out_of_range = check_delays(f, c, count)
    return (f'{settings} MAC words, {messages} message words, {fields} lane fields, {matched} factory burst '
            f'headers and {delays} delays agree. {out_of_range} out-of-range delays refused. '
            f'{checked} wire headers checked, {refused} refused')


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--archive-root', type=Path, help='Local workspace with the work/ and private/ archives')
    parser.add_argument('--stock', action='store_true', help='Check the kernel of the local backup too')
    parser.add_argument('--timing-only', action='store_true',
                        help='Check burst headers and delays against the wire model without any kernel image')
    parser.add_argument('--count', type=int, default=20, help='Random orders of the OLT per kernel')
    opts = parser.parse_args()
    root = opts.archive_root
    if opts.count < 0:
        parser.error('--count must be nonnegative')
    if opts.timing_only and (root or opts.stock):
        parser.error('--timing-only cannot be combined with archive options')
    public = root/'work/uf-wifi-build/public-kernel.bin' if root else PUBLIC
    if not opts.timing_only and not public.is_file():
        parser.error(f'Missing public v4.11.1 kernel at {public}. Use --timing-only for the wire model alone.')
    with tempfile.TemporaryDirectory() as tmp:
        source, library = Path(tmp)/'mac.c', Path(tmp)/'mac.so'
        source.write_text(WRAPPER)
        subprocess.run(['cc', *INCLUDES, '-shared', '-fPIC', '-O2', '-Wall', '-Wextra', '-Werror',
                        source, '-o', library], check=True)
        c = ctypes.CDLL(str(library))
        if opts.timing_only:
            _, checked, refused = check_bursts(None, c, opts.count)
            delays, out_of_range = check_delays(None, c, opts.count)
            print(f'Wire model only: {checked} headers and {delays} delays agree. '
                  f'{refused} headers and {out_of_range} delays refused.')
        else:
            print('Public v4.11.1:', check_kernel(public.read_bytes(), c, opts.count))
        if opts.stock:
            backup = root/'private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin' if root else BACKUP
            with backup.open('rb') as f:
                print('Stock v4.0.4:', check_kernel(stock_kernel(f, SLOTS[0]), c, opts.count))
