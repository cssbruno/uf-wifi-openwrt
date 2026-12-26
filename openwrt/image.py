"""Build/check the UF-WIFI legacy uImage containing a self-extracting MIPS kernel."""
from pathlib import Path
import hashlib
import lzma
import re
import struct
import subprocess
import sys
import zlib

from verify import check, verify_tree, verify_rootfs, read_cpio, get_initramfs

HERE = Path(__file__).resolve().parent
IMAGE = HERE / 'UF-WIFI-RAM.uImage'
TREE = HERE / 'UF-WIFI.dtb'
WIFI = HERE / 'wifi'
HEADER = struct.Struct('>7I4B32s')
NAME = b'UF-WIFI GPON MONITOR V3 RAM'
LOAD = 0x81000000
KERNEL = 0x80100000
STAGING = 0x82000000


def sha(data):
    return hashlib.sha256(data).hexdigest()


def kernel_notes(kernel):
    """Locate the pinned MIPS .notes section, including its GNU build ID.

    Linux exports the whole section in /sys/kernel/notes. Cross-check its
    exact boundaries against the linker symbols on every image build.
    """
    gnu = struct.pack('>III4s', 4, 20, 3, b'GNU')
    linux = (struct.pack('>III8sI', 6, 4, 0x101, b'Linux', 0) +
             struct.pack('>III8sI', 6, 1, 0x100, b'Linux', 0))
    # The initramfs can also contain GNU build IDs. Require the pair of
    # Linux notes immediately following the kernel's own ID.
    end = kernel.find(linux)
    pos = end - len(gnu) - 20
    check(pos >= 0 and pos % 4 == 0 and kernel.find(linux, end+1) < 0,
          'Missing or ambiguous Linux notes')
    check(kernel.startswith(gnu, pos) and any(kernel[end-20:end]), 'Unexpected MIPS kernel notes')
    return kernel[pos:end+len(linux)]


def check_image(data, dtb):
    check(len(data) <= 4 * 1024 * 1024, 'RAM image size limit exceeded')
    check(len(data) > HEADER.size, 'truncated image')
    magic, hcrc, _, size, addr, entry, crc, os_, cpu, kind, comp, name = HEADER.unpack_from(data)
    check(magic == 0x27051956 and name.rstrip(b'\0') == NAME, 'image identity')
    check(zlib.crc32(data[:4]+bytes(4)+data[8:64]) == hcrc, 'header CRC')
    payload = data[64:]
    check(len(payload) == size and zlib.crc32(payload) == crc, 'payload CRC')
    check((os_,cpu,kind,comp) == (5,5,2,0), 'Linux MIPS with its own decompressor')
    check(entry == addr == LOAD and addr + size + 6*1024*1024 < STAGING, 'RAM ranges')
    check(payload.endswith(dtb) and len(dtb) < 1024*1024, 'appended DTB')
    verify_tree(dtb)
    wrapper = payload[:-len(dtb)]
    offset = wrapper.index(bytes.fromhex('fd377a585a0000016922de36'))
    decoder = lzma.LZMADecompressor(lzma.FORMAT_XZ, memlimit=160*1024*1024)
    kernel = decoder.decompress(wrapper[offset:], max_length=LOAD-KERNEL)
    check(decoder.eof and len(decoder.unused_data) in range(4,20), 'kernel XZ')
    tail = decoder.unused_data
    check(tail[:4] == struct.pack('<I',len(kernel)) and not any(tail[4:]), 'ZBOOT size footer')
    check(len(kernel)%32 == 0 and KERNEL+len(kernel)+len(dtb) < LOAD, 'DTB destination')
    config = set(zlib.decompress(kernel[kernel.index(b'IKCFG_ST\x1f\x8b')+8:],31).decode().splitlines())
    for feature in ('RTL9607C_GPON_MONITOR','DEBUG_FS','RTL960X','NET_DSA_RTL960X','NET_RTL960X_GMAC','BRIDGE','MAC80211',
                    'CFG80211_REQUIRE_SIGNED_REGDB','CFG80211_USE_KERNEL_REGDB_KEYS',
                    'MT7603E','MAC80211_DEBUGFS','PCIE_REALTEK','PHY_RTK_PCIEPHY','VLAN_8021Q',
                    'RD_XZ','MIPS_RAW_APPENDED_DTB','MIPS_CMDLINE_FROM_DTB','SERIAL_8250_CONSOLE'):
        check('CONFIG_'+feature+'=y' in config, feature)
    for feature in ('MTD','DEVMEM','MODULES','GPIO_SYSFS','GPIO_CDEV','I2C_CHARDEV'):
        check('# CONFIG_'+feature+' is not set' in config, feature)
    check(b'UF-WIFI GPON monitor ready' in kernel and b'uf_gtc\0' in kernel, 'Driver not linked')
    check(all(tag in kernel for tag in (b'uf_switch_irq\0', b'uf-wifi-link-test\0',
          b'uf-wifi-gtc\0', b'UF-WIFI switch IRQ %d mapped')), 'Missing switch IRQ driver')
    check(b'rtl9607c-onu-v1 serial=' in kernel and
          all(name+b'\0' in kernel for name in (b'onu_identity', b'onu_profile', b'onu_storage', b'onu_optics', b'onu_status', b'onu_test', b'onu_preflight',
                                                b'onu_loopback', b'onu_channel', b'onu_vlans', b'onu_service',
                                                b'onu_binding', b'onu_guard', b'onu_dma', b'onu_data', b'onu_ingress', b'onu_wan', b'onu_gtc'))
          and b'Simulated O1-O5' in kernel and b'controller_state_code=unavailable' in kernel,
          'Missing native pon0 driver')
    check(b'rst_done=%u soft_rst=%u\n' in kernel, 'Missing reset fields')
    check(b'uf_startup\0' in kernel and b'sds0_mode=0x%02x rst_done=%u soft_rst=%u\n' in kernel,
          'Missing GPON startup check')
    check(b'UF-WIFI GPIO mask confirmed 0x%08x' in kernel, 'Missing GPIO guard')
    check(b'ben_force_mode=%u ben_force_value=%u txdis_delay=%u\n' in kernel and
          b'opt_los_force=%u opt_los_value=%u opt_los_inv=%u cdr_los_inv=%u\n' in kernel,
          'Missing burst or loss override fields')
    for endpoint in (b'uf_tx_mux', b'uf_tx_gpio', b'uf_sds_clock', b'uf_sds_tx'):
        check(endpoint+b'\0' in kernel, 'Missing read-only control endpoint')
    check(b'pinmux-select\0' not in kernel, 'Pinmux override present')
    files = read_cpio(get_initramfs(kernel))
    verify_rootfs(files)
    from luci.package import LOCAL, OFFICIAL
    check(OFFICIAL <= files.keys(), 'Missing LuCI runtime')
    for path, local in LOCAL.items():
        check(files[path][1] == (HERE/'luci'/local).read_bytes(), 'LuCI module '+path)
    mode, cli, _ = files['usr/bin/uf-gpon']
    check(cli == (HERE/'gpon/uf-gpon').read_bytes() and mode & 0o111, 'GPON CLI')
    network = (HERE/'network').read_bytes()
    vlan = (b"config interface 'gpon_wan'\n option device 'pon0.600'\n"
            b" option proto 'none'\n option auto '0'\n")
    check(network.endswith(vlan) and b'pon0' not in network[:-len(vlan)] and
          files['etc/rc.local'][1] == (HERE/'gpon/rc.local').read_bytes() and
          b'sh /etc/rc.local' in files['etc/init.d/done'][1], 'Isolated WAN VLAN 600')
    check(b'/sys/class/net/pon0' in cli and b'/bin/diag' not in cli and
          'usr/bin/onu-id' not in files,
          'Expected native-only GPON settings and an isolated pon0')
    mode, simulator, _ = files['usr/bin/uf-reset-test']
    expected = (HERE/'gpon/reset.sha256').read_text().split()[0]
    check(mode & 0o111 and sha(simulator) == expected, 'RAM reset test')
    check(files['usr/share/uf-wifi/ufiber.uc'][1] == (HERE/'gpon/ufiber.uc').read_bytes(), 'GPON service')
    mode, identity, _ = files['usr/bin/uf-id']
    check(mode & 0o111 and identity == (HERE/'uf-id').read_bytes(), 'Identity editor')
    check([s.strip() for s in network.splitlines() if s.strip().startswith(b'list ports ')] ==
          [f"list ports 'lan{i}'".encode() for i in range(1, 5)] and b"'wan'" not in network and
          all(files[path][1] == network for path in ('etc/config/network', 'usr/share/uf-wifi/network')),
          'Default bridge and Ethernet WAN rollback template')
    check(not any(name == 'root/.uf-id' or name.startswith('root/.uf-id/') for name in files),
          'Embedded local identity')
    check(files['usr/bin/uf-check'][1] == (HERE/'uf-check').read_bytes(), 'Board summary')
    check(all(b'uf-gpon' not in body and b'ufiber.uc' not in body and b'uf-reset-test' not in body
              for path, (_,body,_) in files.items()
              if path.startswith(('etc/rc.d/', 'etc/init.d/'))), 'Automatic read')
    for line in (WIFI/'radio.sha256').read_text().splitlines():
        digest, path = line.split()
        check(sha(files['lib/firmware/'+Path(path).name][1]) == digest, path)
    for path in ('etc/config/wireless', 'usr/share/uf-wifi/wireless'):
        mode, profile, _ = files[path]
        check(profile == (WIFI/'wireless').read_bytes() and mode & 0o777 == 0o600, path)
    check(files['usr/bin/uf-ap'][1] == (WIFI/'uf-ap').read_bytes(), 'AP controller')
    check(b"option disabled '1'" in files['etc/config/wireless'][1], 'initial RF state')
    check(b'option key ' not in files['etc/config/wireless'][1], 'embedded password')
    print(f'UF-WIFI RAM check OK: {len(data)} bytes, Linux {len(kernel)} bytes, {len(files)} entries')
    print(f'RAM CRC32 {zlib.crc32(data):08x} | load/entry {entry:#x} | Linux {KERNEL:#x}')
    return kernel


def zboot_entry(elf):
    """Read e_entry from the big-endian ELF32 wrapper."""
    with elf.open('rb') as stream:
        stream.seek(24)
        return int.from_bytes(stream.read(4), 'big')


def build(linux, source_dtb, output):
    image_path = output / IMAGE.name
    tree_path = output / TREE.name
    wrapper = (linux/'arch/mips/boot/vmlinuz.bin').read_bytes()
    dtb = source_dtb.read_bytes()
    elf = linux/'vmlinuz'
    check(zboot_entry(elf) == LOAD, 'zboot entry')
    sections = subprocess.check_output(['readelf','-SW',elf],text=True)
    match = re.search(r'\.appended_dtb\s+NOBITS\s+([0-9a-f]+)',sections)
    check(match and int(match[1],16) == LOAD+len(wrapper), 'wrapper DTB symbol')
    payload = wrapper + dtb
    header = HEADER.pack(0x27051956,0,1797619815,len(payload),LOAD,LOAD,zlib.crc32(payload),5,5,2,0,NAME)
    image = header[:4]+struct.pack('>I',zlib.crc32(header))+header[8:]+payload
    raw = check_image(image,dtb)
    check(raw == (linux/'arch/mips/boot/compressed/vmlinux.bin').read_bytes(), 'kernel mismatch')
    symbols = {p[2]:int(p[0],16) for line in (linux/'System.map').read_text().splitlines()
               if len(p:=line.split())==3 and p[2] in ('_text','__appended_dtb','_end','kernel_entry',
                                                        '__start_notes','__stop_notes')}
    check(symbols['_text']==KERNEL and symbols['__appended_dtb']==KERNEL+len(raw), 'kernel DTB')
    first, last = (symbols[name] - KERNEL for name in ('__start_notes', '__stop_notes'))
    check(0 <= first < last <= len(raw) and raw[first:last] == kernel_notes(raw),
          'Unexpected kernel .notes boundaries')
    check(symbols['_end']<LOAD, 'kernel overlap')
    command = (linux/'arch/mips/boot/compressed/.head.o.cmd').read_text()
    target = int(re.search(r'KERNEL_ENTRY=(0x[0-9a-f]+)',command)[1],16) & 0xffffffff
    check(target == symbols['kernel_entry'], 'kernel entry')
    image_path.parent.mkdir(exist_ok=True)
    image_path.write_bytes(image)
    tree_path.write_bytes(dtb)
    (image_path.parent/'SHA256SUMS').write_text(f'{sha(image)}  {image_path.name}\n{sha(dtb)}  {tree_path.name}\n')


def verified_image():
    data, tree = IMAGE.read_bytes(), TREE.read_bytes()
    lines = f'{sha(data)}  {IMAGE.name}\n{sha(tree)}  {TREE.name}\n'
    check((HERE/'SHA256SUMS').read_text() == lines, 'SHA256 mismatch')
    return data, check_image(data, tree)


def verify():
    return verified_image()[0]


if __name__ == '__main__':
    if len(sys.argv) != 4:
        sys.exit('Use bash openwrt/build.sh to build the RAM image.')
    build(*map(Path, sys.argv[1:]))
