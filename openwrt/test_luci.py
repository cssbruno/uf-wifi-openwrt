"""Run the actual MIPS LuCI dispatcher, CGI, ubusd and rpcd in the private test namespace."""
import os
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
            'onu_status': 'rtl9607c-onu-v1 serial=configured mac=configured mode=0x1f rst_done=0 soft_rst=0 driver_tx=disabled registration=unsupported',
            'onu_vlans': 'live=0 untagged=0 other=0', 'onu_channel': 'channel=unavailable',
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

    def test_browser(self):
        script = (self.root/'usr/libexec/uf-luci').read_text().replace(chr(92)+'\n',' ')
        command = next(x for x in script.splitlines() if 'px5g selfsigned' in x)
        args = shlex.split(command.replace('$dir', '/tmp/uf-luci'))
        sp.run(['/qemu', '/usr/sbin/px5g', *args[1:]], preexec_fn=self.enter, check=True)
        self.assertGreater((self.secret.parent/'cert').stat().st_size, 100)
        sp.run(['/qemu','/bin/date','-d','@1797619815'],preexec_fn=self.enter,check=True)
        init = (self.root/'etc/init.d/uf-luci').read_text().replace(chr(92)+'\n',' ')
        args = shlex.split(next(x for x in init.splitlines() if 'command /usr/sbin/dnsmasq' in x))
        sp.run(['/qemu',*args[2:],'--test'],preexec_fn=self.enter,check=True)
        self.assertIn('Acesso ao LuCI', self.request('/'))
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
        result = submit('vlans',policy='auto',extra='101, 600, 202, 101 4094')
        self.assertIn('Lista recebida',re.search(r'role="status"[^>]*>([^<]*)',result)[1])
        self.assertEqual(policy.read_text(), 'auto 101 202 4094\n')
        self.assertIn('101, 202, 4094', self.request())
        for item in ('4095', '0', '../etc', '2;echo', '1 2 3 4 5 6 7 8 9'):
            self.assertNotIn('Lista recebida',submit('vlans',policy='manual',extra=item))
            self.assertEqual(policy.read_text(), 'auto 101 202 4094\n')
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
