import hashlib
import json
import struct
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

import guarded
import monitor
import verify
import wake
from verify import GPIO, check_tree, read_tree
import serial_test
import check_europa


class TestGuarded(unittest.TestCase):
    def test_firmware(self):
        self.assertEqual(guarded.verify(),guarded.FILE.read_bytes())

    def test_board_identity(self):
        tree = read_tree(guarded.TREE.read_bytes())
        tree['/']['model'] = b'Wrong board'
        with self.assertRaisesRegex(ValueError, 'Model'):
            check_tree(tree)

    def test_reservations_essential(self):
        for field in ('gpio-reserved-ranges','ubnt,uf-wifi-check-gpio-mask'):
            tree=read_tree(guarded.TREE.read_bytes())
            del tree[GPIO][field]
            with self.assertRaises(ValueError):
                check_tree(tree)
        tree=read_tree(guarded.TREE.read_bytes())
        tree[GPIO]['gpio-reserved-ranges']=bytes(16)
        with self.assertRaises(ValueError):
            check_tree(tree)

    def test_gpio30_reservation(self):
        """Each tree is accepted only with its own reserved lines."""
        tree = read_tree(guarded.TREE.read_bytes())
        self.assertEqual(verify.reserved_mask(tree), 0x31f)
        self.assertEqual(guarded.MASK, b'UF-WIFI GPIO mask confirmed 0x0000031f')
        check_tree(tree)
        with self.assertRaisesRegex(ValueError, 'Reserved GPIOs'):
            check_tree(tree, verify.RESERVED_30)
        tree[GPIO]['gpio-reserved-ranges'] = struct.pack('>6I', *verify.RESERVED_30)
        self.assertEqual(verify.reserved_mask(tree), 0x4000031f)
        check_tree(tree, verify.RESERVED_30)
        with self.assertRaisesRegex(ValueError, 'Reserved GPIOs'):
            check_tree(tree)
        for bad in (b'', bytes(4)):
            tree[GPIO]['gpio-reserved-ranges'] = bad
            with self.assertRaises(ValueError):
                verify.reserved_mask(tree)
        # The recorded tree must never pass as the reserved build, or the reverse.
        with wake.identity('reserved'), self.assertRaises(ValueError):
            wake.image.verify_tree(guarded.TREE.read_bytes())
        wake.image.verify_tree(guarded.TREE.read_bytes())

    def test_reserved_tree_comparison(self):
        """A live tree is compared with the build that was actually loaded."""
        base = guarded.TREE.read_bytes()
        # Same size as the recorded property, so only its values change.
        other = base.replace(struct.pack('>4I', 0, 5, 8, 2), struct.pack('>4I', 0, 5, 30, 1))
        self.assertNotEqual(base, other)
        with self.assertRaises(ValueError):
            verify.compare_fdt(other, other)
        with (patch.object(verify, 'RESERVED_30', (0, 5, 30, 1)),
              patch.object(verify, 'TREE_30_SHA256', hashlib.sha256(other).hexdigest())):
            self.assertEqual(verify.compare_fdt(other, other)[1], [])
            self.assertTrue(verify.compare_fdt(other, base)[1])
            self.assertTrue(verify.compare_fdt(base, other)[1])

    def test_no_extra_port(self):
        tree=read_tree(guarded.TREE.read_bytes())
        tree['/ethernet-switch@1b000000/ethernet-ports/port@5']={}
        with self.assertRaises(ValueError):
            check_tree(tree)

    def test_native_pon(self):
        row = b'PON ../../../bus/platform/drivers/rtl960x-switch 0x1002 down\n'
        cmd = Mock(return_value=row)
        guarded.board_check.check_pon(cmd)
        query = cmd.call_args.args[0]
        self.assertLessEqual(len(query.encode('ascii')) + 1, 240)
        self.assertIn('test ! -e $p/master', query)
        self.assertNotIn('cat $p/onu_identity', query)
        self.assertNotIn('/address', query)
        for invalid in (b'', row * 2, row.replace(b'down', b'up'),
                        row.replace(b'1002', b'1003'), row.replace(b'rtl960x-switch', b'dummy')):
            with self.assertRaises(ValueError):
                guarded.board_check.check_pon(Mock(return_value=invalid))

    @patch('board_check.inspect')
    def test_runtime_checks(self, inspect):
        clean=[guarded.MASK,b'UF-WIFI GPON monitor ready']+[b'END_CHECK\n']*6+[b'1\n']
        cmd=Mock(side_effect=clean)
        guarded.runtime(cmd)
        for action in cmd.call_args_list:
            query=action.args[0]
            self.assertFalse('cat ' in query or ' >' in query or 'uf-gpon' in query)
        for i in range(len(clean)):
            wrong=list(clean)
            wrong[i]=b'PRESENT\nEND_CHECK\n' if 2<=i<=7 else b'?'
            with self.assertRaises(ValueError):
                guarded.runtime(Mock(side_effect=wrong))

    def test_v3_tag(self):
        row=serial_test.decode(b'active=0x2f link=0x04 forced=0x00\n',
                               b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n')
        with tempfile.TemporaryDirectory() as tmp:
            path=serial_test.save_report([row],[10],False,'test',Path(tmp),
                                         file=guarded.FILE,version='v3')
            data=json.loads(Path(path).read_text())
            self.assertEqual(data['image_sha256'],monitor.image.sha(guarded.FILE.read_bytes()))
            self.assertTrue(data['driver'].endswith('v3'))
            self.assertEqual(data['exit_code'],2)

    def test_wrong_europa_module(self):
        with self.assertRaisesRegex(ValueError,'MIPS'):
            check_europa.inspect_object(b'bad')

    @patch('guarded.runtime',side_effect=ValueError('Missing mask'))
    @patch('serial_test.load_service')
    @patch('link_check.test_link')
    def test_no_sampling_after_failed_guard(self, link, service, runtime):
        cmd=Mock()
        with self.assertRaisesRegex(ValueError,'Missing mask'):
            guarded.diagnose(cmd,'load',True,True)
        cmd.assert_not_called()
        service.assert_not_called()
        link.assert_not_called()

    @patch('guarded.runtime')
    @patch('guarded.time.sleep')
    @patch('serial_test.save_report')
    def test_partial_status_kept_as_partial(self, save, sleep, runtime):
        replies=[b'active=0x2f link=0x04 forced=0x00\n',
                 b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n']
        cmd=Mock(side_effect=replies*3)
        save.return_value='simulated'
        self.assertEqual(guarded.diagnose(cmd,None,False,True),2)
        self.assertEqual([args.args[0] for args in cmd.call_args_list],
                         ['uf-gpon ports','uf-gpon status']*3)
        self.assertEqual(sleep.call_count,2)
        self.assertEqual(save.call_args.kwargs,dict(file=guarded.FILE,version='v3'))
        self.assertEqual(len(save.call_args.args[0]),3)

    @patch('guarded.runtime')
    @patch('guarded.time.sleep')
    @patch('serial_test.save_report')
    @patch('link_check.test_link', side_effect=ValueError('incomplete'))
    def test_failed_ethernet_keeps_optical_samples(self, link, save, sleep, runtime):
        replies = [b'active=0x2f link=0x04 forced=0x00\n',
                   b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n']
        with self.assertRaisesRegex(ValueError, 'incomplete'):
            guarded.diagnose(Mock(side_effect=replies*3), None, True, True)
        save.assert_called_once()
        self.assertEqual(len(save.call_args.args[0]), 3)
        self.assertEqual(save.call_args.kwargs['ethernet'], {'verified': False})

    def test_no_diagnostic_commands_when_verifying(self):
        with patch('guarded.sys.argv',['guarded.py','verify']), \
             patch('serial_test.console') as uart, patch('monitor.load') as boot:
            self.assertEqual(guarded.main(),0)
            uart.assert_not_called()
            boot.assert_not_called()

if __name__=='__main__':
    unittest.main()
