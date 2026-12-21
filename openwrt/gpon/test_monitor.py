"""Offline checks. No serial, no user secrets and no access to a GPON line."""
from pathlib import Path
import hashlib
import json
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch
from contextlib import nullcontext, redirect_stdout
import io

import monitor
import guarded
import link_check
import serial_test as serial
import watch_boot as watch

HERE=Path(__file__).resolve().parent
PORTS=b'active=0x2f link=0x00 forced=0x20\n'
READY=b'version=0x11110320 ready=1 valid=1\nrst_done=1 soft_rst=0\n'
BODY=(b'state_code=1 superframe=0 filter=0\nopt_raw=1 opt_en=1 opt_pol=1\n'
      b'cdr_raw=0 cdr_en=0 cdr_pol=0\n')


class TestImage(unittest.TestCase):
    def test_core(self):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/'test'
            subprocess.run(['cc','-std=c11','-pedantic','-Wall','-Wextra','-Werror','-O2',
                            HERE/'test_core.c','-o',binary],check=True)
            subprocess.run([binary],check=True)

    def test_activation(self):
        self.run_protocol_test('activation')

    def test_channel(self):
        self.run_protocol_test('channel')

    def test_storage(self):
        self.run_protocol_test('storage')

    def run_protocol_test(self, name):
        with tempfile.TemporaryDirectory() as folder:
            binary = Path(folder)/name
            subprocess.run(['cc', '-std=c11', '-pedantic', '-Wall', '-Wextra', '-Werror', '-O2',
                            HERE/f'test_{name}.c', HERE/'onu_activation.c', '-o', binary],
                           check=True)
            subprocess.run([binary], check=True)

    def test_image(self):
        monitor.verify()

    def test_broken_image(self):
        blob = bytearray(monitor.FILE.read_bytes())
        blob[128] ^= 1
        with self.assertRaisesRegex(ValueError,'payload CRC'):
            monitor.image.check_image(blob,monitor.TREE.read_bytes())

    def test_foreign_image(self):
        data = bytearray(monitor.FILE.read_bytes())
        data[32] ^= 1
        with self.assertRaisesRegex(ValueError,'image identity'):
            monitor.image.check_image(data, monitor.TREE.read_bytes())

    def test_no_write_methods(self):
        adapter=(HERE/'rtl9607c_gpon.c').read_text()
        self.assertIn('regmap_read(ctx, reg, v)',adapter)
        self.assertNotRegex(adapter,r'regmap_(?!read\()|\b(write[lwbq]|iowrite|ioremap|regmap_update_bits)\b')
        self.assertNotIn('SWITCH_PORT(5',(HERE.parent/'uf-wifi.dts').read_text())

    def test_cli(self):
        subprocess.run(['sh','-n',HERE/'uf-gpon'],check=True)
        p=subprocess.run(['sh',HERE/'uf-gpon','enable'],capture_output=True)
        self.assertEqual(p.returncode,2)


class TestLink(unittest.TestCase):
    def test_discovery_and_conflicting_neighbors(self):
        target, mac = 'fe80::1', bytes.fromhex('020000000001').hex(':')
        peer = {'lladdr':mac, 'state':['REACHABLE']}
        with patch.object(link_check,'ip_json') as ip:
            for rows in ([], [{'state':['INCOMPLETE']}]):
                ip.return_value = rows
                link_check.verify_peer(target,mac,before=True)
                with self.assertRaisesRegex(ValueError, 'No resolved'):
                    link_check.verify_peer(target,mac,before=False)
            for before in (True,False):
                ip.return_value = [peer]
                link_check.verify_peer(target,mac,before=before)
                ip.return_value = [peer,peer]
                with self.assertRaisesRegex(ValueError, 'Ambiguous'):
                    link_check.verify_peer(target,mac,before=before)
                ip.return_value = [dict(peer,lladdr=mac[:-1]+'2')]
                with self.assertRaisesRegex(ValueError, 'differs'):
                    link_check.verify_peer(target,mac,before=before)
            for state in ('FAILED','INCOMPLETE'):
                ip.return_value = [dict(peer,state=[state])]
                with self.assertRaisesRegex(ValueError,'resolution failed'):
                    link_check.verify_peer(target,mac,before=False)

    def test_reject_unknown_nic_before_io(self):
        cmd=Mock()
        for name in ('', 'lo', '../eth0', '-v'):
            with patch.object(link_check,'NIC',name), self.assertRaisesRegex(ValueError,'UF_NIC'):
                link_check.test_link(cmd)
        cmd.assert_not_called()

    def test_only_one_usable_link_local_on_bridge(self):
        row = b'fe800000000000000000000000000001 02 40 20 80 br-lan\n'
        self.assertEqual(link_check.endpoint(row), 'fe80::1')
        for invalid in (row * 2, row.replace(b'br-lan', b'lan1'),
                        row.replace(b'80 br-', b'40 br-'), row.replace(b'80 br-', b'08 br-'),
                        row.replace(b'fe80', b'2001')):
            with self.assertRaises(ValueError):
                link_check.endpoint(invalid)

    def test_only_learned_pc_on_selected_port(self):
        pc = bytes.fromhex('020000000001')
        row = (pc + bytes([3, 0]) + bytes(8)).hex().encode()
        self.assertTrue(link_check.learned(row, 3, pc))
        self.assertFalse(link_check.learned(row, 2, pc))
        self.assertFalse(link_check.learned(row, 3, bytes(6)))
        local = (pc + bytes([3, 1]) + bytes(8)).hex().encode()
        self.assertFalse(link_check.learned(local, 3, pc))


class TestReadout(unittest.TestCase):
    def test_reset_sequence(self):
        ready=serial.decode(PORTS,READY+BODY)
        prefix=b'version=0x11110320 ready=0 valid=0\n'
        pending=serial.decode(PORTS,prefix+b'rst_done=0 soft_rst=0\n')
        held=serial.decode(PORTS,prefix+b'rst_done=0 soft_rst=1\n')
        unknown=serial.decode(PORTS,prefix.replace(b'11110320',b'ffffffff'))
        self.assertEqual(serial.diagnosis([ready,ready])[0],0)
        self.assertEqual(serial.diagnosis([pending,ready])[0],2)
        self.assertIn('changed',serial.diagnosis([pending,ready])[1])
        self.assertIn('SOFT_RST=1',serial.diagnosis([held])[1])
        self.assertIn('RST_DONE=0',serial.diagnosis([pending,pending])[1])
        self.assertEqual(serial.diagnosis([unknown,ready])[0],2)

    def test_private_report(self):
        raw=b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n'
        sample=serial.decode(PORTS+b'ignored-text\n',raw)
        with tempfile.TemporaryDirectory() as tmp:
            fixture=Path(tmp)/'synthetic'
            fixture.write_bytes(b'synthetic image')
            d=Path(tmp)/'reports'
            path=Path(serial.save_report([sample,sample],[0,1050],True,'2001-01-01T00:00:00',d,file=fixture))
            self.assertEqual(path.stat().st_mode&0o777,0o600)
            data=json.loads(path.read_text())
            self.assertEqual(data['exit_code'],2)
            self.assertEqual(data['samples'][1]['elapsed_ms'],1050)
            self.assertTrue(data['ubus_checked_against_last_sample'])
            self.assertNotIn('ignored-text',path.read_text())
            d.chmod(0o755)
            with self.assertRaises(ValueError):
                serial.save_report([sample],[0],True,'test',d,file=fixture)

    def test_pause_only_in_confirmed_countdown(self):
        start = b'\n'.join([watch.BANNER,watch.SOC,watch.FLASH,watch.TICK])
        body = start+b':  1 '
        self.assertTrue(watch.countdown(body))
        for incomplete in [start,body.replace(watch.FLASH,b'?'),body.replace(watch.SOC,b''),
                           body.replace(watch.BANNER,b''),body+b'\b\b\b 0 ',body+watch.boot.PROMPT,
                           body+b'\r\nStarting kernel',body+b'login:']:
            self.assertFalse(watch.countdown(incomplete))

    def test_passive_watch_never_sends(self):
        c=Mock()
        banner=b'\n'.join([watch.BANNER,watch.SOC,watch.FLASH,watch.TICK])+b':  1 '
        c.receive.side_effect=[banner,b'\nLinux version 3.18.24\nlogin:']
        with patch('watch_boot.os.write') as write, redirect_stdout(io.StringIO()):
            self.assertEqual(watch.listen(c,1,False),0)
            write.assert_not_called()

    def test_watch_only_one_space(self):
        c=Mock()
        c.receive.side_effect=[watch.BANNER,watch.SOC,watch.FLASH,watch.TICK,b':  1 ',watch.boot.PROMPT]
        with patch('watch_boot.os.write',return_value=1) as write, redirect_stdout(io.StringIO()):
            self.assertEqual(watch.listen(c,1,True),0)
            write.assert_called_once_with(c.fd,b' ')

    def test_serial_entrypoint(self):
        p = subprocess.run(['python3','-B',HERE/'guarded.py','--help'],
                           capture_output=True,check=True)
        self.assertIn(b'--ubus',p.stdout)

    def test_fields(self):
        sample=serial.decode(PORTS,READY+BODY)
        self.assertEqual(sample['state_code'],1)
        self.assertTrue(sample['valid'])
        self.assertEqual(sample['forced_mask'],32)
        self.assertEqual(sample['link_mask'],0)
        self.assertNotIn('onu_id',sample)
        self.assertNotIn('connected',sample)

    def test_unready(self):
        data=serial.decode(PORTS,b'version=0x00000000 ready=0 valid=0\n')
        self.assertFalse(data['valid'])
        self.assertNotIn('state_code',data)

    def test_unready_result_is_partial(self):
        raw = b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n'
        cmd = Mock(side_effect=[PORTS, raw]*3)
        with patch('guarded.verify'), patch('guarded.runtime'), patch('guarded.time.sleep'), \
             patch('serial_test.console', return_value=nullcontext(cmd)), \
             patch('sys.argv', ['guarded.py','status']), redirect_stdout(io.StringIO()) as out:
            self.assertEqual(guarded.main(), 2)
        self.assertIn('Optical status unavailable', out.getvalue())
        self.assertIn('RST_DONE=0', out.getvalue())
        self.assertNotIn('state_code', out.getvalue())

    def test_reset_bits(self):
        prefix=b'version=0x11110320 ready=0 valid=0\n'
        for done,soft in [(0,0),(0,1),(1,1)]:
            bits=f'rst_done={done} soft_rst={soft}\n'.encode()
            row=serial.decode(PORTS,prefix+bits)
            self.assertEqual((row['rst_done'],row['soft_rst']),(done,soft))
            self.assertNotIn('state_code',row)
        for tail in [b'',b'rst_done=1 soft_rst=0\n',bits+bits,b'rst_done=0 soft_rst=4\n']:
            with self.assertRaises(ValueError):
                serial.decode(PORTS,prefix+tail)

    def test_missing_driver_banner(self):
        c=monitor.boot.Console(None,None)
        c.receive=Mock(return_value=b'Linux version 6.18.68\nPlease press Enter')
        with patch('boot.os.write'), self.assertRaises(SystemExit):
            c.boot()

    def test_malformed(self):
        for sample in (READY,READY+BODY+BODY,READY+BODY.replace(b'code=1',b'code=16'),
                       READY+BODY.replace(b'frame=0',b'frame=1073741824'),
                       READY.replace(b'11110320',b'ffffffff')+BODY):
            with self.subTest(sample=sample),self.assertRaises(ValueError):
                serial.decode(PORTS,sample)
        with self.assertRaises(ValueError):
            serial.decode(PORTS.replace(b'2f',b'3f'),READY+BODY)

    def test_compare(self):
        import json
        sample=serial.decode(PORTS,READY+BODY)
        cmd=Mock(return_value=json.dumps(sample).encode())
        serial.check_service(cmd,sample)
        cmd.assert_called_once_with('ubus call ufiber status')
        cmd.return_value=json.dumps(dict(sample,link_mask=1)).encode()
        with self.assertRaises(ValueError):serial.check_service(cmd,sample)

    @patch('serial_test.time.sleep')
    def test_built_in_service(self, sleep):
        path = '/usr/share/uf-wifi/ufiber.uc'
        digest = hashlib.sha256(serial.SERVICE.read_bytes()).hexdigest()
        mounts = b'\ntmpfs /tmp tmpfs rw\n'
        row = (digest+'  '+path).encode()
        cmd = Mock(side_effect=[mounts,row,b'',b'',b'',b'ufiber\n'])
        serial.load_service(cmd)
        self.assertEqual([call.args[0] for call in cmd.call_args_list][1:],
                         ['sha256sum '+path, 'ubus list ufiber',
                          'uf-gpon serve </dev/null >/dev/null 2>&1 &',
                          'ubus list ufiber', 'ubus list ufiber'])
        for replies in ([mounts, b'wrong'], [mounts, row, b'ufiber\n']):
            cmd = Mock(side_effect=replies)
            with self.assertRaises(ValueError):
                serial.load_service(cmd)
            self.assertNotIn('serve ', str(cmd.call_args_list))
        cmd = Mock(side_effect=[mounts, row, b'', b''] + [b'']*10)
        with self.assertRaisesRegex(ValueError, 'Service unavailable'):
            serial.load_service(cmd)

    def test_frame_trends(self):
        row = serial.decode(PORTS,READY+BODY)
        limit = 1 << 30
        for values, code, text in [
            ([limit-4,limit-1,7], 0, 'advanced by 11'),
            ([512,512,512], 0, 'No superframe movement'),
            ([1,1,5], 2, 'intermittently'),
            ([100,99], 2, 'discontinuity'),
            ([0,limit//2], 2, 'discontinuity')]:
            samples = [dict(row,superframe=v) for v in values]
            rc, summary = serial.diagnosis(samples)
            self.assertEqual(rc, code)
            self.assertIn(text, summary)
        for field in ('state_code','opt_raw','cdr_raw','opt_en','cdr_en','opt_pol','cdr_pol','filter'):
            changed = {**row, field: row[field]^1}
            rc, summary = serial.diagnosis([row,changed,row])
            self.assertEqual(rc, 2)
            self.assertIn(field, summary)

    def test_stale_downstream_data(self):
        raw = b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n'
        for row in BODY.splitlines():
            with self.assertRaisesRegex(ValueError,'Unexpected downstream'):
                serial.decode(PORTS,raw+row+b'\n')

    def test_no_service_on_nonvolatile_fs(self):
        cmd=Mock(return_value=b'')
        with self.assertRaises(ValueError):serial.load_service(cmd)
        self.assertEqual(cmd.call_count,1)


if __name__=='__main__':
    unittest.main()
