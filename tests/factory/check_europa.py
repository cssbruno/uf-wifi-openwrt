"""Offline ELF checks of the factory optical module. No target or executable loading."""
import hashlib
from pathlib import Path
import re
import subprocess
import tempfile
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

from check_map import require
from check_init import branch, expect, unique, word


# The stock symbol is local, and the two newer objects lack its name.
# Compare the full function before using the stock interpretation on either.
DISABLE_SIZE = 276
DISABLE_SHA256 = 'e6fbe00b7b0d46437307362519e40579ce995829b3b32b9815d1662ee7f6f640'


def check_power_path(text, power, monitor, ref, hi):
    """Pin the caller, both result stores, the early return and the setter paths."""
    # Two compiler layouts preserve the second and third output pointers
    # in different saved registers. Match the MIPS delay slots as well.
    if word(text, power+0x80) >> 16 == 0x3c18:
        site = power+0x84
        expect(text, power+0x38, 0x00a08821, 0x00c09021)
        expect(text, site+16, 0x24020002, 0xae200000, 0xae400000)
        end, setter, invoke = power+0xc4, power+0xe8, 0x0280f809
    else:
        site = power+0x88
        expect(text, power+0x3c, 0x00a08021, 0x00c08821)
        expect(text, site+16, 0x3c140000, 0xae000000, 0xae200000)
        end, setter, invoke = power+0xcc, power+0x100, 0x02a0f809
    hi(site-4, b'.text')
    ref(site, b'.text')
    upper, lower = word(text, site-4), word(text, site)
    require(upper >> 16 == 0x3c18 and lower >> 16 == 0x2718, 'Unexpected helper load')
    target = ((upper & 0xffff) << 16) + ((lower & 0xffff) ^ 0x8000) - 0x8000
    require(target >= 0 and target+DISABLE_SIZE <= len(text) and not target % 4,
            'Invalid disable helper')
    expect(text, site+4, 0x0300f809, 0)
    require(branch(text, site+12, 0x1040) == end+12, 'Unexpected zero result branch')
    expect(text, end, 0x00001021, 0x03e00008)
    ref(setter, b'drv_setAsicRegBits')
    expect(text, setter+4, invoke)
    hi(monitor+0x14, b'setReg')
    ref(monitor+0x1c, b'setReg')
    expect(text, monitor+0x14, 0x3c100000, 0x00808821, 0x26100000)
    expect(text, monitor+0x24, 0x0200f809)
    return target


def check_disable_helper(text, target, ref, hi):
    body = text[target:target+DISABLE_SIZE]
    require(hashlib.sha256(body).hexdigest() == DISABLE_SHA256, 'Unrecognized TX disable helper')
    hi(target+0xc, b'drv_getAsicRegBits')
    ref(target+0x10, b'drv_getAsicRegBits')
    # The predicate can return true after just three register field reads.
    # It makes no independent optical measurement.
    for offset in (0x1c, 0x2c, 0x3c, 0x7c, 0x8c, 0x9c, 0xdc, 0xec):
        expect(body, offset, 0x0200f809)
    require(branch(body, 0x4c, 0x1058) == 0x74 and branch(body, 0x58, 0x1058) == 0x78,
            'Unexpected disable predicate')
    expect(body, 0x68, 0x24020001, 0x03e00008)


def inspect_object(module):
    """Only function-local relocation metadata and call sites in ELF32 (MSB) MIPS."""
    require(module[:6] == b'\x7fELF\x01\x02' and module[16:20]==b'\0\1\0\10', 'Expected ELF32 MIPS object')
    with tempfile.TemporaryDirectory() as tmp:
        path = Path(tmp)/'europa.ko'
        path.write_bytes(module)
        out = subprocess.run(['readelf','-W','-S','-s','-r',str(path)], capture_output=True,
                             check=True, timeout=10,env={'PATH':'/usr/bin:/bin','LC_ALL':'C'}).stdout
    def function(name, minimum):
        pat = rb'(?m)^\s*\d+: ([\da-f]+)\s+(\d+) FUNC\s+\w+\s+\w+\s+(\d+) '+name+rb'$'
        addr, size, section = unique(re.findall(pat,out), name.decode())
        require(int(section)==int(index),'Unexpected code section')
        start = int(addr,16)
        require(minimum <= int(size) <= len(text) - start, 'Unexpected function extent: '+name.decode())
        return start

    pattern = rb'(?m)^\s*\[\s*(\d+)\] \.text\s+PROGBITS\s+\w+\s+([\da-f]+)\s+([\da-f]+)\s'
    index, off, size = unique(re.findall(pattern,out),'ELF .text')
    start = int(off,16)
    text = module[start:start+int(size,16)]
    require(len(text) == int(size,16), 'Truncated .text')
    relocs, high = {}, {}
    section = None
    for line in out.splitlines():
        if line.startswith(b"Relocation section '"):
            section = line.split(b"'")[1]
        fields = line.split()
        if (section in (b'.rel.text',b'.rel.init.text') and len(fields)==5 and
                fields[2] in (b'R_MIPS_LO16', b'R_MIPS_HI16')):
            entries = high if fields[2] == b'R_MIPS_HI16' else relocs
            key = (section,int(fields[0],16))
            require(key not in entries,'Ambiguous relocation')
            entries[key]=fields[4]
    def require_ref(offset, name):
        require(relocs.get((b'.rel.text',offset))==name,'Unexpected reference '+name.decode())
    def require_hi(offset, name):
        require(high.get((b'.rel.text',offset))==name,'Unexpected upper reference '+name.decode())

    init = [name for (sec,_),name in sorted(relocs.items()) if sec==b'.rel.init.text']
    keys = [b'europa_load_config_file', b'apollo_init', b'europa_init', b'ldd_mapper_init']
    require([name for name in init if name in keys]==keys,'Unexpected init references')
    a = function(b'apollo_init', 0x78)
    for offset,name in ((0x2c,b'rtl8290_gpio_init'), (0x34,b'TXDIS_PIN'), (0x4c,b'TXPWR_PIN'),
                        (0x60,b'I2C_PORT'), (0x74,b'rtl8290_i2c_init')):
        require_ref(a+offset,name)
    # Each parameter is loaded in the delay slot of a call through the same helper.
    for delta in (0x30,0x48):
        expect(text,a+delta,0x0220f809,0x93040000)
    g = function(b'rtl8290_gpio_init', 0x50)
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
    # Pin the layout used by the two-copy offline reader. The third
    # initialization call receives length byte 512 and data at 513.
    param = function(b'parameter_init', 0xcc)
    require_ref(param+0x58, b'ddmi_a0_init')
    require_ref(param+0x60, b'flash_data')
    require_ref(param+0x70, b'flash_data')
    require_ref(param+0x74, b'ddmi_a2_init')
    expect(text, param+0x5c, 0x0300f809, 0x26250000)
    expect(text, param+0x70, 0x24a50100, 0x27180000, 0x0300f809, 0x26310000)
    require_ref(param+0x7c, b'flash_data')
    require_ref(param+0x90, b'patch_code_a4_init')
    require_ref(param+0x98, b'flash_data')
    expect(text, param+0x84, 0x92250200)
    expect(text, param+0x94, 0x0300f809, 0x24c60201)
    # APC values are three unsigned bytes at 1346, in P0, P1, Pavg order.
    # Validate the flash branch independently of its separate default path.
    require_ref(param+0xbc, b'flash_data')
    require_ref(param+0xc0, b'apc_power_init')
    expect(text, param+0xbc, 0x24a50542, 0x27390000)
    expect(text, param+0xc8, 0x03200008)
    apc = function(b'apc_power_init', 0xd8)
    expect(text, apc+0x14, 0x24020001)
    expect(text, apc+0x1c, 0x10820024, 0x00a0c021)
    expect(text, apc+0xb0, 0x90a50000, 0x3c100000, 0x93070002, 0xa6050000, 0x93060001)
    for delta, op, name in ((0xbc,0xa6050000,b'apc_dcl_P0'), (0xcc,0xa6460000,b'apc_dcl_P1'),
                            (0xd4,0xa6270000,b'apc_dcl_Pavg')):
        expect(text, apc+delta, op)
        require_ref(apc+delta, name)
    for obj, length in ((b'local_a4_reg',125), (b'flash_data',2000)):
        pat = rb'(?m)^\s*\d+: [\da-f]+\s+(\d+) OBJECT\s+GLOBAL\s+DEFAULT\s+\d+ '+obj+rb'$'
        require(int(unique(re.findall(pat, out), obj.decode())) == length, 'Unknown object size')
    # Verify the 8-bit I2C device selectors and the common read helper.
    get = function(b'getReg', 0xc0)
    require_ref(get+0x54, b'rtk_i2c_read')
    expect(text, get+0x58, 0x0300f809, 0x27a70010)
    expect(text, get+0x98, 0x24050051, 0x2606fe00, 0x30c6ffff, 0x2cd80100,
           0x1700ffe7, 0x24050054, 0x2606fd00, 0x30c6ffff)
    expect(text, get+0xbc, 0x24050055)
    require_ref(function(b'drv_getAsicRegBits', 0x48)+0x44, b'getReg')
    # Both registers are in the direct 0x55 bank. Match the two masked
    # comparisons and their retry branches, including MIPS delay slots.
    power_on = function(b'rtl8290_powerOnStatus_get', 0x9c)
    require_ref(power_on+0x2c, b'drv_getAsicRegBits')
    expect(text, power_on+0x34, 0x241300c0)
    expect(text, power_on+0x40, 0x24040383, 0x240500ff, 0x0220f809, 0x27a60010,
           0x97b80010, 0x2610ffff, 0x331800e0, 0x1713fff6, 0x3210ffff)
    expect(text, power_on+0x74, 0x24040301, 0x240500ff, 0x0220f809, 0x27a60010,
           0x97b80010, 0x2610ffff, 0x33180080, 0x1300fff6, 0x3210ffff, 0xae400000)
    for kind, reg in ((b'tx',0x166), (b'rx',0x168)):
        mon = function(b'ddmi_diagnostic_monitor_'+kind+b'_power', 0x38)
        require_ref(mon+0x1c, b'setReg')
        expect(text, mon+0x20, 0x24040000+reg, 0x0200f809, 0x7e253a00,
               0x322500ff, 0x0200f809, 0x24040001+reg)
    power = function(b'rtl8290_tx_power_get', 0xf0)
    if word(text, power+0x80) >> 16 != 0x3c18:
        function(b'rtl8290_tx_power_get', 0x108)
    target = check_power_path(text, power, function(b'ddmi_diagnostic_monitor_tx_power', 0x38),
                              require_ref, require_hi)
    if b' _rtl8290_is_tx_disabled\n' in out:
        require(function(b'_rtl8290_is_tx_disabled', DISABLE_SIZE) == target, 'Unexpected named disable helper')
    check_disable_helper(text, target, require_ref, require_hi)
    return ('RTL8290 TXDIS and TXPWR use mode 1, GPIO enable 1, data 0. Polarity unknown. '
            'TX power can return software zeros. DDMI RX/TX mirror writes and I2C selectors verified.')
