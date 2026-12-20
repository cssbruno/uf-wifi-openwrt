"""Testes de bancada com saídas de exemplo. Não abrem serial ou rede."""
import contextlib
import io
import subprocess
import unittest
from unittest.mock import patch
from pathlib import Path

import lan
import optica
import offline
from run import verify_host

def sample(rx='-inf', state='O1', active=False):
    return (f'Rx Power: {rx}  dBm\r\nRTK.0> command:# \r\n'
            f'ONU state: Initial State({state}) \r\n'
            'Port Status Speed    Duplex TX_FC RX_FC\r\n'
            '0    Down    10M    Half   En    En\r\n'
            + ('1    Up    1000M   Full   En   En\r\n' if active else '1    Down   10M   Half   En   En\r\n')
            + '2   Down    10M    Half    En     En\r\n'
            '3   Down    10M    Half    En     En\r\n'
            'RTK.0> command:# \r\ndown\r\n').encode()


class Optical(unittest.TestCase):
    def test_limits(self):
        for number,grade in [('-28.01','fraco'),('-28','faixa_nominal'),('-21,82','faixa_nominal'),
                             ('-8.01','faixa_nominal'),('-8','forte'),('-4','forte'),('0','forte')]:
            with self.subTest(number=number):
                self.assertEqual(optica.classify(optica.parse_dbm(number)),grade)

    def test_invalid(self):
        for val in ('-inf','+inf','NaN','12 mW','1e-9','', 'erro'):
            self.assertIsNone(optica.parse_observation(sample(val))['rx'])

    def test_down(self):
        d=optica.parse_observation(sample())
        self.assertEqual(d['state'],'O1')
        self.assertEqual(d['pon0'],'down')
        self.assertIsNone(d['rx'])
        self.assertEqual(len(d['ports']),4)
        self.assertTrue(all(x[0]=='Down' for x in d['ports'].values()))

    def test_alert_precedes_o5(self):
        d=optica.parse_observation(sample('-8.0','O5',True))
        self.assertEqual(d['ports']['1'],('Up','1000M'))
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(optica.describe(d),3)

    def test_success_requires_both_links_and_rx(self):
        for rx,state,pon,wired,expected in [
            ('-19','O5','up',True,0), ('-19','O5','down',True,2),
            ('-19','O5','unknown',True,2), ('-19','O5','up',False,2),
            ('-inf','O5','up',True,2), ('-29','O5','up',True,2),
            ('-19','O1','up',True,2), ('-8','O5','up',True,3),
        ]:
            with self.subTest(rx=rx,state=state,pon=pon,wired=wired), contextlib.redirect_stdout(io.StringIO()):
                data=sample(rx,state,wired).replace(b'\r\ndown\r\n',b'\r\n'+pon.encode()+b'\r\n')
                self.assertEqual(optica.describe(optica.parse_observation(data)),expected)

    def test_missing_repeated(self):
        d=optica.parse_observation(sample('-20')+sample('-20'))
        self.assertIsNone(d['rx'])
        self.assertIsNone(d['state'])
        self.assertEqual(d['ports'],{})

    def test_do_not_print_unsolicited_text(self):
        d=optica.parse_observation(sample('-20','O5')+b'private synthetic value\n')
        out=io.StringIO()
        with contextlib.redirect_stdout(out):
            optica.describe(d)
        self.assertNotIn('synthetic',out.getvalue())


class Wired(unittest.TestCase):
    def setUp(self):
        nic=patch.object(lan, 'NIC', 'ufbench0')
        nic.start()
        self.addCleanup(nic.stop)

    def test_missing_ethernet(self):
        with patch.object(lan, 'NIC', ''), patch('lan.subprocess.run') as run, self.assertRaises(SystemExit):
            lan.preflight()
        run.assert_not_called()

    def test_route(self):
        base={'dev':lan.NIC,'prefsrc':'192.168.1.10','dst':'192.168.1.1'}
        self.assertTrue(lan.direct_route([base]))
        self.assertFalse(lan.direct_route([]))
        for changes in ({'dev':'wlan0'},{'prefsrc':'192.168.0.3'},{'gateway':'192.168.0.1'},
                        {'type':'local'},{'dst':'192.168.0.1'}):
            self.assertFalse(lan.direct_route([{**base,**changes}]))

    def test_no_link_no_ssh(self):
        with patch.object(Path,'read_text',return_value='0\n'),patch('lan.subprocess.run') as proc:
            with self.assertRaises(SystemExit):
                lan.read_optical()
            proc.assert_not_called()

    def test_conflicts(self):
        ethernet={'ifname':lan.NIC,'addr_info':[]}
        wireless={'ifname':'wlan0','addr_info':[dict(family='inet',local='192.168.0.3',prefixlen=24)]}
        rows=[ethernet,wireless]
        self.assertFalse(offline.address_conflict(rows,[]))
        self.assertTrue(offline.address_conflict(rows,[{'gateway':'192.168.1.1'}]))
        wireless['addr_info'][0]['local']='192.168.1.20'
        self.assertTrue(offline.address_conflict(rows,[]))

    def test_delete_only_new_address_on_error(self):
        fake_iface=[{'ifname':lan.NIC,'addr_info':[]}]
        with patch.object(offline,'LINK') as link,patch.object(offline,'yes',return_value=True), \
             patch.object(offline,'read_ip',side_effect=[[],fake_iface]),patch('offline.subprocess.run') as proc:
            link.read_text.return_value='1'
            with self.assertRaises(TimeoutError):
                with offline.isolated_link(lambda _:None):
                    raise TimeoutError()
            self.assertEqual(proc.call_count,2)
            add,delete=[i.args[0] for i in proc.call_args_list]
            self.assertEqual(add,['sudo','ip','address','add',*offline.TEMP_ADDRESS,'valid_lft','300','preferred_lft','300'])
            self.assertEqual(delete,['sudo','-n','ip','address','del',*offline.TEMP_ADDRESS])

    def test_offline_simulation_never_opens_network(self):
        out=[]
        with patch('offline.subprocess.run') as proc,patch('offline.lan.read_optical') as read:
            self.assertEqual(offline.run(True,out.append),2)
            self.assertIn('SIMULAÇÃO',out[0])
            proc.assert_not_called()
            read.assert_not_called()

    def test_no_new_address_if_already_configured(self):
        existing=[dict(dev=lan.NIC,prefsrc=lan.PC,dst=lan.ONU)]
        with patch.object(offline,'LINK') as link,patch.object(offline,'yes',return_value=True), \
             patch.object(offline,'read_ip',return_value=existing),patch('offline.subprocess.run') as proc:
            link.read_text.return_value='1'
            with offline.isolated_link(lambda _:None):
                pass
            proc.assert_not_called()

    def test_remote_commands(self):
        payload=verify_host()
        for action in ('load','start','stop','test','status'):
            cmd=lan.command_for(action,payload,lan.RAM+'abcdef01')
            subprocess.run(['sh','-n','-c',lan.CHECK+cmd],check=True)
            self.assertNotRegex(cmd,r'(/dev/mtd|sysupgrade|saveenv|diag .* set |reboot)')
            if action=='load':
                self.assertLess(cmd.index('md5sum layer.tgz'),cmd.index('tar xf'))
        with self.assertRaises(SystemExit):
            lan.command_for('load',payload,'/var/tmp/ufhy-../../root')
        with self.assertRaises(SystemExit):
            lan.command_for('other',payload,lan.RAM+'abcdef01')


if __name__=='__main__':unittest.main()
