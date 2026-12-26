"""Local boot and simulation tests, without opening a device."""
import hashlib
import io
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, TESTS

import check_init as init
import optics_metadata as optics

HERE = GPON
# The last lines of the packaged test of the start-up sequence, in this order.
RESET = (b'UF RESET SIM ONLY: phase-deadlines=5 unchanged-updates=3 unstable-assertions=6 OK',
         b'UF INIT SIM ONLY: mode=8 lane=2 clock=verified-in-ram reset=done downstream=verified',
         b'UF SIM ONLY: clock-updates=1 mac-updates=2 guards=39 order=35 lane-limit=1000 poll-limit=65535 OK')


class TestReplay(unittest.TestCase):
    @staticmethod
    def fsnode(kind,body):
        head = struct.pack('>HHI',0x1985,kind|0x2000,12+len(body))
        return head[:2]+struct.pack('>H',kind)+head[4:]+struct.pack('>I',optics.crc(head))+body

    def entry(self, name=b'europa.data', *, version=2, ino=7, active=True):
        body = struct.pack('>IIIIBB2x',1,version,ino,0,len(name),8)
        head = self.fsnode(0xe001 if active else 0xc001,body+bytes(8)+name)[:32]
        return (head+struct.pack('>II',optics.crc(head),optics.crc(name))+name).ljust(
            (40+len(name)+3)&~3,b'\xff')

    def inode(self):
        body = bytearray(56)
        struct.pack_into('>III',body,0,7,1,0o100600)
        struct.pack_into('>I',body,16,16)
        struct.pack_into('>II',body,36,16,16)
        data = self.fsnode(0xe002,body+bytes(16))
        return data[:64]+struct.pack('>I',optics.crc(data[:60]))+data[68:]

    def test_optics_names_without_payload(self):
        class MetadataOnly(io.BytesIO):
            def read(self, size):
                if self.tell() < 84 and self.tell()+size > 68:
                    raise AssertionError('Attempted to read inode payload')
                return super().read(size)
        def names(*entries):
            data = self.inode()+b''.join(entries)
            return optics.filenames(MetadataOnly(data.ljust(4096,b'\xff')),0,4096)
        self.assertEqual(names(self.entry()),{b'europa.data'})
        self.assertEqual(names(self.entry(b'rtl8290b.data')),{b'rtl8290b.data'})
        self.assertFalse(names(self.entry(active=False)))
        self.assertFalse(names(self.entry(ino=0,version=3),self.entry()))
        self.assertFalse(names(self.entry(),self.entry(ino=0,version=3)))
        with self.assertRaisesRegex(ValueError,'Ambiguous'):
            names(self.entry(),self.entry(ino=0))
        with self.assertRaisesRegex(ValueError,'inode'):
            names(self.entry(ino=8))

    def test_erased_space_read_once_per_block_after_header(self):
        blank = b'\xff' * optics.BLOCK
        stream = Mock(wraps=io.BytesIO(blank * 2))
        self.assertFalse(optics.filenames(stream, 0, 2 * optics.BLOCK))
        self.assertEqual(stream.read.call_count, 4)
        for tail, reason in ((blank[:-1], 'Truncated'), (blank[:-1] + b'\0', 'Discontinuous')):
            with self.assertRaisesRegex(ValueError, reason):
                optics.filenames(io.BytesIO(tail), 0, optics.BLOCK)

    def test_reject_corrupt_optics_metadata(self):
        block = (self.inode()+self.entry()).ljust(4096,b'\xff')
        for offset in (0,2,7,11,12,23,31,51,67,84,99,112,116,120,124,300):
            damaged = bytearray(block)
            damaged[offset] ^= 1
            with self.subTest(offset=offset),self.assertRaises(ValueError):
                optics.filenames(io.BytesIO(damaged),0,4096)
        with self.assertRaises(ValueError):
            optics.filenames(io.BytesIO(block[:60]),0,4096)
        with self.assertRaises(ValueError):
            optics.selection(b'unrecognized', {b'europa.data'})
        with self.assertRaises(ValueError):
            init.check_files(metadata=True)

    def test_optics_module_priority(self):
        script = b'fixture'
        with patch.object(optics,'SCRIPT',hashlib.sha256(script).hexdigest()):
            self.assertEqual(optics.selection(script,{b'europa.data'}),'europa_drv_8290.ko')
            self.assertEqual(optics.selection(script,set(optics.NAMES)),'europa_drv.ko')
            for names in (set(), {b'other'}):
                with self.assertRaises(ValueError):
                    optics.selection(script,names)

    def test_reset_machine(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'sim'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            TESTS/'driver/test_reset.c',HERE/'reset_writer.c','-o',exe],check=True)
            output = subprocess.check_output([exe], timeout=5)
            self.assertIn(b'No hardware writes.',output.splitlines()[0])
            self.assertEqual([line for line in output.splitlines() if line.startswith(b'UF ')][-3:], list(RESET))

    def test_no_hardware_binding(self):
        writer = (HERE/'reset_writer.c').read_text()
        self.assertNotIn('regmap_update_bits(',writer)
        self.assertEqual(writer.count('regmap_update_bits_check('),3)
        self.assertIn('regmap_update_bits_check(map, UF_DIG00, UF_FORCE_125, 0, &changed)',writer)
        self.assertIn('regmap_update_bits_check(map, UF_RESET, UF_SOFT_RST, UF_SOFT_RST, &changed)',writer)
        self.assertIn('regmap_update_bits_check(map, UF_RESET, UF_SOFT_RST, 0, &changed)',writer)
        for name in ('rtl9607c_gpon.c','dsa.patch','ufiber.uc'):
            contents = (HERE/name).read_text()
            self.assertNotIn('uf_reset_mac',contents)
            self.assertNotIn('uf_init_mac',contents)
            self.assertNotIn('uf_clock_handoff', contents)
            self.assertNotIn('reset_writer',contents)
        for args in (['reset'],['write'],['test-reset','1'],['test-reset','--live']):
            result = subprocess.run(['sh',HERE/'uf-gpon',*args],capture_output=True)
            self.assertEqual(result.returncode,2)

    def test_init_signatures(self):
        self.assertEqual(init.branch(bytes.fromhex('1611ffff'),0,0x1611),0)
        self.assertEqual(init.callee(init.call(0x1000).to_bytes(4,'big'),0),0x1000)
        for case in (b'',bytes(128),bytes.fromhex('ffffffff')):
            with self.assertRaises(ValueError):
                init.scan(case)
        with self.assertRaises(ValueError):
            init.unique([1,2], 'test')

    def test_lane_mode_selection(self):
        code = bytearray(512)
        start, array_write = 448, 512
        struct.pack_into('>I',code,0x7c,0x2411001f)
        struct.pack_into('>9I',code,0x128,0x27b8002c,0xafb80010,0x240400f5,
                         0x2821,0x2406ffff,0x2407033f,init.call(array_write),0xafb1002c,
                         0x1440ffad)
        struct.pack_into('>10I',code,start-72,0x27b8002c,0xafb80010,0x240400f5,0x24180008,
                         0x2821,0x2406ffff,0x2407033f,init.call(array_write),0xafb8002c,
                         0x1440ff98)
        struct.pack_into('>I',code,start+20,0x1440ff8a)
        init.check_mode_select(code,0,start,array_write)
        for pos in (0x7c,*range(0x128,0x14c,4),*range(start-72,start-32,4),start+20):
            mutated = code.copy()
            mutated[pos+3] ^= 1
            with self.subTest(offset=pos), self.assertRaises(ValueError):
                init.check_mode_select(mutated,0,start,array_write)

    def test_lane_poll_control_flow(self):
        # Synthetic addresses and branch targets. The two exit paths share
        # a continuation only after the conditional operation.
        wait, positive, common, error = 48, 128, 172, 4
        us, rd, wr = 512, 516, 520
        code = bytearray(208)
        def emit(offset, *words):
            struct.pack_into('>'+str(len(words))+'I', code, offset, *words)
        def branch(opcode, at, target):
            return (opcode << 16) | (((target-at-4)//4) & 0xffff)
        emit(wait-8, 0x8021, 0x241103e8, init.call(us), 0x240400c8, 0x240401c5,
             0x24050614, init.call(rd), 0x27a6002c, branch(0x1440,wait+24,4), 0x8fb8002c,
             branch(0x1700,wait+32,positive), 0x26100001, branch(0x1611,wait+40,wait))
        emit(error, 0x8fbf0044, 0x8fb30040, 0x8fb2003c, 0x8fb10038,
             0x8fb00034, 0x03e00008, 0x27bd0048)
        emit(wait+44, 0x3c1800fd, 0x08000000 | (common >> 2), 0x3718a000)
        emit(positive, 0x241803e8, branch(0x1218,positive+4,common-4), 0x3c1800fd,
             0x2404012d, 0x240503e1, 0x27a6002c, init.call(wr), 0xafa0002c,
             branch(0x1440,positive+32,error), 0x3c1800fd, 0x3718a000)
        emit(common, 0x240406da, 0x240503a1, 0x27a6002c, init.call(wr),
             0xafb8002c, 0x08000000 | ((error+4) >> 2), 0x8fbf0044)
        init.check_lane_poll(code,wait,us,rd,wr)
        for pos in (*range(error, error+28, 4), *range(wait-8,wait+56,4),
                    *range(positive,common+28,4)):
            altered = code.copy()
            altered[pos+3] ^= 1
            with self.subTest(offset=pos), self.assertRaises(ValueError):
                init.check_lane_poll(altered,wait,us,rd,wr)

    def test_factory_interpreter_stack(self):
        from mips_interp import BASE, Interp

        cpu = Interp(b'')
        cpu.hooks[BASE] = lambda regs: cpu.load(regs[29]+16, 4)
        self.assertEqual(cpu.call(BASE, 1, 2, 3, 4, 5, preset={29: 0x90000100}), 5)

    def test_factory_settling_wait(self):
        from check_start import compare, essence

        phase = ('F', 'steering')
        expected = essence([('D', 500), phase])
        compare(expected, essence([('D', 600), phase]))
        with self.assertRaisesRegex(ValueError, 'Shorter wait'):
            compare(expected, essence([phase]))

    def test_profile_evidence(self):
        server = b'\x7fELF\x01\x02\0vendorSelection\0oltvendor.id\0'
        ui = (b'_featureVendorSelection=x.isDefined(d.features.vendorSelection)?d.features.vendorSelection:!1,'
              b'hasVendorSelection:function(){return this._featureVendorSelection},'
              b'if(!x.hwInfo.hasVendorSelection())return;x.navigation.addItem(y,{name:"gpon"});')
        for i, name in enumerate((b'Ubnt',b'Huawei',b'FiberHome',b'Zte'), 1):
            ui += b'is%s:function(){return this.get("oltvendor")==%d},' % (name, i)
        ui += b'<select name="oltvendor">' + b''.join(
            b'<option value="%d">Profile %d</option>' % (i,i) for i in range(1,5)) + b'</select>'
        self.assertIn('Runtime flag', init.profile_evidence(ui, server))
        for field in (b'hasVendorSelection', b'!1', b'name:"gpon"', b'isZte', b'Profile 3'):
            with self.subTest(field=field), self.assertRaises(ValueError):
                init.profile_evidence(ui.replace(field,b'_'), server)
        with self.assertRaises(ValueError):
            init.profile_evidence(ui.replace(b'</select>', b'<option value="5">Other</option></select>'), server)
        for bad in (server[:-3], server+server):
            with self.assertRaises(ValueError):
                init.profile_evidence(ui, bad)

    def test_europa_script_mismatch(self):
        script = b'insmod $EUROPADRV I2C_PORT=0 INTR_PIN=8 TXDIS_PIN=2 TXPWR_PIN=4'
        module = b'\x7fELF\x01\x02\0I2C_PORT\0INTR_PIN\0TXDIS_PIN\0TXPWR_PIN\0rtk_gpio_databit_set\0rtk_i2c_read\0'
        with patch.object(init.subprocess,'run',side_effect=[Mock(stdout=script),Mock(stdout=module)]):
            self.assertIn('TXPWR 4',init.inspect_module('dummy'))
        for bad in (script+b' TXPWR_PIN=4',script[:-1]+b'3',script.replace(b'INTR_PIN',b'BAD')):
            with patch.object(init.subprocess,'run',side_effect=[Mock(stdout=bad), Mock(stdout=module)]), self.assertRaises(ValueError):
                init.inspect_module('dummy')


if __name__=='__main__':
    unittest.main()
