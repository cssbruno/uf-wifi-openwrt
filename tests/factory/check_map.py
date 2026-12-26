"""Offline check of switch-field layouts. Reads kernel slots only, never runs a vendor binary."""
from pathlib import Path
import argparse
import lzma
import re
import struct
import zlib
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

ROOT = Path(__file__).resolve().parents[2]
BACKUP = ROOT / 'private/stock-v4.0.4/UF-WIFI-32MiB-nor.bin'
PUBLIC = ROOT / 'work/uf-wifi-build/public-kernel.bin'
UIMAGE = struct.Struct('>7I4B32s')
DESC = struct.Struct('>6I')
FIELD = struct.Struct('>IHH')
# Each tuple gives array extent, then (least significant bit, width).
# Only the non-reserved fields needed by the monitor are required.
MAP = {
    0x108: (0, [(11,1), (3,3), (0,3)]),
    0x270: (2, [(0,5)]),
    0x40000: (0, [(13,1), (12,1)]),
    0x40030: (0, [(11,1), (10,1), (9,1), (8,1), (1,1), (0,1)]),
    0x40038: (0, [(11,1), (10,1), (9,1), (8,1)]),
    0x4003c: (0, [(4,3)]),
    0x40090: (0, [(14,1), (13,1), (12,1), (11,1), (10,1), (9,1), (8,1),
                  (6,2), (5,1), (3,2), (2,1)]),
    0x400a4: (0, [(16,1), (15,1), (14,1), (13,1), (12,1)]),
    0x400e4: (0, [(1,1), (0,1)]),
    0xf0a0bc: (0, [(6,1), (2,1)]),
    0xf020e8: (0, [(6,1), (2,1)]),
    0x10000: (0, [(16,16), (11,5), (0,4)]),
    0x200: (10, [(4,1)]),
    0x238: (10, [(4,1)]),
    0x27c: (0, [(9,11)]),
    0x70000c: (0, [(8,1), (0,1)]),
    0x700010: (0, [(0,32)]),
    0x701008: (0, [(3,1), (2,1), (1,1), (0,1)]),
    0x701010: (0, [(8,8), (0,4)]),
    0x701014: (0, [(11,1), (9,1), (6,2), (5,1), (4,1), (0,1)]),
    0x70101c: (0, [(10,1)]),
    0x701080: (0, [(5,1), (4,1), (0,1)]),
    0x705008: (0, [(7,1), (5,1), (2,1)]),
    0x705010: (0, [(8,8)]),
    0x705014: (0, [(15,1), (14,1), (11,1), (9,1), (0,1)]),
    0x705100: (0, [(4,1), (1,1), (0,1)]),
    0x705200: (0, [(1,1), (0,1)]),
    0x701040: (0, [(10,1), (8,1), (4,1), (3,1), (2,1), (1,1), (0,1)]),
    0x701048: (0, [(0,30)]),
    0x701180: (0, [(0,32)]),
    0x703010: (0, [(15,1), (14,1)]),
    0x703014: (0, [(0,30)]),
    0x703020: (0, [(15,1), (14,1), (7,1), (0,3)]),
    0x703024: (0, [(0,16)]),
}


def require(test, text):
    if not test:
        raise ValueError(text)


def stock_kernel(file, offset):
    file.seek(offset)
    header = file.read(UIMAGE.size)
    magic, crc, _, size, base, entry, checksum, os, arch, kind, comp, _ = UIMAGE.unpack(header)
    require(magic == 0x27051956 and 0 < size <= 0x400000-64 and
            (os,arch,kind,comp) == (5,5,2,3) and base == entry == 0x80000000,
            'Unexpected kernel header')
    require(zlib.crc32(header[:4]+bytes(4)+header[8:]) == crc, 'Header CRC')
    compressed = file.read(size)
    require(len(compressed) == size and zlib.crc32(compressed) == checksum, 'Kernel CRC')
    dec = lzma.LZMADecompressor(lzma.FORMAT_ALONE,memlimit=64<<20)
    kernel = dec.decompress(compressed, max_length=40<<20)
    require(dec.eof and not dec.unused_data, 'Incomplete LZMA stream')
    return kernel


def descriptor_base(kernel):
    # The model descriptor is the 5-field anchor for this switch-core table.
    anchor = struct.pack('>5I', 0x10000, 5, 0, 0, 0)
    hits = []
    for item in re.finditer(re.escape(anchor), kernel):
        # On both UF-WIFI releases SOFTWARE_RST precedes MODEL_NAME_INFO.
        start = item.start() - 154 * DESC.size
        if start < 0 or start % 4 or DESC.unpack_from(kernel, start)[0] != 0x108:
            continue
        found = set()
        for pos in range(start, min(start+4096*DESC.size,len(kernel)-DESC.size+1), DESC.size):
            reg,n,stride,first,last,ptr = DESC.unpack_from(kernel,pos)
            field_off = ptr-0x80000000
            if not (0 < n <= 128 and 0 <= field_off <= len(kernel)-n*FIELD.size):
                break
            if reg not in MAP:
                continue
            extent, needed = MAP[reg]
            shape = (0x200000 if extent else 0, 0, extent<<16)
            if reg in found or (stride,first,last) != shape:
                found.clear()
                break
            fields = [(lsb,width) for tag,lsb,width in
                      FIELD.iter_unpack(kernel[field_off:field_off+n*FIELD.size]) if tag]
            if not all(f in fields for f in needed):
                break
            found.add(reg)
        # A later duplicate still invalidates an otherwise complete table.
        if len(found) == len(MAP):
            hits.append(start)
    require(len(hits) == 1, 'Register layout absent or ambiguous')
    return hits[0]


def check_map(kernel):
    descriptor_base(kernel)
    return len(MAP)


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('--stock',action='store_true',help='Also check the two private v4.0.4 kernel slots')
    args=p.parse_args()
    print('Public kernel, matching register groups:',check_map(PUBLIC.read_bytes()))
    if args.stock:
        require(BACKUP.stat().st_size==32<<20,'Wrong NOR size')
        with BACKUP.open('rb') as file:
            a = stock_kernel(file,0x80000)
            b = stock_kernel(file,0x80000+0x400000+0xbb0000)
            require(a==b,'The two kernel images differ')
            print('Stock k0 and k1 agree, matching register groups:',check_map(a))


if __name__=='__main__':
    main()
