"""Assemble and verify a *RAM-only* legacy MIPS Linux uImage for serial testing."""
from pathlib import Path
import os, subprocess, re, hashlib, struct, lzma, zlib
out=Path(os.environ['UF_OUTPUT'])
root=Path(os.environ['ROOT'])
linux=root/'linux-6.18.68'
elf=linux/'vmlinux'
raw=root/'vmlinux.bin'
tool=os.environ['CROSS_COMPILE']
config=(linux/'.config').read_text()
for line in ('# CONFIG_MTD is not set','# CONFIG_MODULES is not set','CONFIG_RTL960X=y','CONFIG_RD_XZ=y','CONFIG_MIPS_RAW_APPENDED_DTB=y','CONFIG_NET_RTL960X_GMAC=y','CONFIG_NET_DSA_RTL960X=y'):
    assert line in config.splitlines(), line
subprocess.run([tool+'objcopy','-O','binary','-R','.reginfo','-R','.notes','-R','.note','-R','.comment','-R','.mdebug','-R','.note.gnu.build-id','-S',elf,raw],check=True)
syms=subprocess.check_output([tool+'nm',elf],text=True)
def sym(name):
    return int(re.search(r'^([0-9a-f]+) . '+name+'$',syms,re.M)[1],16)
load,entry,append=map(sym,['_text','kernel_entry','__appended_dtb'])
assert entry == int.from_bytes(elf.read_bytes()[24:28],'big')
assert load == 0x80100000 and load < entry < append
kernel=raw.read_bytes()
assert len(kernel)==append-load, (len(kernel),append-load)
dtb=(out/'UF-WIFI.dtb').read_bytes()
assert dtb[:4]==bytes.fromhex('d00dfeed') and int.from_bytes(dtb[4:8],'big')==len(dtb)
assert b'ubnt,uf-wifi\0' in dtb and b'realtek,rtl9607c-soc\0' in dtb
cpio=(root/'ram.cpio.xz').read_bytes()
assert cpio in kernel
archive=lzma.decompress(cpio)
for path in (b'init', b'bin/busybox', b'sbin/procd',b'sbin/init',b'etc/config/network',b'usr/bin/uf-check',b'lib/ld-musl-mips-sf.so.1',b'dev/console'):
    assert path+b'\0' in archive, path
for path in (b'sbin/sysupgrade',b'sbin/mtd',b'usr/sbin/dropbear',b'usr/sbin/dnsmasq'):
    assert path+b'\0' not in archive
payload=kernel+dtb
assert len(payload)<8*1024*1024
stream=lzma.compress(payload,format=lzma.FORMAT_ALONE,filters=[dict(id=lzma.FILTER_LZMA1,dict_size=1<<23,lc=3,lp=0,pb=2)])
# U-Boot 2011 expects an explicit uncompressed size in the LZMA-alone header.
stream=stream[:5]+struct.pack('<Q',len(payload))+stream[13:]
header=struct.pack('>7I4B32s',0x27051956,0,1797619815,len(stream),load,entry,zlib.crc32(stream),5,5,2,3,b'UF-WIFI RAM TEST ONLY')
image=out/'UF-WIFI-RAM-ONLY.uImage'
image.write_bytes(header[:4]+struct.pack('>I',zlib.crc32(header))+header[8:]+stream)
b=image.read_bytes()
assert zlib.crc32(b[:4]+bytes(4)+b[8:64])==int.from_bytes(b[4:8],'big')
assert zlib.crc32(b[64:])==int.from_bytes(b[24:28],'big')
assert lzma.decompress(b[64:],format=lzma.FORMAT_ALONE)==payload
(out/'SHA256SUMS').write_text(''.join(hashlib.sha256(p.read_bytes()).hexdigest()+'  '+p.name+'\n' for p in (image,out/'UF-WIFI.dtb')))
print('Header, CRCs, LZMA roundtrip, embedded cpio, ELF entry and DTB offset passed')
print(f'RAM only: {len(b)} bytes, expands to {len(payload)} bytes, load {load:#x}, entry {entry:#x}')
