"""Native bench launcher tests with a pseudoterminal and synthetic identifiers."""
from contextlib import redirect_stdout
import hashlib
import io
import json
import os
from pathlib import Path
import pty
import select
import threading
import unittest
from unittest.mock import Mock, patch
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

import native_id as editor
import persistent as storage
import serial_test as serial
from monitor import boot

SN = 'LabS00fa00ff'
MAC = '02:00:00:CA:FE:01'
BEFORE = (b'rtl9607c-onu-v1 serial=unset mac=random mode=0x1f rst_done=0 soft_rst=0 '
          b'driver_tx=disabled registration=unsupported')
AFTER = BEFORE.replace(b'unset', b'configured').replace(b'random', b'configured')
OK = b'\r\nUF_NATIVE_RC=0\r\n'
READY = BEFORE.replace(b'0x1f', b'0x08').replace(b'rst_done=0', b'rst_done=1')
SAMPLE = (b'channel=sampled state=5 superframe=12 los=0 lof=0 lom=0 fec=0 rx_crc=1 '
          b'tx_checks=1 us_fec=0 normal_empty=1 urgent_empty=1 suppression=1')


class ConsoleAccess(unittest.TestCase):
    def check_host(self, available=True, access=True, missing='', result=1, stderr=b''):
        port = Path('/dev/ttyUSB90')
        output = io.StringIO()
        with patch('guarded.verify', return_value=b'123456789'), \
                patch('shutil.which', side_effect=lambda x: None if x == missing else '/bin/'+x), \
                patch.object(boot, 'serial_device', return_value=port,
                             side_effect=None if available else ValueError('untrusted')), \
                patch('os.access', return_value=access), \
                patch('subprocess.run', return_value=Mock(returncode=result, stdout=b'', stderr=stderr)) as run, \
                patch.object(boot, 'serial_port') as uart, redirect_stdout(output):
            rc = editor.host_check()
        uart.assert_not_called()
        if available and access and missing != 'fuser':
            run.assert_called_once_with(['/bin/fuser', '-s', port], capture_output=True, timeout=3)
        else:
            run.assert_not_called()
        self.assertIn('CRC32 cbf43926', output.getvalue())
        self.assertNotIn('untrusted', output.getvalue())
        return rc, output.getvalue()

    def test_host_no_open(self):
        self.assertEqual(self.check_host()[0], 0)
        for opts, note in [({'available': False}, 'UF_SERIAL'), ({'access': False}, 'permission'),
                           ({'missing': 'sb'}, 'sb missing'), ({'missing': 'fuser'}, 'fuser missing'),
                           ({'result': 0}, 'Port in use'), ({'result': 2}, 'check whether'),
                           ({'stderr': b'untrusted'}, 'check whether')]:
            with self.subTest(opts=opts):
                code, output = self.check_host(**opts)
                self.assertEqual(code, 2)
                self.assertIn(note, output)

    def test_diagnostic_stops_on_invalid_image(self):
        with patch('guarded.verify', side_effect=ValueError('SHA256 mismatch')), \
                patch.object(boot, 'serial_device') as device, self.assertRaises(ValueError):
            editor.host_check()
        device.assert_not_called()

    def test_adapter_permission_denied(self):
        for tx, mode in ((True, 'reading and writing'), (False, 'reading')):
            with self.subTest(tx=tx), patch('capture.os.open', side_effect=PermissionError), \
                    self.assertRaisesRegex(ValueError, f'{mode} on serial port /dev/ttyUSB0'):
                with boot.serial_port('/dev/ttyUSB0', transmit=tx):
                    self.fail('Opened an inaccessible port')


class RunningImage(unittest.TestCase):
    digest = 'b2' * 32
    notes = digest.encode() + b'  /sys/kernel/notes' + OK
    sample = (b'serial=configured mac=configured lane=off mode=0x1f reset=unconfirmed\r\n'
              b'clock_stop=0 override125=1 burst_override=1\r\n'
              b'controller_state_code=unavailable\r\n'
              b'clock_lock=unverified physical_tx=unknown driver_tx=disabled registration=unsupported')
    matched = b'europa_v1 state=matched calibration=unverified'

    def test_notes_require_complete_unique_section(self):
        header = bytes.fromhex('00000004 00000014 00000003 474e5500')
        notes = (header + bytes(range(20)) +
                 bytes.fromhex('00000006 00000004 00000101 4c696e75 78000000 00000000 '
                               '00000006 00000001 00000100 4c696e75 78000000 00000000'))
        self.assertEqual(editor.image.kernel_notes(header + notes + header), notes)
        for bad in (notes[:-1], notes + notes, notes[4:], b'x'+notes, header + bytes(20) + notes[36:]):
            with self.assertRaises(ValueError):
                editor.image.kernel_notes(bad)

    def test_confirm_board_stable(self):
        replies = [AFTER+OK, self.sample+OK, self.matched+OK, AFTER+OK]
        cmd = Mock(side_effect=[self.notes] + replies * 3 + [self.notes])
        with patch('guarded.runtime'), patch('serial_test.verify_service'), \
                patch('native_id.time.sleep'), redirect_stdout(io.StringIO()) as out:
            editor.confirm_board(cmd, self.digest, 0x123)
        self.assertEqual(cmd.call_count, 14)
        self.assertIn('00000123', out.getvalue())
        self.assertIn('override125=1 burst_override=1', out.getvalue())
        self.assertNotIn(self.digest, out.getvalue())
        for call in cmd.call_args_list:
            self.assertIn(call.args[0], [x+editor.RC for x in
                ('uf-gpon identity status', 'uf-gpon optics', 'cat /sys/class/net/pon0/onu_preflight',
                 'sha256sum /sys/kernel/notes')])

    def test_wrong_kernel_or_changed_sample(self):
        replies = [AFTER+OK, self.sample+OK, self.matched+OK, AFTER+OK]
        good = [self.notes] + replies * 3 + [self.notes]
        for index, bad in [(0, self.notes.replace(b'b2', b'a1')), (0, self.notes * 2),
                           (2, self.sample.replace(b'physical_tx=unknown', b'physical_tx=untrusted')+OK),
                           (3, self.matched.replace(b'matched', b'invalid')+OK),
                           (4, BEFORE+OK), (6, self.sample.replace(b'125=1', b'125=0')+OK),
                           (-1, self.notes.replace(b'b2', b'a1'))]:
            changed = good.copy()
            changed[index] = bad
            cmd = Mock(side_effect=changed)
            with patch('guarded.runtime'), patch('serial_test.verify_service'), \
                    patch('native_id.time.sleep'), redirect_stdout(io.StringIO()) as out, \
                    self.assertRaises(ValueError):
                editor.confirm_board(cmd, self.digest, 0x123)
            self.assertEqual(out.getvalue(), '')
            if not index:
                self.assertEqual(cmd.call_count, 1)

    def test_idle_record_does_not_copy_identity_or_fill_in_panel(self):
        from bench_records import idle_readings
        marker = b'14530000-1000-4000-8000-000000000000'
        replies = [AFTER+OK, self.sample+OK, self.matched+OK, AFTER+OK]
        cmd = Mock(side_effect=[self.notes, marker+OK] + replies * 3 + [marker+OK, self.notes])
        with patch('guarded.runtime'), patch('serial_test.verify_service'), \
                patch('native_id.time.sleep'), patch('serial_test.save_private') as save, \
                redirect_stdout(io.StringIO()) as out:
            editor.confirm_board(cmd, self.digest, 0x123, report=True)
        save.assert_called_once()
        record = save.call_args.args[0]
        self.assertIsNone(record['luci'])
        result, issues = idle_readings(record, '00000123', self.digest)
        self.assertEqual(len(result['samples']), 3)
        self.assertEqual(len(issues), 1)
        self.assertIn('LuCI', issues[0])
        for field in (marker.decode(), 'configured', 'serial=', 'mac=', 'calibration'):
            self.assertNotIn(field, json.dumps(record) + out.getvalue())

    def test_idle_record_rejects_reboot_in_same_kernel(self):
        marker = b'14530000-1000-4000-8000-000000000000'
        replies = [AFTER+OK, self.sample+OK, self.matched+OK, AFTER+OK]
        for changed in (marker.replace(b'1453', b'1234'), marker+b'\n'+marker, b''):
            cmd = Mock(side_effect=[self.notes, marker+OK] + replies * 3 + [changed+OK, self.notes])
            with patch('guarded.runtime'), patch('serial_test.verify_service'), \
                    patch('native_id.time.sleep'), patch('serial_test.save_private') as save, \
                    redirect_stdout(io.StringIO()) as out, self.assertRaises(ValueError):
                editor.confirm_board(cmd, self.digest, 0x123, report=True)
            save.assert_not_called()
            self.assertEqual(out.getvalue(), '')


class PersistentProfile(unittest.TestCase):
    def test_firmware_layouts(self):
        for checksums, valid in [
                ([0x8fb1687d, 0x53700705], True),
                ([0x7d5b6975, 0xa3963336, 0xa3963336], True),
                ([0x8fb1687d, 0xa3963336], False),
                ([0x7d5b6975, 0x53700705], False),
                ([0x7d5b6975, 0xa3963336, 1], False)]:
            with self.subTest(valid=valid), patch.object(storage, 'read_crc', side_effect=checksums):
                if valid:
                    storage.check_firmware_regions(None)
                else:
                    with self.assertRaises(ValueError):
                        storage.check_firmware_regions(None)

    def test_primary_single_image(self):
        with patch.object(storage, 'read_crc', side_effect=[0x7d5b6975, 0xa3963336, 0xa3963336]) as crc:
            storage.check_firmware_regions(None, active=0)
            self.assertEqual(crc.call_args_list[0].args[1], storage.BASE + 0x1030000)
        with patch.object(storage, 'read_crc', side_effect=[0x8fb1687d, 0x53700705]), self.assertRaises(ValueError):
            storage.check_firmware_regions(None, active=0)

    def test_status_metadata(self):
        for state, gen in [('empty',0), ('loaded',1), ('invalid',0), ('fallback',2),
                           ('loaded',0), ('empty',1), ('loaded',1<<32)]:
            cmd = Mock(return_value=f'profile_v1 state={state} generation={gen}'.encode()+OK)
            if (state,gen) in [('empty',0), ('loaded',1)]:
                self.assertEqual(storage.generation_at_boot(cmd),gen)
            else:
                with self.assertRaises(ValueError):
                    storage.generation_at_boot(cmd)

    def test_update_ranges_and_cleanup(self):
        raw = [storage.EMPTY,storage.EMPTY]
        updates = []
        def read(console,index):
            return storage.parse(raw[index][:64],index)
        def command(console,query,timeout=12):
            if query == 'cmp.b 82000000 82500000 10000':
                return b'Total of 65536 bytes were the same'
            self.assertIn(query, ('sf update 82000000 1fa0000 10000',
                                  'sf update 82000000 1fb0000 10000'))
            i = storage.OFFSETS.index(int(query.split()[3],16))
            data = send.call_args.args[1]
            self.assertEqual(len(data),65536)
            raw[i] = data
            updates.append(i)
        first = storage.payload(SN, MAC, 'auto')
        other = storage.payload(SN, MAC, 'bench')
        blank = storage.payload('', '', 'auto')
        with patch.object(storage, 'read_slot', read), patch.object(storage, 'checked', command), \
             patch.object(storage, 'transfer') as send:
            self.assertEqual(storage.install(None,0,blank),0)
            self.assertEqual(storage.install(None,0,first),1)
            self.assertEqual(storage.install(None,1,first),1)
            with self.assertRaises(ValueError):
                storage.install(None,0,other)
            self.assertEqual(send.call_count,1)
            self.assertEqual(storage.install(None,1,other),2)
            self.assertEqual(storage.install(None,2,first),3)
            self.assertEqual(updates,[0,1,0])
            self.assertEqual(storage.install(None,3,blank),0)
            self.assertEqual(updates,[0,1,0,1,0])
            self.assertEqual(raw,[storage.EMPTY,storage.EMPTY])
            raw[1] = b'?' * 65536
            with self.assertRaises(ValueError):
                storage.install(None,0,first)
            self.assertEqual(len(updates),5)

    def test_round_trip(self):
        for mode in ('auto','bench'):
            for sn,mac in (('', ''), (SN,''), ('',MAC), (SN,MAC)):
                profile = storage.payload(sn, mac, mode)
                for i in (1, 2, 3, 0xffffffff):
                    data = storage.record(i, profile)
                    self.assertEqual(data[64:], storage.EMPTY[64:])
                    self.assertEqual(storage.parse(data[:64], (i-1)%2), (i,profile))
                    with self.assertRaises(ValueError):
                        storage.parse(data[:64], i%2)
        self.assertEqual(storage.parse(storage.EMPTY[:64],0), (0,None))
        with self.assertRaises(ValueError):
            storage.record(0x100000000,profile)

    def test_corruption(self):
        raw = storage.record(1,storage.payload('LabS01AB00FF',MAC,'auto'))[:64]
        self.assertEqual(raw[-4:].hex(), '28ba0abd')
        for bit in range(512):
            bad = bytearray(raw)
            bad[bit//8] ^= 1 << (bit%8)
            with self.assertRaises(ValueError):
                storage.parse(bytes(bad),0)

    def test_saving_requires_confirmation(self):
        with patch('sys.argv', ['onu-id','save']), redirect_stdout(io.StringIO()) as log, \
             patch.object(storage, 'save', side_effect=ValueError(SN)), self.assertRaises(SystemExit) as result:
            editor.main()
        self.assertEqual(str(result.exception), storage.MESSAGE)
        self.assertNotIn(SN, log.getvalue())


class NativeBench(unittest.TestCase):
    def test_optics_report(self):
        line = 'uf-gpon optics'+editor.RC
        for state in (b'matched', b'missing', b'invalid', b'mismatch', b'unsupported', b'unavailable'):
            for echo in (b'', line.encode()+b'\r\n'):
                cmd = Mock(return_value=echo+b'europa_v1 state='+state+b' calibration=unverified'+OK)
                result = editor.optics_report(cmd)
                self.assertEqual('verified' in result, state == b'matched')
                self.assertIn('not validated', result)
                cmd.assert_called_once_with(line)

    def test_untrusted_optics_reply(self):
        row = b'europa_v1 state=matched calibration=unverified'
        for bad in (b'', row+b'\n'+row, row+b' SECRET', row.replace(b'unverified', b'ok'),
                    row.replace(b'matched', b'unknown'), b'SECRET\n'+row):
            with self.assertRaises(ValueError) as error:
                editor.optics_report(Mock(return_value=bad+OK))
            self.assertNotIn('SECRET', str(error.exception))

    def test_observed_vlans(self):
        self.assertEqual(editor.parse_vlans(b'live=1 untagged=3 other=1 600=47 23=2'),
                         (True,3,1,{600:47,23:2}))
        self.assertEqual(editor.parse_vlans(b'live=1 untagged=0 other=0 4083=4294967295'),
                         (True,0,0,{4083:4294967295}))
        for bad in (b'live=0 untagged=1 other=0', b'live=1 untagged=0 other=0 600=3 600=4',
                    b'live=1 untagged=0 other=0 4084=1', b'live=1 untagged=0 other=0 4094=1',
                    b'live=1 untagged=0 other=0 4095=1',b'live=1 untagged=0 other=0 0=100',
                    b'live=1 untagged=0 other=4294967296',b'live=1 untagged=0 other=0 600=0'):
            with self.assertRaises(ValueError):
                editor.parse_vlans(bad)
        cfg = b'pon0.600  | 600 | pon0'+OK
        idle = Mock(side_effect=[cfg,b'live=0 untagged=0 other=0'+OK])
        self.assertIn('waiting for GPON service',editor.vlan_report(idle))
        active = Mock(side_effect=[cfg,b'live=1 untagged=0 other=0 20=89 40=100'+OK])
        report = editor.vlan_report(active)
        self.assertIn('VLAN 20 (89), VLAN 40 (100)',report)
        self.assertNotIn('600 (',report)

    def test_mode_only(self):
        def legacy_echo(query):
            raw = query.encode()
            return raw[:60]+b'\r\n'+raw[60:]+b'\r\nlegacy'+OK
        self.assertEqual(editor.profile(legacy_echo), 'legacy')
        for first, other in (('auto', 'bench'), ('bench', 'auto')):
            cmd = Mock(side_effect=[AFTER+OK, first.encode()+OK, OK, other.encode()+OK, AFTER+OK])
            self.assertEqual(editor.set_profile(cmd, other), other)
            self.assertEqual(cmd.call_args_list[2].args,
                             (f'echo {other} > {editor.PROFILE}'+editor.RC,))
            self.assertFalse(any('identity set' in c.args[0] for c in cmd.call_args_list))
            cmd = Mock(side_effect=[BEFORE+OK, first.encode()+OK, BEFORE+OK])
            self.assertEqual(editor.set_profile(cmd, first), first)
            self.assertEqual(cmd.call_count, 3)
        for bad in ([READY+OK], [BEFORE+OK, b'legacy'+OK], [BEFORE+OK, b'auto\nbench'+OK],
                    [BEFORE+OK, b'bench'+OK, OK, b'bench'+OK],
                    [BEFORE+OK, b'bench'+OK, OK, b'auto'+OK, AFTER+OK]):
            cmd = Mock(side_effect=bad)
            with self.assertRaises(ValueError):
                editor.set_profile(cmd, 'auto')
            self.assertEqual(cmd.call_count, len(bad))
        cmd = Mock()
        with self.assertRaises(ValueError):
            editor.profile(cmd, 'auto;exit')
        cmd.assert_not_called()

    def test_bench_keeps_configuration(self):
        initial = b'irq=28 level_high=1 mask=0x0 link_pending=1 link_tests=5 gpon_routed=0'+OK
        after = initial.replace(b'tests=5', b'tests=6')
        for row in (BEFORE, AFTER):
            status = row+OK
            replies = [status, status, initial, after, after, status,
                       status, editor.LOOP+OK, status]
            if row == AFTER:
                replies.extend([status, editor.TEST+OK, status])
            cmd = Mock(side_effect=replies)
            with redirect_stdout(io.StringIO()) as output:
                editor.operate(cmd, 'bench')
            self.assertEqual(cmd.call_count, len(replies))
            calls = [c.args[0] for c in cmd.call_args_list]
            self.assertTrue(all(' set' not in c and 'restore' not in c for c in calls))
            self.assertEqual('uf-gpon identity test'+editor.RC in calls, row == AFTER)
            self.assertIn('Fiber and OLT not tested', output.getvalue())

    def test_switch_irq(self):
        initial = b'irq=29 level_high=1 mask=0x0 link_pending=1 link_tests=0 gpon_routed=0'+OK
        after = initial.replace(b'tests=0', b'tests=1')
        cmd = Mock(side_effect=[BEFORE+OK, initial, after, after, BEFORE+OK])
        with redirect_stdout(None):
            editor.operate(cmd, 'irq-test')
        self.assertEqual(cmd.call_args_list[2].args[0], 'uf-gpon irq-test'+editor.RC)
        for bad in (initial, after.replace(b'irq=29', b'irq=31'), after+after,
                    after.replace(b'0x0', b'0x400'), after.replace(b'routed=0', b'routed=1'),
                    after.replace(b'high=1', b'high=0')):
            cmd = Mock(side_effect=[BEFORE+OK, initial, bad, after, BEFORE+OK])
            with self.assertRaises(ValueError):
                editor.operate(cmd, 'irq-test')
        cmd = Mock(return_value=READY+OK)
        with self.assertRaises(ValueError):
            editor.operate(cmd, 'irq-test')
        self.assertEqual(cmd.call_count, 1)

    def test_local_formats(self):
        for sn in (SN, 'LabS-00fa00FF', 'LabS 00FA00FF', '4c61625300fa00ff'):
            for mac in (MAC, MAC.replace(':', '-'), MAC.replace(':', '')):
                self.assertEqual(editor.normalize_field('serial', sn).lower(), SN.lower())
                self.assertEqual(editor.normalize_field('mac', mac).lower(), MAC.lower())
        for sn, mac in [(SN+'\n', MAC), ('0000000000000000', MAC), (SN, '010000000000'),
                        (SN, '000000000000'), (SN, '00:13-31:22:11:AA'), ('bad', MAC)]:
            with self.assertRaises(ValueError) as err:
                editor.normalize_field('serial', sn)
                editor.normalize_field('mac', mac)
            self.assertNotIn(sn, str(err.exception))
            self.assertNotIn(mac, str(err.exception))

    def test_local_pair_validated_again(self):
        for bad in ({}, dict(serial=SN), dict(serial=SN, mac=MAC+'\r')):
            cmd = Mock(return_value=BEFORE+OK)
            with self.assertRaises(ValueError), patch('native_id.getpass.getpass') as ask:
                editor.operate(cmd, 'set', supplied=bad)
            cmd.assert_called_once_with('uf-gpon identity status'+editor.RC)
            ask.assert_not_called()

    def test_luci_opens_without_usb(self):
        with patch('sys.argv', ['onu-id','prepare']), redirect_stdout(io.StringIO()), \
             patch('webbrowser.open') as browser, patch('serial_test.console') as console:
            editor.main()
        browser.assert_called_once_with('https://192.168.58.1/cgi-bin/luci/admin/network/gpon', new=2)
        console.assert_not_called()

    def test_channel_off(self):
        cmd = Mock(side_effect=[BEFORE+OK, b'channel=unavailable'+OK, BEFORE+OK])
        with redirect_stdout(io.StringIO()) as log, self.assertRaises(SystemExit) as result:
            editor.operate(cmd, 'channel')
        self.assertEqual(result.exception.code, 2)
        self.assertIn('Lane 0x1f', log.getvalue())
        self.assertEqual(cmd.call_count, 3)

    @patch('native_id.time.sleep')
    def test_channel_samples(self, sleep):
        echo = b'cat /sys/class/net/pon0/onu_channel'+editor.RC.encode()+b'\r\n'
        first = SAMPLE.replace(b'frame=12', b'frame=1073741823')
        last = SAMPLE.replace(b'frame=12', b'frame=15').replace(b'normal_empty=1', b'normal_empty=0')
        cmd = Mock(side_effect=[READY+OK, echo+first+OK, SAMPLE+OK, last+OK, READY+OK])
        with redirect_stdout(io.StringIO()) as log:
            self.assertEqual(editor.operate(cmd, 'channel')[2:], ('08', '1', '0'))
        self.assertEqual(sleep.call_count, 2)
        self.assertIn('superframe increments 13 3', log.getvalue())
        self.assertIn('normal_empty 1 1 0', log.getvalue())
        self.assertNotIn('UF_NATIVE_RC', log.getvalue())

    @patch('native_id.time.sleep')
    def test_channel_inconsistent(self, sleep):
        for row in (SAMPLE.replace(b'los=0', b'los=1'), SAMPLE.replace(b'state=5', b'state=16'),
                    SAMPLE.replace(b'frame=12', b'frame=1073741824'),
                    SAMPLE.replace(b'suppression=1', b'suppression=0'),
                    SAMPLE+b'\n'+SAMPLE, SAMPLE+b'\n'+SN.encode(), b''):
            with self.assertRaises(ValueError) as reason:
                editor.read_channel(Mock(return_value=row+OK))
            self.assertNotIn(SN, str(reason.exception))
        for row in (b'channel=unavailable', SAMPLE.replace(b'frame=12', b'frame=11')):
            cmd = Mock(side_effect=[READY+OK, SAMPLE+OK, row+OK, SAMPLE+OK, READY+OK])
            with self.assertRaises(ValueError):
                editor.operate(cmd, 'channel')
        cmd = Mock(side_effect=[READY+OK, SAMPLE+OK, SAMPLE+OK, SAMPLE+OK, READY+OK])
        with redirect_stdout(io.StringIO()), self.assertRaises(SystemExit) as result:
            editor.operate(cmd, 'channel')
        self.assertEqual(result.exception.code, 2)

    def test_uart_roundtrip(self):
        """Exercise the serial transport as well as the exact prompt handshake."""
        master, slave = pty.openpty()
        self.addCleanup(os.close, master)
        self.addCleanup(os.close, slave)
        target = os.ttyname(slave)
        serial_port = boot.serial_port
        digest = hashlib.sha256((serial.HERE/'uf-gpon').read_bytes()).hexdigest().encode()
        rc = editor.RC
        status = 'uf-gpon identity status'+rc
        exchange = [
            ('', b''), ('cat /proc/device-tree/model; echo', serial.MODEL+b'\0\r\n'),
            ('uname -r', b'6.18.68\r\n'),
            ('sha256sum /usr/bin/uf-gpon', digest+b'  /usr/bin/uf-gpon\r\n'),
            ('test ! -e /proc/mtd && echo NO_MTD_OK', b'NO_MTD_OK\r\n'),
            (status, BEFORE+OK),
            ('uf-gpon identity set both'+rc, b'Assigned GPON serial (hidden): '),
            (SN, b'\r\nAssigned pon0 MAC (hidden): '),
            (MAC, b'\r\n'+editor.SUCCESS+OK),
            (status, AFTER+OK),
            (status, AFTER+OK),
            ('uf-gpon identity test'+rc, editor.TEST+OK),
            (status, AFTER+OK),
            (status, AFTER+OK),
            ('uf-gpon identity restore'+rc, editor.SUCCESS+OK),
            (status, BEFORE+OK),
        ]
        received = []

        def peer():
            for expected, response in exchange:
                data = b''
                while not data.endswith(b'\r'):
                    if not select.select([master], [], [], 3)[0]:
                        return
                    data += os.read(master, 300)
                received.append(data[:-1].decode())
                if expected not in (SN, MAC):
                    os.write(master, data+b'\n')
                if response.endswith(b'(hidden): '):
                    os.write(master, response)
                else:
                    os.write(master, response+serial.PROMPT)

        output = io.StringIO()
        with patch.object(boot, 'serial_device', return_value=Path('/dev/ttyUSB99')), \
                patch.object(boot, 'serial_port', side_effect=lambda *a, **kw: serial_port(target, **kw)), \
                patch('subprocess.run', return_value=Mock(returncode=1, stdout=b'', stderr=b'')), \
                patch('native_id.getpass.getpass', side_effect=[SN, MAC]), redirect_stdout(output):
            thread = threading.Thread(target=peer, daemon=True)
            thread.start()
            with serial.console() as cmd:
                self.assertEqual(editor.operate(cmd, 'set')[:2], ('configured', 'configured'))
                editor.operate(cmd, 'test')
                self.assertEqual(editor.operate(cmd, 'restore')[:2], ('unset', 'random'))
            thread.join(timeout=1)
        self.assertFalse(thread.is_alive())
        self.assertEqual(received, [q for q, _ in exchange])
        self.assertNotIn(SN, output.getvalue())
        self.assertNotIn(MAC, output.getvalue())

    def test_bounded_rx_tx(self):
        cmd = Mock(side_effect=[BEFORE+OK, editor.LOOP+OK, BEFORE+OK])
        with redirect_stdout(io.StringIO()) as output:
            self.assertEqual(editor.operate(cmd, 'rx-tx')[:2], ('unset', 'random'))
        self.assertIn('No optical packets', output.getvalue())
        self.assertEqual(cmd.call_args_list[1].args,
                         ('cat /sys/class/net/pon0/onu_loopback'+editor.RC,))
        for resp in (b'secret'+OK, editor.LOOP.replace(b'rx_frames=3', b'rx_frames=2')+OK,
                     editor.LOOP+b'\nUF_NATIVE_RC=1\n', editor.LOOP+b'\n'+editor.LOOP+OK):
            with self.assertRaises(ValueError) as err:
                editor.operate(Mock(side_effect=[BEFORE+OK, resp]), 'rx-tx')
            self.assertNotIn('secret', str(err.exception))
        live = Mock(return_value=BEFORE.replace(b'0x1f', b'0x08')+OK)
        with self.assertRaises(ValueError):
            editor.operate(live, 'rx-tx')
        self.assertEqual(live.call_count, 1)

    def test_reject_invalid_pair_before_remote_edit(self):
        for pair in [('BAD!', MAC), (SN, '00:00:00:00:00:00'),
                     (SN, '03:00:00:00:00:01'), (SN+'\r', MAC)]:
            cmd = Mock(return_value=BEFORE+OK)
            with patch('native_id.getpass.getpass', side_effect=pair), self.assertRaises(ValueError):
                editor.operate(cmd, 'set')
            cmd.assert_called_once_with('uf-gpon identity status'+editor.RC)

    def test_require_correct_firmware_and_idle_driver(self):
        for reply in (b'other firmware'+OK, BEFORE.replace(b'0x1f', b'0x08')+OK,
                      BEFORE.replace(b'rst_done=0', b'rst_done=1')+OK, BEFORE+OK+OK):
            cmd = Mock(return_value=reply)
            with patch('native_id.getpass.getpass') as ask, self.assertRaises(ValueError):
                editor.operate(cmd, 'set')
            ask.assert_not_called()
            self.assertEqual(cmd.call_count, 1)

    def test_only_send_after_prompt(self):
        cmd = Mock(side_effect=[BEFORE+OK, b'', ValueError('Lost MAC prompt'), b''])
        with patch('native_id.getpass.getpass', side_effect=[SN, MAC]), self.assertRaises(ValueError):
            editor.operate(cmd, 'set')
        self.assertEqual(cmd.call_args_list[-2].args, (SN,))
        self.assertEqual(cmd.call_args.args, ('',))
        self.assertNotIn(MAC, str(cmd.call_args_list))

    def test_interrupted_local_entry_sends_no_edit(self):
        cmd = Mock(return_value=BEFORE+OK)
        with patch('native_id.getpass.getpass', side_effect=[SN, KeyboardInterrupt]), \
                self.assertRaises(KeyboardInterrupt):
            editor.operate(cmd, 'set')
        cmd.assert_called_once_with('uf-gpon identity status'+editor.RC)

    def test_single_field_and_no_untrusted_output(self):
        for field, value, after in [('serial', SN, BEFORE.replace(b'unset', b'configured')),
                                    ('mac', MAC, BEFORE.replace(b'random', b'configured'))]:
            with patch('native_id.getpass.getpass', return_value=value), redirect_stdout(io.StringIO()) as output:
                cmd = Mock(side_effect=[BEFORE+OK, b'', editor.SUCCESS+OK, after+OK])
                editor.operate(cmd, 'set', field)
                self.assertEqual(cmd.call_args_list[2].args, (value,))
                cmd = Mock(side_effect=[BEFORE+OK, b'', value.encode()+b'\nUF_NATIVE_RC=1\n'])
                with self.assertRaises(ValueError) as error:
                    editor.operate(cmd, 'set', field)
            self.assertNotIn(value, output.getvalue()+str(error.exception))


if __name__ == '__main__':
    unittest.main()
