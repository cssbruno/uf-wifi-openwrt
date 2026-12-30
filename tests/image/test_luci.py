"""Run the actual MIPS LuCI dispatcher, CGI, ubusd and rpcd in the private test namespace."""
import os
import http.client
import json
import socket
import ssl
from pathlib import Path
import re
import stat
import subprocess as sp
import shutil
import shlex
import time
import unittest
from urllib.parse import urlencode
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON

from router import verified_files


class LuCI(unittest.TestCase):
    def setUp(self):
        self.assertEqual(os.getuid(), 0, 'Use tests/run.sh --router in its private namespace')
        root = Path('/guest')
        self.assertTrue((root/'dev/urandom').exists())
        shutil.copy(os.environ['UF_QEMU_MIPS'], root/'qemu')
        def enter():
            os.chroot(root)
            os.chdir('/')
        self.enter = enter
        for name, (mode, body, _) in verified_files().items():
            path = root/name
            if stat.S_ISDIR(mode):
                path.mkdir(parents=True, exist_ok=True)
            elif stat.S_ISREG(mode):
                path.write_bytes(body)
                path.chmod(mode & 0o777)
            elif stat.S_ISLNK(mode):
                path.symlink_to(body.rstrip(b'\0').decode())
        # Test a synthetic login only. The real password never enters the VM.
        password = sp.check_output(['openssl','passwd','-6','-stdin'], input=b'lab-only\n').strip()
        conf = root/'etc/config/rpcd'
        conf.write_bytes(re.sub(rb"option password '[^']+'", b"option password '"+password+b"'", conf.read_bytes()))
        self.runner = ['/qemu']
        (root/'tmp/run').mkdir(exist_ok=True)
        self.root = root
        self.pon = root/'sys/class/net/pon0'
        self.pon.mkdir(parents=True)
        self.secret = root/'tmp/uf-luci/slid'
        self.secret.parent.mkdir(exist_ok=True, mode=0o700)
        for name, value in {
            'onu_optics': 'europa_v1 state=matched calibration=unverified',
            'onu_status': 'rtl9607c-onu-v1 serial=configured mac=configured mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported',
            'onu_preflight': ('serial=configured mac=configured lane=off mode=0x1f reset=unconfirmed\n'
                              'clock_stop=0 override125=1 burst_override=1\n'
                              'controller_state_code=unavailable\n'
                              'clock_lock=unverified physical_tx=unknown driver_tx=disabled registration=unsupported'),
            'onu_vlans': 'live=0 untagged=0 other=0', 'onu_channel': 'channel=unavailable',
            'onu_service': 'service=detached',
            'onu_guard': 'guard=idle last=none phase=0 trips=0',
            'onu_storage': 'profile_v1 state=loaded generation=1', 'onu_profile':'auto',
            'onu_identity':'TEST00000000 02:00:00:00:00:01', 'address':'02:00:00:00:00:01'
        }.items():
            (self.pon/name).write_text(value+'\n')
        (root/'proc/net/vlan').mkdir(parents=True)
        (root/'proc/net/vlan/config').write_text('pon0.600 | 600 | pon0\n')
        for prog in ['sbin/ubusd','sbin/rpcd']:
            proc = sp.Popen([*self.runner, '/'+prog],preexec_fn=enter)
            self.addCleanup(proc.wait, 3)
            self.addCleanup(proc.terminate)
            deadline = time.monotonic() + 12
            # ubusd answers a list request. rpcd also registers the session object.
            args = ['session'] if prog.endswith('rpcd') else []
            while True:
                self.assertIsNone(proc.poll(), prog)
                if time.monotonic() >= deadline:
                    self.fail(f'{prog} did not become ready')
                probe = sp.run([*self.runner, '/bin/ubus', '-t', '1', 'list', *args],
                               preexec_fn=enter, capture_output=True, timeout=3)
                if probe.returncode == 0 and (not args or b'session' in probe.stdout.splitlines()):
                    break
                time.sleep(.05)
        self.cookie = ''

    def request(self, path='/admin/network/gpon', data=None, **kwargs):
        raw = urlencode(data or {}).encode()
        env = dict(PATH='/usr/sbin:/usr/bin:/bin', REMOTE_ADDR='192.168.58.100',
                   SERVER_NAME='192.168.58.1', SERVER_PORT='443', HTTPS='on',
                   SCRIPT_NAME='/cgi-bin/luci', PATH_INFO=path, HTTP_COOKIE=self.cookie,
                   REQUEST_METHOD='GET' if data is None else 'POST',
                   CONTENT_TYPE='application/x-www-form-urlencoded', CONTENT_LENGTH=str(len(raw)))
        env.update(kwargs)
        reply = sp.run([*self.runner,'/usr/bin/ucode','/www/cgi-bin/luci'],
                       env=env, preexec_fn=self.enter, input=raw, stdout=sp.PIPE, timeout=8, check=True)
        return reply.stdout.decode()

    def check_ip_https(self, script):
        # Only the private Bubblewrap network with loopback. No host LAN.
        parent = os.environ.get('UF_PARENT_NET')
        self.assertTrue(parent and parent != os.readlink('/proc/self/ns/net'))
        self.assertEqual(socket.if_nameindex(), [(1, 'lo')])
        ip = '192.168.58.1'
        sp.run(['ip', 'addr', 'add', ip+'/32', 'dev', 'lo'], check=True)
        cert = (self.secret.parent/'cert').read_bytes()
        ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_CLIENT)
        ctx.load_verify_locations(cadata=ssl.DER_cert_to_PEM_cert(cert))
        args = shlex.split(next(x for x in script.splitlines() if x.startswith('exec ')).replace('$dir', '/tmp/uf-luci'))
        server = sp.Popen(['/qemu', *args[1:]], preexec_fn=self.enter)
        try:
            for _ in range(50):
                self.assertIsNone(server.poll())
                try:
                    sock = socket.create_connection((ip, 443), timeout=3)
                    break
                except ConnectionRefusedError:
                    time.sleep(.05)
            else:
                self.fail('uhttpd did not start')
            with sock, self.assertRaises(ssl.SSLCertVerificationError) as mismatch:
                ctx.wrap_socket(sock, server_hostname='192.168.58.2')
            self.assertIn('IP address mismatch', mismatch.exception.verify_message)
            for _ in range(2):
                client = http.client.HTTPSConnection(ip, context=ctx, timeout=5)
                try:
                    client.connect()
                    self.assertEqual(client.sock.getpeercert()['subjectAltName'], (('IP Address', ip),))
                    client.request('GET', '/index.html')
                    response = client.getresponse()
                    self.assertEqual(response.status, 200)
                    self.assertEqual(response.read(), (self.root/'www/index.html').read_bytes())
                finally:
                    client.close()
            print('MIPS HTTPS verified IPv4 SAN, rejected wrong IP and served two exact LuCI pages')
        finally:
            server.terminate()
            server.wait(5)

    def check_ipoe(self, token, binding):
        """Use the real CGI and ubus transport, with a service recorder in place of PID 1."""
        page = '/admin/network/ipoe'
        apply = page+'/apply'
        self.assertIn('Service manager unavailable', self.request(page))
        record = self.root/'tmp/ipoe-instance'
        mock = self.root/'tmp/ipoe-service.uc'
        mock.write_text(r'''
const loop = require('uloop');
const fs = require('fs');
loop.init();
const conn = require('ubus').connect();
const file = '/tmp/ipoe-instance';
let state = {};
const handle = conn.publish('service', {
    list: {
        args: { name: '', verbose: true },
        call: function(req) {
            if (req.args.name != 'uf-ipoe') return 2;
            if (fs.stat(file + '.exited') && state['uf-ipoe'])
                state['uf-ipoe'].instances.wan.running = false;
            return state;
        }
    },
    set: {
        args: { name: '', instances: {} },
        call: function(req) {
            if (req.args.name != 'uf-ipoe' || fs.stat(file)) return 2;
            fs.writefile(file, sprintf('%J', req.args));
            req.args.instances.wan.running = true;
            state['uf-ipoe'] = { instances: req.args.instances };
            return {};
        }
    },
    'delete': {
        args: { name: '', instance: '' },
        call: function(req) {
            if (req.args.name != 'uf-ipoe' || req.args.instance != 'wan') return 2;
            fs.unlink(file);
            if (fs.stat(file + '.exited')) fs.unlink(file + '.exited');
            state = {};
            return {};
        }
    }
});
if (!handle) exit(1);
fs.writefile('/tmp/ipoe-ready', 'ready');
loop.run();
''')
        proc = sp.Popen([*self.runner, '/usr/bin/ucode', '/tmp/ipoe-service.uc'], preexec_fn=self.enter)
        self.addCleanup(proc.wait, 5)
        self.addCleanup(proc.terminate)
        for _ in range(100):
            self.assertIsNone(proc.poll())
            if (self.root/'tmp/ipoe-ready').exists():
                break
            time.sleep(.05)
        self.assertTrue((self.root/'tmp/ipoe-ready').exists())
        guard = self.pon/'onu_guard'
        self.assertFalse(guard.exists())
        guard.write_text('guard=running last=none phase=0 trips=0\n')
        devices = self.pon/'onu_handoffs'
        current = ('handoffs=v1 generation=9 0:6:1:1:0:0 202:8:0:0:0:0 303:0:0:0:0:0 '
                   '600:7:1:1:1:0 4083:10:0:0:0:0\n')
        devices.write_text(current)
        self.assertIn('Internet on the ONU', self.request('/'))
        view = self.request(page)
        self.assertNotIn('Start DHCP<', view)
        for text in ('Connect and share', 'Router mode in RAM', 'name="secret"', 'value="pppoe"'):
            self.assertIn(text, view)
        self.assertIn('value="untagged"', view)
        self.assertIn('value="303"', view)
        self.assertNotIn('value="600"', view)
        form = dict(token=token, action='start', mode='watch', service='303', generation='9')
        self.assertIn('405', self.request(apply))
        self.assertIn('403', self.request(apply, dict(form, token='bad')))
        for change in (dict(service='303 600'), dict(service='600'), dict(service='4084'),
                       dict(mode='other'), dict(generation='8'), dict(action='other')):
            self.assertNotIn('Start requested', self.request(apply, dict(form, **change)))
            self.assertFalse(record.exists())
        for bad in (current.replace('generation=9', 'generation=8'), current.replace('303:', '302:'),
                    current.replace('303:0:0:0:0:0', '303:11:0:0:1:1'), current+'UNTRUSTED'):
            devices.write_text(bad)
            reply = self.request(apply, form)
            self.assertNotIn('UNTRUSTED', reply)
            self.assertFalse(record.exists())
        devices.write_text(current)
        grant = self.pon/'onu_binding'
        grant.write_text(binding.replace('encrypted=0', 'encrypted=?'))
        self.assertNotIn('Start requested', self.request(apply, form))
        self.assertFalse(record.exists())
        for state in ('0', '1'):
            grant.write_text(binding.rstrip().replace('encrypted=0', 'encrypted=?') + ' olt_config=' + state + '\n')
            self.assertIn('value="303"', self.request(page))
        for bad in ('2', '00', '0 olt_config=1'):
            grant.write_text(binding.rstrip().replace('encrypted=0', 'encrypted=?') + ' olt_config=' + bad + '\n')
            self.assertNotIn('value="303"', self.request(page))
        grant.write_text(binding)
        lock = self.root/'tmp/uf-ipoe'
        lock.mkdir()
        self.assertNotIn('value="start"', self.request(page))
        self.assertIn('already in use', self.request(apply, form))
        self.assertIn('No session', self.request(apply, dict(token=token, action='stop')))
        self.assertFalse(record.exists())
        # Only a lock whose owner is known to be gone can be started over.
        # Its link may still be up and have an address.
        devices.write_text(current.replace('303:0:0:0:0:0', '303:11:1:1:1:0'))
        owner, process = lock/'pid', self.root/'proc/4242'
        process.mkdir()
        for number, program in (('4242', '/bin/sh\0/usr/bin/uf-ipoe\0watch\0'), ('', ''), ('-1', ''), ('4242 ', ''), ('../x', '')):
            owner.write_text(number+'\n')
            (process/'cmdline').write_text(program)
            self.assertIn('already in use', self.request(apply, form))
            self.assertFalse(record.exists())
        owner.write_text('4242\n')
        (process/'cmdline').write_text('/sbin/other\0')
        self.assertIn('value="303"', self.request(page))
        (process/'cmdline').unlink()
        process.rmdir()
        self.assertIn('value="303"', self.request(page))
        self.assertNotIn('Start requested', self.request(apply, dict(form, generation='8')))
        self.assertIn('Start requested', self.request(apply, form))
        self.assertIn('Stop requested', self.request(apply, dict(token=token, action='stop')))
        owner.unlink()
        lock.rmdir()
        devices.write_text(current)
        # A stopped procd instance must be retired before the next request.
        # Also exercise a tagged-only and a native-only binding.
        prefix = binding.split('untagged=')[0]
        grant.write_text(prefix+'untagged=0 vlans=600\n')
        devices.write_text('handoffs=v1 generation=9 600:7:0:0:0:0\n')
        self.assertNotIn('value="untagged"', self.request(page))
        self.assertIn('Start requested', self.request(apply, dict(form, service='600')))
        self.assertEqual(json.loads(record.read_text())['instances']['wan']['command'][-1], '600')
        lock.mkdir()
        state = lock/'state'
        header = 'ipoe=v1 generation=9 vid=600 index=7 mode=watch phase='
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:0:0\n')
        for phase, expected in (('discover', 'Requesting IPv4'), ('retry', 'Trying again automatically')):
            state.write_text(header+phase+'\n')
            self.assertIn(expected, self.request(page))
        active = header+'active\n'
        state.write_text(active)
        self.assertNotIn('gateway and DNS routes', self.request(page))
        for flags in ('1:0:1:0', '1:1:1:1', '1:1:2:0', '0:0:1:0'):
            devices.write_text(f'handoffs=v1 generation=9 600:7:{flags}\n')
            self.assertNotIn('gateway and DNS routes', self.request(page))
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:1:0\n')
        self.assertIn('gateway and DNS routes', self.request(page))
        for wrong in (active.replace('generation=9', 'generation=8'), active.replace('index=7', 'index=8'),
                      active.replace('watch', 'run'), active.replace('600', '303'), active+'UNTRUSTED'):
            state.write_text(wrong)
            view = self.request(page)
            self.assertNotIn('gateway and DNS routes', view)
            self.assertNotIn('UNTRUSTED', view)
        grant.write_text('binding=unavailable')
        state.write_text(header+'waiting\n')
        self.assertIn('Waiting for a new GPON authorization', self.request(page))
        state.unlink()
        lock.rmdir()
        record.with_suffix('.exited').touch()
        grant.write_text(binding)
        devices.write_text(current)
        for selection, mode in (('303', 'watch'), ('untagged', 'run')):
            if selection == 'untagged':
                grant.write_text(prefix+'untagged=1 vlans=-\n')
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:0:0\n')
                self.assertNotIn('value="303"', self.request(page))
            reply = self.request(apply, dict(form, service=selection, mode=mode))
            self.assertIn('Start requested', reply)
            self.assertIn('Stop DHCP', reply)
            self.assertEqual(json.loads(record.read_text()), {
                'name': 'uf-ipoe', 'instances': {'wan': {
                    'command': ['/usr/bin/uf-ipoe', mode, selection], 'term_timeout': 15,
                    'env': {'UF_IPOE_GENERATION': '9'}}}})
            self.assertIn('already in use', self.request(apply, form))
            if selection == 'untagged':
                lock.mkdir()
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:1:0\n')
                native = 'ipoe=v1 generation=9 vid=0 index=6 mode=run phase='
                state.write_text(native+'active\n')
                self.assertIn('gateway and DNS routes', self.request(page))
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:0:0\n')
                state.write_text(native+'retry\n')
                self.assertNotIn('Trying again automatically', self.request(page))
                state.unlink()
                lock.rmdir()
            grant.write_text('binding=unavailable')
            self.assertIn('Stop requested', self.request(apply, dict(token=token, action='stop')))
            self.assertFalse(record.exists())
            grant.write_text(binding)
        self.check_pppoe(token, form, lock, record)
        grant.write_text(binding)
        devices.write_text(current)
        pending = dict(token=token, action='await', generation='0', service='auto', vid='')
        self.assertNotIn('Wait requested', self.request(apply, pending))
        grant.write_text('binding=unavailable\n')
        self.assertNotIn('Wait requested', self.request(apply, pending))
        devices.write_text('handoffs=unavailable\n')
        guard.write_text('guard=blocked last=signal phase=5 trips=1\n')
        self.assertNotIn('value="await"', self.request(page))
        self.assertNotIn('Wait requested', self.request(apply, pending))
        guard.write_text('guard=idle last=none phase=0 trips=0\n')
        self.assertIn('value="await"', self.request(page))
        self.assertIn('403', self.request(apply, dict(pending, token='bad')))
        for change in (dict(generation='9'), dict(service='600'), dict(vid='303'),
                       *(dict(service='vlan', vid=v) for v in ('', '0', '0303', '4084', '303 600'))):
            self.assertNotIn('Wait requested', self.request(apply, dict(pending, **change)))
            self.assertFalse(record.exists())
        for choice, vid in (('untagged', ''), ('vlan', '303'), ('auto', '')):
            reply = self.request(apply, dict(pending, service=choice, vid=vid))
            self.assertIn('Wait requested', reply)
            instance = json.loads(record.read_text())['instances']['wan']
            self.assertEqual(instance['command'], ['/usr/bin/uf-ipoe', 'await', vid or choice])
            self.assertEqual(instance['env'], {'UF_IPOE_GENERATION': '0'})
            lock.mkdir()
            state.write_text('ipoe=pending request=600\n')
            self.assertNotIn('Waiting for the first GPON authorization', self.request(page))
            state.write_text(f'ipoe=pending request={vid or choice}\n')
            self.assertIn('Waiting for the first GPON authorization', self.request(page))
            if choice == 'auto':
                guard.write_text('guard=running last=none phase=0 trips=0\n')
                state.write_text(active)
                grant.write_text(binding)
                devices.write_text(current)
                self.assertNotIn('gateway and DNS routes', self.request(page))
                grant.write_text(prefix+'untagged=0 vlans=600\n')
                devices.write_text('handoffs=v1 generation=9 600:7:1:1:1:0\n')
                self.assertIn('gateway and DNS routes', self.request(page))
            self.assertIn('Stop requested', self.request(apply, dict(token=token, action='stop')))
            state.unlink()
            lock.rmdir()
        grant.write_text(binding)
        devices.unlink()
        guard.unlink()
        print('LuCI IPoE verified forms, grant selection, DHCP phases, stale state rejection and service control.')

    def check_pppoe(self, token, form, lock, record):
        """The login must reach only its private file, never the page or procd."""
        page = '/admin/network/ipoe'
        apply = page+'/apply'
        login = self.root/'tmp/uf-pppoe/login'
        user, secret = 'customer@test', '<b>"a\\\'&$#</b>'
        (self.pon/'onu_binding').write_text(
            'binding=v1 epoch=2 revision=4 generation=9 state=5 onu_id=42 omcc_gem=427 alloc_id=1451 '
            'tcont=32769 gem=1724 queue_us=32770 queue_ds=35 omci=basic encrypted=0 untagged=0 vlans=600\n')
        devices = self.pon/'onu_handoffs'
        devices.write_text('handoffs=v1 generation=9 600:7:0:0:0:0\n')
        dial = dict(form, service='600', access='pppoe', user=user, secret=secret)
        self.assertIn('Invalid connection type', self.request(apply, dict(dial, access='pptp')))
        for change in (dict(user=''), dict(secret=''), dict(user='a b'), dict(secret='x\ny'), dict(user='café'),
                       dict(secret='x'*64)):
            self.assertIn('Check the PPPoE username', self.request(apply, dict(dial, **change)))
            self.assertFalse(record.exists() or login.exists())
        # A directory that others can enter is not a safe place.
        login.parent.mkdir()
        login.parent.chmod(0o755)
        self.assertIn('Check the PPPoE username', self.request(apply, dial))
        login.parent.chmod(0o700)
        reply = self.request(apply, dial)
        self.assertIn('Start requested', reply)
        self.assertIn('Stop PPPoE', reply)
        self.assertEqual(login.read_text(), f'{user}\n{secret}\n')
        self.assertEqual((login.stat().st_mode & 0o777, login.parent.stat().st_mode & 0o777), (0o600, 0o700))
        instance = json.loads(record.read_text())['instances']['wan']
        self.assertEqual(instance['env'], {'UF_IPOE_GENERATION': '9', 'UF_IPOE_ACCESS': 'pppoe'})
        self.assertEqual(instance['command'], ['/usr/bin/uf-ipoe', 'watch', '600'])
        lock.mkdir()
        header = 'ipoe=v1 generation=9 vid=600 index=7 mode=watch phase='
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:0:0\n')
        views = [reply, record.read_text()]
        for phase, expected in (('discover', 'Connecting by PPPoE'), ('auth', 'Username or password refused'),
                                ('retry', 'PPPoE session ended'), ('active', 'PPPoE connected')):
            (lock/'state').write_text(header+phase+'\n')
            views.append(self.request(page))
            self.assertIn(expected, views[-1])
        for view in views:
            self.assertNotIn(user, view)
            self.assertNotIn('$#', view)
        # An IPv4 address on the PON link does not belong to PPPoE.
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:1:0\n')
        self.assertNotIn('PPPoE connected', self.request(page))
        (lock/'state').unlink()
        lock.rmdir()
        self.assertIn('Stop requested', self.request(apply, dict(token=token, action='stop')))
        self.assertFalse(login.exists() or record.exists())
        login.parent.rmdir()
        print('LuCI PPPoE verified login storage, refusals, phases and removal on stop.')

    def test_browser(self):
        script = (self.root/'usr/libexec/uf-luci').read_text().replace(chr(92)+'\n',' ')
        command = next(x for x in script.splitlines() if 'px5g selfsigned' in x)
        args = shlex.split(command.replace('$dir', '/tmp/uf-luci'))
        sp.run(['/qemu', '/usr/sbin/px5g', *args[1:]], preexec_fn=self.enter, check=True)
        self.assertGreater((self.secret.parent/'cert').stat().st_size, 100)
        self.check_ip_https(script)
        sp.run(['/qemu','/bin/date','-d','@1797619815'],preexec_fn=self.enter,check=True)
        init = (self.root/'etc/init.d/uf-luci').read_text().replace(chr(92)+'\n',' ')
        args = shlex.split(next(x for x in init.splitlines() if 'command /usr/sbin/dnsmasq' in x))
        sp.run(['/qemu',*args[2:],'--test'],preexec_fn=self.enter,check=True)
        self.assertIn('Sign in to LuCI', self.request('/'))
        self.assertIn('Sign in to LuCI', self.request('/admin/network/ipoe'))
        self.assertIn('Sign in to LuCI', self.request())
        self.assertIn('Wrong username', self.request(data=dict(luci_username='admin', luci_password='wrong')))
        self.assertIn('403', self.request(QUERY_STRING='luci_password=invalid'))
        self.assertIn('403', self.request(REMOTE_ADDR='203.0.113.2'))
        self.assertIn('403', self.request(HTTPS='off'))
        page = self.request(data=dict(luci_username='admin', luci_password='lab-only'))
        cookie = re.search(r'Set-Cookie: (sysauth_https=\w+);.*HttpOnly; secure', page, re.I)
        self.assertTrue(cookie, page[:320])
        self.cookie = cookie[1]
        page = self.request()
        self.assertIn('Waiting for GPON service', page)
        self.assertIn('No controller attached', page)
        self.assertIn('Two copies verified in RAM', page)
        self.assertIn('No active supervision', page)
        self.assertIn('None recorded', page)
        dma = self.pon/'onu_dma'
        row = 'dma=v1 rx=4294967295 tx=31 stalled=2 stale=8 recovered=2 expired=0'
        self.assertIn('Receive DMA events</dt><dd>No reading', page)
        dma.write_text(row)
        page = self.request()
        self.assertIn('RX accepted >=4294967295 · OMCI replies transmitted 31', page)
        self.assertIn('Queue full 2 · Stale frames dropped 8 · Resumed 2 · Expired 0', page)
        for bad in (row+' EXAMPLE', row.replace('7295', '7296'), row.replace('v1', 'v2'),
                    row.replace('=31', '=031'), row.replace('=8', '=-1'), row[:-2]):
            dma.write_text(bad)
            page = self.request()
            self.assertIn('Receive DMA events</dt><dd>No reading', page)
            self.assertNotIn('EXAMPLE', page)
        ingress = self.pon/'onu_ingress'
        row = 'ingress=v1 accepted=4294967295 stale=3 inactive=1 rejected=4'
        self.assertIn('Frames received from the PON</dt><dd>No reading', page)
        ingress.write_text(row)
        page = self.request()
        self.assertIn('Accepted >=4294967295 · Rejected 4', page)
        self.assertIn('Previous session 3 · Service inactive 1', page)
        for bad in ('ingress=unavailable', row+' EXAMPLE', row.replace('v1', 'v2'),
                    row.replace('7295', '7296'), row.replace('=3', '=03'), row[:-2]):
            ingress.write_text(bad)
            page = self.request()
            self.assertIn('Frames received from the PON</dt><dd>No reading', page)
            self.assertNotIn('EXAMPLE', page)
        data = self.pon/'onu_data'
        row = 'data=v1 posted=11 completed=7 discarded=3 pending=1 busy=1 faults=2'
        self.assertIn('Transmit DMA events</dt><dd>No reading', page)
        data.write_text(row)
        page = self.request()
        self.assertIn('Posted 11 · Completed 7 · Pending 1', page)
        self.assertIn('Discarded 3 · Queue full 1 · Faults 2', page)
        data.write_text(row.replace('11','4294967295').replace('=7 ', '=4294967295 '))
        self.assertIn('Posted >=4294967295 · Completed >=4294967295', self.request())
        for bad in ('data=unavailable', row+' EXAMPLE', row.replace('v1', 'v2'),
                    row.replace('=11', '=12'), row.replace('=3', '=03'), row+'4294967295',
                    row.replace('11', '2058').replace('pending=1', 'pending=2048')):
            data.write_text(bad)
            page = self.request()
            self.assertIn('Transmit DMA events</dt><dd>No reading', page)
            self.assertNotIn('EXAMPLE', page)
        gtc = self.pon/'onu_gtc'
        row = 'gtc=v1 o5=4 to1=3 polled=4294967295 irq_faults=1'
        self.assertIn('GPON events</dt><dd>No reading', page)
        gtc.write_text(row)
        snapshot = self.request()
        self.assertIn('Entries into O5 4 · TO1 timeouts 3', snapshot)
        self.assertIn('GTC polling cycles >=4294967295 · Interrupt faults 1', snapshot)
        for bad in (row.replace('v1', 'v2'), row.replace('7295','7296'), row.replace('=3 ', '=03 '),
                    row[:-1], row + ' unexpected'):
            gtc.write_text(bad)
            snapshot = self.request()
            self.assertIn('GPON events</dt><dd>No reading', snapshot)
            self.assertNotIn('unexpected', snapshot)
        guard = self.pon/'onu_guard'
        for line, state, last in (
                ('prepared last=timeout phase=0 trips=1', 'Waiting to start',
                 'Start time limit reached · outside a session · Total 1'),
                ('running last=signal phase=0 trips=1', 'Supervision active',
                 'GPON synchronization failed · outside a session · Total 1'),
                ('running last=signal phase=5 trips=7', 'Supervision active', 'Optical alarm · O5 · Total 7'),
                ('running last=signal phase=6 trips=8', 'Supervision active', 'GPON synchronization failed · O6 · Total 8'),
                ('idle last=activation phase=4 trips=8', 'No active supervision',
                 'TO1 activation time limit reached · O4 · Total 8'),
                ('running last=irq phase=2 trips=9', 'Supervision active', 'GPON interrupt · O2 · Total 9'),
                ('running last=dma phase=5 trips=10', 'Supervision active', 'GPON DMA check failed · O5 · Total 10'),
                ('idle last=watchdog phase=5 trips=10', 'No active supervision',
                 'Supervision time limit reached · O5 · Total 10'),
                ('idle last=shutdown phase=0 trips=1', 'No active supervision',
                 'Transceiver shutdown not confirmed · outside a session · Total 1'),
                ('blocked last=supply phase=2 trips=4294967295', 'Restart blocked',
                 'Transceiver power · O2 · Total >=4294967295')):
            guard.write_text('guard='+line)
            current = self.request()
            self.assertIn(state, current)
            self.assertIn(last, current)
        for bad in ('blocked last=none phase=0 trips=0', 'running last=none phase=5 trips=0',
                    'idle last=shutdown phase=0 trips=0', 'idle last=data phase=5 trips=0',
                    'idle last=untrusted phase=1 trips=9', 'idle last=dma phase=5 trips=4294967296',
                    'idle last=frame phase=0 trips=1 untrusted'):
            guard.write_text('guard='+bad)
            current = self.request()
            self.assertIn('Last monitored fault</dt><dd>No reading', current)
            self.assertNotIn('untrusted', current)
        guard.unlink()
        self.assertIn('Transceiver protection</dt><dd>No reading', self.request())
        self.assertIn('Optical calibration pending', page)
        self.assertIn('Optical lane</dt><dd>Off<', page)
        self.assertIn('125 MHz override, burst override', page)
        self.assertIn('Not measured', page)
        pre = self.pon/'onu_preflight'
        off = pre.read_text()
        node = self.pon/'onu_status'
        idle = node.read_text()
        self.assertIn('TX by the driver</dt><dd>Disabled<', page)
        for bad in ('', 'invalid driver_tx=enabled registration=managed'):
            node.write_text(bad)
            self.assertIn('TX by the driver</dt><dd>No reading<', self.request())
        node.write_text(idle)
        for bad in (off.replace('off', 'gpon'), off.replace('disabled', 'enabled'),
                    off.replace('unavailable', '5'), off.replace('unknown', 'untrusted'),
                    off + 'untrusted\n', ''):
            pre.write_text(bad)
            sample = self.request()
            self.assertIn('Optical lane</dt><dd>No reading', sample)
            self.assertNotIn('untrusted', sample)
            self.assertNotIn('burst override', sample)
        node.write_text(idle.replace('0x1f rst_done=0', '0x08 rst_done=1'))
        pre.write_text(off.replace('off mode=0x1f reset=unconfirmed', 'gpon mode=0x08 reset=complete')
                       .replace('override125=1 burst_override=1', 'override125=0 burst_override=0')
                       .replace('unavailable', '5'))
        sample = self.request()
        self.assertIn('GPON mode selected', sample)
        self.assertIn('GPON MAC reset</dt><dd>Complete<', sample)
        self.assertIn('Not registered with the OLT', sample)
        self.assertIn('Not measured', sample)
        service = self.pon/'onu_service'
        node.write_text(node.read_text().replace('unsupported', 'managed'))
        info = 'service=configured phase=5 omcc=1 ext=1 sync=255 rx=8 tx=2 tcont=1 gem=1 iw=0 lock=1 live=0'
        service.write_text(info)
        sample = self.request()
        self.assertIn('Basic and extended OMCI · MIB 255', sample)
        self.assertIn('RX 8/8 · TX 2/8', sample)
        self.assertIn('Administrative lock', sample)
        for bad in (info.replace('255','256'), info.replace('rx=8','rx=9'), info.replace('phase=5','phase=4'),
                    info.replace('live=0','live=1'), info + ' untrusted'):
            service.write_text(bad)
            sample = self.request()
            self.assertIn('OMCI queues</dt><dd>No reading', sample)
            self.assertNotIn('untrusted', sample)
        node.write_text(node.read_text().replace('disabled', 'enabled'))
        service.write_text(info.replace('lock=1 live=0','lock=0 live=1'))
        sample = self.request()
        self.assertIn('Data interface active', sample)
        self.assertIn('TX by the driver</dt><dd>Enabled<', sample)
        self.assertIn('Optical power</dt><dd>Not measured<', sample)
        binding = self.pon/'onu_binding'
        capture = (EXAMPLES/'onu.status').read_text().strip()
        binding.write_text(capture)
        wan = self.pon/'onu_wan'
        row = 'wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=1 carrier=1 ipv4=1 stale=0'
        blocked = row.replace('up=1 carrier=1', 'up=0 carrier=0').replace('stale=0', 'stale=1')
        self.assertIn('WAN on VLAN 600</dt><dd>No reading', self.request())
        for bad in (row+' EXAMPLE', row.replace('vid=600', 'vid=601'), row.removesuffix(' stale=0'),
                    row.replace('stale=0', 'stale=1'), blocked.replace('ipv4=1', 'ipv4=0'),
                    row.replace('generation=9', 'generation=8'), row.replace('allowed=1', 'allowed=0'),
                    row.replace('ifindex=6', 'ifindex=0'), row.replace('up=1', 'up=0'),
                    row.replace('ipv4=1', 'ipv4=4294967296'), row.replace('ipv4=1', 'ipv4=01')):
            wan.write_text(bad)
            sample = self.request()
            self.assertIn('WAN on VLAN 600</dt><dd>No reading', sample)
            self.assertNotIn('EXAMPLE', sample)
        wan.write_text(blocked)
        self.assertIn('Reopening blocked · IPv4 from the previous session', self.request())
        wan.write_text(row.replace('ipv4=1', 'ipv4=0'))
        self.assertIn('No IPv4 address', self.request())
        wan.write_text(row)
        sample = self.request()
        self.assertIn('IPv4 addresses on the interface · 1', sample)
        self.check_ipoe(re.search(r'name="token" value="(\w+)"', sample)[1], capture)
        for label in ('ONU-ID 42 · Management GEM 427 · Data GEM 1724',
                      'T-CONT 32769 · Alloc-ID 1451', 'Send 32770 · Receive 35',
                      'Last service change</dt><dd>Basic OMCI',
                      'Service encryption</dt><dd>Inactive', '202, 303, 600, 4083, untagged'):
            self.assertIn(label, sample)
        binding.write_text(capture.replace('encrypted=0', 'encrypted=?').replace('basic','extended'))
        sample = self.request()
        self.assertIn('Last service change</dt><dd>Extended OMCI', sample)
        self.assertIn('Service encryption</dt><dd>Not confirmed', sample)
        for state, label in (('0', 'Disabled'), ('1', 'Enabled')):
            binding.write_text(capture.rstrip().replace('encrypted=0', 'encrypted=?') + ' olt_config=' + state + '\n')
            self.assertIn(label + ' by the OLT, checked on the chip', self.request())
        for bad in ('binding=unavailable', capture + ' secret=EXAMPLE', capture.replace('202,303','303,202'),
                    capture.replace('4083','4084'), capture.replace('1724','427'),
                    capture.replace('42 ', '042 '), capture.replace('generation=9','generation=0')):
            binding.write_text(bad)
            sample = self.request()
            self.assertNotIn('Management GEM', sample)
            self.assertNotIn('EXAMPLE', sample)
        binding.write_text(capture)
        service.write_text('service=detached')
        node.write_text(idle)
        self.assertIn('WAN on VLAN 600</dt><dd>No reading', self.request())
        wan.write_text('wan=v2 vid=600 ifindex=6 generation=0 allowed=0 up=0 carrier=0 ipv4=1 stale=0')
        self.assertIn('IPv4 kept while the VLAN is inactive', self.request())
        wan.write_text(blocked.replace('generation=9 allowed=1', 'generation=0 allowed=0'))
        self.assertIn('Reopening blocked · IPv4 from the previous session', self.request())
        self.assertNotIn('Management GEM', self.request())
        pre.write_text(off)
        storage = self.pon/'onu_storage'
        for record, label in (('fallback generation=1', 'Loaded from backup copy'),
                              ('empty generation=0', 'No confirmed profile'),
                              ('fallback generation=0', 'No confirmed profile'),
                              ('loaded generation=1', 'Loaded from flash')):
            storage.write_text('profile_v1 state=' + record)
            self.assertIn(f'<dt>Startup profile</dt><dd>{label}</dd>', self.request())
        optics = self.pon/'onu_optics'
        for code, label in [('missing', 'Copy missing'), ('invalid', 'Integrity failure'),
                            ('unsupported', 'Unsupported format'), ('mismatch', 'Copies differ'),
                            ('matched secret', 'Reading unavailable')]:
            optics.write_text(f'europa_v1 state={code} calibration=unverified')
            update = self.request()
            self.assertIn(label, update)
            self.assertNotIn('Two copies verified in RAM', update)
            self.assertNotIn('matched secret', update)
        optics.unlink()
        self.assertIn('Reading unavailable', self.request())
        self.assertIn('600 · pon0.600',page)
        self.assertNotIn('TEST00000000',page)
        token = re.search(r'name="token" value="(\w+)"', page)[1]
        path = '/admin/network/gpon/apply'
        self.assertIn('405', self.request(path))
        self.assertIn('403', self.request(path,dict(token='bad',action='mode',mode='bench')))
        self.assertEqual((self.pon/'onu_profile').read_text().strip(),'auto')
        def submit(action, **values):
            return self.request(path,dict(token=token, action=action, **values))
        policy = self.secret.parent/'vlans'
        result = submit('vlans',policy='auto',extra='101, 600, 202, 101 4083')
        self.assertIn('List received',re.search(r'role="status"[^>]*>([^<]*)',result)[1])
        self.assertEqual(policy.read_text(), 'auto 101 202 4083\n')
        self.assertIn('101, 202, 4083', self.request())
        for item in ('4084', '4094', '101 4084', '4095', '0', '../etc', '2;echo', '1 2 3 4 5 6 7 8 9'):
            self.assertNotIn('List received',submit('vlans',policy='manual',extra=item))
            self.assertEqual(policy.read_text(), 'auto 101 202 4083\n')
        self.assertIn('List received',submit('vlans',policy='manual',extra=''))
        self.assertEqual(policy.read_text(), 'manual\n')
        self.assertIn('updated in RAM', submit('mode',mode='bench'))
        self.assertEqual((self.pon/'onu_profile').read_text(),'bench')
        self.assertIn('Check the GPON serial',submit('identity',sn='invalid',mac=''))
        self.assertIn('unicast',submit('identity',sn='',mac='010000000001'))
        # A plain fixture file cannot emulate sysfs readback. Verify both the
        # exact request and refusal to acknowledge an unconfirmed write.
        self.assertIn('Not confirmed by the driver', submit('identity', sn='544553540123abcd', mac='021122334455'))
        self.assertEqual((self.pon/'onu_identity').read_text(), 'both TEST0123ABCD 02:11:22:33:44:55')
        (self.pon/'onu_vlans').write_text('live=1 untagged=0 other=0 600=5 101=4\n')
        self.assertIn('600 (5), 101 (4)', self.request())
        (self.pon/'onu_vlans').write_text('live=1 untagged=0 other=0 4083=4294967295\n')
        self.assertIn('4083 (>=4294967295)', self.request())
        active = self.secret.parent/'active'
        active.write_text('600 101 4083\n')
        self.assertIn('600, 101, 4083', self.request())
        active.write_text('600 101 4084\n')
        for sample in ('live=1 untagged=0 other=0 600=5 4084=1',
                       'live=1 untagged=0 other=0 600=1 600=2',
                       'live=1 untagged=0 other=0 101=4294967296',
                       'live=0 untagged=0 other=0 600=5'):
            (self.pon/'onu_vlans').write_text(sample+'\n')
            update = self.request()
            self.assertIn('Automatic detection</dt><dd>No reading', update)
            self.assertIn('Waiting for confirmation', update)
            self.assertNotIn('600, 101, 4084', update)
        previous = (self.pon/'onu_status').read_text()
        (self.pon/'onu_status').write_text(previous.replace('0x1f', '0x08'))
        self.assertIn('is not available', submit('mode',mode='auto'))
        self.assertEqual((self.pon/'onu_profile').read_text(),'bench')
        self.assertIn('is not available', submit('slid',slid='0123456789'))
        self.assertFalse(self.secret.exists())
        (self.pon/'onu_status').write_text(previous)
        self.assertIn('stored in RAM',submit('slid',slid='0123456789'))
        self.assertEqual(self.secret.read_bytes(), b'0123456789')
        self.assertEqual(self.secret.stat().st_mode & 0o777,0o600)
        self.assertNotIn('0123456789',self.request())
        self.assertIn('was kept',submit('slid',slid='abc'))
        self.assertEqual(self.secret.read_bytes(), b'0123456789')
        self.assertIn('stored in RAM',submit('slid',slid='000102030405060708ff'))
        self.assertEqual(self.secret.read_bytes(), bytes(range(9))+b'\xff')
        self.assertIn('SLID removed',submit('forget'))
        self.assertFalse(self.secret.exists())
        self.request('/admin/logout',dict(token=token))
        self.assertIn('Sign in to LuCI',self.request())

if __name__ == '__main__':
    unittest.main()
