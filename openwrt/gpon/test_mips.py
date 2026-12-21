"""Exercise the packaged GPON service on a private Unix socket with synthetic data."""
import io
import json
import os
from pathlib import Path
import pty
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

import monitor
import native_id
from mips_tools import extract_tools
import serial_test as serial
import replay_reset
from test_monitor import PORTS, READY, BODY

PENDING = b'version=0x11110320 ready=0 valid=0\nrst_done=0 soft_rst=0\n'


@unittest.skipUnless(os.environ.get('UF_QEMU_MIPS'), 'Run bash scripts/test.sh --mips')
class TestMipsService(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        guest = tempfile.TemporaryDirectory()
        cls.addClassCleanup(guest.cleanup)
        cls.root = Path(guest.name)
        extract_tools(cls.root)
        cls.runner = [os.environ['UF_QEMU_MIPS'], '-L', guest.name]

    def setUp(self):
        lab = tempfile.TemporaryDirectory()
        self.addCleanup(lab.cleanup)
        self.lab = Path(lab.name)
        self.ports = self.lab / 'uf_ports'
        self.gtc = self.lab / 'uf_gtc'
        self.ports.write_bytes(PORTS)
        self.gtc.write_bytes(PENDING)
        self.socket = self.lab / 'bus.sock'
        program = self.lab / 'ufiber.uc'
        # Redirect only the three driver files and the ubus socket.
        source = serial.SERVICE.read_text()
        self.assertEqual(source.count('/sys/kernel/debug/'), 3)
        self.assertEqual(source.count('ubus.connect()'), 1)
        source = source.replace('/sys/kernel/debug/', str(self.lab)+'/')
        source = source.replace('ubus.connect()', f'ubus.connect({json.dumps(str(self.socket))})')
        program.write_text(source)
        self.cmd = [*self.runner, self.root/'ucode', '-L', self.root/'modules', program]

    def invoke(self, action, code):
        proc = subprocess.run([*self.cmd,action], capture_output=True, timeout=4)
        self.assertEqual(proc.returncode,code,proc.stderr)
        return proc.stdout

    def test_bundled_reset_writer(self):
        # Run the packaged shell and RAM test. Redirect only the executable
        # invocation through QEMU. Neither debugfs file needs to exist.
        self.ports.unlink()
        self.gtc.unlink()
        script = (monitor.HERE/'uf-gpon').read_text().replace(
            'exec /usr/bin/uf-reset-test', 'exec "$QEMU" -L "$GUEST" "$GUEST/uf-reset-test"')
        cmd = [*self.runner,self.root/'busybox','ash','-c',script,'uf-gpon','test-reset']
        env = dict(os.environ, QEMU=self.runner[0], GUEST=str(self.root))
        result = subprocess.run(cmd, env=env, capture_output=True, check=True, timeout=5)
        self.assertIn(replay_reset.SUCCESS, result.stdout.splitlines())
        self.assertIn(replay_reset.INITIALIZED, result.stdout.splitlines())
        self.assertIn(b'No hardware writes.', result.stdout)

    def identity_script(self):
        # Keep the sysfs readback separate from the single request written by ash.
        script = (monitor.HERE/'uf-gpon').read_text().replace('/sys/class/net/pon0', str(self.lab))
        script = script.replace('/root/.uf-id', str(self.lab)).replace('/sys/class/ieee80211', str(self.lab))
        return script.replace('> "$pon/onu_identity"', '> "$pon/request"')

    def test_interactive_identity(self):
        # Drive the image's real ash read -rs through a terminal. An interrupted
        # second prompt must return to the shell without submitting the pair.
        sn, mac = 'LabS01ab00ff', '02:00:00:CA:FE:01'
        pair = 'LabS01AB00FF 02:00:00:ca:fe:01'
        (self.lab/'onu_status').touch()
        (self.lab/'onu_identity').write_text(pair+'\n')
        (self.lab/'address').write_text(mac.lower()+'\n')
        request = self.lab/'request'
        script = ('IFS= read -r line || exit 2\n'
                  'trap \'echo UF_NATIVE_RC=$?; printf "root@uf-wifi-ram:~# "\' EXIT\n'
                  + self.identity_script())
        for stop in (True, False):
            master, slave = pty.openpty()
            self.addCleanup(os.close, master)
            self.addCleanup(os.close, slave)
            transcript = io.BytesIO()
            uart = monitor.boot.Console(master, transcript)

            def cmd(line, until=serial.PROMPT):
                os.write(master, line.encode()+b'\r')
                data = uart.receive(4, until)
                self.assertTrue(data.endswith(until), data)
                if stop and until == native_id.FIELDS['mac'][0]:
                    raise KeyboardInterrupt
                return data[:-len(until)].replace(b'\r', b'')

            with subprocess.Popen([*self.runner, self.root/'busybox', 'ash', '-c', script,
                                   'uf-gpon', 'identity', 'set', 'both'], stdin=slave,
                                  stdout=slave, stderr=slave) as proc, \
                    patch('native_id.getpass.getpass', side_effect=[sn, mac]):
                try:
                    if stop:
                        with self.assertRaises(KeyboardInterrupt):
                            native_id.set_fields(cmd, 'both')
                        self.assertEqual(proc.wait(3), 1)
                        self.assertFalse(request.exists())
                    else:
                        self.assertIn(native_id.SUCCESS, native_id.set_fields(cmd, 'both'))
                        self.assertEqual(proc.wait(3), 0)
                        self.assertEqual(request.read_text(), 'both '+pair+'\n')
                finally:
                    if proc.poll() is None:
                        proc.kill()
            for private in (sn, mac):
                self.assertNotIn(private.lower().encode(), transcript.getvalue().lower())

    def test_native_identity(self):
        script = self.identity_script()
        cmd = [*self.runner, self.root/'busybox', 'ash', '-c', script, 'uf-gpon', 'identity']
        request = self.lab/'request'
        serial_number = 'LabS01AB00FF'
        mac = '02:00:00:ca:fe:01'
        pair = f'{serial_number}\n{mac}\n'

        def invoke(action, data='', code=0):
            result = subprocess.run([*cmd, *action.split()], input=data, text=True,
                                    capture_output=True, timeout=5)
            self.assertEqual(result.returncode, code, result.stderr)
            for private in (serial_number, mac):
                self.assertNotIn(private.lower(), (result.stdout+result.stderr).lower())
            return result.stdout

        invoke('set', pair, 1)
        (self.lab/'onu_status').write_text('serial=unset mac=random driver_tx=disabled registration=unsupported\n')
        (self.lab/'onu_test').write_text('Synthetic test passed\n')
        (self.lab/'onu_identity').write_text(f'{serial_number} {mac}\n')
        (self.lab/'address').write_text(mac+'\n')
        self.assertIn('tx=disabled', invoke(''))
        self.assertIn('Synthetic test passed', invoke('test'))
        invoke('set serial extra', code=2)
        for data in ('LabS01AB00FZ\n', serial_number+'\n', pair.replace('02:', '03:'),
                     pair.replace(mac, '00:00:00:00:00:00')):
            invoke('set', data, 1)
        for name in ('ap-mac', 'lan-mac', 'wan-mac'):
            (self.lab/name).write_text(f'02:00:00:00:00:02\n{mac}\n')
            invoke('set', pair, 1)
            (self.lab/name).unlink()
        self.assertFalse(request.exists())
        for field, data, expected in (
                ('', 'LabS01ab00ff\n'+mac.upper()+'\n', f'both {serial_number} {mac}'),
                ('both', pair, f'both {serial_number} {mac}'),
                ('serial', serial_number+'\n', f'serial {serial_number}'),
                ('mac', mac+'\n', f'mac {mac}')):
            self.assertIn('verified in RAM', invoke('set '+field, data))
            self.assertEqual(request.read_text(), expected+'\n')
        (self.lab/'address').write_text('02:00:00:00:00:02\n')
        invoke('set', pair, 1)
        (self.lab/'address').write_text(mac+'\n')
        (self.lab/'onu_identity').write_text(f'- {mac}\n')
        invoke('set', pair, 1)
        invoke('restore')
        self.assertEqual(request.read_text(), 'restore\n')
        request.unlink()
        request.mkdir()
        invoke('set', pair, 1)

    def test_activation_check(self):
        script = (monitor.HERE/'uf-gpon').read_text().replace('/sys/class/net/pon0', str(self.lab))
        cmd = [*self.runner, self.root/'busybox', 'ash', '-c', script, 'uf-gpon', 'activation-check']
        self.assertEqual(subprocess.run(cmd, capture_output=True, timeout=4).returncode, 1)
        row = b'lane=off mode=0x1f reset=unconfirmed\nregistration=unsupported\n'
        (self.lab/'onu_preflight').write_bytes(row)
        p = subprocess.run(cmd, capture_output=True, timeout=4)
        self.assertEqual(p.returncode, 2)
        self.assertTrue(p.stdout.startswith(row))
        self.assertIn(b'Keep fiber disconnected', p.stdout)
        self.assertNotIn(b'lane=off', subprocess.run([*cmd, 'enable'], capture_output=True, timeout=4).stdout)

    def test_passive_controls(self):
        script = (monitor.HERE/'uf-gpon').read_text().replace('/sys/kernel/debug/',str(self.lab)+'/')
        cmd = [*self.runner,self.root/'busybox','ash','-c',script,'uf-gpon']
        for name, files in [('pin-check',['uf_tx_mux','uf_tx_gpio']),
                            ('clock-check',['uf_sds_clock']), ('tx-check',['uf_sds_tx'])]:
            def invoke(*args):
                return subprocess.run([*cmd,name,*args],capture_output=True,timeout=4)
            for f in files:
                self.assertNotEqual(invoke().returncode,0)
                (self.lab/f).write_text(f+'\n')
            result = invoke()
            self.assertEqual(result.returncode,0,result.stderr)
            self.assertEqual(result.stdout.decode().splitlines()[:-1],files)
            self.assertRegex(result.stdout.decode().splitlines()[-1],'unknown|unverified')
            self.assertEqual(invoke('enable').returncode,2)

    def test_startup(self):
        self.ports.unlink()
        self.gtc.unlink()
        path = self.lab/'uf_startup'
        self.assertEqual(self.invoke('init-check',1),b'')
        for mode,done,soft,code,msg in [
                (31,0,0,2,b'lane 0 is off'), (12,1,0,2,b'not selected'),
                (8,0,1,2,b'asserted'), (8,0,0,2,b'unconfirmed'),
                (8,1,1,2,b'asserted'), (8,1,0,0,b'completion observed')]:
            row = f'sds0_mode=0x{mode:02x} rst_done={done} soft_rst={soft}\n'.encode()
            path.write_bytes(row)
            result = self.invoke('init-check',code)
            self.assertTrue(result.startswith(row))
            self.assertIn(msg, result)
        for invalid in (b'',row*2,row[:-1],row.replace(b'0x08',b'0x28'),row.replace(b'=1',b'=2')):
            path.write_bytes(invalid)
            self.assertEqual(self.invoke('init-check',1),b'')

    def test_diagnose(self):
        self.assertIn(b'Downstream fields were not read', self.invoke('diagnose',2))
        self.gtc.write_bytes(PENDING.replace(b'soft_rst=0',b'soft_rst=1'))
        self.assertIn(b'Software reset is active', self.invoke('diagnose',2))
        self.gtc.write_bytes(READY+BODY)
        self.assertIn(b'State code 1', self.invoke('diagnose',0))

    def test_snapshot(self):
        for raw, code in ((PENDING,2), (b'version=0x00000000 ready=0 valid=0\n',2),
                          (READY+BODY,0), (READY+BODY.replace(b'frame=0',b'frame=1073741823'),0)):
            self.gtc.write_bytes(raw)
            self.assertEqual(json.loads(self.invoke('snapshot',code)), serial.decode(PORTS,raw))

    def test_invalid_sample(self):
        for raw in (b'', PENDING+BODY, PENDING.replace(b'0 soft', b'1 soft'),
                    READY, READY+BODY+BODY, READY+BODY.replace(b'code=1',b'code=16'),
                    READY+BODY.replace(b'frame=0',b'frame=1073741824')):
            self.gtc.write_bytes(raw)
            self.assertEqual(self.invoke('snapshot',1),b'')
        self.gtc.write_bytes(PENDING)
        self.ports.write_bytes(PORTS.replace(b'0x2f',b'0x3f'))
        self.assertEqual(self.invoke('snapshot',1),b'')

    def background(self, args):
        proc = subprocess.Popen(args, cwd=self.lab, stdout=subprocess.DEVNULL)
        def stop():
            if proc.poll() is None:
                proc.terminate()
                try:
                    proc.wait(timeout=2)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
        self.addCleanup(stop)
        return proc

    def await_ready(self, process, ready):
        for _ in range(80):
            self.assertIsNone(process.poll(), 'Process stopped before startup')
            if ready():
                return
            time.sleep(0.025)
        self.fail('Local ubus test timed out')

    def test_local_ubus(self):
        self.assertEqual(os.getuid(), 0, 'Run bash scripts/test.sh --mips in a rootless sandbox')
        daemon = self.background([*self.runner,self.root/'ubusd','-A',self.lab,'-s',self.socket])
        self.await_ready(daemon,self.socket.exists)
        client = [*self.runner,self.root/'ubus','-s',self.socket]
        service = self.background([*self.cmd,'serve'])
        self.await_ready(service, lambda: b'ufiber' in subprocess.check_output(
            [*client,'list'], timeout=3).splitlines())
        def query(command):
            self.assertEqual(command, 'ubus call ufiber status')
            return subprocess.check_output([*client,'call','ufiber','status'],timeout=3)
        for raw in (PENDING,READY+BODY,PENDING):
            self.gtc.write_bytes(raw)
            serial.check_service(query,serial.decode(PORTS,raw))
        self.gtc.write_bytes(READY)
        proc = subprocess.run([*client,'call','ufiber','status'],capture_output=True,timeout=3)
        self.assertNotEqual(proc.returncode,0)
        self.assertNotIn(b'state_code',proc.stdout)


if __name__ == '__main__':
    unittest.main()
