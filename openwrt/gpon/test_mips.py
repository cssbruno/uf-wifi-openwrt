"""Exercise the packaged GPON service on a private Unix socket with synthetic data."""
import json
import os
from pathlib import Path
import subprocess
import tempfile
import time
import unittest

import monitor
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
