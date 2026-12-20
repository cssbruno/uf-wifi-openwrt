"""Local boot and simulation tests, without opening a device."""
import copy
import hashlib
from pathlib import Path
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
                            HERE/'test_reset.c','-o',exe],check=True)
            self.assertEqual(subprocess.check_output([exe],timeout=5).strip(),replay.SUCCESS)

    def test_refuse_changes_and_non_tmpfs(self):
        cmd = Mock(return_value=b'/dev/root /tmp squashfs ro 0 0')
        with self.assertRaises(ValueError):
            replay.stage(cmd,b'bad')
        cmd.assert_not_called()
        with patch.object(replay,'DIGEST',hashlib.sha256(b'test').hexdigest()):
            with self.assertRaises(ValueError):
                replay.stage(cmd,b'test')
        self.assertEqual(cmd.call_count,1)

    def test_stage_and_verify_only_in_temp(self):
        blob = bytes(range(256))
        with tempfile.TemporaryDirectory() as tmp:
            dest = '/tmp/ufsim.X0y1Z9'
            def cmd(query):
                self.assertLess(len(query),240)
                if query.startswith('grep '):
                    return b'tmpfs /tmp tmpfs rw,nodev 0 0\n'
                if query.startswith('mktemp '):
                    return dest.encode()+b'\n'
                self.assertIn(dest,query)
                return subprocess.check_output(['sh','-ec',query.replace(dest,tmp)]).replace(
                    tmp.encode(),dest.encode())
            with patch.object(replay,'DIGEST',hashlib.sha256(blob).hexdigest()):
                self.assertEqual(replay.stage(cmd,blob), dest+'/test')
            self.assertEqual((Path(tmp)/'test').read_bytes(),blob)

    def test_corrupt_transfer_stops(self):
        cmd=Mock(side_effect=[b'tmpfs /tmp tmpfs rw 0 0',b'/tmp/ufsim.Abc345',b'',b'bad'])
        with patch.object(replay,'DIGEST',hashlib.sha256(b'test').hexdigest()):
            with self.assertRaisesRegex(ValueError,'Transferência'):
                replay.stage(cmd,b'test')
        self.assertEqual(cmd.call_count,4)

    def test_init_signatures(self):
        self.assertEqual(init.branch(bytes.fromhex('1611ffff'),0,0x1611),0)
        self.assertEqual(init.callee(init.call(0x1000).to_bytes(4,'big'),0),0x1000)
        for case in (b'',bytes(128),bytes.fromhex('ffffffff')):
            with self.assertRaises(ValueError):
                init.scan(case)
        with self.assertRaises(ValueError):
            init.unique([1,2], 'test')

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
