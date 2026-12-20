"""Local boot and simulation tests, without opening a device."""
import copy
import hashlib
from pathlib import Path
import struct
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch

import board_check as board
import check_init as init
import replay_reset as replay

HERE = Path(__file__).resolve().parent


class TestBoard(unittest.TestCase):
    def setUp(self):
        self.dt = board.read_tree(board.TREE.read_bytes())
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

    def test_fdt_integrity(self):
        raw = board.TREE.read_bytes()
        rows = b'\n'.join(raw[i:i+16].hex().encode() for i in range(0,len(raw),16))
        digest = hashlib.sha256(raw).hexdigest().encode()+b'  /sys/firmware/fdt'
        self.assertEqual(board.check_fdt(Mock(side_effect=[rows, digest])), (len(self.dt),0))
        with self.assertRaises(ValueError):
            board.check_fdt(Mock(side_effect=[rows[:-2], digest]))


class TestReplay(unittest.TestCase):
    def test_reset_machine(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp)/'sim'
            subprocess.run(['cc','-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            HERE/'test_reset.c',HERE/'reset_writer.c','-o',exe],check=True)
            lines = subprocess.check_output([exe], timeout=5).splitlines()
            self.assertIn(replay.SUCCESS, lines)
            self.assertIn(b'No hardware writes.',lines[0])

    def test_require_verified_test_binary(self):
        cmd = Mock(return_value=b'wrong digest')
        with patch.object(replay, 'runtime'), self.assertRaisesRegex(ValueError, 'built-in RAM test'):
            replay.run(cmd)
        cmd.assert_called_once_with('sha256sum '+replay.TEST)

    def test_stable_board_state(self):
        row = (replay.DIGEST+'  '+replay.TEST).encode()
        ok = replay.SUCCESS+b'\nSIM_EXIT_OK\n'
        for result, after, error in ((ok, 1, None), (ok, 0, 'Board state'),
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
        self.assertEqual(writer.count('regmap_update_bits('),2)
        self.assertIn('regmap_update_bits(map, UF_RESET, UF_SOFT_RST, UF_SOFT_RST)',writer)
        self.assertIn('regmap_update_bits(map, UF_RESET, UF_SOFT_RST, 0)',writer)
        for name in ('rtl9607c_gpon.c','dsa.patch','ufiber.uc'):
            contents = (HERE/name).read_text()
            self.assertNotIn('uf_reset_mac',contents)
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

    def test_lane_poll_control_flow(self):
        # Synthetic addresses and branch targets. The two exit paths share
        # a continuation only after the conditional operation.
        wait, positive, common = 32, 112, 156
        us, rd, wr = 512, 516, 520
        code = bytearray(200)
        def emit(offset, *words):
            struct.pack_into('>'+str(len(words))+'I', code, offset, *words)
        def branch(opcode, at, target):
            return (opcode << 16) | (((target-at-4)//4) & 0xffff)
        emit(wait-8, 0x8021, 0x241103e8, init.call(us), 0x240400c8, 0x240401c5,
             0x24050614, init.call(rd), 0x27a6002c, branch(0x1440,wait+24,4), 0x8fb8002c,
             branch(0x1700,wait+32,positive), 0x26100001, branch(0x1611,wait+40,wait))
        emit(wait+48, 0x08000000 | (common >> 2))
        emit(positive, 0x241803e8, branch(0x1218,positive+4,common-4), 0,
             0x2404012d, 0x240503e1, 0x27a6002c, init.call(wr), 0xafa0002c,
             branch(0x1440,positive+32,4))
        emit(common, 0x240406da, 0x240503a1, 0x27a6002c, init.call(wr))
        init.check_lane_poll(code,wait,us,rd,wr)
        for pos in (wait-4,wait+24,wait+36,wait+40,wait+48,positive+4,positive+32,common):
            altered = code.copy()
            altered[pos+3] ^= 1
            with self.subTest(offset=pos), self.assertRaises(ValueError):
                init.check_lane_poll(altered,wait,us,rd,wr)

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
