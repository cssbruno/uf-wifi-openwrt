"""Small MIPS32 big-endian interpreter for functions of the archived factory kernel.

It reads the image as data on the PC. Nothing is loaded or executed natively.
Every register access of the routine ends in a hook of the caller.
"""
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

BASE = 0x80000000
END = 0xdead0000
MASK = 0xffffffff


def signed(value, bits=32):
    value &= (1 << bits) - 1
    return value - (1 << bits) if value >> (bits - 1) else value


class Interp:
    """hooks: address -> function(registers) returning the result."""

    def __init__(self, image):
        self.image, self.memory, self.hooks = image, {}, {}

    def byte(self, at):
        at &= MASK
        if at in self.memory:
            return self.memory[at]
        return self.image[at-BASE] if 0 <= at-BASE < len(self.image) else 0

    def load(self, at, size):
        return int.from_bytes(bytes(self.byte(at+i) for i in range(size)), 'big')

    def store(self, at, value, size):
        for i in range(size):
            self.memory[(at+i) & MASK] = value >> 8*(size-1-i) & 255

    def call(self, pc, *args, limit=300000, preset=None):
        r = [0]*32
        r[29], r[31] = (preset or {}).get(29, 0x90000000), END
        for i, value in enumerate(args):
            if i < 4:
                r[4+i] = value & MASK
            else:
                self.store(r[29]+4*i, value, 4)
        for number, value in (preset or {}).items():
            r[number] = value
        pc |= BASE
        following, hi, lo = pc+4, 0, 0
        for _ in range(limit):
            if pc == END:
                return signed(r[2])
            if pc in self.hooks:
                r[2] = self.hooks[pc](r) & MASK
                pc, following = r[31], r[31]+4
                continue
            code = self.load(pc, 4)
            here, pc, following = pc, following, following+4
            op, rs, rt, rd, sh, fn = (code >> 26, code >> 21 & 31, code >> 16 & 31,
                                      code >> 11 & 31, code >> 6 & 31, code & 63)
            imm, a, b = signed(code, 16), r[rs], r[rt]
            out = target = None
            if op == 0:
                if fn in (0, 2, 3, 4, 6, 7):
                    n = sh if fn < 4 else a & 31
                    out = rd, (b << n if fn & 3 == 0 else b >> n if fn & 3 == 2 else signed(b) >> n)
                elif fn in (8, 9):
                    target = a
                    out = (rd, here+8) if fn == 9 else None
                elif fn in (10, 11):
                    out = (rd, a) if (b == 0) == (fn == 10) else None
                elif fn == 16:
                    out = rd, hi
                elif fn == 18:
                    out = rd, lo
                elif fn in (24, 25):
                    product = signed(a)*signed(b) if fn == 24 else a*b
                    lo, hi = product & MASK, product >> 32 & MASK
                elif fn == 26:
                    n, d = signed(a), signed(b)
                    lo = abs(n)//abs(d)*(1 if (n < 0) == (d < 0) else -1) if d else 0
                    lo, hi = lo & MASK, n-lo*d & MASK
                elif fn == 27:
                    lo, hi = (a//b, a % b) if b else (0, 0)
                elif fn in (33, 35, 36, 37, 38, 39, 42, 43):
                    out = rd, {33: a+b, 35: a-b, 36: a & b, 37: a | b, 38: a ^ b, 39: ~(a | b),
                               42: signed(a) < signed(b), 43: a < b}[fn]
                elif fn not in (15, 52):
                    raise ValueError(f'Unknown operation {code:08x} at {here:08x}')
            elif op == 1:
                if (signed(a) < 0) == (rt & 1 == 0):
                    target = here+4+4*imm
            elif op in (2, 3):
                target = here & 0xf0000000 | (code & 0x3ffffff) << 2
                out = (31, here+8) if op == 3 else None
            elif op in (4, 5, 6, 7, 20, 21):
                taken = {4: a == b, 5: a != b, 6: signed(a) <= 0, 7: signed(a) > 0}[op & 7]
                if taken:
                    target = here+4+4*imm
                elif op >= 20:
                    pc, following = pc+4, pc+8
            elif 8 <= op <= 15:
                low = imm & 0xffff
                out = rt, {8: a+imm, 9: a+imm, 10: signed(a) < imm, 11: a < (imm & MASK),
                           12: a & low, 13: a | low, 14: a ^ low, 15: low << 16}[op]
            elif op == 28 and fn == 2:
                out = rd, signed(a)*signed(b)
            elif op == 31 and fn == 0:
                out = rt, a >> sh & (1 << rd+1)-1
            elif op == 31 and fn == 4:
                field = (1 << rd-sh+1)-1 << sh
                out = rt, b & ~field | a << sh & field
            elif op == 31 and fn == 32 and sh in (16, 24):
                out = rd, signed(b, 8 if sh == 16 else 16)
            elif op in (32, 33, 35, 36, 37):
                size = {0: 1, 1: 2, 3: 4}[op & 3]
                value = self.load(a+imm, size)
                out = rt, value if op > 33 else signed(value, 8*size)
            elif op in (34, 38, 42, 46):
                at = a+imm & MASK
                n = 4-(at & 3) if op & 7 == 2 else (at & 3)+1
                at, low = (at, 32-8*n) if op & 7 == 2 else (at & ~3, 0)
                if op < 40:
                    out = rt, b & ~(((1 << 8*n)-1) << low) | self.load(at, n) << low
                else:
                    self.store(at, b >> low, n)
            elif op in (40, 41, 43):
                self.store(a+imm, b, {40: 1, 41: 2, 43: 4}[op])
            else:
                raise ValueError(f'Unknown instruction {code:08x} at {here:08x}')
            if target is not None:
                following = target & MASK
            if out and out[0]:
                r[out[0]] = out[1] & MASK
        raise ValueError('The factory routine did not return')
