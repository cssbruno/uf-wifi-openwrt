from unittest import TestCase,main
from unittest.mock import Mock, patch

import features as f
import pair_check


class TestFeatures(TestCase):
    def test_inventory(self):
        data=f.offline()
        self.assertTrue(data['kernel']['VLAN_8021Q'])
        self.assertFalse(data['kernel']['NETFILTER'])
        self.assertFalse(data['programs'][f.CLIENT[1:]])
        self.assertTrue(data['programs']['usr/sbin/wpad'])

    def test_radio(self):
        raw=(b' HT20/HT40\nvalid interface combinations:\n'
             b' * #{ managed, AP, P2P-client } <= 4,\n'
             b'   total <= 4, #channels <= 1, STA/AP BI must match\n')
        modes=f.radio(raw)
        self.assertTrue(modes['ap_and_station'] and modes['same_beacon'])
        self.assertEqual((modes['max_channels'],modes['max_interfaces']),(1,4))
        self.assertFalse(f.radio(raw.replace(b'managed, ',b''))['ap_and_station'])
        with self.assertRaises(ValueError):
            f.radio(b' * managed\n * AP\n')

    def test_incomplete_data(self):
        data=b'\n'.join(s.encode()+b'=0' for s in f.FEATURES)
        self.assertTrue(f.capabilities(data)['sae'])
        with self.assertRaises(ValueError):
            f.capabilities(data+b'\nsae=1')
        with self.assertRaises(ValueError):
            f.numbers(b'cat temp\n58000\n',2)

    def test_link_never_replaced(self):
        for result in (b'OTHER',b'custom',b'wpad'):
            cmd=Mock(side_effect=[b'sha  /usr/sbin/wpad',result])
            if result==b'wpad':
                self.assertTrue(f.client(cmd,'sha',True))
            else:
                with self.assertRaises(ValueError):
                    f.client(cmd,'sha',True)
            self.assertEqual(cmd.call_count,2)

    def test_read_only_by_default(self):
        cmd=Mock(side_effect=[b'sha  /usr/sbin/wpad',b'ABSENT'])
        self.assertFalse(f.client(cmd,'sha',False))
        self.assertEqual(cmd.call_count,2)

    def test_require_tmpfs(self):
        for mount in (b'/ ext4',b'/ tmpfs\n/usr ext4',b'',b'/ squashfs'):
            cmd=Mock(side_effect=[b'sha  /usr/sbin/wpad',b'ABSENT',mount])
            with self.assertRaises(ValueError):
                f.client(cmd,'sha',True)
            self.assertEqual(cmd.call_count,3)

    def test_exact_link(self):
        cmd=Mock(side_effect=[b'sha  /usr/sbin/wpad',b'ABSENT',b'/ tmpfs',b'/usr/sbin',b'CREATED',b'wpad'])
        self.assertTrue(f.client(cmd,'sha',True))
        self.assertEqual(cmd.call_args_list[4].args[0],'ln -s wpad /usr/sbin/wpa_supplicant && echo CREATED')

    @patch('guarded.runtime')
    def test_no_existing_clients_touched(self, guard):
        cmd=Mock(return_value=b'ACTIVE\nCOMPLETE\n')
        with self.assertRaises(ValueError):
            pair_check.probe(cmd)
        self.assertEqual(cmd.call_count,1)

    @patch('guarded.runtime')
    def test_remove_only_created_interface(self, guard):
        success=b'PAIR_OK\n'
        cmd=Mock(side_effect=[b'COMPLETE\n',success,success,success,b'0x1002\n',
                              b'failed',success,b'COMPLETE\n',b'1\n'])
        with self.assertRaisesRegex(ValueError,'uftap0'):
            pair_check.probe(cmd)
        removed=[call.args[0] for call in cmd.call_args_list if ' del ' in call.args[0]]
        self.assertEqual(removed,['iw dev uftsta0 del && echo PAIR_OK'])


if __name__=='__main__':
    main()
