"""Build/check the UF-WIFI legacy uImage containing a self-extracting MIPS kernel."""
from pathlib import Path
import hashlib
import lzma
import re
import struct
import subprocess
import sys
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from verify import check, verify_tree, verify_rootfs, read_cpio, get_initramfs

WORK = HERE.parents[1] / 'work/uf-wifi-build'
LINUX = WORK / 'linux-ap'
COMPACT = sys.argv[2:] == ['--compact']
OUTPUT = HERE/'compact' if COMPACT else HERE
IMAGE = OUTPUT / ('UF-WIFI-AP-compact.uImage' if COMPACT else 'UF-WIFI-AP-RAM.uImage')
TREE = OUTPUT / 'UF-WIFI-AP.dtb'
HEADER = struct.Struct('>7I4B32s')
NAME = b'UF-WIFI AP RAM ONLY'
LOAD = 0x81000000
KERNEL = 0x80100000
STAGING = 0x82000000


def sha(data):
    return hashlib.sha256(data).hexdigest()


def check_image(data, dtb, *, expected_name=NAME):
    if COMPACT:
        check(len(data)<=4*1024*1024, 'kernel partition size exceeded')
    check(len(data) > HEADER.size, 'truncated image')
    magic, hcrc, _, size, addr, entry, crc, os_, cpu, kind, comp, name = HEADER.unpack_from(data)
    check(magic == 0x27051956 and name.rstrip(b'\0') == expected_name, 'image identity')
    check(zlib.crc32(data[:4]+bytes(4)+data[8:64]) == hcrc, 'header CRC')
    payload = data[64:]
    check(len(payload) == size and zlib.crc32(payload) == crc, 'payload CRC')
    check((os_,cpu,kind,comp) == (5,5,2,0), 'Linux MIPS with its own decompressor')
    check(entry == addr == LOAD and addr + size + 6*1024*1024 < STAGING, 'RAM ranges')
    check(payload.endswith(dtb) and len(dtb) < 1024*1024, 'appended DTB')
    verify_tree(dtb, ap=True)
    wrapper = payload[:-len(dtb)]
    offset = wrapper.index(bytes.fromhex('fd377a585a0000016922de36'))
    decoder = lzma.LZMADecompressor(lzma.FORMAT_XZ, memlimit=160*1024*1024)
    kernel = decoder.decompress(wrapper[offset:], max_length=LOAD-KERNEL)
    check(decoder.eof and len(decoder.unused_data) in range(4,20), 'kernel XZ')
    tail = decoder.unused_data
    check(tail[:4] == struct.pack('<I',len(kernel)) and not any(tail[4:]), 'ZBOOT size footer')
    check(len(kernel)%32 == 0 and KERNEL+len(kernel)+len(dtb) < LOAD, 'DTB destination')
    config = zlib.decompress(kernel[kernel.index(b'IKCFG_ST\x1f\x8b')+8:],31).decode().splitlines()
    for feature in ('RTL960X','NET_DSA_RTL960X','NET_RTL960X_GMAC','BRIDGE','MAC80211',
                    'CFG80211_REQUIRE_SIGNED_REGDB','CFG80211_USE_KERNEL_REGDB_KEYS',
                    'MT7603E','MAC80211_DEBUGFS','PCIE_REALTEK','PHY_RTK_PCIEPHY',
                    'RD_XZ','MIPS_RAW_APPENDED_DTB','MIPS_CMDLINE_FROM_DTB','SERIAL_8250_CONSOLE'):
        check('CONFIG_'+feature+'=y' in config, feature)
    for feature in ('MTD','DEVMEM','MODULES'):
        check('# CONFIG_'+feature+' is not set' in config, feature)
    files = read_cpio(get_initramfs(kernel))
    verify_rootfs(files, ap=True)
    for line in (HERE/'radio.sha256').read_text().splitlines():
        digest, path = line.split()
        check(sha(files['lib/firmware/'+Path(path).name][1]) == digest, path)
    check(files['etc/config/wireless'][1] == (HERE/'wireless').read_bytes(), 'wireless settings')
    check(files['usr/bin/uf-ap'][1] == (HERE/'uf-ap').read_bytes(), 'AP controller')
    check(b"option disabled '1'" in files['etc/config/wireless'][1], 'initial RF state')
    check(b'option key ' not in files['etc/config/wireless'][1], 'embedded password')
    print(f'AP RAM check OK: {len(data)} bytes, Linux {len(kernel)} bytes, {len(files)} entries')
    print(f'RAM CRC32 {zlib.crc32(data):08x} | load/entry {entry:#x} | Linux {KERNEL:#x}')
    return kernel


def build(*, linux=LINUX, source_dtb=WORK/'ap.dtb', image_path=IMAGE, tree_path=TREE, name=NAME):
    wrapper = (linux/'arch/mips/boot/vmlinuz.bin').read_bytes()
    dtb = source_dtb.read_bytes()
    elf = linux/'vmlinuz'
    check(int.from_bytes(elf.read_bytes()[24:28],'big') == LOAD, 'zboot entry')
    sections = subprocess.check_output(['readelf','-SW',elf],text=True)
    match = re.search(r'\.appended_dtb\s+NOBITS\s+([0-9a-f]+)',sections)
    check(match and int(match[1],16) == LOAD+len(wrapper), 'wrapper DTB symbol')
    payload = wrapper + dtb
    header = HEADER.pack(0x27051956,0,1797619815,len(payload),LOAD,LOAD,zlib.crc32(payload),5,5,2,0,name)
    image = header[:4]+struct.pack('>I',zlib.crc32(header))+header[8:]+payload
    raw = check_image(image,dtb,expected_name=name)
    check(raw == (linux/'arch/mips/boot/compressed/vmlinux.bin').read_bytes(), 'kernel mismatch')
    symbols = {p[2]:int(p[0],16) for line in (linux/'System.map').read_text().splitlines()
               if len(p:=line.split())==3 and p[2] in ('_text','__appended_dtb','_end','kernel_entry')}
    check(symbols['_text']==KERNEL and symbols['__appended_dtb']==KERNEL+len(raw), 'kernel DTB')
    check(symbols['_end']<LOAD, 'kernel overlap')
    command = (linux/'arch/mips/boot/compressed/.head.o.cmd').read_text()
    target = int(re.search(r'KERNEL_ENTRY=(0x[0-9a-f]+)',command)[1],16) & 0xffffffff
    check(target == symbols['kernel_entry'], 'kernel entry')
    image_path.parent.mkdir(exist_ok=True)
    image_path.write_bytes(image)
    tree_path.write_bytes(dtb)
    (image_path.parent/'SHA256SUMS').write_text(f'{sha(image)}  {image_path.name}\n{sha(dtb)}  {tree_path.name}\n')


if __name__ == '__main__':
    if sys.argv[1:] in (['build'], ['build','--compact']):
        build()
    elif sys.argv[1:] in (['verify'], ['verify','--compact']):
        expected = ''.join(f'{sha(p.read_bytes())}  {p.name}\n' for p in (IMAGE,TREE))
        check((OUTPUT/'SHA256SUMS').read_text() == expected, 'SHA256')
        check_image(IMAGE.read_bytes(),TREE.read_bytes())
    else:
        sys.exit('Usage: image.py build|verify [--compact]')
