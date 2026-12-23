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

import image
from verify import get_initramfs, read_cpio


class LuCI(unittest.TestCase):
    def setUp(self):
        self.assertEqual(os.getuid(), 0, 'Use scripts/test.sh --mips in its private namespace')
        root = Path('/guest')
        self.assertTrue((root/'dev/urandom').exists())
        shutil.copy(os.environ['UF_QEMU_MIPS'], root/'qemu')
        def enter():
            os.chroot(root)
            os.chdir('/')
        self.enter = enter
        self.candidate = os.environ.get('UF_CANDIDATE') == '1'
        if self.candidate:
            if os.environ.get('UF_ROUTER') == '1':
                from router import verified_files
            else:
                from candidate import verified_files
            files = verified_files()
        else:
            _, kernel = image.verified_image()
            files = read_cpio(get_initramfs(kernel))
        for name, (mode, body, _) in files.items():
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
            time.sleep(.35)
            self.assertIsNone(proc.poll(), prog)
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
        self.assertIn('Gerenciador indisponível', self.request(page))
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
        self.assertIn('Internet na ONU', self.request('/'))
        view = self.request(page)
        self.assertIn('Iniciar DHCP', view)
        if os.environ.get('UF_ROUTER') == '1':
            self.assertIn('Iniciar DHCP e compartilhar', view)
            self.assertIn('Modo roteador em RAM', view)
        else:
            self.assertNotIn('Iniciar DHCP e compartilhar', view)
        self.assertIn('value="untagged"', view)
        self.assertIn('value="303"', view)
        self.assertNotIn('value="600"', view)
        form = dict(token=token, action='start', mode='watch', service='303', generation='9')
        self.assertIn('405', self.request(apply))
        self.assertIn('403', self.request(apply, dict(form, token='bad')))
        for change in (dict(service='303 600'), dict(service='600'), dict(service='4084'),
                       dict(mode='other'), dict(generation='8'), dict(action='other')):
            self.assertNotIn('Início solicitado', self.request(apply, dict(form, **change)))
            self.assertFalse(record.exists())
        for bad in (current.replace('generation=9', 'generation=8'), current.replace('303:', '302:'),
                    current.replace('303:0:0:0:0:0', '303:11:0:0:1:1'), current+'UNTRUSTED'):
            devices.write_text(bad)
            reply = self.request(apply, form)
            self.assertNotIn('UNTRUSTED', reply)
            self.assertFalse(record.exists())
        devices.write_text(current)
        grant = self.pon/'onu_binding'
        grant.write_text(binding.replace('criptografado=0', 'criptografado=?'))
        self.assertNotIn('Início solicitado', self.request(apply, form))
        self.assertFalse(record.exists())
        grant.write_text(binding)
        lock = self.root/'tmp/uf-ipoe'
        lock.mkdir()
        self.assertNotIn('Iniciar DHCP', self.request(page))
        self.assertIn('já está em uso', self.request(apply, form))
        self.assertIn('Nenhuma sessão', self.request(apply, dict(token=token, action='stop')))
        self.assertFalse(record.exists())
        lock.rmdir()
        # A stopped procd instance must be retired before the next request.
        # Also exercise a tagged-only and a native-only binding.
        prefix = binding.split('sem_tag=')[0]
        grant.write_text(prefix+'sem_tag=0 vlans=600\n')
        devices.write_text('handoffs=v1 generation=9 600:7:0:0:0:0\n')
        self.assertNotIn('value="untagged"', self.request(page))
        self.assertIn('Início solicitado', self.request(apply, dict(form, service='600')))
        self.assertEqual(json.loads(record.read_text())['instances']['wan']['command'][-1], '600')
        lock.mkdir()
        state = lock/'state'
        header = 'ipoe=v1 generation=9 vid=600 index=7 mode=watch phase='
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:0:0\n')
        for phase, expected in (('discover', 'Solicitando IPv4'), ('retry', 'Nova tentativa automática')):
            state.write_text(header+phase+'\n')
            self.assertIn(expected, self.request(page))
        active = header+'active\n'
        state.write_text(active)
        self.assertNotIn('rotas do gateway', self.request(page))
        for flags in ('1:0:1:0', '1:1:1:1', '1:1:2:0', '0:0:1:0'):
            devices.write_text(f'handoffs=v1 generation=9 600:7:{flags}\n')
            self.assertNotIn('rotas do gateway', self.request(page))
        devices.write_text('handoffs=v1 generation=9 600:7:1:1:1:0\n')
        self.assertIn('rotas do gateway', self.request(page))
        for wrong in (active.replace('generation=9', 'generation=8'), active.replace('index=7', 'index=8'),
                      active.replace('watch', 'run'), active.replace('600', '303'), active+'UNTRUSTED'):
            state.write_text(wrong)
            view = self.request(page)
            self.assertNotIn('rotas do gateway', view)
            self.assertNotIn('UNTRUSTED', view)
        grant.write_text('binding=unavailable')
        state.write_text(header+'waiting\n')
        self.assertIn('Aguardando nova autorização', self.request(page))
        state.unlink()
        lock.rmdir()
        record.with_suffix('.exited').touch()
        grant.write_text(binding)
        devices.write_text(current)
        for selection, mode in (('303', 'watch'), ('untagged', 'run')):
            if selection == 'untagged':
                grant.write_text(prefix+'sem_tag=1 vlans=-\n')
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:0:0\n')
                self.assertNotIn('value="303"', self.request(page))
            reply = self.request(apply, dict(form, service=selection, mode=mode))
            self.assertIn('Início solicitado', reply)
            self.assertIn('Parar DHCP', reply)
            self.assertEqual(json.loads(record.read_text()), {
                'name': 'uf-ipoe', 'instances': {'wan': {
                    'command': ['/usr/bin/uf-ipoe', mode, selection], 'term_timeout': 15,
                    'env': {'UF_IPOE_GENERATION': '9'}}}})
            self.assertIn('já está em uso', self.request(apply, form))
            if selection == 'untagged':
                lock.mkdir()
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:1:0\n')
                native = 'ipoe=v1 generation=9 vid=0 index=6 mode=run phase='
                state.write_text(native+'active\n')
                self.assertIn('rotas do gateway', self.request(page))
                devices.write_text('handoffs=v1 generation=9 0:6:1:1:0:0\n')
                state.write_text(native+'retry\n')
                self.assertNotIn('Nova tentativa automática', self.request(page))
                state.unlink()
                lock.rmdir()
            grant.write_text('binding=unavailable')
            self.assertIn('Parada solicitada', self.request(apply, dict(token=token, action='stop')))
            self.assertFalse(record.exists())
            grant.write_text(binding)
        pending = dict(token=token, action='await', generation='0', service='auto', vid='')
        self.assertNotIn('Espera solicitada', self.request(apply, pending))
        grant.write_text('binding=unavailable\n')
        self.assertNotIn('Espera solicitada', self.request(apply, pending))
        devices.write_text('handoffs=unavailable\n')
        guard.write_text('guard=blocked last=signal phase=5 trips=1\n')
        self.assertNotIn('value="await"', self.request(page))
        self.assertNotIn('Espera solicitada', self.request(apply, pending))
        guard.write_text('guard=idle last=none phase=0 trips=0\n')
        self.assertIn('value="await"', self.request(page))
        self.assertIn('403', self.request(apply, dict(pending, token='bad')))
        for change in (dict(generation='9'), dict(service='600'), dict(vid='303'),
                       *(dict(service='vlan', vid=v) for v in ('', '0', '0303', '4084', '303 600'))):
            self.assertNotIn('Espera solicitada', self.request(apply, dict(pending, **change)))
            self.assertFalse(record.exists())
        for choice, vid in (('untagged', ''), ('vlan', '303'), ('auto', '')):
            reply = self.request(apply, dict(pending, service=choice, vid=vid))
            self.assertIn('Espera solicitada', reply)
            instance = json.loads(record.read_text())['instances']['wan']
            self.assertEqual(instance['command'], ['/usr/bin/uf-ipoe', 'await', vid or choice])
            self.assertEqual(instance['env'], {'UF_IPOE_GENERATION': '0'})
            lock.mkdir()
            state.write_text('ipoe=pending request=600\n')
            self.assertNotIn('Aguardando a primeira autorização', self.request(page))
            state.write_text(f'ipoe=pending request={vid or choice}\n')
            self.assertIn('Aguardando a primeira autorização', self.request(page))
            if choice == 'auto':
                guard.write_text('guard=running last=none phase=0 trips=0\n')
                state.write_text(active)
                grant.write_text(binding)
                devices.write_text(current)
                self.assertNotIn('rotas do gateway', self.request(page))
                grant.write_text(prefix+'sem_tag=0 vlans=600\n')
                devices.write_text('handoffs=v1 generation=9 600:7:1:1:1:0\n')
                self.assertIn('rotas do gateway', self.request(page))
            self.assertIn('Parada solicitada', self.request(apply, dict(token=token, action='stop')))
            state.unlink()
            lock.rmdir()
        grant.write_text(binding)
        devices.unlink()
        guard.unlink()
        print('LuCI IPoE verified forms, grant selection, DHCP phases, stale state rejection and service control.')

    def test_browser(self):
        script = (self.root/'usr/libexec/uf-luci').read_text().replace(chr(92)+'\n',' ')
        command = next(x for x in script.splitlines() if 'px5g selfsigned' in x)
        args = shlex.split(command.replace('$dir', '/tmp/uf-luci'))
        sp.run(['/qemu', '/usr/sbin/px5g', *args[1:]], preexec_fn=self.enter, check=True)
        self.assertGreater((self.secret.parent/'cert').stat().st_size, 100)
        if self.candidate:
            self.check_ip_https(script)
        sp.run(['/qemu','/bin/date','-d','@1797619815'],preexec_fn=self.enter,check=True)
        init = (self.root/'etc/init.d/uf-luci').read_text().replace(chr(92)+'\n',' ')
        args = shlex.split(next(x for x in init.splitlines() if 'command /usr/sbin/dnsmasq' in x))
        sp.run(['/qemu',*args[2:],'--test'],preexec_fn=self.enter,check=True)
        self.assertIn('Acesso ao LuCI', self.request('/'))
        if self.candidate:
            self.assertIn('Acesso ao LuCI', self.request('/admin/network/ipoe'))
        self.assertIn('Acesso ao LuCI', self.request())
        self.assertIn('incorretos', self.request(data=dict(luci_username='admin', luci_password='wrong')))
        self.assertIn('403', self.request(QUERY_STRING='luci_password=invalid'))
        self.assertIn('403', self.request(REMOTE_ADDR='203.0.113.2'))
        self.assertIn('403', self.request(HTTPS='off'))
        page = self.request(data=dict(luci_username='admin', luci_password='lab-only'))
        cookie = re.search(r'Set-Cookie: (sysauth_https=\w+);.*HttpOnly; secure', page, re.I)
        self.assertTrue(cookie, page[:320])
        self.cookie = cookie[1]
        page = self.request()
        self.assertIn('Aguardando serviço GPON', page)
        self.assertIn('Sem controlador associado', page)
        self.assertIn('Duas cópias conferidas em RAM', page)
        self.assertIn('Sem supervisão ativa', page)
        self.assertIn('Nenhuma registrada', page)
        dma = self.pon/'onu_dma'
        row = 'dma=v1 rx=4294967295 tx=31 stalled=2 stale=8 recovered=2 expired=0'
        self.assertIn('Eventos do DMA de recepção</dt><dd>Sem leitura', page)
        dma.write_text(row)
        page = self.request()
        self.assertIn('RX aceitos 4294967295 · TX concluídos 31', page)
        self.assertIn('Fila cheia 2 · Descartes por revisão 8 · Retomadas 2 · Prazos vencidos 0', page)
        for bad in (row+' EXEMPLO', row.replace('7295', '7296'), row.replace('v1', 'v2'),
                    row.replace('=31', '=031'), row.replace('=8', '=-1'), row[:-2]):
            dma.write_text(bad)
            page = self.request()
            self.assertIn('Eventos do DMA de recepção</dt><dd>Sem leitura', page)
            self.assertNotIn('EXEMPLO', page)
        ingress = self.pon/'onu_ingress'
        row = 'ingress=v1 accepted=4294967295 stale=3 inactive=1 rejected=4'
        self.assertIn('Quadros recebidos da PON</dt><dd>Sem leitura', page)
        ingress.write_text(row)
        page = self.request()
        self.assertIn('Aceitos 4294967295 · Rejeitados 4', page)
        self.assertIn('Sessão anterior 3 · Serviço inativo 1', page)
        for bad in ('ingress=unavailable', row+' EXEMPLO', row.replace('v1', 'v2'),
                    row.replace('7295', '7296'), row.replace('=3', '=03'), row[:-2]):
            ingress.write_text(bad)
            page = self.request()
            self.assertIn('Quadros recebidos da PON</dt><dd>Sem leitura', page)
            self.assertNotIn('EXEMPLO', page)
        data = self.pon/'onu_data'
        row = 'data=v1 posted=11 completed=7 discarded=3 pending=1 busy=1 faults=2'
        self.assertIn('Eventos do DMA de transmissão</dt><dd>Sem leitura', page)
        data.write_text(row)
        page = self.request()
        self.assertIn('Publicados 11 · Concluídos 7 · Pendentes 1', page)
        self.assertIn('Descartados 3 · Fila cheia 1 · Falhas 2', page)
        data.write_text(row.replace('11','4294967295').replace('=7 ', '=4294967295 '))
        self.assertIn('Publicados 4294967295 · Concluídos 4294967295', self.request())
        for bad in ('data=unavailable', row+' EXEMPLO', row.replace('v1', 'v2'),
                    row.replace('=11', '=12'), row.replace('=3', '=03'), row+'4294967295',
                    row.replace('11', '2058').replace('pending=1', 'pending=2048')):
            data.write_text(bad)
            page = self.request()
            self.assertIn('Eventos do DMA de transmissão</dt><dd>Sem leitura', page)
            self.assertNotIn('EXEMPLO', page)
        gtc = self.pon/'onu_gtc'
        row = 'gtc=v1 o5=4 to1=3 polled=4294967295 irq_faults=1'
        self.assertIn('Eventos GPON</dt><dd>Sem leitura', page)
        gtc.write_text(row)
        snapshot = self.request()
        self.assertIn('Entradas em O5 4 · Prazos TO1 vencidos 3', snapshot)
        self.assertIn('Eventos tratados pelo monitor 4294967295 · Falhas de interrupção 1', snapshot)
        for bad in (row.replace('v1', 'v2'), row.replace('7295','7296'), row.replace('=3 ', '=03 '),
                    row[:-1], row + ' unexpected'):
            gtc.write_text(bad)
            snapshot = self.request()
            self.assertIn('Eventos GPON</dt><dd>Sem leitura', snapshot)
            self.assertNotIn('unexpected', snapshot)
        guard = self.pon/'onu_guard'
        for line, state, last in (
                ('prepared last=timeout phase=0 trips=1', 'Aguardando partida',
                 'Prazo de partida esgotado · fora da sessão · Total 1'),
                ('running last=signal phase=5 trips=7', 'Supervisão ativa', 'Alarme óptico · O5 · Total 7'),
                ('idle last=activation phase=4 trips=8', 'Sem supervisão ativa',
                 'Prazo de ativação TO1 esgotado · O4 · Total 8'),
                ('running last=irq phase=2 trips=9', 'Supervisão ativa', 'Interrupção GPON · O2 · Total 9'),
                ('idle last=watchdog phase=5 trips=10', 'Sem supervisão ativa',
                 'Prazo de supervisão esgotado · O5 · Total 10'),
                ('blocked last=supply phase=2 trips=4294967295', 'Reinício bloqueado',
                 'Alimentação do transceptor · O2 · Total 4294967295')):
            guard.write_text('guard='+line)
            current = self.request()
            self.assertIn(state, current)
            self.assertIn(last, current)
        for bad in ('blocked last=none phase=0 trips=0', 'running last=none phase=5 trips=0',
                    'idle last=shutdown phase=0 trips=1', 'idle last=data phase=5 trips=0',
                    'idle last=untrusted phase=1 trips=9', 'idle last=dma phase=5 trips=4294967296',
                    'idle last=frame phase=0 trips=1 untrusted'):
            guard.write_text('guard='+bad)
            current = self.request()
            self.assertIn('Última falha monitorada</dt><dd>Sem leitura', current)
            self.assertNotIn('untrusted', current)
        guard.unlink()
        self.assertIn('Proteção do transceptor</dt><dd>Sem leitura', self.request())
        self.assertIn('Calibração óptica pendente', page)
        self.assertIn('Desligada', page)
        self.assertIn('override de 125 MHz, override de rajada', page)
        self.assertIn('Sem medição', page)
        pre = self.pon/'onu_preflight'
        off = pre.read_text()
        node = self.pon/'onu_status'
        idle = node.read_text()
        for bad in (off.replace('off', 'gpon'), off.replace('disabled', 'enabled'),
                    off.replace('unavailable', '5'), off.replace('unknown', 'untrusted'),
                    off + 'untrusted\n', ''):
            pre.write_text(bad)
            sample = self.request()
            self.assertIn('Via óptica</dt><dd>Sem leitura', sample)
            self.assertNotIn('untrusted', sample)
            self.assertNotIn('override de rajada', sample)
        node.write_text(idle.replace('0x1f rst_done=0', '0x08 rst_done=1'))
        pre.write_text(off.replace('off mode=0x1f reset=unconfirmed', 'gpon mode=0x08 reset=complete')
                       .replace('override125=1 burst_override=1', 'override125=0 burst_override=0')
                       .replace('unavailable', '5'))
        sample = self.request()
        self.assertIn('Modo GPON selecionado', sample)
        self.assertIn('Concluído', sample)
        self.assertIn('Sem registro na OLT', sample)
        self.assertIn('Sem medição', sample)
        service = self.pon/'onu_service'
        node.write_text(node.read_text().replace('unsupported', 'managed'))
        info = 'service=configured phase=5 omcc=1 ext=1 sync=255 rx=8 tx=2 tcont=1 gem=1 iw=0 lock=1 live=0'
        service.write_text(info)
        sample = self.request()
        self.assertIn('OMCI básico e estendido · MIB 255', sample)
        self.assertIn('RX 8/8 · TX 2/8', sample)
        self.assertIn('Bloqueio administrativo', sample)
        for bad in (info.replace('255','256'), info.replace('rx=8','rx=9'), info.replace('phase=5','phase=4'),
                    info.replace('live=0','live=1'), info + ' untrusted'):
            service.write_text(bad)
            sample = self.request()
            self.assertIn('Filas OMCI</dt><dd>Sem leitura', sample)
            self.assertNotIn('untrusted', sample)
        node.write_text(node.read_text().replace('disabled', 'enabled'))
        service.write_text(info.replace('lock=1 live=0','lock=0 live=1'))
        self.assertIn('Interface de dados ativa', self.request())
        binding = self.pon/'onu_binding'
        capture = (image.HERE/'gpon/exemplo-onu.txt').read_text().strip()
        binding.write_text(capture)
        wan = self.pon/'onu_wan'
        row = 'wan=v2 vid=600 ifindex=6 generation=9 allowed=1 up=1 carrier=1 ipv4=1 stale=0'
        blocked = row.replace('up=1 carrier=1', 'up=0 carrier=0').replace('stale=0', 'stale=1')
        self.assertIn('WAN na VLAN 600</dt><dd>Sem leitura', self.request())
        for bad in (row+' EXEMPLO', row.replace('vid=600', 'vid=601'), row.removesuffix(' stale=0'),
                    row.replace('stale=0', 'stale=1'), blocked.replace('ipv4=1', 'ipv4=0'),
                    row.replace('generation=9', 'generation=8'), row.replace('allowed=1', 'allowed=0'),
                    row.replace('ifindex=6', 'ifindex=0'), row.replace('up=1', 'up=0'),
                    row.replace('ipv4=1', 'ipv4=4294967296'), row.replace('ipv4=1', 'ipv4=01')):
            wan.write_text(bad)
            sample = self.request()
            self.assertIn('WAN na VLAN 600</dt><dd>Sem leitura', sample)
            self.assertNotIn('EXEMPLO', sample)
        wan.write_text(blocked)
        self.assertIn('Reabertura bloqueada · IPv4 da sessão anterior', self.request())
        wan.write_text(row.replace('ipv4=1', 'ipv4=0'))
        self.assertIn('Sem endereço IPv4', self.request())
        wan.write_text(row)
        sample = self.request()
        self.assertIn('Endereços IPv4 na interface · 1', sample)
        if self.candidate:
            self.check_ipoe(re.search(r'name="token" value="(\w+)"', sample)[1], capture)
        for label in ('ONU-ID 42 · GEM de gerência 427 · GEM de dados 1724',
                      'T-CONT 32769 · Alloc-ID 1451', 'Envio 32770 · Recepção 35',
                      'Última alteração do serviço</dt><dd>OMCI básico',
                      'Criptografia do serviço</dt><dd>Inativa', '202, 303, 600, 4083, sem tag'):
            self.assertIn(label, sample)
        binding.write_text(capture.replace('criptografado=0', 'criptografado=?').replace('basico','estendido'))
        sample = self.request()
        self.assertIn('Última alteração do serviço</dt><dd>OMCI estendido', sample)
        self.assertIn('Criptografia do serviço</dt><dd>Sem confirmação', sample)
        for bad in ('binding=unavailable', capture + ' secret=EXEMPLO', capture.replace('202,303','303,202'),
                    capture.replace('4083','4084'), capture.replace('1724','427'),
                    capture.replace('42 ', '042 '), capture.replace('generation=9','generation=0')):
            binding.write_text(bad)
            sample = self.request()
            self.assertNotIn('GEM de gerência', sample)
            self.assertNotIn('EXEMPLO', sample)
        binding.write_text(capture)
        service.write_text('service=detached')
        node.write_text(idle)
        self.assertIn('WAN na VLAN 600</dt><dd>Sem leitura', self.request())
        wan.write_text('wan=v2 vid=600 ifindex=6 generation=0 allowed=0 up=0 carrier=0 ipv4=1 stale=0')
        self.assertIn('IPv4 mantido com a VLAN inativa', self.request())
        wan.write_text(blocked.replace('generation=9 allowed=1', 'generation=0 allowed=0'))
        self.assertIn('Reabertura bloqueada · IPv4 da sessão anterior', self.request())
        self.assertNotIn('GEM de gerência', self.request())
        pre.write_text(off)
        optics = self.pon/'onu_optics'
        for code, label in [('missing', 'Cópia ausente'), ('invalid', 'Falha de integridade'),
                            ('unsupported', 'Formato incompatível'), ('mismatch', 'Cópias divergentes'),
                            ('matched secret', 'Leitura indisponível')]:
            optics.write_text(f'europa_v1 state={code} calibration=unverified')
            update = self.request()
            self.assertIn(label, update)
            self.assertNotIn('Duas cópias conferidas em RAM', update)
            self.assertNotIn('matched secret', update)
        optics.unlink()
        self.assertIn('Leitura indisponível', self.request())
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
        self.assertIn('Lista recebida',re.search(r'role="status"[^>]*>([^<]*)',result)[1])
        self.assertEqual(policy.read_text(), 'auto 101 202 4083\n')
        self.assertIn('101, 202, 4083', self.request())
        for item in ('4084', '4094', '101 4084', '4095', '0', '../etc', '2;echo', '1 2 3 4 5 6 7 8 9'):
            self.assertNotIn('Lista recebida',submit('vlans',policy='manual',extra=item))
            self.assertEqual(policy.read_text(), 'auto 101 202 4083\n')
        self.assertIn('Lista recebida',submit('vlans',policy='manual',extra=''))
        self.assertEqual(policy.read_text(), 'manual\n')
        self.assertIn('atualizado em RAM', submit('mode',mode='bench'))
        self.assertEqual((self.pon/'onu_profile').read_text(),'bench')
        self.assertIn('Confira o serial',submit('identity',sn='invalid',mac=''))
        self.assertIn('unicast',submit('identity',sn='',mac='010000000001'))
        # A plain fixture file cannot emulate sysfs readback. Verify both the
        # exact request and refusal to acknowledge an unconfirmed write.
        self.assertIn('Sem confirmação', submit('identity', sn='544553540123abcd', mac='021122334455'))
        self.assertEqual((self.pon/'onu_identity').read_text(), 'both TEST0123ABCD 02:11:22:33:44:55')
        (self.pon/'onu_vlans').write_text('live=1 untagged=0 other=0 600=5 101=4\n')
        self.assertIn('600 (5), 101 (4)', self.request())
        (self.pon/'onu_vlans').write_text('live=1 untagged=0 other=0 4083=4294967295\n')
        self.assertIn('4083 (4294967295)', self.request())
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
            self.assertIn('Detecção automática</dt><dd>Sem leitura', update)
            self.assertIn('Aguardando confirmação', update)
            self.assertNotIn('600, 101, 4084', update)
        previous = (self.pon/'onu_status').read_text()
        (self.pon/'onu_status').write_text(previous.replace('0x1f', '0x08'))
        self.assertIn('não está disponível', submit('mode',mode='auto'))
        self.assertEqual((self.pon/'onu_profile').read_text(),'bench')
        self.assertIn('não está disponível', submit('slid',slid='0123456789'))
        self.assertFalse(self.secret.exists())
        (self.pon/'onu_status').write_text(previous)
        self.assertIn('guardado em RAM',submit('slid',slid='0123456789'))
        self.assertEqual(self.secret.read_bytes(), b'0123456789')
        self.assertEqual(self.secret.stat().st_mode & 0o777,0o600)
        self.assertNotIn('0123456789',self.request())
        self.assertIn('mantido',submit('slid',slid='abc'))
        self.assertEqual(self.secret.read_bytes(), b'0123456789')
        self.assertIn('guardado em RAM',submit('slid',slid='000102030405060708ff'))
        self.assertEqual(self.secret.read_bytes(), bytes(range(9))+b'\xff')
        self.assertIn('removido',submit('forget'))
        self.assertFalse(self.secret.exists())
        self.request('/admin/logout',dict(token=token))
        self.assertIn('Acesso ao LuCI',self.request())

if __name__ == '__main__':
    unittest.main()
