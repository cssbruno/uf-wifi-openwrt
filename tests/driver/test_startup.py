"""Local boot and simulation tests, without opening a device."""
import copy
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
from common import GPON, INCLUDES, TESTS, requires_dtb

import board_check as board
import check_init as init
import optics_metadata as optics
import replay_reset as replay
import serial_test as serial
import guarded

HERE = GPON


class TestBoard(unittest.TestCase):
    def setUp(self):
        if board.TREE.is_file():
            self.dt = board.read_tree(board.TREE.read_bytes())
        else:
            self.dt = {'/chosen': {}, '/ethernet-switch@1b000000/i2c@b4': {'status': b'disabled\0'}}
        self.pins = b''.join(f'pin {i} (PIN{i}): UNCLAIMED\n'.encode() for i in board.PINS[:-1])
        self.pins += b'pin 40 (PIN40): GPIO 1800331c.gpio-controller:552\n'

    def test_initrd_only(self):
        live = copy.deepcopy(self.dt)
        self.assertEqual(board.compare_nodes(self.dt, live), 0)
        for k in board.INITRD:
            live['/chosen'][k] = bytes(4)
        self.assertEqual(board.compare_nodes(self.dt, live), 2)
        live['/chosen'][board.INITRD[0]] = bytes([0, 0, 0, 1])
        with self.assertRaises(ValueError):
            board.compare_nodes(self.dt, live)
        del live['/chosen'][board.INITRD[0]]
        with self.assertRaises(ValueError):
            board.compare_nodes(self.dt, live)

    def test_refuse_new_devices_or_changed_pin_owners(self):
        live = copy.deepcopy(self.dt)
        live['/ethernet-switch@1b000000/i2c@b4']['status'] = b'okay\0'
        with self.assertRaises(ValueError):
            board.compare_nodes(self.dt, live)
        with self.assertRaises(ValueError):
            board.compare_nodes(self.dt, dict(self.dt, extra={}))
        board.check_owners(self.pins)
        for data in (self.pins+self.pins, self.pins[21:], self.pins.replace(b'PIN4)',b'PIN5)'),
                     self.pins.replace(b'UNCLAIMED',b'GPIO'), self.pins.replace(b'331c',b'3300')):
            with self.assertRaises(ValueError):
                board.check_owners(data)

    @requires_dtb
    def test_fdt_integrity(self):
        raw = board.TREE.read_bytes()
        rows = b'\n'.join(raw[i:i+16].hex().encode() for i in range(0,len(raw),16))
        digest = hashlib.sha256(raw).hexdigest().encode()+b'  /sys/firmware/fdt'
        self.assertEqual(board.check_fdt(Mock(side_effect=[rows, digest])), (len(self.dt),0))
        with self.assertRaises(ValueError):
            board.check_fdt(Mock(side_effect=[rows[:-2], digest]))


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

    def test_startup_report(self):
        ports = b'active=0x2f link=0x04 forced=0x00\n'
        gtc = b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n'
        row = b'sds0_mode=0x1f rst_done=0 soft_rst=0\nUF_INIT_RC=2\n'
        cmd = Mock(side_effect=[ports,gtc,row]*3)
        with patch('guarded.runtime'), patch('serial_test.verify_service') as verify, \
             patch('guarded.time.sleep'), patch('serial_test.save_report') as save, \
             patch('serial_test.check_service') as service:
            self.assertEqual(guarded.diagnose(cmd,'check',False,True,True),2)
            verify.assert_called_once_with(cmd)
            service.assert_called_once_with(cmd, serial.decode(ports,gtc))
            samples = save.call_args.args[0]
            self.assertEqual([s['sds0_mode'] for s in samples],[31]*3)
            self.assertIn('lane 0 is off',serial.diagnosis(samples)[1])
            samples[0]['sds0_mode'] = 8
            self.assertIn('changed',serial.diagnosis(samples)[1])

    def test_startup_cross_check(self):
        row = b'sds0_mode=0x08 rst_done=1 soft_rst=0\nUF_INIT_RC=0\n'
        ref = dict(version='11110320',ready=True,rst_done=1,soft_rst=0)
        self.assertEqual(serial.startup(Mock(return_value=row),ref),8)
        for bad in (b'', row*2, row.replace(b'08',b'ff'),row.replace(b'done=1',b'done=0'),
                    row.replace(b'rst=0',b'rst=1'),row.replace(b'RC=0',b'RC=2'),
                    row.replace(b'08',b'1f')):
            with self.subTest(row=bad),self.assertRaises(ValueError):
                serial.startup(Mock(return_value=bad),ref)
        cmd = Mock()
        with self.assertRaises(ValueError):
            serial.startup(cmd,dict(version='00000000'))
        cmd.assert_not_called()

    def test_reset_machine(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'sim'
            subprocess.run(['cc', *INCLUDES, '-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            TESTS/'driver/test_reset.c',HERE/'reset_writer.c','-o',exe],check=True)
            output = subprocess.check_output([exe], timeout=5)
            replay.check_output(output)
            self.assertIn(b'No hardware writes.',output.splitlines()[0])

    def test_reset_output_requires_one_ordered_run(self):
        lines = [replay.BOUNDARIES, replay.INITIALIZED, replay.SUCCESS, b'SIM_EXIT_OK']
        replay.check_output(b'\r\n'.join(lines), console_exit=True)
        for i in range(len(lines)):
            for replaced in ([], [lines[i]] * 2, [lines[i] + b' extra']):
                with self.subTest(index=i, replacement=replaced), self.assertRaisesRegex(ValueError, 'simulation failed'):
                    replay.check_output(b'\n'.join(lines[:i] + replaced + lines[i+1:]), console_exit=True)
        with self.assertRaises(ValueError):
            replay.check_output(b'\n'.join(lines[::-1]), console_exit=True)

    def test_require_verified_test_binary(self):
        cmd = Mock(return_value=b'wrong digest')
        with patch.object(replay, 'runtime'), self.assertRaisesRegex(ValueError, 'built-in RAM test'):
            replay.run(cmd)
        cmd.assert_called_once_with('sha256sum '+replay.TEST)

    def test_stable_board_state(self):
        row = (replay.DIGEST+'  '+replay.TEST).encode()
        ok = b'\n'.join([replay.BOUNDARIES, replay.INITIALIZED, replay.SUCCESS, b'SIM_EXIT_OK', b''])
        for result, after, error in ((ok, 1, None), (ok, 0, 'Board state'),
                                     (replay.SUCCESS+b'\nSIM_EXIT_OK\n', 1, 'simulation failed'),
                                     (replay.SUCCESS, 1, 'simulation failed'), (b'SIM_EXIT_OK', 1, 'simulation failed')):
            cmd = Mock(side_effect=[row,result])
            with patch.object(replay,'runtime'), patch.object(replay,'snapshot',side_effect=[1,after]) as read:
                if error:
                    with self.assertRaisesRegex(ValueError,error):
                        replay.run(cmd)
                else:
                    replay.run(cmd)
                self.assertEqual(read.call_count,2)
                self.assertEqual([c.args[0] for c in cmd.call_args_list],
                                 ['sha256sum '+replay.TEST, 'uf-gpon test-reset && echo SIM_EXIT_OK'])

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
        for bad in (server[:-3], server+server):
            with self.assertRaises(ValueError):
                init.profile_evidence(ui, bad)

    def test_europa_script_mismatch(self):
        script = b'insmod $EUROPADRV I2C_PORT=0 INTR_PIN=8 TXDIS_PIN=2 TXPWR_PIN=4'
        module = b'\x7fELF\x01\x02\0I2C_PORT\0INTR_PIN\0TXDIS_PIN\0TXPWR_PIN\0rtk_gpio_databit_set\0rtk_i2c_read\0'
        with patch.object(init.subprocess,'run',side_effect=[Mock(stdout=script),Mock(stdout=module)]):
            self.assertIn('TXPWR 4',init.inspect_module('dummy'))
        for bad in (script+b' TXPWR_PIN=4',script[:-1]+b'3',script.replace(b'INTR_PIN',b'BAD')):
            with patch.object(init.subprocess,'run',return_value=Mock(stdout=bad)), self.assertRaises(ValueError):
                init.inspect_module('dummy')


if __name__=='__main__':
    unittest.main()
