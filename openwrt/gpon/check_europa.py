"""Offline ELF checks of the factory optical module. No target or executable loading."""
from pathlib import Path
import re
import subprocess
import tempfile

from check_map import require
from check_init import expect, unique


def inspect_object(module):
    """Only function-local relocation metadata and call sites in ELF32 (MSB) MIPS."""
    require(module[:6] == b'\x7fELF\x01\x02' and module[16:20]==b'\0\1\0\10', 'Expected ELF32 MIPS object')
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/'europa.ko'
        path.write_bytes(module)
        out = subprocess.run(['readelf','-W','-S','-s','-r',str(path)], capture_output=True,
                             check=True, timeout=10,env={'PATH':'/usr/bin:/bin','LC_ALL':'C'}).stdout
    def function(name):
        pat = rb'(?m)^\s*\d+: ([\da-f]+)\s+(\d+) FUNC\s+\w+\s+\w+\s+(\d+) '+name+rb'$'
        addr, size, section = unique(re.findall(pat,out), name.decode())
        require(int(section)==int(index),'Unexpected code section')
        start = int(addr,16)
        require(start+int(size)<=len(text),'Function outside .text')
        return start

    pattern = rb'(?m)^\s*\[\s*(\d+)\] \.text\s+PROGBITS\s+\w+\s+([\da-f]+)\s+([\da-f]+)\s'
    index, off, size = unique(re.findall(pattern,out),'ELF .text')
    start = int(off,16)
    text = module[start:start+int(size,16)]
    require(len(text) == int(size,16), 'Truncated .text')
    relocs = {}
    section = None
    for line in out.splitlines():
        if line.startswith(b"Relocation section '"):
            section = line.split(b"'")[1]
        fields = line.split()
        if section in (b'.rel.text',b'.rel.init.text') and len(fields)==5 and fields[2]==b'R_MIPS_LO16':
            key = (section,int(fields[0],16))
            require(key not in relocs,'Ambiguous relocation')
            relocs[key]=fields[4]
    def require_ref(offset, name):
        require(relocs.get((b'.rel.text',offset))==name,'Unexpected reference '+name.decode())

    init = [name for (sec,_),name in sorted(relocs.items()) if sec==b'.rel.init.text']
    keys = [b'europa_load_config_file', b'apollo_init', b'europa_init', b'ldd_mapper_init']
    require([name for name in init if name in keys]==keys,'Unexpected init references')
    a = function(b'apollo_init')
    for offset,name in ((0x2c,b'rtl8290_gpio_init'), (0x34,b'TXDIS_PIN'), (0x4c,b'TXPWR_PIN'),
                        (0x60,b'I2C_PORT'), (0x74,b'rtl8290_i2c_init')):
        require_ref(a+offset,name)
    # Each parameter is loaded in the delay slot of a call through the same helper.
    for delta in (0x30,0x48):
        expect(text,a+delta,0x0220f809,0x93040000)
    g = function(b'rtl8290_gpio_init')
    for delta,name in ((0x14,b'rtk_gpio_mode_set'),(0x2c,b'rtk_gpio_state_set'),
                       (0x44,b'rtk_gpio_databit_set')):
        require_ref(g+delta,name)
        expect(text,g+delta+4,0x0300f809)
    expect(text,g+0x10,0x24050001)
    expect(text,g+0x1c,0x00808021)
    expect(text,g+0x28,0x02002021)
    expect(text,g+0x34,0x24050001)
    expect(text,g+0x40,0x02002021)
    expect(text,g+0x4c,0x2821)
    # This proves a shared software argument only. No inference of physical polarity.
    return 'RTL8290 helper for TXDIS and TXPWR: mode 1, GPIO enable 1, data 0. Electrical polarity unknown.'
