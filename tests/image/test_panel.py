# SPDX-License-Identifier: GPL-2.0-only
"""Run the panel of the fiber image with its own MIPS programs in the private test namespace.

The programs come from openwrt/stack/build.sh and the rest from the sources, so
this needs neither a built image nor the private files that it holds.
"""
import base64
from concurrent.futures import ThreadPoolExecutor
import fcntl
import gzip
import hashlib
import html
import json
import os
from pathlib import Path
import re
import shutil
import socket
import subprocess as sp
import sys
import tarfile
import tempfile
import time
import unittest
from urllib.parse import urlencode

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT

import fiber_bank
import panel
import translation
from luci import package as luci

GUEST = Path('/guest')
PROGRAMS = OPENWRT.parent/'work/openwrt/out/userspace.tar.gz'
LUCI = 'usr/share/ucode/luci/'
BYTECODE = b'\x1bucb'
PON = {
    'onu_optics': 'europa_v1 state=matched calibration=unverified',
    'onu_status': 'rtl9607c-onu-v1 serial=configured mac=configured mode=0x08 rst_done=1 soft_rst=0 '
                  'driver_tx=enabled registration=managed',
    'onu_vlans': 'live=1 untagged=0 other=0 600=12345', 'onu_channel': 'channel=unavailable',
    'onu_service': 'service=configured phase=5 omcc=1 ext=1 sync=12 rx=8 tx=8 tcont=1 gem=1 iw=1 lock=0 live=1',
    'onu_binding': 'binding=v1 epoch=7 revision=3 generation=2 state=5 onu_id=12 omcc_gem=12 alloc_id=300 tcont=32768 '
                   'gem=1000 queue_us=1 queue_ds=2 omci=extended encrypted=1 untagged=0 vlans=600',
    'onu_handoffs': 'handoffs=v1 generation=2 600:9:1:1:0:0', 'onu_guard': 'guard=running last=none phase=0 trips=0',
    'onu_storage': 'profile_v1 state=loaded generation=1', 'onu_profile': 'auto',
    'onu_identity': 'TEST00000000 02:00:00:00:00:01', 'address': '02:00:00:00:00:01',
}
STATE = {
    'sys/kernel/debug/uf_fiber': 'fiber=v1 state=running error=0 ended=0 restarts=1 releases=0 registration=5 last=none\n',
    'tmp/uf-ipoe/state': 'ipoe=v1 generation=2 vid=600 index=9 mode=watch phase=active\n',
    'tmp/uf-saved': 'settings=v1 state=saved generation=3 serial=1 mac=0 slid=1 login=1 vlan=600\n',
}
# In place of procd.
SERVICES = r'''
const loop = require('uloop');
loop.init();
const conn = require('ubus').connect();
conn.publish('system', { board: { args: {}, call: () => ({ hostname: 'UF-WIFI' }) } });
conn.publish('service', { list: { args: { name: '', verbose: true }, call: () => ({ 'uf-ipoe': { instances: { wan: {
    running: !require('fs').stat('/tmp/test-client-stopped'), pid: 321,
    command: [ '/usr/libexec/uf-online', 'await', require('fs').readfile('/tmp/test-selection') ?? '600' ],
    env: { UF_IPOE_ACCESS: require('fs').readfile('/tmp/test-access') ?? 'pppoe' } } } } }) } });
// The radio, as the test wrote it down.
const radio = (what) => ({ args: { device: '' }, call: (req) => json(require('fs').readfile('/tmp/radio/' + what + '.' + req.args.device) ?? '{}') });
conn.publish('iwinfo', { assoclist: radio('assoclist'), scan: radio('scan') });
require('fs').writefile('/tmp/ready', '1');
loop.run();
'''
# The emulator cannot start a second MIPS program, so the shell runs on the PC.
UCODE = '''#!/usr/bin/python3
import os, sys
folder = os.getcwd()
folder = folder.removeprefix('/guest') if folder.startswith('/guest/') else '/'
os.chroot('/guest')
os.chdir(folder)
os.execv('/qemu', ['/qemu', '/usr/bin/ucode', *(arg.removeprefix('/guest') for arg in sys.argv[1:])])
'''
BINDINGS = r'''
const fs = require('fs');
const line = trim(fs.readfile('/sys/class/net/pon0/onu_binding'));
let text = fs.readfile('/tmp/original.uc'), before = loadstring(text, { raw_mode: true })();
let after = require('luci.controller.ufgpon'), answers = [];
for (let vlans in json(fs.readfile('/tmp/lists')))
    for (let native in [ '0', '1' ]) {
        fs.writefile('/sys/class/net/pon0/onu_binding',
            replace(replace(line, 'untagged=0', 'untagged=' + native), 'vlans=600', 'vlans=' + vlans) + '\n');
        let old = sprintf('%J', before.status().service.grant);
        if (old !== sprintf('%J', after.status().service.grant) || old !== sprintf('%J', after.grant()))
            die('Another answer for ' + vlans);
        push(answers, old !== 'null');
    }
fs.writefile('/sys/class/net/pon0/onu_binding', line + '\n');
printf('%J', answers);
'''

# The settings tool with files in place of the flash. It keeps what it was
# given, for the checks of the real parser.
STORE = r'''#!/bin/sh
cd /tmp/flash || exit 1
[ ! -e silent ] || exit 1
case "$1" in
    status) echo settings=v1 ;;
    get)
        [ ! -e read-error ] || exit 1
        if [ "$2" = lan ]; then
            if [ -e short-read ]; then printf '\n\n'; exit 0; fi
            for name in devices forwards dns; do printf '%s\n' "$(cat "$name" 2>/dev/null)"; done
            exit 0
        fi
        [ "$2" != slid-raw ] || { [ -s slid-raw ] && cat slid-raw; exit; }
        [ "$2" = all ] || { [ -s "$2" ] && echo "$(cat "$2")"; exit; }
        for name in $(cat names); do [ ! -s $name ] || echo "$name=$(cat $name)"; done ;;
    previous) [ -s before/info ] && cat before/info ;;
    undo)
        read -r seen saved
        echo "$seen" > undone
        [ ! -e refuse ] || exit 1
        for name in $(cat names); do rm -f $name; [ ! -e before/$name ] || mv before/$name .; done
        rm -r before ;;
    set)
        cat > given
        [ ! -e refuse ] || exit 1
        # Someone saves another page while the flash is busy.
        [ ! -e meanwhile ] || mv meanwhile /etc/config/system
        while IFS= read -r line; do printf '%s' "${line#*=}" > "${line%%=*}"; done < given ;;
esac
'''
CHECKER = '''#define UF_LONE_VLAN
#define UF_FILES
#include "settings.h"
int main(void)
{
	static char text[UF_TEXT];
	static struct uf_fields fields;
	size_t n = fread(text, 1, sizeof(text), stdin);

	return uf_parse(text, n, &fields) ? 1 : 0;
}
'''
# Any program of the guest runs in the emulator, only inside this namespace.
FORMAT = r':mips:M::\x7fELF\x01\x02\x01\x00\x00' + r'\x00'*7 + r'\x00\x02\x00\x08:' + r'\xff'*7 + r'\x00\x00' + \
    r'\xff'*7 + r'\xff\xfe\xff\xff:/guest/qemu:F'


def enter():
    os.chroot(GUEST)
    os.chdir('/')


def write(path, body, mode=0o644):
    path = GUEST/path
    path.parent.mkdir(parents=True, exist_ok=True)
    path.unlink(missing_ok=True)
    path.write_bytes(body.encode() if isinstance(body, str) else body)
    path.chmod(mode)


def unpack():
    """The panel's own files over the programs, without the pages of other profiles."""
    with tarfile.open(PROGRAMS) as tar:
        tar.extractall(GUEST, filter=lambda item, _: None if item.isdev() or 'lib/apk/' in item.name else item)
    for folder in ('usr/share/luci/menu.d', 'usr/share/rpcd/acl.d'):
        for path in (GUEST/folder).iterdir():
            path.unlink()
    private = Path('/tmp/private')
    login = luci.auth(private).encode()
    digest = sp.check_output(['openssl', 'passwd', '-6', '-stdin'], input=b'lab-only\n').strip()
    login = re.sub(rb"option password '[^']+'", b"option password '" + digest + b"'", login)
    files = {name: ('file', (GUEST/name).read_bytes(), 0o755) for name in ('www/cgi-bin/luci', 'usr/libexec/cgi-io', panel.DISPATCHER)}
    luci.auth, original = lambda: login.decode(), luci.auth
    try:
        full = dict.fromkeys(luci.OFFICIAL, ('file', b'', 0)) | files
        luci.install(full, lambda name, body, mode=0o644: full.update({name: ('file', body.encode(), mode)}))
    finally:
        luci.auth = original
    panel.apply(full)
    for path, (mode, body) in fiber_bank.overlay().items():
        full[path] = 'file', body, mode
    for path, (kind, body, mode) in full.items():
        if kind == 'file' and body and path not in fiber_bank.REMOVED:
            write(path, body, mode)
    write('etc/config/rpcd', panel.login(login), 0o600)


def kept_text(path):
    return base64.b64decode(path.read_text()).decode()


@unittest.skipUnless(PROGRAMS.exists(), 'Build the programs first with openwrt/stack/build.sh')
class Panel(unittest.TestCase):
    """The panel with a session, for this file and for test_connection.py."""
    @classmethod
    def setUpClass(cls):
        assert os.getuid() == 0, 'Use tests/run.sh --panel in its private namespace'
        unpack()
        write('qemu', Path(os.environ['UF_QEMU_MIPS']).read_bytes(), 0o755)
        for name, value in PON.items():
            write('sys/class/net/pon0/'+name, value+'\n')
        for name, value in STATE.items():
            write(name, value)
        (GUEST/'tmp/uf-luci').mkdir(exist_ok=True)
        write('etc/uf-files', 'flash\n')
        write('tmp/services.uc', SERVICES)
        # rpcd's own look at the devices would come in the middle of some test.
        plugin = (GUEST/'usr/share/rpcd/ucode/uf-panel').read_text()
        assert plugin.count('timer(20000,') == 1
        write('usr/share/rpcd/ucode/uf-panel', plugin.replace('timer(20000,', 'timer(86400000,'))
        (GUEST/'tmp/run').mkdir(exist_ok=True)
        for command in (['/sbin/ubusd'], ['/usr/bin/ucode', '/tmp/services.uc'], ['/sbin/rpcd']):
            proc = sp.Popen(['/qemu', *command], preexec_fn=enter)
            cls.addClassCleanup(proc.wait, 5)
            cls.addClassCleanup(proc.terminate)
            time.sleep(.5)
            assert proc.poll() is None, command
        assert (GUEST/'tmp/ready').exists()
        cls.cookie = ''
        reply = cls.page('/admin/network/wan', {'luci_username': 'admin', 'luci_password': 'lab-only'})
        cls.cookie = 'sysauth_https=' + re.search('sysauth_https=([0-9a-f]{32});', reply)[1]

    @classmethod
    def run_guest(cls, *command, **kwargs):
        done = sp.run(['/qemu', *command], preexec_fn=enter, capture_output=True, timeout=20, **kwargs)
        assert done.returncode == 0, (command, done.stdout, done.stderr)
        return done.stdout

    @classmethod
    def page(cls, path, data=None, browser='', cookie=None, address='192.168.58.100', timeout=20):
        raw = urlencode(data or {}).encode()
        return cls.run_guest('/usr/bin/ucode', '/www/cgi-bin/luci', input=raw, env=dict(
            PATH='/usr/sbin:/usr/bin:/sbin:/bin', REMOTE_ADDR=address, SERVER_NAME='192.168.58.1',
            SERVER_PORT='443', HTTPS='on', SCRIPT_NAME='/cgi-bin/luci', PATH_INFO=path, HTTP_COOKIE=cls.cookie if cookie is None else cookie, HTTP_ACCEPT_LANGUAGE=browser,
            REQUEST_METHOD='POST' if data else 'GET', CONTENT_LENGTH=str(len(raw)),
            CONTENT_TYPE='application/x-www-form-urlencoded', UF_ORDER='1')).decode()	# The part that works, see Orders

    def store(self, **fields):
        """The owner's settings in this file's own store, with every program of the guest at work."""
        mount = Path('/tmp/formats')
        mount.mkdir()
        sp.run(['mount', '-t', 'binfmt_misc', 'none', mount], check=True)
        self.addCleanup(mount.rmdir)
        self.addCleanup(sp.run, ['umount', mount], check=True)
        (mount/'register').write_text(FORMAT)
        flash = GUEST/'tmp/flash'
        flash.mkdir()
        (GUEST/'dev').mkdir(exist_ok=True)
        self.addCleanup(shutil.rmtree, flash)
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-devices', True)
        self.addCleanup((GUEST/'tmp/uf-saved').write_text, STATE['tmp/uf-saved'])
        source = (OPENWRT/'wan/settings.h').read_text()
        names = re.findall(r'"([a-z]+)"', source.split('uf_names[F_COUNT] = {')[1].split('};')[0])
        (flash/'names').write_text(' '.join(names))
        # Match the ten stored bytes advertised by STATE's slid=1.
        (flash/'slid-raw').write_bytes(b'lab-only\0\0')
        for name, value in fields.items():
            (flash/name).write_text(value)
        write('usr/bin/uf-settings', STORE, 0o755)
        write('usr/sbin/nft', '#!/bin/sh\ncase "$1" in\n-j) exec cat "/tmp/flash/set.$4.$6" ;;\ndelete*) echo "$1" >> /tmp/flash/deleted; exit 0 ;;\nesac\n[ "$1" = -f ] || exec cat /tmp/flash/counters\ncat > /tmp/flash/rules\n[ ! -e /tmp/flash/no-rules ]\n', 0o755)
        write('usr/sbin/ip', '#!/bin/sh\n[ "$*" != "-4 addr show" ] || cat /tmp/addresses\n', 0o755)
        write('tmp/addresses', '')
        write('proc/uptime', '100.00 100.00\n')
        write('proc/net/arp', 'IP address  HW type  Flags  HW address  Mask  Device\n'
              '192.168.58.20    0x1         0x2         02:00:00:00:00:0a     *        br-lan\n'
              '192.168.58.21    0x1         0x0         00:00:00:00:00:00     *        br-lan\n'
              '100.64.0.1       0x1         0x2         02:00:00:00:00:99     *        pon0.600\n')
        write('tmp/dhcp.leases', '1 02:00:00:00:00:0a 192.168.58.20 tv *\n1 02:00:00:00:00:0b 192.168.58.101 <b>x *\n'
              '1 02:00:00:00:00:0c 192.168.58.102 * *\n')
        write('sys/class/net/br-lan/brif/lan1/port_no', '0x1\n')
        write('sys/class/net/br-lan/brif/phy0-ap0/port_no', '0x5\n')
        entry = lambda mac, port, own: bytes.fromhex(mac) + bytes([port, own]) + bytes(8)
        write('sys/class/net/br-lan/brforward', entry('02000000000a', 1, 0) + entry('02000000000b', 5, 0) +
              entry('020000000077', 1, 1))
        Path('/tmp/check.c').write_text(CHECKER)
        # The plain name of the linker can be a link to /etc, which is not here.
        sp.run(['cc', '-fuse-ld=bfd', '-I', OPENWRT/'wan', '-o', '/tmp/check', '/tmp/check.c'], check=True)
        return flash

    def post(self, path, /, **fields):
        """Press a button and return the page with the router's answer."""
        token = re.search('name="token" value="([0-9a-f]+)"', self.page('/admin/system/admin'))[1]
        body = self.page(path+'/apply', {'token': token, **fields})
        found = re.search(r'role="status" class="alert-message (success|error)">([^<]*)<', body)
        given = GUEST/'tmp/flash/given'
        if given.exists():
            # Whatever a page sends must pass the parser of the flash.
            sp.run(['/tmp/check'], input=given.read_bytes(), check=True)
            given.unlink()
        return found and found[1] == 'success', html.unescape(found[2]) if found else '', body

    def rows(self, body):
        text = body.split('<table', 1)[1].split('</table>')[0]
        return [[html.unescape(re.sub(r'<[^>]*>', '', cell.replace('<small>', ' '))).strip() for cell in re.findall('<td[^>]*>(.*?)</td>', row, re.S)][:-1]
                for row in text.split('<tr class="tr">')[1:]]

    def capture_service_log(self):
        """Only the simulated board's logger. Keep the original applet for other tests."""
        program = GUEST/'usr/bin/logger'
        original = GUEST/'tmp/flash/original-logger'
        if program.exists() or program.is_symlink():
            program.rename(original)
            self.addCleanup(original.rename, program)
        write('usr/bin/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/service-log\n', 0o755)
        self.addCleanup(program.unlink, True)
        trace = GUEST/'tmp/flash/service-log'
        return lambda: trace.read_text().splitlines() if trace.exists() else []

    def keep(self, action):
        """The real uf-keep, as the start-up and the triggers of the standard pages run it."""
        done = sp.run(['/qemu', '/usr/bin/ucode', '/usr/libexec/uf-keep', action], preexec_fn=enter, capture_output=True, text=True, timeout=20)
        return done.returncode, done.stderr

    def speak(self, lang):
        text = (OPENWRT/'panel/luci.conf').read_text()
        self.assertIn("option lang 'en'", text)
        write('etc/config/luci', text.replace("option lang 'en'", f"option lang '{lang}'"))

    @staticmethod
    def seen(text):
        """What a page shows, piece by piece."""
        body = re.sub(r'<(script|style).*?</\1>', '', text.partition('<body')[2], flags=re.S)
        shown = re.sub(r'<[^>]*>', '\0', body).split('\0') + re.findall('(?:placeholder|title|aria-label|data-sure)="([^"]*)"', body)
        return {html.unescape(part).strip() for part in shown}

    @staticmethod
    def words():
        """English and Portuguese, without what the two share, or what is also a name."""
        return [(entry['msgid'], entry['msgstr']) for entry in translation.own() if len(entry['msgid']) > 5 and
                'msgstr' in entry and '%' not in entry['msgid'] and entry['msgid'] != entry['msgstr']]


class Orders(Panel):
    """The program that the web server starts for a form, and the one that does the work."""
    PAGE = '/admin/network/devices/apply'

    def setUp(self):
        self.flash = self.store()
        self.done = GUEST/'tmp/flash/done'
        path = GUEST/'usr/libexec/uf-lan'
        self.addCleanup(write, 'usr/libexec/uf-lan', path.read_bytes(), 0o755)
        write('usr/libexec/uf-lan', '#!/bin/sh\necho begin >> /tmp/flash/done\nsleep 2\necho said\necho end >> /tmp/flash/done\n', 0o755)
        for name in ('null', 'urandom'):
            if not (GUEST/'dev'/name).exists():
                (GUEST/'dev'/name).touch()
                self.addCleanup((GUEST/'dev'/name).unlink)
                sp.run(['mount', '--bind', '/dev/'+name, GUEST/'dev'/name], check=True)
                self.addCleanup(sp.run, ['umount', GUEST/'dev'/name], check=True)
        self.token = re.search('name="token" value="([0-9a-f]+)"', self.page('/admin/system/admin'))[1]

    def send(self, short=0, cookie=None, path=PAGE, **fields):
        """Like uhttpd: one program with pipes, known by its number alone."""
        raw = urlencode({'token': self.token, 'action': 'dns', 'servers': 'own', 'dns1': '9.9.9.9', **fields}).encode()
        proc = sp.Popen(['/qemu', '/usr/bin/ucode', '/www/cgi-bin/luci'], preexec_fn=enter, stdin=sp.PIPE, stdout=sp.PIPE, env=dict(
            PATH='/usr/sbin:/usr/bin:/sbin:/bin', REMOTE_ADDR='192.168.58.100', SERVER_NAME='192.168.58.1', SERVER_PORT='443', HTTPS='on',
            SCRIPT_NAME='/cgi-bin/luci', PATH_INFO=path, HTTP_COOKIE=self.cookie if cookie is None else cookie, REQUEST_METHOD='POST',
            CONTENT_LENGTH=str(len(raw)), CONTENT_TYPE='application/x-www-form-urlencoded'))
        proc.stdin.write(raw[:len(raw)-short])
        proc.stdin.close()
        proc.stdin = None
        return proc

    def lines(self):
        return self.done.read_text().split() if self.done.exists() else []

    def until(self, check, seconds=20):
        end = time.monotonic() + seconds
        while not check():
            self.assertLess(time.monotonic(), end)
            time.sleep(.05)

    def test_browser_that_leaves(self):
        """The order ends as it should, and nobody finds it half done."""
        proc = self.send()
        self.until(self.lines)
        proc.kill()
        proc.stdout.close()
        proc.wait()
        self.assertEqual(self.lines(), ['begin'])
        # The next one waits for it, and gets its own answer.
        text = self.send(dns1='1.1.1.1').communicate(timeout=30)[0].decode()
        self.assertIn('alert-message success', text)
        self.assertEqual(text.count('Status: '), 1)
        self.assertEqual(self.lines(), ['begin', 'end']*2)
        self.assertEqual((self.flash/'dns').read_text(), '1.1.1.1')

    def test_unavailable_order_lock(self):
        """A failed open must not start an order without its lock."""
        path = GUEST/'tmp/uf-luci/order'
        path.unlink(missing_ok=True)
        path.mkdir()
        self.addCleanup(path.rmdir)
        text = self.send().communicate(timeout=30)[0].decode()
        self.assertIn('Nothing from this form was saved.', text)
        self.assertEqual((self.lines(), (self.flash/'dns').exists()), ([], False))

    def test_order_that_waited_in_vain(self):
        """It says so on a page of its own, and was not carried out. One whose browser left while it waited is not either."""
        with (GUEST/'tmp/uf-luci/order').open('w') as lock:
            fcntl.flock(lock, fcntl.LOCK_EX)
            gone = self.send(dns1='1.1.1.1')
            time.sleep(1)
            gone.kill()
            gone.stdout.close()
            gone.wait()
            text = self.send().communicate(timeout=30)[0].decode()
        self.assertEqual(text.count('Status: '), 1)
        self.assertIn('Nothing from this form was saved.', text)
        self.assertIn('href="/cgi-bin/luci/admin/network/devices"', text)
        self.assertNotIn('9.9.9.9', text)
        time.sleep(2)
        self.assertEqual((self.lines(), (self.flash/'dns').exists()), ([], False))

    def test_forms_that_are_no_order(self):
        """Half a form, a form without a session and one without its token change nothing."""
        self.assertEqual(self.send(short=5).communicate(timeout=30)[0], b'')
        for more in ({'cookie': ''}, {'cookie': 'sysauth_https='+'0'*32}, {'token': '0'*32}):
            self.assertIn(b'Status: 403', self.send(**more).communicate(timeout=30)[0], more)
        self.assertEqual((self.lines(), (self.flash/'dns').exists()), ([], False))
        self.assertNotIn(b'sysauth_https=;', self.send(path='/admin/network/nothing/apply').communicate(timeout=30)[0])

    def test_secrets_stay_in_the_pipe(self):
        """Neither the command line nor the environment of any program has the form, and no file is left."""
        proc = self.send(name='s3cret-in-the-form')
        self.until(self.lines)
        seen = b''
        for folder in Path('/proc').glob('[0-9]*'):
            for name in ('cmdline', 'environ'):
                try:
                    seen += (folder/name).read_bytes()
                except OSError:
                    pass
        self.assertIn(b'UF_ORDER=1', seen)
        self.assertNotIn(b's3cret-in-the-form', seen)
        proc.communicate(timeout=30)
        for path in (GUEST/'tmp').rglob('*'):
            if path.is_file():
                self.assertNotIn(b's3cret-in-the-form', path.read_bytes(), path)
        self.assertEqual((GUEST/'tmp/uf-luci/order').stat().st_size, 0)


class SignIn(Panel):
    """Whoever guesses the password gets slower and slower. The owner does not."""
    def setUp(self):
        self.clock(1000)
        (GUEST/'tmp/uf-luci/gate').unlink(missing_ok=True)
        self.addCleanup((GUEST/'tmp/uf-luci/gate').unlink, True)

    def clock(self, now):
        self.now = now
        write('proc/uptime', f'{now}.00 1.00\n')

    def sign(self, password='wrong', address='192.168.58.50', cookie=''):
        """"in" with the new cookie, "wrong", or the text that says how long to wait."""
        text = self.page('/admin/network/wan', {'luci_username': 'admin', 'luci_password': password}, cookie=cookie, address=address)
        found = re.search('sysauth_https=([0-9a-f]{32});', text)
        if found:
            return 'in', 'sysauth_https=' + found[1]
        self.assertIn('Status: 403', text)
        wait = re.search('Too many wrong passwords. Try again in ([^.]*)[.]', text)
        return (wait[1] if wait else 'wrong'), None

    def test_one_address(self):
        self.assertEqual([self.sign()[0] for _ in range(5)], ['wrong']*5)
        # Now not even the right one counts, so an answer says nothing about it.
        self.assertEqual([self.sign(word)[0] for word in ('wrong', 'lab-only')], ['6 seconds']*2)
        waits = []
        for _ in range(9):
            kept = json.loads((GUEST/'tmp/uf-luci/gate').read_text())
            waits.append(round(kept['from']['192.168.58.50']['until']) - self.now)
            self.clock(self.now + waits[-1])
            self.assertEqual(self.sign()[0], 'wrong')
        self.assertEqual(waits, [5, 10, 20, 40, 80, 160, 320, 640, 900])
        self.assertEqual(self.sign('lab-only')[0], '16 minutes')
        # Another device is not held up, and an hour later neither is this one.
        self.assertEqual(self.sign('lab-only', '192.168.58.51')[0], 'in')
        self.clock(self.now + 3601)
        self.assertEqual(self.sign('lab-only')[0], 'in')

    def test_many_addresses(self):
        """To change the address does not help, and the owner's browser waits for nobody."""
        cookie = self.sign('lab-only', '192.168.58.60')[1]
        for i in range(20):
            self.assertEqual(self.sign(address=f'192.168.58.{100+i}')[0], 'wrong')
        self.assertEqual(self.sign(address='192.168.58.200')[0], '6 seconds')
        for i in range(8):
            self.clock(self.now + 31)
            self.assertEqual(self.sign(address=f'192.168.58.{201+i}')[0], 'wrong')
        self.assertEqual(self.sign('lab-only', '192.168.58.220')[0], '31 seconds')
        # The session itself may be long gone.
        self.run_guest('/bin/ubus', 'call', 'session', 'destroy', json.dumps({'ubus_rpc_session': cookie[14:]}))
        self.assertEqual(self.sign('lab-only', '192.168.58.60', cookie)[0], 'in')
        self.assertEqual(self.sign('lab-only', '192.168.58.60', 'sysauth_https='+'1'*32)[0], '31 seconds')
        text = self.page('/admin/system/admin')
        self.assertIn('Wrong passwords since the router started: 28. The last one came from 192.168.58.208, 0 seconds ago.', text)

    def test_many_at_once(self):
        with ThreadPoolExecutor(10) as pool:
            seen = list(pool.map(lambda _: self.sign()[0], range(10)))
        self.assertEqual(sorted(seen), ['6 seconds']*5 + ['wrong']*5)

    def test_right_ones_do_not_count(self):
        for _ in range(8):
            self.assertEqual(self.sign('lab-only')[0], 'in')
        self.assertNotIn('Wrong passwords since', self.page('/admin/system/admin'))
        # What is not a file of this program is no reason to let anyone in or to fail.
        for text in ('', 'x', '[]', '{"from":3,"known":[],"wrong":"a"}'):
            (GUEST/'tmp/uf-luci/gate').write_text(text)
            self.assertEqual((self.sign()[0], self.sign('lab-only')[0]), ('wrong', 'in'), text)

    def test_other_forms_with_the_password(self):
        """A session does not help to guess the password either."""
        change = dict(action='password', current='wrong', next='new password', again='new password')
        for _ in range(5):
            self.assertIn('does not match', self.post('/admin/system/admin', **change)[1])
        self.assertIn('Too many wrong passwords', self.post('/admin/system/admin', **change)[1])
        self.assertIn('Too many wrong passwords', self.post('/admin/system/backup', action='download', password='lab-only')[1])
        self.clock(self.now + 6)
        self.assertNotIn('Too many', self.post('/admin/system/backup', action='download', password='lab-only')[2])

    def test_new_password_ends_other_sessions(self):
        self.store()
        self.addCleanup(write, 'etc/config/rpcd', (GUEST/'etc/config/rpcd').read_bytes(), 0o600)
        text = self.page('/admin/network/wan', {'luci_username': 'admin', 'luci_password': 'lab-only'}, cookie='', address='192.168.58.66')
        other = 'sysauth_https=' + re.search('sysauth_https=([0-9a-f]{32});', text)[1]
        inside = lambda cookie: 'name="token"' in self.page('/admin/system/admin', cookie=cookie, address='192.168.58.66')
        self.assertTrue(inside(other))
        self.post('/admin/system/admin', action='password', current='wrong', next='lab-other-1', again='lab-other-1')
        self.assertTrue(inside(other))
        self.assertTrue(self.post('/admin/system/admin', action='password', current='lab-only', next='lab-other-1', again='lab-other-1')[0])
        self.assertFalse(inside(other))
        self.assertTrue(inside(self.cookie))
        # rpcd goes on, and answers the pages of whoever stayed.
        self.assertIn('headline', json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary')))


class PanelPages(Panel):
    def connected(self):
        # A live session also needs an address on its own interface.
        self.assertEqual(socket.if_nameindex(), [(1, 'lo')])
        sp.run(['ip', 'link', 'add', 'ppp-wan', 'type', 'dummy'], check=True)
        self.addCleanup(sp.run, ['ip', 'link', 'del', 'ppp-wan'], check=True)
        sp.run(['ip', 'addr', 'add', '100.64.7.20/32', 'dev', 'ppp-wan'], check=True)

    def test_software(self):
        """The page only shows and orders. uf-packages does the work, see tests/vm/test_packages_vm.py."""
        flash, page, work, home = self.store(), '/admin/system/packages', GUEST/'tmp/uf-packages', GUEST/'etc/uf-packages'
        for name in ('usr/libexec/uf-packages', 'usr/bin/apk'):
            path = GUEST/name
            self.addCleanup(write, name, path.read_bytes(), 0o755)
        self.addCleanup(shutil.rmtree, work, True)
        self.addCleanup(shutil.rmtree, home, True)
        work.mkdir()
        write('usr/libexec/uf-packages', '#!/bin/sh\necho "$@" >> /tmp/uf-packages/orders\n', 0o755)
        item = {'name': 'tool', 'version': '1-r1', 'description': '<i>A tool</i>', 'installed-size': 3 << 20, 'depends': ['libc']}
        found = [item, {**item, 'name': 'needs-module', 'depends': ['kmod-tun']}, {**item, 'name': 'kmod-tun'}, {**item, 'name': 'tool-dev'},
                 {**item, 'name': 'luci-i18n-tool-de'}, {**item, 'name': 'luci-i18n-tool-pt-br'}, {**item, 'name': 'here'}]
        write('tmp/found', json.dumps(found))
        write('usr/bin/apk', '#!/bin/sh\ncase "$*" in *"--from installed"*) echo \'[{"name":"here"}]\' ;; *) cat /tmp/found ;; esac\n', 0o755)
        write('etc/uf-packages/wanted', '')
        self.assertIn('None yet.', self.page(page))
        for fields, answer in (({'action': 'search', 'term': 'tool'}, 'Get the list of programs first.'),
                               ({'action': 'search', 'term': 'a;b'}, 'Type one word with 2 to 40 letters or digits, without accents.'),
                               ({'action': 'install', 'name': '-x'}, 'Invalid option.'), ({'action': 'install', 'name': 'a b'}, 'Invalid option.'),
                               ({'action': 'remove', 'name': 'here'}, 'This program is not one of yours.'), ({'action': 'x'}, 'Invalid option.')):
            self.assertEqual(self.post(page, **fields)[:2], (False, answer))
        self.assertFalse((work/'orders').exists())
        write('tmp/uf-packages/lists', '1')
        body = self.post(page, action='search', term='Tool')[2]
        self.assertEqual([row[0].split()[0] for row in self.rows(body.split('id="uf-found"')[1])], ['tool', 'luci-i18n-tool-pt-br', 'needs-module'])
        self.assertEqual((body.count('value="install"'), body.count('Needs a kernel module')), (2, 1))
        self.assertIn('&#60;i&#62;A tool', body)
        self.assertIn('3.0 MB', body)
        # Exact match first, then names, then descriptions. Duplicates from
        # the second query count only once, even when outside the first page.
        names = [f'tool-{i:03d}' for i in range(90)]
        write('tmp/found', json.dumps([{**item, 'name': name} for name in reversed(names)] + [item]))
        write('tmp/descriptions', json.dumps([item, {**item, 'name': 'aaa'}, {**item, 'name': names[-1]}]))
        write('usr/bin/apk', '#!/bin/sh\ncase "$*" in *"--from installed"*) echo "[]" ;; *"--match description"*) cat /tmp/descriptions ;; *) cat /tmp/found ;; esac\n', 0o755)
        body = self.post(page, action='search', term='tool')[2]
        self.assertIn('The first 40 of 92.', body)
        self.assertEqual([row[0].split()[0] for row in self.rows(body.split('id="uf-found"')[1])], ['tool', *names[:39]])
        write('usr/bin/apk', '#!/bin/sh\ncase "$*" in *"--from installed"*) echo \'[{"name":"here"}]\' ;; *) cat /tmp/found ;; esac\n', 0o755)
        write('tmp/found', json.dumps(found))
        helper = GUEST/'usr/libexec/uf-packages'
        helper.chmod(0o644)
        self.assertEqual(self.post(page, action='update')[:2], (False, 'The operation did not start. Try again.'))
        self.assertFalse((work/'state').exists())
        helper.chmod(0o755)
        # One at a time.
        self.assertIn('Installing tool…', self.post(page, action='install', name='tool')[2])
        self.assertIn('still working on another program', self.post(page, action='update')[1])
        time.sleep(.5)
        self.assertEqual((work/'orders').read_text(), 'install tool\n')
        for result, says in ((['file', '/x<b>'], 'It would replace a file of the router: /x&#60;b&#62;.'), (['space', '3145728', '512000'], 'It needs about 3.0 MB of flash, and only 500 kB is free.'),
                             (['space', '0', '9'], 'did not fit in the flash'), (['restart'], 'first needs a restart'),
                             (['other', '<script>'], '&#60;script&#62;'), (['kernel'], 'kernel module'), (['part'], 'already a part'),
                             (['network'], 'did not answer'), (['version'], 'other versions'), (['signature'], 'signature'), (['unknown'], 'do not have it')):
            (work/'state').write_text(json.dumps({'order': 'install', 'name': 'tool', 'result': result, 'saved': 'all'}))
            self.assertIn(says, self.page(page))
        (work/'state').write_text(json.dumps({'order': 'install', 'name': 'tool', 'result': 'done', 'saved': 'names'}))
        (home/'field').write_text(json.dumps({'saved': 'names'}))
        self.assertIn('are too long for a copy', self.page(page))
        (home/'wanted').write_text('here\ngone\n')
        (work/'state').write_text(json.dumps({'order': 'restore', 'result': 'done', 'failed': {'gone': ['unknown']}, 'saved': 'all'}))
        body = self.page(page)
        self.assertIn('The OpenWrt servers do not have it.', body)
        self.assertEqual(body.count('value="remove"'), 2)

        # Without the file system in flash there is only one thing to do here.
        self.addCleanup(write, 'usr/libexec/uf-root', (GUEST/'usr/libexec/uf-root').read_bytes(), 0o755)
        self.addCleanup(write, 'etc/uf-files', 'flash\n')
        write('usr/libexec/uf-root', '#!/bin/sh\n[ ! -e /tmp/flash/refuse ] && echo "$@" >> /tmp/uf-packages/orders\n', 0o755)
        (work/'orders').unlink()
        self.assertEqual(self.post(page, action='erase', sure='yes')[:2], (False, 'Invalid option.'))
        write('usr/bin/apk', '#!/bin/sh\necho query >> /tmp/uf-packages/queries\n', 0o755)
        for state, says in ('safe', 'did not finish three starts in a row'), ('other', 'their space in flash did not open'), ('none', 'their space'):
            write('etc/uf-files', state+'\n')
            body = self.page(page)
            self.assertIn(says, body)
            self.assertIn(says, self.page('/admin/network/wan'))
            self.assertEqual([body.count(f'value="{name}"') for name in ('erase', 'install', 'update', 'search', 'remove')], [1, 0, 0, 0, 0])
            self.assertEqual(self.post(page, action='install', name='tool')[:2], (False, 'Without your space in flash no program can be installed.'))
        self.assertFalse((work/'queries').exists())
        self.assertEqual(self.post(page, action='erase')[:2], (False, 'Invalid option.'))
        self.assertFalse((work/'orders').exists())
        (flash/'refuse').touch()
        self.assertIn('did not answer', self.post(page, action='erase', sure='yes')[1])
        (flash/'refuse').unlink()
        self.addCleanup((GUEST/'tmp/uf-restart.needed').unlink, True)
        self.assertEqual(self.post(page, action='erase', sure='yes')[:2], (True, 'Your programs and files are erased with the next restart.'))
        self.assertEqual((work/'orders').read_text(), 'erase\n')

    def test_saved_programs(self):
        """The list in the store counts when it changed, with good names and files below /etc alone. Root gets the panel's password."""
        flash, work, home = self.store(), GUEST/'tmp/uf-packages', GUEST/'etc/uf-packages'
        shadow, inside = (GUEST/'etc/shadow').read_text(), (GUEST/'etc/config/system').read_bytes()
        self.addCleanup(write, 'etc/shadow', shadow, 0o600)
        self.addCleanup(write, 'etc/uf-files', 'flash\n')
        for folder in work, home, GUEST/'etc/tool.d', GUEST/'rom/etc', GUEST/'etc/apk', GUEST/'lib/apk':
            self.addCleanup(shutil.rmtree, folder, True)
        write('rom/etc/config/system', inside)
        write('etc/apk/world', 'uf-wifi\n')
        write('lib/apk/db/installed', 'C:x\nP:uf-wifi\nV:1\n\nP:tool\nV:1\n\nP:other\nV:1\n\nP:by-hand\n')
        encode = lambda text: base64.b64encode(text.encode()).decode()
        pack = lambda content: base64.b64encode(gzip.compress(json.dumps(content).encode())).decode()
        content = {'names': ['tool', '-x', 'a b', '$(id)', 7, 'other'], 'files': {
            '/etc/tool.d/deep/one': [0o640, encode('one')], '/etc/config/system': [0o644, encode('bad')], '/etc/../tmp/two': [0o644, encode('two')],
            '/tmp/three': [0o644, encode('three')], '/etc/tool.d/four': ['x', encode('four')], '/etc/tool.d/five': None}}
        (flash/'packages').write_text(pack(content))
        def run(action, *rest):
            return sp.run(['/qemu', '/usr/bin/ucode', '/usr/libexec/uf-packages', action, *rest], preexec_fn=enter, capture_output=True, text=True, timeout=30)
        def boot():
            done = run('boot')
            self.assertEqual((done.returncode, done.stderr), (0, ''))
            return (home/'wanted').read_text(), (home/'again').exists()
        # Without the file system in flash the store is not touched, and nothing gets into RAM.
        write('etc/uf-files', 'safe\n')
        self.assertEqual((run('boot').returncode, run('store').returncode, run('install', 'tool').returncode, home.exists()), (5, 5, 5, False))
        write('etc/uf-files', 'flash\n')
        self.assertEqual(boot(), ('tool\nother\n', True))
        one = GUEST/'etc/tool.d/deep/one'
        self.assertEqual((one.read_text(), one.stat().st_mode & 0o777), ('one', 0o640))
        self.assertEqual((GUEST/'etc/config/system').read_bytes(), inside)
        self.assertFalse(any((GUEST/path).exists() for path in ('tmp/two', 'tmp/three', 'etc/tool.d/four', 'etc/tool.d/five')))
        self.assertRegex((GUEST/'etc/shadow').read_text(), r'^root:\$6\$[^:]+:')
        self.assertEqual((GUEST/'etc/shadow').read_text().split(':', 2)[2], shadow.split(':', 2)[2])
        for wrong in (('install', 'uf-wifi'), ('install', '-x'), ('install', '$(id)'), ('install',), ('remove', 'nothing'), ('other',)):
            self.assertEqual(run(*wrong).returncode, 2, wrong)

        # The owner's files count while the store is the same, and nothing is written twice.
        one.write_text('changed')
        (home/'again').unlink()
        write('etc/apk/world', 'other\ntool\nuf-wifi\nby-hand\n')
        self.assertEqual((boot(), one.read_text()), (('other\ntool\nby-hand\n', False), 'changed'))
        stamps = lambda: {path: path.stat().st_ino for path in (home/'wanted', home/'field', GUEST/'etc/shadow', one)}
        before = stamps(), (flash/'packages').read_bytes()
        self.assertEqual(boot(), ('other\ntool\nby-hand\n', False))
        self.assertEqual((stamps(), (flash/'packages').read_bytes()), before)
        # The power went between apk's two lists.
        write('lib/apk/db/installed', 'P:uf-wifi\n\nP:other\n\nP:by-hand\n')
        self.assertEqual(boot(), ('other\ntool\nby-hand\n', True))
        write('lib/apk/db/installed', 'P:uf-wifi\n\nP:tool\n\nP:other\n\nP:by-hand\n')
        (home/'again').unlink()
        # A store that does not answer says nothing about the programs.
        (flash/'silent').touch()
        self.assertEqual(boot(), ('other\ntool\nby-hand\n', False))
        (flash/'silent').unlink()
        # A damaged list takes nothing away.
        for broken in ('QUJD', base64.b64encode(gzip.compress(b'[1]')).decode()):
            (flash/'packages').write_text(broken)
            self.assertIn('refused', run('boot').stderr)
            self.assertEqual((home/'wanted').read_text(), 'other\ntool\nby-hand\n')
        # "Undo" or a restored copy.
        (flash/'packages').write_text(pack({'names': ['tool'], 'files': {'/etc/tool.d/deep/one': [0o640, encode('two')]}}))
        self.assertEqual((boot(), one.read_text()), (('tool\n', True), 'two'))
        (home/'again').unlink()
        (flash/'packages').unlink()
        self.assertEqual(boot(), ('', True))

    def test_scheduled_tasks(self):
        """The page's file goes to flash with the system settings, and a start-up brings it back."""
        flash = self.store()
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-keep')
        self.addCleanup(shutil.rmtree, GUEST/'etc/uf-keep', True)
        original = (GUEST/'etc/config/system').read_text()
        self.addCleanup(write, 'etc/config/system', original)
        path = GUEST/'etc/crontabs/root'
        self.assertEqual((self.keep('boot'), path.read_text()), ((0, ''), ''))
        self.assertEqual(self.keep('tasks'), (0, ''))
        text = "# Isn't it \\ \"odd\"\n0 4 * * 1 logger 'a  b' $HOME `date +%H`\n\n*/5 * * * * true\n"
        path.write_text(text)
        self.assertEqual(self.keep('tasks'), (0, 'uf-keep: saved system\n'))
        self.assertEqual(self.keep('tasks'), (0, ''))
        # A missing file must not clear the saved schedule. An empty file can.
        before = (GUEST/'etc/config/system').read_text()
        path.unlink()
        self.assertEqual(self.keep('tasks'), (1, 'uf-keep: tasks_save_failed reason=file_read\n'))
        self.assertEqual((GUEST/'etc/config/system').read_text(), before)
        # The live system file still holds the tasks. A missing crontab is not an edit.
        self.assertEqual((self.keep('boot'), path.read_text()), ((0, ''), text))
        path.unlink()
        path.mkdir()
        try:
            from unittest.mock import patch
            write('tmp/flash/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/log\n', 0o755)
            with patch.dict(os.environ, PATH='/tmp/flash:/usr/sbin:/usr/bin:/sbin:/bin'):
                self.assertEqual(self.keep('boot'), (1, 'uf-keep: tasks_restore_failed reason=file_read\n'))
            self.assertEqual((flash/'log').read_text(), '-t uf-keep -p daemon.err tasks_restore_failed reason=file_read\n')
            self.assertEqual((GUEST/'etc/config/system').read_text(), before)
        finally:
            path.rmdir()
        # A start-up from the store alone.
        write('etc/config/system', original)
        shutil.rmtree(GUEST/'tmp/uf-keep')
        shutil.rmtree(GUEST/'etc/uf-keep')
        self.assertEqual((self.keep('boot'), path.read_text()), ((0, ''), text))
        # A real empty file is an explicit deletion, even across a restart.
        path.write_text('')
        self.assertEqual(self.keep('boot'), (0, 'uf-keep: saved system\n'))
        self.assertNotIn('tasks', kept_text(flash/'system'))
        self.assertEqual((self.keep('boot'), path.read_text()), ((0, ''), ''))
        # Too long for the store: it is only in the file, and a start-up leaves it alone.
        long = '# ' + 'x'*4000 + '\n'
        path.write_text(long)
        code, said = self.keep('tasks')
        self.assertEqual((code, 'only in their own file' in said), (0, True))
        for start in range(2):
            shutil.rmtree(GUEST/'tmp/uf-keep')
            self.assertEqual((self.keep('boot')[0], path.read_text()), (0, long))
        # Without the file system in flash it works now, and every page says that it was not saved.
        self.addCleanup(write, 'etc/uf-files', 'flash\n')
        write('etc/uf-files', 'safe\n')
        path.write_text(long + '\n# more\n')
        self.assertEqual(self.keep('tasks'), (1, 'uf-keep: system settings are too long to be saved\n'))
        self.assertEqual((GUEST/'tmp/uf-keep/missed').read_text(), 'system\n')
        path.write_text('')
        self.assertEqual(self.keep('tasks'), (0, 'uf-keep: saved system\n'))
        self.assertNotIn('tasks', (GUEST/'etc/config/system').read_text())

    def test_parts_of_a_page(self):
        """Each part has a name and a title for its tab, and the forms that open one name a part that is there."""
        self.store()
        for page in ('network/wan', 'network/gpon', 'network/wifi', 'network/devices', 'network/forwards', 'status/connection', 'system/backup', 'system/packages'):
            text = self.page('/admin/'+page)
            parts = re.findall(r'<section class="cbi-section" ([^>]*data-part[^>]*)>\s*<h3', text)
            names = [re.search('id="([^"]+)"', part)[1] for part in parts]
            # Without a radio the Wi-Fi page has only the part that says so.
            self.assertGreater(len(names), 0 if page == 'network/wifi' else 1, page)
            self.assertEqual((len(set(names)), len(names)), (len(names), text.count(' data-part')), page)
            self.assertLessEqual(set(re.findall(r'/apply#([^"]+)"', text)), set(names), page)

    def test_grant_is_the_same(self):
        """The shorter pattern and the direct question accept and refuse what the full page did."""
        source = fiber_bank.wan.overlay()[LUCI+'controller/ufgpon.uc'][1]
        write('tmp/original.uc', source)
        write('tmp/bindings.uc', BINDINGS)
        # Sixteen VLANs of four digits fit in the 84 characters that are allowed, and so do seventeen.
        many = [','.join(str(4000+vid) for vid in range(count)) for count in (16, 17, 18)]
        good = ['600', '100,600', *many[:2]]
        bad = ['', '600,600', '600,100', '4084', '0600', many[2], '1,'+many[1], '600,', 'x']
        write('tmp/lists', json.dumps(['-', *good, *bad]))
        answers = json.loads(self.run_guest('/usr/bin/ucode', '/tmp/bindings.uc'))
        self.assertEqual(answers, [False, True] + [True]*2*len(good) + [False]*2*len(bad))

    @unittest.skipUnless(translation.SOURCE.exists(), "Needs LuCI's own texts")
    def test_startup_profile(self):
        storage = GUEST/'sys/class/net/pon0/onu_storage'
        self.addCleanup(storage.write_bytes, storage.read_bytes())
        self.addCleanup(self.speak, 'en')
        for lang, labels in [('en', ('Loaded from flash', 'Loaded from backup copy', 'No confirmed profile')),
                             ('pt_br', ('Carregado da flash', 'Carregado da cópia de reserva', 'Nenhum perfil confirmado'))]:
            self.speak(lang)
            for state, label in zip(('loaded generation=1', 'fallback generation=1', 'empty generation=0'), labels):
                storage.write_text('profile_v1 state=' + state)
                self.assertIn(f'<dd>{label}</dd>', self.page('/admin/network/gpon'))

    def test_two_languages(self):
        """Every page in both languages, the sign-in too. Only the owner's choice changes the language."""
        self.connected()
        paths = ('status/overview', 'status/connection', 'network/wan', 'network/gpon', 'network/devices', 'network/forwards',
                 'network/security', 'network/wifi', 'system/admin', 'system/backup', 'system/reboot', 'network/network', 'system/system')
        asked = {f'/admin/{path}': None for path in paths} | {'/admin/nothing': None}
        for path in ('network/wan', 'network/gpon', 'network/devices', 'network/forwards', 'network/security', 'network/wifi', 'system/admin', 'system/backup',
                     'system/reboot', 'status/connection'):
            asked[f'/admin/{path}/apply'] = {'action': 'nonsense', 'token': re.search('name="token" value="([^"]*)"', self.page('/admin/network/wan'))[1]}
        def visit(cookie=None):
            pages = {path: self.page(path, data) for path, data in asked.items()}
            mine, type(self).cookie = self.cookie, ''
            pages['sign-in'] = self.page('/admin/network/wan')
            type(self).cookie = mine
            return pages
        self.addCleanup(self.speak, 'en')
        english, words = visit(), self.words()
        self.speak('pt_br')
        found = set()
        for path, text in visit().items():
            if path != '/admin/nothing':
                self.assertIn('<html lang="pt-BR"', text, path)
                self.assertIn(f'src="/luci-static/resources/uf-pt-br.js?v={panel.version()}"', text, path)
                self.assertNotIn('window.TR', text, path)
                self.assertEqual(re.findall('Status: .*', text), re.findall('Status: .*', english[path]))
            now, before = self.seen(text), self.seen(english[path])
            self.assertEqual([one for one, _ in words if one in now], [], path)
            found |= {one for one, other in words if one in before and other in now}
        self.assertGreater(len(found), 150)
        summary = lambda **query: json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary', json.dumps(query)))['headline']
        for _ in range(2):
            self.assertEqual([summary(lang='pt-br'), summary(), summary(lang='en'), summary(lang='../x')],
                             ['Conectado à internet'] + ['Connected to the internet']*3)
        # A language that the image does not have, and a browser that names none.
        for lang in ('en', 'xx', '../../etc', 'auto'):
            self.speak(lang)
            for path in ('/admin/network/wan', '/admin/status/connection'):
                self.assertEqual(self.page(path), english[path], (lang, path))
        for browser, lang in (('pt-BR,pt;q=0.9,en;q=0.8', 'pt-BR'), ('de-DE,de;q=0.9', 'en')):
            self.assertIn(f'<html lang="{lang}"', self.page('/admin/network/wan', browser=browser))

    def test_pages_from_bytecode(self):
        self.connected()
        paths = ('/', '/admin/network/wan', '/admin/status/connection', '/admin/network/gpon', '/admin/system/admin', '/admin/status/overview',
                 '/admin/network/wireless', '/admin/menu', '/admin/nothing')
        def visit():
            return {path: self.page(path) for path in paths}
        before = visit()
        self.assertIn('Connected to the internet', before['/admin/network/wan'])
        self.assertIn('Status: 404', before['/admin/nothing'])
        for path, text in before.items():
            self.assertNotIn('translations', text, path)
        for address in re.findall(r'(?:src|href)="(/luci-static/[^"]*uf[^"]*)"', before['/admin/network/wan']):
            self.assertTrue(address.endswith('?v='+panel.version()), address)

        tools = Path(self.enterContext(tempfile.TemporaryDirectory()))
        (tools/'ucode').write_text(UCODE)
        (tools/'ucode').chmod(0o755)
        script = (OPENWRT/'panel/uf-compile').read_text()
        for folder in ('/tmp/uf-luci', '/www/', '/usr/share/ucode'):
            script = script.replace(folder, '/guest'+folder)
        sources = {path: path.read_bytes() for path in (GUEST/LUCI).rglob('*') if path.is_file()}
        broken = GUEST/LUCI/'template/broken.ut'
        broken.write_text('{% if ( %}')
        done = sp.run(['sh', '-c', script], env={'PATH': f'{tools}:/usr/bin:/bin'}, capture_output=True, text=True)
        self.assertEqual(done.returncode, 0, done)
        self.assertEqual(broken.read_text(), '{% if ( %}')
        broken.unlink()
        self.assertEqual([*(GUEST/'usr/share/ucode').rglob('*.new')], [])
        self.assertEqual((GUEST/'www/cgi-bin/luci').read_bytes()[:21], b'#!/usr/bin/ucode\n'+BYTECODE)
        self.assertEqual((GUEST/'www/cgi-bin/luci').stat().st_mode & 0o777, 0o755)
        for path, source in sources.items():
            name, body = str(path.relative_to(GUEST/LUCI)), path.read_bytes()
            if name.startswith(('template/', 'controller/')) or name in ('ufsaved.uc', 'uflaser.uc', 'ufevents.uc', 'ufseen.uc', 'ufgate.uc'):
                self.assertEqual(body[:4], BYTECODE, name)
                self.assertEqual(path.stat().st_mode & 0o777, 0o644, name)
            else:
                self.assertEqual(body, source, name)
        self.assertEqual(visit(), before)
        # A restart of the service must leave them alone.
        compiled = (GUEST/'www/cgi-bin/luci').stat()
        self.assertEqual(sp.run(['sh', '-c', script], env={'PATH': '/usr/bin:/bin'}).returncode, 0)
        self.assertEqual((GUEST/'www/cgi-bin/luci').stat(), compiled)

    def test_orders_for_the_laser(self):
        """What reaches the driver for each form, and what the page says about its answer."""
        node = GUEST/'sys/kernel/debug/uf_fiber'
        self.addCleanup(node.write_text, STATE['sys/kernel/debug/uf_fiber'])
        write('tmp/orders.uc', '''const fs = require('fs'); let put = fs.writefile, sent, answer;
fs.writefile = function(path, text) { sent = text; return put(path, answer); };
const laser = require('luci.uflaser');
for (let step in json(fs.readfile('/tmp/orders.json'))) {
    sent = null; answer = 'fiber=v1 ' + step[1] + '\\n';
    let r = laser.order(...step[0]);
    print(sprintf('%J', [r[0], r[1], sent]), '\\n');
}'''.encode())
        def state(name, error=0, phase=1):
            return f'state={name} error={error} ended=0 restarts=1 releases=1 registration={phase}'
        on = lambda vid='', secret='', ready='yes', priority='': ['laser-on', vid, secret, ready, priority]
        good, off, going = 'Order accepted', ['laser-off', '', '', ''], state('receiving')
        cases = [(on(ready=''), going, False, 'Confirm that the provider', None),
                 *((on(vid), going, False, 'Enter a VLAN from', None) for vid in ('0', '01', '4084', '-1', '1 ', '6e2', '1\n')),
                 *((on('', key), going, False, 'The GPON password has', None) for key in ('elevenchars', 'a b', 'é', '0'*19, '0'*21)),
                 *((on('600', '', 'yes', rank), going, False, 'The priority is', None) for rank in ('8', '-1', '1\n', '11')),
                 (on(), going, True, good, 'laser-on vlan=0\n'), (on('600'), going, True, good, 'laser-on vlan=600\n'),
                 (on('600', 'abc'), going, True, good, 'laser-on vlan=600 password=61626300000000000000\n'),
                 (on('', '00FF3031323334353637'), going, True, good, 'laser-on vlan=0 password=00ff3031323334353637\n'),
                 (on('600', 'abc', 'yes', '5'), going, True, good, 'laser-on vlan=600 priority=5 password=61626300000000000000\n'),
                 (on(), state('off', -61), False, 'The driver refused the order (error 61)', 'laser-on vlan=0\n'),
                 (on(), state('off'), False, 'The laser is still off', 'laser-on vlan=0\n'),
                 (on(), state('off', -16, 0), False, 'A resource is busy (error 16)', 'laser-on vlan=0\n'),
                 (on(), state('stuck', -16), False, 'The driver refused the order (error 16)', 'laser-on vlan=0\n'),
                 (on(), state('ended', -16), False, 'The driver refused the order (error 16)', 'laser-on vlan=0\n'),
                 (on(), state('running', -16, 5), True, 'The laser is already on', 'laser-on vlan=0\n'),
                 (off, state('off'), True, 'Laser off', 'laser-off\n'),
                 (off, state('stuck', -5), False, 'The driver refused the order (error 5)', 'laser-off\n'),
                 (off, state('running', 0, 5), False, 'Stop not confirmed', 'laser-off\n'),
                 (['other', '', '', ''], going, False, 'Invalid order', None)]
        write('tmp/orders.json', json.dumps([case[:2] for case in cases]).encode())
        lines = self.run_guest('/usr/bin/ucode', '-L', '/usr/share/ucode/*.uc', '-R', '/tmp/orders.uc').decode().splitlines()
        self.assertEqual(len(lines), len(cases))
        for line, (form, _, done, text, sent) in zip(lines, cases):
            answer = json.loads(line)
            self.assertEqual((answer[0], answer[2]), (done, sent), form)
            # A sentence for the page, with its values behind it if it has any.
            words = answer[1] if isinstance(answer[1], str) else answer[1][0] % tuple(answer[1][1:])
            self.assertTrue(words.startswith(text), (form, answer[1]))

    def test_summary_without_a_program(self):
        """rpcd answers with what the page shows, and only to a session."""
        self.connected()
        now = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
        self.assertEqual((now['level'], now['headline'], [step['level'] for step in now['steps']]),
                         ('good', 'Connected to the internet', ['good']*4))
        node = GUEST/'sys/kernel/debug/uf_fiber'
        self.addCleanup(node.write_text, STATE['sys/kernel/debug/uf_fiber'])
        node.write_text('fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0 last=none\n')
        now = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
        self.assertEqual((now['level'], now['headline']), ('idle', 'Laser off'))
        for session, allowed in ((self.cookie.partition('=')[2], True), ('0'*32, False)):
            query = {'ubus_rpc_session': session, 'scope': 'ubus', 'object': 'uf-panel', 'function': 'summary'}
            answer = json.loads(self.run_guest('/bin/ubus', 'call', 'session', 'access', json.dumps(query)))
            self.assertEqual(answer['access'], allowed)

    def test_summary_covers_the_page(self):
        """The Internet page is fetched again only when the summary changes, so nothing else may change it."""
        nodes = {name: GUEST/name for name in ('sys/kernel/debug/uf_fiber', 'tmp/uf-saved')}
        for name, node in nodes.items():
            self.addCleanup(node.write_text, STATE[name])
        seen = {}
        for state in ('off', 'waiting', 'receiving', 'running', 'ended', 'stuck', 'unknown'):
            for phase in (0, 5):
                for saved in ('serial=1 mac=0 slid=1 login=1 vlan=600', 'serial=1 mac=0 slid=0 login=0 vlan=-', 'none'):
                    nodes['sys/kernel/debug/uf_fiber'].write_text(
                        f'fiber=v1 state={state} error=0 ended=0 restarts=1 releases=0 registration={phase} last=none\n')
                    nodes['tmp/uf-saved'].write_text(f'settings=v1 state=saved generation=3 {saved}\n')
                    text = self.page('/admin/network/wan')
                    live = re.search('<span id="uf-state".*?</span>', text)[0] + \
                        re.search('<section class="cbi-section" id="uf-line".*?</section>', text, re.S)[0]
                    summary = self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary')
                    self.assertEqual(seen.setdefault(summary, live), live, (state, phase, saved))
                    self.assertNotIn('laser-o', text)

    def test_faults_that_stay(self):
        """What does not end by itself has its own words. "Connecting" is only for what does."""
        self.connected()
        nodes = {name: GUEST/name for name in ('sys/kernel/debug/uf_fiber', 'tmp/uf-ipoe/state')}
        nodes['guard'] = GUEST/'sys/class/net/pon0/onu_guard'
        failed = GUEST/'tmp/uf-laser.failed'
        for name, node in nodes.items():
            self.addCleanup(node.write_text, node.read_text())
        self.addCleanup(failed.unlink, True)
        nodes['tmp/uf-ipoe/state'].unlink()
        def summary(state, phase=1, restarts=5, guard='signal', cause='', why=''):
            nodes['sys/kernel/debug/uf_fiber'].write_text(
                f'fiber=v1 state={state} error=0 ended=0 restarts={restarts} releases=0 registration={phase}{cause}\n')
            nodes['guard'].write_text(f'guard=running last={guard} phase=0 trips=4\n' if guard else '')
            failed.write_text(why)
            now = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            text = self.page('/admin/network/wan')
            self.assertIn(f'class="uf-pill {now["level"]}">{now["headline"]}<', text)
            for step in now['steps']:
                self.assertIn(html.escape(step['text'], quote=False), html.escape(html.unescape(text), quote=False))
            return now['level'], now['headline'], [step['level'] for step in now['steps']]

        blocked = 'bad', 'Blocked by the provider', ['good', 'idle', 'bad', 'idle']
        dark = 'bad', 'GPON synchronization failed', ['good', 'good', 'bad', 'idle']
        trying = 'busy', 'Connecting', ['good', 'good', 'busy', 'idle']
        self.assertEqual(summary('running', phase=7, guard='disabled'), blocked)
        self.assertIn('Transmission blocked', self.page('/admin/network/wan'))
        self.assertIn('class="uf-pill bad">Blocked by the provider<', self.page('/admin/network/gpon'))
        for state in 'waiting', 'receiving':
            self.assertEqual(summary(state), dark, state)
            # The driver's own word counts more than its record of the guard.
            self.assertEqual(summary(state, guard='', cause=' last=signal'), dark)
            self.assertEqual(summary(state, cause=' last=burst'), trying)
            self.assertEqual(summary(state, restarts=1), trying)
            self.assertEqual(summary(state, guard='burst'), trying)
            self.assertEqual(summary(state, guard=''), trying)
        # The record stays after the line is back.
        self.assertEqual(summary('running', phase=3), trying)

        # At power-on there was no order yet.
        off = 'idle', 'Laser off', ['good', 'idle', 'idle', 'idle']
        why = 'The driver did not take the saved serial number or MAC. The laser is still off.\n'
        self.assertEqual(summary('off', phase=0), off)
        self.assertEqual(summary('off', phase=0, why=why), ('bad', 'The laser did not start', ['good', 'bad', 'idle', 'idle']))
        self.assertIn(why.strip(), self.page('/admin/network/wan'))

        nodes['tmp/uf-ipoe/state'].write_text('ipoe=v1 generation=2 vid=600 index=9 mode=watch phase=auth\n')
        self.assertEqual(summary('running', phase=5), ('bad', 'Username or password refused', ['good', 'good', 'good', 'bad']))
        nodes['tmp/uf-ipoe/state'].write_text(STATE['tmp/uf-ipoe/state'])
        self.assertEqual(summary('running', phase=5), ('good', 'Connected to the internet', ['good']*4))

    def test_vlans_of_the_provider(self):
        """Without a service, the page says which VLANs the provider configured. The driver's file can be missing."""
        files = {name: GUEST/name for name in (*STATE, 'sys/class/net/pon0/onu_binding')}
        for node in files.values():
            self.addCleanup(node.write_text, node.read_text())
        offers, history, clock = GUEST/'sys/class/net/pon0/onu_offers', GUEST/'tmp/uf-events', GUEST/'proc/uptime'
        self.addCleanup(offers.unlink, True)
        self.addCleanup(shutil.rmtree, history, True)
        shutil.rmtree(history, True)
        files['sys/class/net/pon0/onu_binding'].write_text('binding=unavailable\n')
        files['tmp/uf-ipoe/state'].write_text('ipoe=pending request=600\n')
        saved = files['tmp/uf-saved'].read_text()
        def internet(vlans=None, vid='600', count=0, phase=5, connections=5):
            files['tmp/uf-saved'].write_text(saved.replace('vlan=600', 'vlan='+vid))
            offers.unlink(True)
            if vlans:
                offers.write_text(f'offers=v1 connections={connections} open={count} vlans={vlans} lost=-\n')
            files['sys/kernel/debug/uf_fiber'].write_text(
                f'fiber=v1 state=running error=0 ended=0 restarts=1 releases=0 registration={phase}\n')
            now = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            text = now['steps'][3]['text']
            self.assertIn(text, html.unescape(self.page('/admin/network/wan')))
            return now['level'], text
        waiting = 'busy', 'Waiting for the first GPON authorization. Connection stopped.'
        told = 'bad', 'The provider does not offer VLAN 600. It uses VLAN 110, 120.'
        write('proc/uptime', '100.00 100.00\n')
        self.assertEqual(internet(), waiting)
        self.assertEqual(internet('110,120'), told)
        self.assertEqual(internet('110', 'untagged', connections=1), waiting)
        self.assertEqual(internet('110', 'untagged'), ('bad', 'The provider lists VLAN 110 and several GEM ports. '
                         'Check the internet service with the provider.'))
        self.assertEqual(internet('110,120,4084,4094'), told)
        self.assertEqual(internet('4083,4084'), ('bad', 'The provider does not offer VLAN 600. It uses VLAN 4083.'))
        for invalid in ('0', '110,110', '110,100', '4095', '110,'):
            self.assertEqual(internet(invalid), waiting)
        self.assertEqual(internet('110,120', 'untagged'), ('bad', 'The provider uses VLAN 110, 120. Save the internet VLAN.'))
        self.assertEqual(internet(','.join(map(str, range(101, 116))))[1],
                         'The provider does not offer VLAN 600. It uses VLAN ' + ', '.join(map(str, range(101, 113))) + ' and 3 more.')
        for quiet in (dict(vlans='-'), dict(vlans='110,600'), dict(vlans='110', count=1), dict(vlans='<b>'), dict(vlans='110', phase=4)):
            self.assertEqual(internet(**quiet), waiting, quiet)
        # A provider still sends its settings right after the registration.
        history.mkdir(exist_ok=True)
        (history/'new').write_text('\n95.00 line up .')
        self.assertEqual(internet('110,120'), waiting)
        clock.write_text('106.00 106.00\n')
        self.assertEqual(internet('110,120'), told)

    def test_session_that_ended_during_a_form(self):
        """Signing in again leads to the page of the form, not to its address, which takes no reading."""
        cookie, type(self).cookie = self.cookie, ''
        self.addCleanup(setattr, type(self), 'cookie', cookie)
        for path in ('network/wan', 'system/admin'):
            body = self.page(f'/admin/{path}/apply', {'token': 'x', 'action': 'password'})
            self.assertIn('Status: 403', body)
            action = re.search(r'<form method="post" class="cbi-map" id="uf-login" action="([^"]*)">', body)
            self.assertEqual(action and action[1], '/cgi-bin/luci/admin/'+path)
            self.assertIn('<button form="uf-login" type="submit"', body)
            self.assertIn('<form method="post" class="cbi-map" id="uf-login">', self.page('/admin/'+path))
        for path, parent in (('status/connection/diagnostics', 'status/connection'), ('status/guide', 'status')):
            self.assertIn(f'id="uf-login" action="/cgi-bin/luci/admin/{parent}">', self.page('/admin/'+path, {'token': 'x'}))
        self.assertIn('id="uf-login">', self.page('/admin/network/diagnostics'))
        reply = self.page('/admin/system/admin', {'luci_username': 'admin', 'luci_password': 'lab-only'})
        self.assertRegex(reply, 'Status: 302')
        self.assertRegex(reply, r'(?i)Location: \S*/admin/system/admin\s')

    def test_devices(self):
        flash, page = self.store(), '/admin/network/devices'
        first = self.page(page)
        self.assertEqual(self.rows(first), [
            ['tv New TV', '192.168.58.20', '02:00:00:00:00:0a', 'Cable · Online now'],
            ['<b>x New', '192.168.58.101', '02:00:00:00:00:0b', 'Wi-Fi · Online now'],
            ['No name New', '192.168.58.102', '02:00:00:00:00:0c', 'Not seen since power-on']])
        self.assertNotIn('<b>x', first)
        form = self.post(page, action='edit', mac='02000000000a')[2]
        self.assertIn('<h3 class="ic i-devices">tv</h3>', form)
        self.assertNotIn('value="forget"', form)
        device = dict(action='device', mac='02000000000a')
        self.assertEqual(self.post(page, **device, name=' TV <b>"ç ', address='192.168.58.30')[:2],
                         (True, 'Device saved. It gets the new address when it connects again.'))
        self.assertEqual((flash/'devices').read_text(), '02000000000a:30:'+'TV <b>"ç'.encode().hex()+':0:')
        self.assertEqual((GUEST/'tmp/uf-router/hosts').read_text(), '02:00:00:00:00:0a,192.168.58.30\n')
        shown = self.page(page)
        self.assertEqual(self.rows(shown)[0][:2], ['TV <b>"ç TV', '192.168.58.20, then 192.168.58.30'])
        self.assertNotIn('TV <b>', shown)
        form = self.post(page, action='edit', mac='02000000000a')[2]
        self.assertEqual(html.unescape(re.search('name="name" [^>]* value="([^"]*)"', form)[1]), 'TV <b>"ç')
        other = dict(action='device', mac='02-00-00-00-00-0B', name='')
        for address, reason in {'192.168.58.30': 'Another device', '30': 'Another device', '192.168.58.1': 'Use an address',
                                '192.168.58.255': 'Use an address', '192.168.1.9': 'Use an address', '031': 'Use an address',
                                '40,1': 'Use an address'}.items():
            done, answer, body = self.post(page, **other, address=address)
            self.assertFalse(done, address)
            self.assertIn(reason, answer)
            self.assertIn(f'name="address" maxlength="14" autocomplete="off" inputmode="decimal" placeholder="Automatic" value="{address}"', body)
        for name in ('x'*81, 'a\tb'):
            self.assertFalse(self.post(page, **{**other, 'name': name}, address='')[0])
        for mac in ('', '01:00:00:00:00:0b', '00:00:00:00:00:00', '0200000000', '02:00:00:00:00:0b,x', '02000000000b\n'*2):
            done, answer, _ = self.post(page, action='device', mac=mac, name='x', address='')
            self.assertEqual((done, answer[:17]), (False, 'Use a MAC address'), mac)
        self.assertTrue(self.post(page, **other, address='31')[0])
        # A device that gets nothing takes no place, and sixteen fit.
        self.assertTrue(self.post(page, action='device', mac='020000000100', name='', address='')[0])
        self.assertEqual((flash/'devices').read_text().count(','), 1)
        with (flash/'devices').open('a') as out:
            out.write(''.join(f',0200000001{i:02x}:{200+i}:{"c3a7"*20}:0:' for i in range(13)))
        self.assertTrue(self.post(page, action='device', mac='020000000200', name='ç'*20, address='254')[0])
        self.assertEqual(self.post(page, action='device', mac='0200000002ff', name='x', address='')[1],
                         'The list is full. It takes 16 devices.')
        self.assertTrue(self.post(page, action='forget', mac='02000000000a')[0])
        self.assertNotIn('02000000000a', (flash/'devices').read_text())
        # Without the flash nothing may be written over what is there.
        (flash/'silent').touch()
        before = (flash/'devices').read_text()
        self.assertEqual(self.post(page, **other, address='')[1], 'Router memory not responding. Nothing was changed.')
        self.assertIn('Router memory not responding', self.page(page))
        self.assertEqual((flash/'devices').read_text(), before)
        (flash/'silent').unlink()
        # A separate status call would succeed despite the lost list.
        for fault in ('read-error', 'short-read'):
            (flash/fault).touch()
            self.assertEqual(self.post(page, **other, address='')[1], 'Router memory not responding. Nothing was changed.')
            self.assertEqual((flash/'devices').read_text(), before)
            (flash/fault).unlink()
        (flash/'refuse').touch()
        self.assertEqual(self.post(page, **other, address='')[1], 'Could not save. The previous settings were kept.')

    def test_guests_in_the_list(self):
        """A guest can be paused too. The address says which network it is on."""
        flash, page = self.store(), '/admin/network/devices'
        lease = '1 02:00:00:00:00:1a 192.168.59.101 phone *\n1 02:00:00:00:00:0a 192.168.59.102 tv *\n'
        write('tmp/dhcp.guests', lease)
        self.addCleanup((GUEST/'tmp/dhcp.guests').unlink)
        self.assertNotIn('192.168.59.', self.page(page))
        folder = GUEST/'sys/class/net/br-guest'
        self.addCleanup(shutil.rmtree, folder)
        entry = lambda mac, ago: bytes.fromhex(mac) + bytes([1, 0]) + (ago*100).to_bytes(4, 'big') + bytes(4)
        write('sys/class/net/br-guest/brif/phy0-ap1/port_no', '0x1\n')
        write('sys/class/net/br-guest/brforward', entry('02000000001a', 0) + entry('02000000000a', 50))
        body = self.page(page)
        # The television is at home now, whatever it was before.
        self.assertEqual([row[:4] for row in self.rows(body)][:3], [
            ['tv New TV', '192.168.58.20', '02:00:00:00:00:0a', 'Cable · Online now'],
            ['<b>x New', '192.168.58.101', '02:00:00:00:00:0b', 'Wi-Fi · Online now'],
            ['phone New Phone or tablet', '192.168.59.101', '02:00:00:00:00:1a', 'Guest Wi-Fi · Online now']])
        self.assertTrue(self.post(page, action='pause', mac='02000000001a')[0])
        self.assertIn('quiet 02:00:00:00:00:1a\n', (GUEST/'tmp/uf-router/lan').read_text())
        self.assertEqual(self.rows(self.page(page))[2][3], 'Guest Wi-Fi · Online now · Internet paused')
        # It moves to the guest network, and later both are gone.
        home = GUEST/'sys/class/net/br-lan/brforward'
        home.write_bytes(entry('02000000000a', 90))
        self.assertIn(['tv New TV', '192.168.59.102', '02:00:00:00:00:0a', 'Guest Wi-Fi · Online now'], [row[:4] for row in self.rows(self.page(page))])
        (folder/'brforward').write_bytes(b'')
        home.write_bytes(b'')
        write('tmp/dhcp.guests', '')
        write('proc/uptime', '3700.00 100.00\n')
        rows = {row[2][-2:]: (row[0], row[1], row[3]) for row in self.rows(self.page(page))}
        self.assertEqual(rows['1a'], ('phone Phone or tablet', 'None now', 'Last seen 1 h 0 min ago · Internet paused'))

    def test_signal_in_words(self):
        page = '/admin/network/devices'
        self.addCleanup(shutil.rmtree, GUEST/'tmp/radio')
        (GUEST/'sys/class/net/phy0-ap0').mkdir()
        self.addCleanup((GUEST/'sys/class/net/phy0-ap0').rmdir)
        for signal, words in ((-40, 'Excellent signal (-40 dBm)'), (-55, 'Excellent signal (-55 dBm)'), (-56, 'Good signal (-56 dBm)'),
                              (-67, 'Good signal (-67 dBm)'), (-68, 'Weak signal (-68 dBm)'), (-75, 'Weak signal (-75 dBm)'),
                              (-76, 'Very weak signal (-76 dBm)'), (0, ''), ('<b>', ''), (None, '')):
            # The radio may write a MAC address in capitals. The television is on a cable.
            heard = {'results': [{'mac': '02:00:00:00:00:0B', 'signal': signal}, {'mac': '02:00:00:00:00:99', 'signal': -50}]}
            write('tmp/radio/assoclist.phy0-ap0', json.dumps(heard))
            rows = self.rows(self.page(page))
            self.assertEqual([row[3] for row in rows][:2], ['Cable · Online now', 'Wi-Fi · Online now' + (words and ' ' + words)])
        write('tmp/radio/assoclist.phy0-ap0', '{}')
        self.assertEqual([row[3] for row in self.rows(self.page(page))][:2], ['Cable · Online now', 'Wi-Fi · Online now'])

    def test_new_and_known_devices(self):
        """A device is new until its owner opens or names it, and the router remembers when it was here."""
        flash, page = self.store(), '/admin/network/devices'
        folder, entry = GUEST/'tmp/uf-devices', lambda mac, ago: bytes.fromhex(mac) + bytes([1, 0]) + (ago*100).to_bytes(4, 'big') + bytes(4)
        new = lambda: re.findall(r'>([^<]*)</strong> <b class="uf-new">', self.page(page))
        look = lambda: self.run_guest('/usr/bin/ucode', '-L', '/usr/share/ucode/*.uc', '-e', "require('luci.ufseen').look();")
        write('proc/net/arp', '')
        write('tmp/dhcp.leases', ''.join(f'1 02:00:00:00:00:{i:02x} 192.168.58.{i} {name} *\n' for i, name in
                                         ((10, 'Lab-iPhone'), (11, 'DESKTOP-LAB'), (12, 'EPSON0A0B0C'), (13, '*'))))
        self.assertEqual(new(), ['Lab-iPhone', 'DESKTOP-LAB', 'EPSON0A0B0C', 'No name'])
        self.assertIn('without power', self.page(page))
        # Opening, naming or pausing one is enough, and a refused address does not count.
        self.assertIn('ago, last seen just now', self.post(page, action='edit', mac='02000000000a')[2])
        self.assertFalse(self.post(page, action='edit', mac='01000000000b')[0])
        self.assertEqual(new(), ['DESKTOP-LAB', 'EPSON0A0B0C', 'No name'])
        self.assertTrue(self.post(page, action='device', mac='02000000000b', name='Desk', address='')[0])
        self.assertEqual(new(), ['EPSON0A0B0C', 'No name'])
        # Without power the RAM is empty, and only the name in flash remains.
        shutil.rmtree(folder)
        self.assertEqual(new(), ['Lab-iPhone', 'EPSON0A0B0C', 'No name'])
        self.assertTrue(self.post(page, action='known')[0])
        self.assertEqual((new(), 'value="known"' in self.page(page)), ([], False))
        # Damaged files count as empty, and a link under the name is not followed.
        (folder/'known').write_text('[')
        (folder/'seen').write_text('{"x":')
        self.assertEqual(len(new()), 3)
        shutil.rmtree(folder)
        folder.symlink_to('/tmp/flash')
        self.assertFalse(self.post(page, action='known')[0])
        self.assertEqual(len(new()), 3)
        self.assertFalse((flash/'known').exists() or (flash/'seen').exists())
        folder.unlink()

        # Without a page open, rpcd keeps the time and the name of who was here.
        table = GUEST/'sys/class/net/br-lan/brforward'
        table.write_bytes(entry('02000000000a', 40) + entry('02000000000c', 0) + entry('0200000000ee', 0))
        look()
        seen = json.loads((folder/'seen').read_text())
        self.assertEqual({mac: (when['first'], when['last'], when['says']) for mac, when in seen.items()},
                         {'02000000000a': (60, 60, 'Lab-iPhone'), '02000000000c': (100, 100, 'EPSON0A0B0C')})
        table.write_bytes(b'')
        write('tmp/dhcp.leases', '')
        write('proc/uptime', '7360.00 100.00\n')
        look()
        rows = {row[2][-2:]: (row[0], row[1], row[3]) for row in self.rows(self.page(page))}
        self.assertEqual(rows['0a'], ('Lab-iPhone New Phone or tablet', 'None now', 'Last seen 2 h 1 min ago'))
        self.assertEqual(rows['0c'][2], 'Last seen 2 h 1 min ago')
        self.assertEqual(rows['0b'], ('Desk', 'None now', 'Not seen since power-on'))
        # The list has an end, and the oldest leave first.
        write('proc/uptime', '9000.00 100.00\n')
        write('tmp/dhcp.leases', ''.join(f'1 02:00:00:00:01:{i:02x} 192.168.58.{i+2} * *\n' for i in range(70)))
        table.write_bytes(b''.join(entry(f'0200000001{i:02x}', i) for i in range(70)))
        look()
        seen = json.loads((folder/'seen').read_text())
        self.assertEqual((len(seen), min(when['last'] for when in seen.values())), (64, 9000-63))

    def test_permission_for_new_devices(self):
        """Who asks to be asked keeps everyone who is here, and lets the next ones in one by one."""
        flash, page = self.store(devices='02000000000d::4f6c64:0:'), '/admin/network/devices'
        guard = '/admin/network/security'
        kept = lambda name: (flash/name).read_text() if (flash/name).exists() else ''
        waiting = lambda: re.findall(r'>([^<]*)</strong> <b class="uf-new">Waits', self.page(page))
        self.assertNotIn('value="allow"', self.page(page))
        done, text, body = self.post(guard, action='guard', **{f'guard-{key}': '1' for key in 'aflp'})
        self.assertEqual((done, text), (True, 'Protections saved. Your devices stay allowed. The next new one has to wait for you.'))
        self.assertEqual(kept('guard'), 'aflp')
        self.assertEqual(sorted(kept('known').split(',')), ['02000000000a', '02000000000b', '02000000000c', '02000000000d'])
        self.assertIn('add rule ip uf_guard leaving iifname br-lan ether saddr != @known counter name strangers drop\n', kept('rules'))
        self.assertIn('add element ip uf_guard known { 02:00:00:00:00:0a', kept('rules'))
        self.assertEqual(waiting(), [])

        write('tmp/dhcp.leases', ''.join(f'1 02:00:00:00:00:{i:02x} 192.168.58.{i} {name} *\n' for i, name in ((10, 'tv'), (32, 'visitor'), (33, 'camera'), (34, 'plug'))))
        self.assertEqual(waiting(), ['visitor', 'camera', 'plug'])
        self.assertIn('Waiting for your permission: 3', self.page(guard))
        # To look at one does not let it in. To name it does, and it stays in without the name.
        self.post(page, action='edit', mac='020000000020')
        self.assertEqual(len(waiting()), 3)
        self.assertEqual(self.post(page, action='allow', mac='020000000020')[1], 'Allowed. The internet works there within a few seconds.')
        self.assertIn('02:00:00:00:00:20', kept('rules'))
        self.assertTrue(self.post(page, action='device', mac='020000000021', name='Door', address='')[0])
        self.assertTrue(self.post(page, action='device', mac='020000000021', name='', address='')[0])
        self.assertEqual(waiting(), ['plug'])
        self.assertTrue(self.post(page, action='allow-all')[0])
        self.assertEqual((waiting(), kept('known').count(',')), ([], 6))
        # Someone who is away can lose the permission too.
        self.assertIn('02:00:00:00:00:0C', self.page(page).upper())
        self.assertIn('until you allow it again', self.post(page, action='forget', mac='02000000000c')[1])
        self.assertNotIn('02000000000c', kept('known'))
        # Another choice does not take everyone in again, and without the question nothing is kept.
        write('tmp/dhcp.leases', '1 02:00:00:00:00:30 192.168.58.30 late *\n')
        self.assertTrue(self.post(guard, action='guard', **{'guard-a': '1'})[0])
        self.assertEqual((kept('guard'), waiting()), ('a', ['late']))
        (flash/'known').write_text(','.join(f'0200000001{i:02x}' for i in range(64)))
        self.assertIn('It takes 64 devices.', self.post(page, action='allow', mac='020000000030')[1])
        self.assertTrue(self.post(guard, action='guard')[0])
        self.assertEqual((kept('guard'), kept('known'), waiting()), ('none', '', []))

    def test_security(self):
        """What the page says about the network, and the choices that it keeps."""
        flash, page = self.store(), '/admin/network/security'
        (GUEST/'tmp/uf-luci/gate').unlink(missing_ok=True)	# Other tests also guess
        state = lambda: {title: (level, html.unescape(text)) for level, title, text in
                         re.findall(r'<li class="([a-z]*)">.*?<strong>(?:<a [^>]*>)?([^<]*)(?:</a>)?</strong><span>([^<]*)</span>', self.page(page))}
        ticked = lambda body: ''.join(re.findall('name="guard-([a-z])" value="1" checked', body))
        self.assertIn('are not working now', self.page(page))
        tables = lambda *names: ''.join(f'table {name} uf_guard {{\n\tcounter ports {{\n\t\tpackets 4 bytes 9\n\t}}\n\tcounter refused {{\n\t\tpackets 7 bytes 9\n\t}}\n}}\n' for name in names)
        (flash/'counters').write_text('table ip other {\n\tcounter ports {\n\t\tpackets 99 bytes 9\n\t}\n}\n' + tables('ip'))
        self.assertIn('are not working now', self.page(page))
        (flash/'counters').write_text(tables('ip', 'ip6', 'bridge'))
        body = self.page(page)
        self.assertNotIn('are not working now', body)
        self.assertEqual((ticked(body), re.findall('Stopped so far: ([0-9]+)', body)), ('fsilpg', ['12']))
        now = state()
        self.assertEqual(now['Panel password'], ('busy', 'Still the first one. Choose your own'))
        self.assertEqual(now['Open ports'], ('good', 'None'))
        self.assertEqual(now['From the internet'], ('good', 'Uninvited connections refused since the router started: 21'))
        (flash/'panel').write_text('$6$x')
        (flash/'forwards').write_text('t:8080:8080:20:80:')
        self.assertEqual((state()['Panel password'], state()['Open ports'][0]), (('good', 'Your own'), 'busy'))

        # Only fixed name servers can be the only ones.
        done, text, body = self.post(page, action='guard', **{'guard-d': '1', 'guard-p': '1'})
        self.assertEqual((done, ticked(body)), (False, 'dp'))
        self.assertFalse((flash/'guard').exists())
        self.assertTrue(self.post('/admin/network/devices', action='dns', servers='safe')[0])
        self.assertEqual((flash/'dns').read_text(), '1.1.1.2,1.0.0.2')
        self.assertEqual(self.post(page, action='guard', **{'guard-d': '1', 'guard-p': '1'})[:2], (True, 'Protections saved.'))
        self.assertEqual((flash/'guard').read_text(), 'dp')
        self.assertIn('udp dport 53 counter name names dnat to 1.1.1.2\n', (flash/'rules').read_text())
        self.assertIn('delete table bridge uf_guard\n', (flash/'rules').read_text())
        self.assertTrue(self.post('/admin/network/devices', action='dns', servers='provider')[0])
        self.assertIn('Not in use, because', self.page(page))
        self.assertNotIn('dnat to', (flash/'rules').read_text())
        # The usual choices need no place in flash.
        self.assertTrue(self.post(page, action='guard', **{f'guard-{key}': '1' for key in 'fgilps'})[0])
        self.assertEqual((flash/'guard').read_text(), '')
        self.assertFalse(self.post(page, action='nonsense')[0])
        # Rules that the kernel does not take are no protection, and the page says so.
        waiting = GUEST/'tmp/uf-restart.needed'
        self.addCleanup(waiting.unlink, True)
        (flash/'no-rules').touch()
        self.assertIn('It applies after a restart.', self.post(page, action='guard')[1])
        (flash/'silent').touch()
        self.assertIn('Router memory not responding.', self.page(page))
        self.assertFalse(self.post(page, action='guard')[0])

    def test_caught(self):
        """Who is shut out at this moment, by name, and the button that lets one go."""
        flash, page = self.store(), '/admin/network/security'
        self.assertNotIn('Caught now', self.page(page))
        entry = lambda value, left: {'elem': {'val': value, 'timeout': 600, 'expires': left}}
        for name, elements in (('ip.shut', [entry({'concat': ['02:00:00:00:00:0a', 22]}, 119)]), ('ip6.shut', []),
                               ('bridge.snoops', [entry('02:00:00:00:00:0b', 3599)]), ('ip.scanners', [entry('203.0.113.9', 5)])):
            (flash/f'set.{name}').write_text(json.dumps({'nftables': [{'metainfo': {}}, {'set': {'name': 'x', **({'elem': elements} if elements else {})}}]}))
        (flash/'devices').write_text('02000000000a::54563c623e:0:')
        body = self.page(page)
        rows = re.findall(r'name="who" value="([^"]*)">\s*<div><strong>([^<]*)</strong> <small>([^<]*)</small>', body)
        self.assertEqual([row[:2] for row in rows], [('shut/02:00:00:00:00:0a/22', 'TV&#60;b&#62;'), ('snoops/02:00:00:00:00:0b/', '&#60;b&#62;x'),
                                                    ('scanners/203.0.113.9/', '203.0.113.9')])
        self.assertIn('at port 22. It may have a virus. Leaves the list in 2 min.', rows[0][2])
        self.assertIn('2. See the list below', body)
        for who, _, _ in rows:
            self.assertTrue(self.post(page, action='release', who=who)[0])
        self.assertEqual((flash/'deleted').read_text().splitlines(), [f'delete element {what} }}' for what in (
            'ip uf_guard shut { 02:00:00:00:00:0a . 22', 'ip uf_guard pace { 02:00:00:00:00:0a . 22', 'ip6 uf_guard shut { 02:00:00:00:00:0a . 22',
            'ip6 uf_guard pace { 02:00:00:00:00:0a . 22', 'bridge uf_guard snoops { 02:00:00:00:00:0b', 'bridge uf_guard looks { 02:00:00:00:00:0b',
            'ip uf_guard scanners { 203.0.113.9', 'ip uf_guard tries { 203.0.113.9')])
        (flash/'deleted').unlink()
        for who in ('', 'shut/02:00:00:00:00:0a/', "shut/02:00:00:00:00:0a/22 }'; reboot; '", 'shut/203.0.113.9/22', "scanners/1.1.1.1'$(id)/", 'scanners/02:00:00:00:00:0b/',
                    'known/02:00:00:00:00:0b/', 'snoops/02:00:00:00:00:0b }/'):
            self.assertEqual(self.post(page, action='release', who=who)[:2], (False, 'Invalid option.'), who)
        self.assertFalse((flash/'deleted').exists())
        # The list of dangerous networks says how old it is.
        self.assertTrue(self.post(page, action='guard', **{'guard-b': '1'})[0])
        self.assertIn('No list yet.', self.page(page))
        state = GUEST/'tmp/uf-router/drop'
        state.parent.mkdir(exist_ok=True)
        self.addCleanup(state.unlink, True)
        state.write_text('1769 80 1797953204\n')
        self.assertIn('1849 networks, list of 2026-12-22.', self.page(page))

    def test_what_gets_through(self):
        """UPnP and the helpers are the owner's wish, and the ports that devices opened are in view."""
        flash, page, ports = self.store(), '/admin/network/security', '/admin/network/forwards'
        wish = GUEST/'tmp/uf-router/upnp'
        wish.parent.mkdir(exist_ok=True)
        self.addCleanup(wish.unlink, True)
        wish.write_text('7\ntcp 4000 50 4100\nudp 4000 51 4000\nend 7\n')
        # Without the choice nothing is open, whatever an old file says.
        self.assertNotIn('Opened by devices', self.page(page) + self.page(ports))
        self.assertTrue(self.post(page, action='guard', **{f'guard-{key}': '1' for key in 'fgilpstux'})[0])
        self.assertEqual((flash/'guard').read_text(), 'fgilpstux')
        rules = (flash/'rules').read_text()
        for name, port in (('pptp', 'tcp dport 1723'), ('tftp', 'udp dport 69'), ('ftp', 'tcp dport 21')):
            self.assertIn(f'add rule ip uf_guard aid iifname br-lan ct state new {port} ct helper set "{name}"\n', rules)
        self.assertIn('Opened by devices: 2', self.page(page))
        listed = lambda: re.findall(r'data-title="Outside port">([0-9]+) · ([A-Z]+)</td>\s*<td class="td" data-title="Goes to">([0-9.]+), port ([0-9]+)', self.page(ports))
        self.assertEqual(listed(), [('4000', 'TCP', '192.168.58.50', '4100'), ('4000', 'UDP', '192.168.58.51', '4000')])
        (flash/'forwards').write_text('t:3999:4001:20:3999:')
        self.assertEqual(listed(), [('4000', 'UDP', '192.168.58.51', '4000')])
        self.assertIn('1. Remove the ones that you do not use · Opened by devices: 1', self.page(page))
        for broken in ('', '7\n', '7\ntcp 4000 50 4100\n', '7\ntcp 4000 50 4100\nend 8\n', '7\nudp 4000 50 <b>\nend 7\n'):
            wish.write_text(broken)
            self.assertNotIn('Opened by devices', self.page(page) + self.page(ports))
        self.assertTrue(self.post(page, action='guard')[0])
        self.assertNotIn('ct helper', (flash/'rules').read_text())

    def test_type_of_a_device(self):
        flash, page = self.store(), '/admin/network/devices'
        names = {'Lab-iPhone': 'phone', 'Galaxy-S24': 'phone', 'android-0a1b': 'phone', 'moto-g': 'phone', 'iPad': 'phone',
                 'DESKTOP-0A1B2C': 'computer', 'Labs-MacBook-Air': 'computer', 'lab-pc': 'computer', 'LAPTOP-1': 'computer',
                 'LG-webOS-TV': 'tv', 'Chromecast': 'tv', 'AndroidTV': 'tv', 'tv': 'tv', 'Samsung-TV': 'tv', 'Roku-1': 'tv',
                 'EPSON0A0B0C': 'printer', 'NPI0A1B2C': 'printer', 'HP0A1B2C': 'printer', 'BRW001122334455': 'printer',
                 'ipcam': 'camera', 'front-camera': 'camera', 'lab-dvr': 'camera', 'PS5-0A1': 'console', 'XBOX': 'console',
                 'octvo': '', 'camila': '', 'hpx': '', 'upcoming': '', '': ''}
        script = f"let s = require('luci.ufseen'); printf('%J', map(json('{json.dumps(list(names))}'), v => s.types[s.guess(v)]?.[1] ?? ''));"
        self.assertEqual(json.loads(self.run_guest('/usr/bin/ucode', '-L', '/usr/share/ucode/*.uc', '-e', script)), list(names.values()))
        self.assertIn('<strong class="ic i-tv">tv</strong>', self.page(page))
        self.assertIn('<strong class="ic i-unknown">No name</strong>', self.page(page))
        form = self.post(page, action='edit', mac='02000000000a')[2]
        self.assertIn('<option value="">Automatic (tv)</option>', form)
        # The owner's word counts more, and alone it is worth a place in flash.
        device = dict(action='device', mac='02000000000a', name='', address='')
        self.assertTrue(self.post(page, **device, type='g')[0])
        self.assertEqual((flash/'devices').read_text(), '02000000000a:::0::g')
        self.assertIn('<strong class="ic i-console">tv</strong>', self.page(page))
        self.assertIn('<option value="g" selected>', self.post(page, action='edit', mac='02000000000a')[2])
        self.assertTrue(self.post(page, action='pause', mac='02000000000a')[0])
        self.assertEqual((flash/'devices').read_text(), '02000000000a:::1::g')
        self.assertTrue(self.post(page, action='resume', mac='02000000000a')[0])
        for wrong in ('x', 'pp', 'g:', 'keys'):
            self.assertEqual(self.post(page, **device, type=wrong)[1], 'Choose the type of the device.')
        self.assertTrue(self.post(page, **device, type='')[0])
        self.assertEqual((flash/'devices').read_text(), '')

    def test_paused_devices(self):
        flash, page = self.store(devices='02000000000a:20:5456:0:'), '/admin/network/devices'
        lan = GUEST/'tmp/uf-router/lan'
        self.assertIn('private', self.page(page))
        self.assertTrue(self.post(page, action='pause', mac='02000000000a')[0])
        self.assertTrue(self.post(page, action='pause', mac='02000000000b')[0])
        self.assertEqual((flash/'devices').read_text(), '02000000000a:20:5456:1:,02000000000b:::1:')
        self.assertIn('quiet 02:00:00:00:00:0a\nquiet 02:00:00:00:00:0b\n', lan.read_text())
        body = self.page(page)
        self.assertEqual([row[3] for row in self.rows(body)], ['Cable · Online now · Internet paused', 'Wi-Fi · Online now · Internet paused', 'Not seen since power-on'])
        self.assertEqual((body.count('value="resume"'), body.count('value="pause"')), (2, 1))
        # A new name does not end the pause.
        device = dict(action='device', mac='02000000000a', name='TV 2', address='20')
        self.assertTrue(self.post(page, **device)[0])
        self.assertTrue(self.post(page, action='resume', mac='02000000000b')[0])
        self.assertEqual((flash/'devices').read_text(), '02000000000a:20:54562032:1:')
        self.assertTrue(self.post(page, action='resume', mac='02000000000a')[0])
        self.assertNotIn('quiet', lan.read_text())

        hours = {'from': '21:00', 'to': '07:30', 'day0': '1', 'day6': '1'}
        self.assertTrue(self.post(page, **device, **hours)[0])
        self.assertEqual((flash/'devices').read_text(), '02000000000a:20:54562032:0:4121000730')
        self.assertIn('times 02:00:00:00:00:0a 65 12100 10730\n', lan.read_text())
        body = self.page(page)
        self.assertEqual(self.rows(body)[0][3], 'Cable · Online now No internet from 21:00 to 07:30, Mon Sun')
        self.assertIn('do not count for now', body)
        write('tmp/uf-clock', '')
        self.addCleanup((GUEST/'tmp/uf-clock').unlink)
        self.assertNotIn('do not count for now', self.page(page))
        form = self.post(page, action='edit', mac='02000000000a')[2]
        self.assertEqual(re.findall(r'type="time" value="([^"]*)"', form), ['21:00', '07:30'])
        self.assertEqual(re.findall(r'name="(day\d)" value="1" checked', form), ['day0', 'day6'])
        for change in ({'from': ''}, {'to': ''}, {'to': '21:00'}, {'from': '24:00'}, {'to': '7:30'}, {'to': '07:60'},
                       {'day0': '', 'day6': ''}, {'from': '21:00\n1'}):
            self.assertFalse(self.post(page, **device, **{**hours, **change})[0], change)
        (flash/'devices').write_text(','.join(f'0200000001{i:02x}:::0:7f21000700' for i in range(8)))
        self.assertEqual(self.post(page, **device, **hours)[1], 'Up to 8 devices can have daily hours.')
        (flash/'devices').write_text(','.join(f'0200000001{i:02x}:{20+i}::0:' for i in range(16)))
        self.assertEqual(self.post(page, action='pause', mac='02000000000b')[1], 'The list is full. It takes 16 devices.')
        self.assertTrue(self.post(page, action='pause', mac='020000000100')[0])

    def test_name_servers(self):
        flash, page = self.store(), '/admin/network/devices'
        for choice, text in {'cloudflare': '1.1.1.1,1.0.0.1', 'google': '8.8.8.8,8.8.4.4', 'quad9': '9.9.9.9,149.112.112.112',
                             'provider': ''}.items():
            self.assertTrue(self.post(page, action='dns', servers=choice, dns1='', dns2='')[0])
            self.assertEqual((flash/'dns').read_text(), text)
            if text:
                self.assertIn(f'<option value="{choice}" selected>', self.page(page))
                self.assertIn('dns '+text.replace(',', ' ')+'\n', (GUEST/'tmp/uf-router/lan').read_text())
        self.assertTrue(self.post(page, action='dns', servers='own', dns1='', dns2='198.51.100.7')[0])
        self.assertEqual((flash/'dns').read_text(), '198.51.100.7')
        self.assertIn('value="198.51.100.7"', self.page(page))
        for first, second in (('', ''), ('192.168.58.1', ''), ('127.0.0.1', ''), ('0.1.1.1', ''), ('224.0.0.1', ''), ('169.254.1.1', ''),
                              ('255.255.255.255', ''), ('1.1.1.1', '1.1.1.1'), ('1.1.1', ''), ('1.1.1.256', ''), ('01.1.1.1', ''),
                              ('1.1.1.1,2.2.2.2', ''), ('1.1.1.1', 'x')):
            self.assertFalse(self.post(page, action='dns', servers='own', dns1=first, dns2=second)[0], (first, second))
        self.assertFalse(self.post(page, action='dns', servers='x')[0])
        self.assertEqual((flash/'dns').read_text(), '198.51.100.7')

    def test_forwarded_ports(self):
        flash = self.store(devices='02000000000a:20:5456:0:')
        page = '/admin/network/forwards'
        rule = dict(action='forward', old='', name='Web "1"', protocol='t', outside='8080', address='192.168.58.20', inside='80')
        self.assertTrue(self.post(page, **rule)[0])
        self.assertEqual((flash/'forwards').read_text(), 't:8080:8080:20:80:'+b'Web "1"'.hex())
        self.assertIn('tcp 8080 8080 20 80\n', (GUEST/'tmp/uf-router/lan').read_text())
        self.assertTrue(self.post(page, **{**rule, 'name': '', 'protocol': 'b', 'outside': '5000 - 5010', 'address': '101', 'inside': ''})[0])
        body = self.page(page)
        self.assertEqual(self.rows(body), [
            ['Web "1"', '8080 · TCP', '192.168.58.20, port 80 (TV)'],
            ['No name', '5000-5010 · TCP and UDP', '192.168.58.101 (<b>x) Not a fixed address, so it can change.']])
        self.assertNotIn('<b>x', body)
        for change in ({'protocol': 'x'}, {'outside': ''}, {'outside': '0'}, {'outside': '65536'}, {'outside': '9-8'}, {'outside': '080'},
                       {'outside': '8080'}, {'outside': '5005'}, {'outside': '1-65535'}, {'outside': '9000;'}, {'address': ''},
                       {'address': '192.168.58.1'}, {'address': '192.168.58.255'}, {'address': '10.0.0.1'}, {'inside': '0'},
                       {'inside': '70000'}, {'inside': '80-81'}, {'outside': '9000-9001', 'inside': '80'}, {'name': 'x'*81},
                       {'protocol': 'u', 'outside': '67', 'inside': ''}, {'protocol': 'b', 'outside': '60-70', 'inside': ''}):
            fields = {**rule, 'outside': '9000', **change}
            done, answer, body = self.post(page, **fields)
            self.assertFalse(done, change)
            self.assertIn(f'value="{fields["outside"]}" required', body)
        # The same port for the other protocol is another rule.
        self.assertTrue(self.post(page, **{**rule, 'protocol': 'u', 'name': ''})[0])
        form = self.post(page, action='edit', rule='t8080')[2]
        self.assertIn('name="old" value="t8080"', form)
        self.assertIn('Change the rule', form)
        self.assertTrue(self.post(page, **{**rule, 'old': 't8080', 'outside': '8081', 'name': 'New'})[0])
        self.assertEqual((flash/'forwards').read_text().split(',')[0], 't:8081:8081:20:80:'+b'New'.hex())
        self.assertTrue(self.post(page, action='remove', rule='b5000')[0])
        self.assertEqual(self.post(page, action='remove', rule='b5000')[1], 'This rule does not exist anymore.')
        with (flash/'forwards').open('a') as out:
            out.write(''.join(f',t:{100+i}:{100+i}:20:{100+i}:' for i in range(13)))
        self.assertTrue(self.post(page, **{**rule, 'name': 'ç'*20, 'outside': '150', 'inside': ''})[0])
        self.assertEqual(self.post(page, **{**rule, 'outside': '200'})[1], 'The list is full. It takes 16 rules.')
        # Behind the provider's own translation nothing can arrive, and the page says so.
        self.assertIn('all ports are closed now', self.page(page))
        for address, word in {'100.64.7.20': 'CGNAT', '100.127.255.1': 'CGNAT', '100.128.0.1': None, '100.63.0.1': None,
                              '10.1.2.3': 'a private one', '172.31.0.1': 'a private one', '172.32.0.1': None,
                              '192.168.1.2': 'a private one', '198.51.100.20': None}.items():
            write('tmp/addresses', '1: lo: <LOOPBACK,UP>\n    inet 127.0.0.1/8 scope host lo\n4: br-lan: <UP>\n    inet 192.168.58.1/24 '
                  f'scope global br-lan\n9: ppp-wan: <UP>\n    inet {address} peer 10.0.0.1/32 scope global ppp-wan\n')
            body = self.page(page)
            self.assertIn(f'Outside address: {address}.', body)
            self.assertEqual('cannot work' in body, bool(word), address)
            self.assertIn(word or '', body)

    def test_backup(self):
        fields = dict(serial='TEST00000000', user='someone@isp', secret='pa=ss<w>&%', vlan='600', wireless='QUJD+/==',
                      devices='02000000000a:20:5456:0::t', forwards='t:8080:8080:20:80:', dns='1.1.1.1',
                      restart='7f0400', guide='off', saved='1797619815')
        flash, page = self.store(**fields), '/admin/system/backup'
        whole = (OPENWRT/'panel/ufbackup.uc').read_text().split('const names = [')[1].split(']')[0]
        self.assertEqual(re.findall("'([a-z]+)'", whole), (flash/'names').read_text().split())
        for password in ('', 'wrong'):
            done, answer, body = self.post(page, action='download', password=password)
            self.assertEqual((done, answer), (False, 'The password does not match.'))
            self.assertNotIn('someone', body)
        reply = self.post(page, action='download', password='lab-only')[2]
        head, text = reply.replace('\r\n', '\n').split('\n\n', 1)
        for line in ('Cache-Control: no-store', 'X-Content-Type-Options: nosniff', 'Content-Type: text/plain; charset=UTF-8',
                     'Content-Disposition: attachment; filename="uf-wifi-settings.txt"'):
            self.assertIn(line.lower(), head.lower())
        self.assertEqual(text.splitlines()[:-1], ['UF-WIFI settings 1', *(f'{name}={value}' for name, value in fields.items())])
        seal = lambda body: body + 'sha256=' + hashlib.sha256(body.encode()).hexdigest() + '\n'
        self.assertEqual(text, seal(text[:text.index('sha256=')]))

        # Another state, which has a field that the file does not.
        (flash/'user').write_text('other')
        (flash/'priority').write_text('5')
        before = {path.name: path.read_text() for path in flash.iterdir()}
        body = text[:text.index('sha256=')]
        for wrong in ('', 'x', text[:-2], text.replace('600', '601'), text.replace('settings 1', 'settings 2'), body,
                      seal(body+'other=1\n'), seal(body+'dns=8.8.8.8\n'), seal(body+'label=\n'), seal(body+'\n'), seal('hello\n'),
                      seal(body.replace('UF-WIFI settings 1\n', '')), text+'dns=8.8.8.8\n'):
            done, answer, page_text = self.post(page, action='restore', file=wrong, sure='yes')
            self.assertFalse(done, wrong)
            self.assertTrue(answer.endswith('Nothing was changed.'), answer)
            self.assertNotIn('someone', page_text)
        self.assertIn('another version', self.post(page, action='restore', file=text.replace('settings 1', 'settings 2'), sure='yes')[1])
        self.assertFalse(self.post(page, action='restore', file=text)[0])
        self.assertIn('Tick the confirmation', self.post(page, action='restore', file='incomplete')[1])
        self.assertEqual({path.name: path.read_text() for path in flash.iterdir()}, before)
        # A browser sends the lines of a text field with CR LF.
        self.assertTrue(self.post(page, action='restore', file=text.replace('\n', '\r\n'), sure='yes')[0])
        # All but the time, which is the one of this save. Without a clock there is none.
        self.assertEqual({name: (flash/name).read_text() for name in fields}, {**fields, 'saved': ''})
        (flash/'saved').write_text(fields['saved'])
        self.assertEqual((flash/'priority').read_text(), '')
        self.assertEqual(self.post(page, action='download', password='lab-only')[2].split('\n\n', 1)[-1][-80:], reply.split('\n\n', 1)[-1][-80:])
        (flash/'refuse').touch()
        self.assertEqual(self.post(page, action='restore', file=text, sure='yes')[1], 'The router refused this file. Nothing was changed.')
        # The largest file passes the length limit, and only on this page.
        large = seal(body.replace('QUJD+/==', 'QUJ+'*1023) + 'system='+'QUJ/'*1023+'\nluci='+'QUJD'*1023+'\npackages='+'QUJ+'*1023+'\n')
        (flash/'refuse').unlink()
        self.assertTrue(self.post(page, action='restore', file=large, sure='yes')[0])
        self.assertIn('Status: 403', self.page('/admin/network/devices/apply', {'file': 'x'*5000}))
        self.assertIn('Status: 403', self.page('/admin/system/backup/apply', {'file': 'x'*50000}))

    def test_backup_io_errors(self):
        """A read can fail after the new plan has reached the flash."""
        flash = self.store(restart='7f0500')
        page = '/admin/system/backup'
        logger = GUEST/'usr/sbin/logger'
        if logger.exists() or logger.is_symlink():
            logger.rename(flash/'original-logger')
            self.addCleanup((flash/'original-logger').rename, logger)
        write('usr/sbin/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/log\n', 0o755)
        self.addCleanup(logger.unlink, True)
        write('tmp/flash/store', STORE, 0o755)
        tool = '''#!/bin/sh
cd /tmp/flash || exit 1
case "$1" in
    previous) [ -e read-failed ] || exec ./store "$@" ;;
    set|undo)
        if [ -e write-failed ]; then
            cat >/dev/null
            echo 'uf-settings: Refused values. Nothing was written.' >&2
            exit 1
        fi
        ./store "$@" || exit 1 ;;
    *) exec ./store "$@" ;;
esac
echo 'uf-settings: The flash did not confirm the operation.' >&2
exit 1
'''
        write('usr/bin/uf-settings', tool, 0o755)
        self.addCleanup(write, 'usr/bin/uf-settings', STORE, 0o755)
        missing = 'The router could not read the previous settings. Try again.'
        uncertain = 'The router could not confirm the save. Check the settings before trying again.'
        self.assertIn('There is no earlier save', self.page(page))
        self.assertFalse((flash/'log').exists())
        (flash/'before').mkdir()
        (flash/'before/info').write_text('previous=v1 generation=7 saved=none before=none changes=restart\n')
        (flash/'before/restart').write_text('7f0300')
        (flash/'read-failed').touch()
        self.assertIn(missing, self.page(page))
        done, message, body = self.post(page, action='undo', sure='yes', seen='7')
        self.assertEqual((done, message, body.count(missing)), (False, missing, 1))
        self.assertNotIn('There is no earlier save', body)
        self.assertFalse((flash/'undone').exists())
        (flash/'read-failed').unlink()
        self.assertEqual(self.post(page, action='undo', sure='yes', seen='7')[:2], (False, uncertain))
        self.assertEqual((flash/'restart').read_text(), '7f0300')
        body = 'UF-WIFI settings 1\nrestart=7f0400\n'
        text = body + 'sha256=' + hashlib.sha256(body.encode()).hexdigest() + '\n'
        (flash/'write-failed').touch()
        self.assertIn('Nothing was changed.', self.post(page, action='restore', sure='yes', file=text)[1])
        self.assertEqual((flash/'restart').read_text(), '7f0300')
        (flash/'write-failed').unlink()
        self.assertEqual(self.post(page, action='restore', sure='yes', file=text)[:2], (False, uncertain))
        self.assertEqual((flash/'restart').read_text(), '7f0400')
        self.assertEqual(self.post('/admin/system/reboot', action='plan', on='1', at='04:30', day0='1')[:2],
                         (False, uncertain))
        self.assertEqual((flash/'restart').read_text(), '010430')
        self.assertEqual((flash/'log').read_text().splitlines(), ['-t uf-saved -p daemon.err ' + line for line in (
            'action=previous result=unavailable', 'action=previous result=unavailable',
            'action=undo result=unconfirmed reason=flash', 'action=set result=refused reason=invalid',
            'action=set result=unconfirmed reason=flash', 'action=set result=unconfirmed reason=flash')])

    def test_undo(self):
        """Back to the save before. The page tells what changes and never a value."""
        page, waiting = '/admin/system/backup', GUEST/'tmp/uf-restart.needed'
        flash = self.store(vlan='700', secret='lab-new', dns='9.9.9.9', guide='off')
        waiting.unlink(True)
        self.addCleanup(waiting.unlink, True)
        for name in ('usr/libexec/uf-lan', 'etc/init.d/uf-restart'):
            path = GUEST/name
            self.addCleanup(write, name, path.read_bytes(), 0o755)
            write(name, f'#!/bin/sh\necho {path.name} >> /tmp/flash/ran\n', 0o755)
        def older(changes, times='saved=1797619815 before=1797533400', **fields):
            (flash/'before').mkdir(exist_ok=True)
            (flash/'before/info').write_text(f'previous=v1 generation=7 {times} changes={changes}\n')
            for name, value in fields.items():
                (flash/'before'/name).write_text(value)
        def ran():
            text = (flash/'ran').read_text().split() if (flash/'ran').exists() else []
            (flash/'ran').unlink(missing_ok=True)
            return text
        self.assertIn('There is no earlier save to go back to.', self.page(page))
        self.assertIn('meantime', self.post(page, action='undo', sure='yes', seen='7')[1])
        older('')
        self.assertIn('The last save changed nothing.', self.page(page))
        older('vlan,+secret,-dns,guide', vlan='600', secret='lab-old')
        text = self.page(page)
        self.assertEqual(re.findall(r'<li><strong>([^<]*)</strong> ([^<]*)</li>', text), [
            ('Internet VLAN', 'as it was before'), ('Internet password', 'comes back'), ('Name servers', 'is removed'), ('First steps list', 'as it was before')])
        self.assertRegex(text, r'last save of 2026-12-1\d, \d\d:\d\d[.] They are from 2026-12-1\d, \d\d:\d\d[.]')
        self.assertNotRegex(text, 'lab-(old|new)')
        # Nothing without the token, the tick, the same save, or a flash that takes it.
        self.page(page+'/apply', {'action': 'undo', 'sure': 'yes', 'seen': '7', 'token': '0'*32})
        self.assertFalse(self.post(page, action='undo', seen='7')[0])
        self.assertIn('meantime', self.post(page, action='undo', sure='yes', seen='6')[1])
        self.assertFalse((flash/'undone').exists())
        (flash/'refuse').touch()
        self.assertEqual(self.post(page, action='undo', sure='yes', seen='7')[:2], (False, 'Could not go back. The current settings were kept.'))
        (flash/'refuse').unlink()
        self.assertEqual(((flash/'vlan').read_text(), waiting.exists(), ran()), ('700', False, []))
        good, text = self.post(page, action='undo', sure='yes', seen='7')[:2]
        self.assertEqual((good, text), (True, 'The settings from before the last save are back. The router uses all of them after a restart.'))
        self.assertEqual(((flash/'vlan').read_text(), (flash/'secret').read_text(), (flash/'dns').exists()), ('600', 'lab-old', False))
        self.assertEqual((waiting.exists(), ran()), (True, ['uf-lan']))
        waiting.unlink()
        # The lists are in use at once.
        for changes, programs in (('devices,forwards,+dns', ['uf-lan']), ('guard,-known', ['uf-lan']), ('restart', ['uf-restart']), ('guide,label', [])):
            older(changes, 'saved=none before=none')
            self.assertIn('before the last save. This is what changes', self.page(page))
            self.assertEqual(self.post(page, action='undo', sure='yes', seen='7')[1], 'The settings from before the last save are back.')
            self.assertEqual((waiting.exists(), ran()), (False, programs), changes)
        # Each field has words, and only those that are listed do without a restart.
        for name in (flash/'names').read_text().split():
            if name == 'saved':
                continue
            for sign in ('', '-'):
                # An undo restoring a list makes its value available to the worker.
                older(sign + name, **({'vlans': 'manual,700:5:5456'} if sign + name == 'vlans' else {}))
                self.assertNotIn(f'<strong>{name}<', self.page(page))
                self.assertTrue(self.post(page, action='undo', sure='yes', seen='7')[0])
                self.assertEqual(waiting.exists(), name not in ('devices', 'forwards', 'dns', 'guard', 'known', 'restart', 'guide', 'label') and sign + name != 'vlans', sign + name)
                waiting.unlink(missing_ok=True)

    def test_restart_waits_for_update(self):
        """Keep the pending change, but offer no restart while the image is incomplete."""
        self.store()
        state, waiting = GUEST/'tmp/uf-update/state', GUEST/'tmp/uf-restart.needed'
        for path in (state, waiting):
            self.addCleanup(path.unlink, True)
        state.parent.mkdir(exist_ok=True)
        waiting.touch()
        for stage in ('writing 0', 'broken', 'unknown', 'unreadable'):
            state.write_text(stage+'\n')
            for page in ('/admin/network/devices', '/admin/system/reboot'):
                shown = self.page(page)
                self.assertIn('The router is updating.' if stage == 'writing 0' else 'Open the Update page', shown)
                self.assertNotIn('value="restart"', shown)
        state.unlink()
        self.assertIn('value="restart"', self.page('/admin/network/devices'))

    def test_update_recovery(self):
        self.store()
        page = '/admin/system/update'
        work = GUEST/'tmp/uf-update'
        work.mkdir(exist_ok=True)
        self.addCleanup(shutil.rmtree, work, True)
        for path in ('usr/bin/uf-image', 'usr/libexec/uf-update'):
            if (GUEST/path).exists():
                self.addCleanup(write, path, (GUEST/path).read_bytes(), 0o755)
            else:
                self.addCleanup((GUEST/path).unlink, True)
        write('usr/bin/uf-image', '''#!/bin/sh
flash=$(cat /tmp/uf-update/flash)
if [ "$1" = running ]; then echo "image=v1 flash=$flash"; exit; fi
[ -s "$2" ] && ! grep -q bad "$2" || { echo incomplete >&2; exit 1; }
echo "image=v1 file=22222222 size=$(wc -c < "$2") flash=$flash"
''', 0o755)
        write('usr/libexec/uf-update', '#!/bin/sh\necho "$*" > /tmp/uf-update/order\n', 0o755)
        (work/'flash').write_text('11111111')
        self.assertIn('11111111', self.page(page))
        (work/'state').write_text('unreadable\n')
        (work/'flash').write_text('')
        self.assertIn('Check the image again', self.page(page))
        self.assertNotIn('value="restart"', self.page('/admin/system/reboot'))
        (work/'flash').write_text('33333333')
        self.assertIn('33333333', self.page(page))
        self.assertEqual((work/'state').read_text(), 'refused\n')
        (work/'flash').write_text('broken')
        (work/'part00').write_bytes(b'A'*524288)
        shown = self.post(page, action='check', parts='1')[2]
        self.assertIn('No whole image', shown)
        self.assertIn('value="write"', shown)
        self.assertEqual((work/'state').read_text(), 'broken\n')
        self.assertNotIn('value="restart"', self.page('/admin/system/reboot'))
        for count, data in (('0', b''), ('2', b'B'*524288), ('2', b'B'*200), ('1', b'bad')):
            (work/'part00').write_bytes(data)
            good, message, shown = self.post(page, action='check', parts=count)
            self.assertFalse(good)
            self.assertIn('incomplete' if data == b'bad' else 'did not arrive', message)
            self.assertEqual((work/'image').read_bytes(), b'A'*524288)
            self.assertIn('value="write"', shown)
        (work/'part00').write_bytes(b'C'*300)
        self.assertIn('value="write"', self.post(page, action='check', parts='1')[2])
        self.assertEqual((work/'image').read_bytes(), b'C'*300)
        self.assertIn('data-state="writing"', self.post(page, action='write', crc='22222222', sure='yes')[2])
        time.sleep(1)
        self.assertEqual((work/'order').read_text(), 'write 22222222 again\n')
        for name in ('state', 'order', 'image'):
            (work/name).unlink()
        (work/'flash').write_text('unknown')
        shown = self.page(page)
        self.assertIn('Use the serial console', shown)
        self.assertNotIn('value="write"', shown)
        self.assertEqual((work/'state').read_text(), 'unknown\n')
        self.assertNotIn('value="restart"', self.page('/admin/system/reboot'))

    def test_update_verification_progress(self):
        """Completion requires the full readback, even after the last block."""
        self.store()
        directory = GUEST/'tmp/uf-update'
        directory.mkdir(exist_ok=True)
        state, progress = directory/'state', directory/'progress'
        for path in (state, progress):
            self.addCleanup(path.unlink, True)
        progress.write_text('77 78\n78 78\n')
        for stage, percent in (('writing 0', 99), ('done', 100)):
            state.write_text(stage + '\n')
            page = self.page('/admin/system/update')
            self.assertIn(f'title="{percent}%"', page)
            self.assertIn('id="uf-status-lost" hidden', page)

    def test_restart(self):
        """The button, the plan, and the notice after a change that waits for a restart."""
        flash, page = self.store(serial='TEST00000000'), '/admin/system/reboot'
        waiting, log = GUEST/'tmp/uf-restart.needed', GUEST/'tmp/restarts'
        waiting.unlink(True)
        for path in (waiting, log, GUEST/'tmp/no-service', GUEST/'tmp/uf-clock'):
            self.addCleanup(path.unlink, True)
        write('usr/libexec/uf-restart', '#!/bin/sh\necho "$*" >> /tmp/restarts\n', 0o755)
        write('etc/init.d/uf-restart', '#!/bin/sh\necho "service $*" >> /tmp/restarts\n[ ! -e /tmp/no-service ]\n', 0o755)
        notice = 'A restart is needed for a change that you saved.'
        def calls():
            time.sleep(.3)
            text = log.read_text() if log.exists() else ''
            log.unlink(missing_ok=True)
            return text
        first = self.page(page)
        self.assertIn('<title>UF-WIFI | Restart</title>', first)
        self.assertIn('without it nothing happens', first)
        self.assertNotIn(' checked', first.split('name="on"')[1].split('>')[0])
        self.assertNotIn('data-restart', first)
        for invalid in ('000400', '012400', '010460', '019999'):
            (flash/'restart').write_text(invalid)
            shown = self.page(page)
            self.assertNotIn('The router restarts at', shown, invalid)
            self.assertNotIn(' checked', shown.split('name="on"')[1].split('>')[0], invalid)
        (flash/'restart').unlink()

        # Looking never restarts, and an order needs the token.
        self.page(page+'/apply')
        self.page(page+'/apply', {'action': 'restart'})
        self.page(page+'/apply', {'action': 'restart', 'token': '0'*32})
        self.assertEqual(self.post(page, action='x')[1], 'Invalid option.')
        self.assertEqual(calls(), '')
        write('usr/libexec/uf-restart', '#!/bin/sh\nexit 1\n', 0o755)
        self.assertEqual(self.post(page, action='restart')[:2], (False, 'The restart did not begin. Try again.'))
        write('usr/libexec/uf-restart', '#!/bin/sh\necho "$*" >> /tmp/restarts\n', 0o755)
        body = self.post(page, action='restart')[2]
        self.assertEqual(calls(), 'request\n')
        # Without JavaScript the page says how long it takes and has a way back.
        self.assertIn('This takes about two minutes.', body)
        self.assertRegex(body, r'<noscript><meta http-equiv="refresh" content="1[0-9]{2}; url=/"></noscript>')
        self.assertIn('data-restart="120"', body)

        plan = dict(action='plan', on='1', at='04:30')
        for wrong in ({}, {'day0': '1', 'at': ''}, {'day0': '1', 'at': '24:00'}, {'day0': '1', 'at': '4:30'}, {'day0': '1', 'at': '04:30\n1'}):
            self.assertEqual(self.post(page, **{**plan, **wrong})[1], 'Choose at least one day and the time.')
        self.assertFalse((flash/'restart').exists())
        self.assertEqual(self.post(page, **plan, day0='1', day6='1')[:2], (True, 'Plan saved.'))
        self.assertEqual(((flash/'restart').read_text(), calls()), ('410430', 'service restart\n'))
        write('tmp/uf-clock', '')
        shown = self.page(page)
        self.assertIn('The router restarts at <strong>04:30</strong>, Mon Sun.', shown)
        self.assertNotIn('without it nothing happens', shown)
        self.assertEqual(re.findall(r'name="(on|day\d)" value="1" checked', shown), ['on', 'day0', 'day6'])
        self.assertNotIn(notice, self.page('/admin/network/devices'))
        self.assertTrue(self.post(page, action='plan', at='04:30', day0='1')[0])
        self.assertEqual((flash/'restart').read_text(), '')
        (flash/'refuse').touch()
        self.assertEqual(self.post(page, **plan, day0='1')[1], 'Could not save. The previous plan was kept.')
        (flash/'refuse').unlink()
        (flash/'silent').touch()
        self.assertIn('Router memory not responding.', self.page(page))
        (flash/'silent').unlink()

        # Whatever waits for a restart shows it everywhere, also on the standard pages, but not here nor before the sign-in.
        def waits(done):
            self.assertTrue(done[0], done[1])
            for path in ('/admin/network/devices', '/admin/status/overview', '/admin/network/wireless'):
                body = self.page(path)
                self.assertIn(notice, body, path)
                self.assertRegex(body, r'action="/cgi-bin/luci/admin/system/reboot/apply" method="post">\s*<input type="hidden" name="token" value="[0-9a-f]{32}">')
            self.assertIn(notice, done[2])
            self.assertNotIn(notice, self.page(page))
            waiting.unlink()
        (GUEST/'tmp/no-service').touch()
        waits(self.post(page, **plan, day0='1')[:2] + (notice,))
        waits(self.post('/admin/system/admin', action='erase-all', sure='yes'))
        waits(self.post('/admin/network/gpon', action='forget-serial'))
        waits(self.post('/admin/network/gpon', action='identity', sn='TEST00000001', mac=''))
        self.assertFalse(self.post('/admin/system/admin', action='erase-all')[0])
        self.assertTrue(self.post('/admin/network/gpon', action='forget-slid')[0])
        self.assertFalse(waiting.exists())
        body = 'UF-WIFI settings 1\nserial=TEST00000000\n'
        waits(self.post('/admin/system/backup', action='restore', sure='yes', file=body+'sha256='+hashlib.sha256(body.encode()).hexdigest()+'\n'))
        # The LAN's helper does not run: the list is in flash and waits as well.
        helper = (GUEST/'usr/libexec/uf-lan').read_bytes()
        self.addCleanup(write, 'usr/libexec/uf-lan', helper, 0o755)
        write('usr/libexec/uf-lan', '#!/bin/sh\nexit 1\n', 0o755)
        waits(self.post('/admin/network/devices', action='device', mac='02000000000a', name='x', address=''))
        waiting.touch()
        cookie, type(self).cookie = self.cookie, ''
        try:
            self.assertNotIn(notice, self.page('/admin/network/devices'))
        finally:
            type(self).cookie = cookie

    def test_first_steps(self):
        """What a new router still needs, until it is done or hidden. Nothing private is on the page."""
        self.connected()
        flash, mark, start = self.store(), GUEST/'tmp/uf-guide', GUEST/'tmp/uf-start'
        node, wireless = GUEST/'sys/kernel/debug/uf_fiber', GUEST/'etc/config/wireless'
        for path in (mark, start, wireless, GUEST/'tmp/refused'):
            self.addCleanup(path.unlink, True)
        self.addCleanup(node.write_text, STATE['sys/kernel/debug/uf_fiber'])
        off = 'fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0 last=none\n'
        write('etc/uf-field/passphrase', 'lab-original-key\n')
        write('usr/share/uf-wifi/wireless', (OPENWRT/'wifi/wireless').read_bytes())
        def wifi(ssid, key):
            text = (OPENWRT/'wifi/wireless').read_text().replace('UFiber-AP', ssid)
            write('etc/config/wireless', text+f"\toption key '{key}'\n")
        def shown(path='/admin/status/overview'):
            body = self.page(path)
            self.assertNotIn('lab-original-key', body)
            part = body.split('<div id="uf-guide" class="uf" data-live>')[1].split('</div>')[0]
            return re.findall(r'<li class="(good|idle)">.*?<strong>([^<]*)</strong>', part) or part.strip()
        saved = lambda vlan: write('tmp/uf-saved', 'settings=v1 state=saved generation=3 serial=1 mac=0 slid=1 ' +
                                   ('login=1 vlan=600\n' if vlan else 'login=0 vlan=none\n'))
        names = ['Panel password', 'Wi-Fi name and password', 'Provider details', 'Internet']
        state = lambda *done: [('good' if is_done else 'idle', name) for is_done, name in zip(done, names)]
        wifi('UFiber-AP', 'lab-original-key')
        saved(False)
        node.write_text(off)
        self.assertEqual(shown(), state(0, 0, 0, 0))
        self.assertEqual(shown('/admin/network/wan'), state(0, 0, 0, 0))
        links = re.findall(r'<a href="/cgi-bin/luci/admin/([^"]*)">', self.page('/admin/status/overview').split('id="uf-guide"')[1].split('</ol>')[0])
        self.assertEqual(links, ['system/admin', 'network/wifi', 'network/wan', 'status/connection'])
        self.assertNotIn('uf-guide', self.page('/admin/network/devices'))
        # The name and the password of the network must both be new.
        for ssid, key in (('Lab', 'lab-original-key'), ('UFiber-AP', 'lab-own-key')):
            wifi(ssid, key)
            self.assertEqual(shown(), state(0, 0, 0, 0))
        wifi('Lab', 'lab-own-key')
        self.assertEqual(shown(), state(0, 1, 0, 0))
        (flash/'panel').write_text('x')
        saved(True)
        self.assertEqual(shown(), state(1, 1, 1, 0))
        node.write_text(STATE['sys/kernel/debug/uf_fiber'])
        self.assertEqual(shown(), '')
        node.write_text(off)
        self.assertEqual(shown(), '')
        # After the next power-on, a connection that takes its time brings nothing back, nor does the Wi-Fi that starts.
        mark.unlink()
        (flash/'wireless').write_text('QUJD')
        write('tmp/uf-start', 'Wi-Fi: starting\n')
        wifi('UFiber-AP', '')
        self.assertEqual(shown(), '')

        mark.unlink()
        (flash/'panel').unlink()
        self.assertEqual(shown(), state(0, 1, 1, 0))
        self.page('/admin/status/guide', {'x': 'y'})
        self.assertFalse((flash/'guide').exists())
        token = re.search('name="token" value="([0-9a-f]+)"', self.page('/admin/system/admin'))[1]
        (flash/'refuse').touch()
        logger = GUEST/'usr/sbin/logger'
        if logger.exists() or logger.is_symlink():
            logger.rename(flash/'original-logger')
            self.addCleanup((flash/'original-logger').rename, logger)
        write('usr/sbin/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/log\n', 0o755)
        self.addCleanup(logger.unlink, True)
        failed = self.page('/admin/status/guide', {'token': token})
        self.assertRegex(failed, r'(?i)Location: \S*/admin/status/overview\?guide=save-failed\s')
        self.assertEqual((flash/'log').read_text(), '-t uf-guide -p daemon.err hide_failed stage=store\n')
        saved(True)
        overview = self.run_guest('/usr/bin/ucode', '/www/cgi-bin/luci', input=b'', env=dict(
            PATH='/usr/sbin:/usr/bin:/sbin:/bin', REMOTE_ADDR='192.168.58.100', SERVER_NAME='192.168.58.1',
            SERVER_PORT='443', HTTPS='on', SCRIPT_NAME='/cgi-bin/luci', PATH_INFO='/admin/status/overview',
            HTTP_COOKIE=self.cookie, REQUEST_METHOD='GET', QUERY_STRING='guide=save-failed')).decode()
        self.assertIn('Could not save your choice to hide First steps. Try again.', overview)
        self.assertEqual(shown(), state(0, 1, 1, 0))
        (flash/'refuse').unlink()
        self.assertRegex(self.page('/admin/status/guide', {'token': token}), r'(?i)Location: \S*/admin/status/overview\s')
        saved(True)
        self.assertEqual(((flash/'guide').read_text(), shown()), ('off', ''))
        mark.unlink()
        self.assertEqual(shown(), '')
        # Without an answer from the flash there is nothing to say.
        mark.unlink()
        (flash/'guide').unlink()
        write('tmp/uf-saved', 'settings=v1 state=damaged\n')
        self.assertEqual(shown(), '')

    def test_settings_of_the_standard_pages(self):
        flash = self.store()
        write('etc/config/wireless', (OPENWRT/'wifi/wireless').read_bytes())
        for name in ('system', 'luci'):
            self.addCleanup(write, f'etc/config/{name}', (GUEST/'etc/config'/name).read_bytes())
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-keep')
        self.addCleanup(shutil.rmtree, GUEST/'etc/uf-keep')
        self.addCleanup(write, 'etc/uf-files', 'flash\n')
        write('etc/uf-files', 'none\n')
        kept = lambda name: base64.b64decode((flash/name).read_text()).decode()
        radio = "config wifi-device 'radio0'\n\toption type 'mac80211'\n"
        original = (GUEST/'etc/config/wireless').read_text()

        # A radio without any network: the owner removed the last one, and it stays removed.
        self.assertEqual(self.keep('wireless')[0], 1)		# Nothing saved
        self.assertEqual(self.keep('mark')[0], 0)
        write('etc/config/wireless', radio)
        self.assertEqual(self.keep('store'), (0, 'uf-keep: saved wireless\n'))
        shutil.rmtree(GUEST/'etc/uf-keep')
        write('etc/config/wireless', original)			# The next power-on, without the file system in flash
        self.assertEqual(self.keep('wireless')[0], 0)
        self.assertEqual((GUEST/'etc/config/wireless').read_text(), radio)
        for damaged in ("config wifi-iface 'home'\n", 'config {', ''):
            (flash/'wireless').write_text(base64.b64encode(damaged.encode()).decode())
            write('etc/config/wireless', original)
            self.assertEqual(self.keep('wireless')[0], 1, damaged)
            self.assertEqual((GUEST/'etc/config/wireless').read_text(), original)
        self.assertEqual(self.keep('mark')[0], 0)		# As uf-start does with a new network

        # A change during the save is not in flash, so the next save must take it.
        name = "config system\n\toption hostname '{}'\n\toption notes '{}'\n".format
        write('etc/config/system', name('Before', ''))
        self.keep('boot')
        write('etc/config/system', name('One', ''))
        (flash/'meanwhile').write_text(name('Two', ''))
        self.assertEqual(self.keep('store')[0], 0)
        self.assertEqual(kept('system'), name('One', ''))
        self.assertEqual(self.keep('store'), (0, 'uf-keep: saved system\n'))
        self.assertEqual(kept('system'), name('Two', ''))
        self.assertEqual(self.keep('store'), (0, ''))

        # What does not fit, or what the flash refuses, is told on every page until it is saved.
        notice = 'the router could not save it'
        self.assertNotIn(notice, self.page('/admin/network/wan'))
        write('etc/config/system', name('Three', 'x'*3100))
        write('etc/config/wireless', original + '\n')
        code, said = self.keep('store')
        self.assertEqual((code, 'system settings are too long' in said, 'saved wireless' in said), (1, True, True))
        for page in ('/admin/network/wan', '/admin/system/admin'):
            self.assertIn('change on System works now, but '+notice, self.page(page))
        write('etc/config/system', name('Three', 'x'))
        (flash/'refuse').touch()
        write('etc/config/wireless', original)
        self.assertEqual(self.keep('store')[0], 1)
        self.assertIn('change on Wi-Fi and System works now, but '+notice, self.page('/admin/network/wan'))
        (flash/'refuse').unlink()
        self.assertEqual(self.keep('store')[0], 0)
        self.assertNotIn(notice, self.page('/admin/network/wan'))

    def test_wifi_file_without_a_copy(self):
        """A file too long for the store survives a radio that failed once, and so does the owner's first file."""
        flash, original = self.store(), (OPENWRT/'wifi/wireless').read_text()
        write('etc/config/wireless', original)
        path, failed = GUEST/'etc/config/wireless', GUEST/'etc/uf-keep/failed'
        self.addCleanup(write, 'etc/config/wireless', original)
        for name in ('etc/uf-keep', 'tmp/uf-keep', 'rom/etc'):
            self.addCleanup(shutil.rmtree, GUEST/name, True)
        files = (GUEST/'etc/uf-files').read_text() if (GUEST/'etc/uf-files').exists() else None
        self.addCleanup(lambda: write('etc/uf-files', files) if files is not None else (GUEST/'etc/uf-files').unlink(missing_ok=True))
        write('etc/uf-files', 'flash\n')
        write('rom/etc/config/wireless', original)
        network = lambda name, more='': f"config wifi-device 'radio0'\n\toption type 'mac80211'\n\nconfig wifi-iface 'home'\n\toption ssid '{name}'\n{more}"
        coded = lambda text: base64.b64encode(text.encode()).decode()
        long = network('Long', ''.join(f"\tlist maclist '02:00:00:00:00:{i:02x}'\n" for i in range(120)))
        def give_up():						# As uf-start does
            self.assertEqual(self.keep('failed')[0], 0)
            shutil.rmtree(GUEST/'tmp/uf-keep')
            (GUEST/'etc/uf-keep/wireless').unlink()
            write('etc/config/wireless', original)

        (flash/'wireless').write_text(coded(network('Short')))
        self.assertEqual(self.keep('wireless')[0], 0)
        give_up()
        self.assertFalse(failed.exists())			# The store has it
        self.assertEqual(self.keep('wireless')[0], 0)
        self.assertEqual(path.read_text(), network('Short'))
        write('etc/config/wireless', long)
        self.assertEqual(self.keep('store')[0], 0)
        give_up()
        for _ in range(2):
            self.assertEqual(self.keep('wireless')[0], 0)
            self.assertEqual((path.read_text(), failed.exists()), (long, False))
        self.assertEqual(kept_text(flash/'wireless'), network('Short'))
        # What the owner saved or brought back since then counts more.
        give_up()
        (flash/'wireless').write_text(coded(network('Other')))
        self.assertEqual(self.keep('wireless')[0], 0)
        self.assertEqual((path.read_text(), failed.exists()), (network('Other'), False))

        # The power went before the first file of the owner reached the store.
        for name in ('etc/uf-keep', 'tmp/uf-keep'):
            shutil.rmtree(GUEST/name)
        (flash/'wireless').unlink()
        for text in (original, '# Managed by uf-ap\n' + network('UFiber-AP'), 'config {'):
            write('etc/config/wireless', text)
            self.assertEqual(self.keep('wireless')[0], 1)
            self.assertEqual((path.read_text(), (flash/'wireless').exists()), (text, False))
        write('etc/config/wireless', network('First'))
        self.assertEqual(self.keep('wireless')[0], 0)
        self.assertEqual((path.read_text(), kept_text(flash/'wireless')), (network('First'), network('First')))

    def keep_store(self, **fields):
        """A guest with both the settings store and the owner's writable files."""
        for name in ('etc/config/system', 'etc/config/wireless', 'etc/crontabs/root', 'etc/uf-files', 'tmp/uf-restart.needed'):
            path = GUEST/name
            if path.exists():
                self.addCleanup(write, name, path.read_bytes())
            else:
                self.addCleanup(path.unlink, True)
        for folder in ('tmp/uf-keep', 'etc/uf-keep', 'rom/etc'):
            self.addCleanup(shutil.rmtree, GUEST/folder, True)
        write('etc/uf-files', 'flash\n')
        write('etc/crontabs/root', '')
        return self.store(**{name: base64.b64encode(body.encode()).decode() for name, body in fields.items()})

    def test_keep_read_errors(self):
        """Failed reads do not erase a timezone, a crontab or the Wi-Fi file."""
        from unittest.mock import patch
        schedule = '# planned task'
        zone = "config system\n\toption timezone 'BRT3'\n"
        system = zone + f"config tasks 'tasks'\n\toption text '{schedule}'\n"
        radio = "config wifi-device 'radio0'\n\toption channel '6'\n"
        flash = self.keep_store(system=system, wireless=radio)
        write('rom/etc/config/system', "config system\n\toption timezone 'UTC'\n")
        write('rom/etc/config/wireless', "config wifi-device 'radio0'\n")
        write('rom/etc/config/luci', (OPENWRT/'panel/luci.conf').read_bytes())
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual(self.keep('wireless'), (0, ''))
        self.assertEqual((GUEST/'etc/crontabs/root').read_text(), schedule+'\n')
        notes = {name: (GUEST/'etc/uf-keep'/name).read_bytes() for name in ('system', 'wireless')}
        write('tmp/flash/uf-settings', '''#!/bin/sh
case "$*" in
    'get system'|'get wireless') echo 'read error' >&2; exit 1 ;;
esac
exec /usr/bin/uf-settings "$@"
''', 0o755)
        write('tmp/flash/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/log\n', 0o755)
        with patch.dict(os.environ, PATH='/tmp/flash:/usr/sbin:/usr/bin:/sbin:/bin'):
            self.assertEqual(self.keep('boot'), (1, 'uf-keep: settings_read_failed file=system\n'
                                                     'uf-keep: tasks_restore_failed reason=settings_read\n'))
            self.assertEqual(self.keep('wireless'), (2, 'uf-keep: settings_read_failed file=wireless\n'))
            self.assertEqual(self.keep('failed')[0], 1)
        self.assertEqual((GUEST/'etc/crontabs/root').read_text(), schedule+'\n')
        for name, body in (('system', system), ('wireless', radio)):
            self.assertEqual((GUEST/'etc/config'/name).read_text(), body)
            self.assertEqual((GUEST/'etc/uf-keep'/name).read_bytes(), notes[name])
            self.assertFalse((GUEST/'tmp/uf-keep'/name).exists())
            self.assertIn('settings_read_failed file='+name, (flash/'log').read_text())
        self.assertNotIn('read error', (flash/'log').read_text())
        self.assertFalse((GUEST/'etc/uf-keep/failed').exists())
        self.assertFalse((flash/'given').exists())
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual(self.keep('wireless'), (0, ''))
        # A pending copy must survive a failed get even if the previous field was empty.
        (flash/'wireless').unlink()
        self.assertEqual(self.keep('wireless')[0], 1)
        self.assertEqual(self.keep('mark')[0], 0)
        (flash/'wireless').write_bytes(base64.b64encode(radio.encode()))
        write('etc/config/wireless', radio.replace("'6'", "'11'"))
        with patch.dict(os.environ, PATH='/tmp/flash:/usr/sbin:/usr/bin:/sbin:/bin'):
            self.assertEqual(self.keep('store'), (1, 'uf-keep: settings_read_failed file=wireless\n'))
        self.assertEqual(kept_text(flash/'wireless'), radio)
        self.assertEqual(self.keep('store')[0], 3)

    def test_keep_reference_failure(self):
        """Undo is still protected if the RAM copy of the last save could not be written."""
        name = "config system\n\toption hostname '{}'\n".format
        flash = self.keep_store(system=name('First'))
        work = GUEST/'tmp/uf-keep'
        self.assertEqual(self.keep('boot'), (0, ''))
        (work/'system.flash.new').mkdir()
        write('etc/config/system', name('Second'))
        self.assertIn('settings_reference_failed file=system', self.keep('store')[1])
        self.assertEqual(kept_text(flash/'system'), name('Second'))
        self.assertFalse((work/'system.flash').exists())
        (work/'system.flash.new').rmdir()
        (flash/'system').write_bytes(base64.b64encode(name('First').encode()))
        write('etc/config/system', name('Third'))
        self.assertEqual(self.keep('store')[0], 3)
        self.assertEqual(kept_text(flash/'system'), name('First'))
        self.assertEqual((work/'missed').read_text(), 'restart system\n')
        # A second undo restores the last known value and the next save repairs the mark.
        (flash/'system').write_bytes(base64.b64encode(name('Second').encode()))
        self.assertEqual(self.keep('store')[0], 0)
        self.assertEqual(kept_text(flash/'system'), name('Third'))
        self.assertEqual((work/'system.flash').read_bytes(), (flash/'system').read_bytes())

    def test_backup_local_settings(self):
        """A stale copy is not downloadable. An intentional restore can replace a larger local file."""
        first = "config system\n\toption hostname 'First'\n"
        large = "config system\n\toption hostname 'Second'\n\toption notes '" + 'x'*3100 + "'\n"
        flash = self.keep_store(system=first)
        page = '/admin/system/backup'
        self.assertEqual(self.keep('boot'), (0, ''))
        write('etc/config/system', large)
        self.assertIn('only in their own file', self.keep('store')[1])
        self.assertEqual(kept_text(flash/'system'), first)
        self.assertIn('too long for a backup', self.page(page))
        done, message, body = self.post(page, action='download', password='lab-only')
        self.assertFalse(done)
        self.assertIn('too long for a backup', message)
        self.assertNotIn('attachment;', body)
        body = 'UF-WIFI settings 1\nsystem=' + (flash/'system').read_text() + '\n'
        text = body + 'sha256=' + hashlib.sha256(body.encode()).hexdigest() + '\n'
        blocked = GUEST/'etc/uf-keep/system.restore'
        blocked.mkdir()
        self.assertIn('could not prepare', self.post(page, action='restore', sure='yes', file=text)[1])
        blocked.rmdir()
        self.assertTrue(self.post(page, action='restore', sure='yes', file=text)[0])
        write('etc/config/system', first + '# another edit\n')
        self.assertEqual(self.keep('store')[0], 3)
        write('etc/config/system', large)
        write('etc/crontabs/root', '# previous edit\n')
        shutil.rmtree(GUEST/'tmp/uf-keep')
        # Neither a failed install nor a stale crontab can consume this restore.
        for name, reason in (('etc/config/system.new', 'settings_install'), ('etc/crontabs/root.new', 'file_write')):
            blocked = GUEST/name
            blocked.mkdir()
            try:
                status, message = self.keep('boot')
                self.assertEqual(status, 1)
                self.assertIn('tasks_restore_failed reason=' + reason, message)
                self.assertEqual((GUEST/'etc/crontabs/root').read_text(), '# previous edit\n')
                self.assertEqual(kept_text(flash/'system'), first)
                self.assertEqual((GUEST/'etc/uf-keep/system').read_text(), 'restore\n')
            finally:
                blocked.rmdir()
            shutil.rmtree(GUEST/'tmp/uf-keep')
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual((GUEST/'etc/config/system').read_text(), first)
        self.assertEqual((GUEST/'etc/crontabs/root').read_text(), '')
        self.assertNotIn('too long for a backup', self.page(page))
        self.assertIn('system=' + (flash/'system').read_text(), self.post(page, action='download', password='lab-only')[2])

    def test_keep_mixed_notices(self):
        """Both kinds of unsaved changes must remain visible, including on a refused write."""
        first = "config system\n\toption hostname 'First'\n"
        radio = "config wifi-device 'radio0'\n\toption channel '{}'\n".format
        flash = self.keep_store(system=first, wireless=radio(1))
        write('etc/uf-files', 'none\n')
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual(self.keep('wireless'), (0, ''))
        (flash/'wireless').write_bytes(base64.b64encode(radio(6).encode()))
        write('etc/config/wireless', radio(11))
        (flash/'refuse').touch()
        for size, status in ((3100, 3), (1, 1)):
            write('etc/config/system', first + "\toption notes '" + 'x'*size + "'\n")
            self.assertEqual(self.keep('store')[0], status)
            self.assertEqual((GUEST/'tmp/uf-keep/missed').read_text(), 'system\nrestart wireless\n')
            page = self.page('/admin/system/admin')
            self.assertIn('change on System works now, but the router could not save it', page)
            self.assertIn('change on Wi-Fi works now, but was not saved', page)
        self.assertIn('Some changes have not been saved.', self.page('/admin/system/backup'))
        self.assertEqual(kept_text(flash/'system'), first)
        self.assertEqual(kept_text(flash/'wireless'), radio(6))

    def test_luci_read_error_keeps_language(self):
        """A failed get followed by a successful status is not a cleared preference."""
        from unittest.mock import patch
        path = GUEST/'etc/config/luci'
        work, note = GUEST/'tmp/uf-keep', GUEST/'etc/uf-keep/luci'
        self.addCleanup(write, 'etc/config/luci', path.read_bytes())
        for folder in (work, note.parent, GUEST/'rom/etc'):
            self.addCleanup(shutil.rmtree, folder, True)
        original = (OPENWRT/'panel/luci.conf').read_text()
        language = original.replace("option lang 'en'", "option lang 'pt_br'")
        self.assertNotEqual(language, original)
        code = base64.b64encode(language.encode()).decode()
        flash = self.store(luci=code)
        write('rom/etc/config/luci', original)
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual(path.read_text(), language)
        old = note.read_bytes()
        write('tmp/flash/uf-settings', '''#!/bin/sh
if [ "$*" = "get luci" ]; then
    echo 'uf-settings: The flash did not confirm the operation.' >&2
    exit 1
fi
exec /usr/bin/uf-settings "$@"
''', 0o755)
        write('tmp/flash/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/log\n', 0o755)
        pending = language + '# local edit\n'
        path.write_text(pending)
        failure = (1, 'uf-keep: settings_read_failed file=luci\n')
        with patch.dict(os.environ, PATH='/tmp/flash:/usr/sbin:/usr/bin:/sbin:/bin'):
            self.assertEqual(self.keep('store'), failure)
            self.assertEqual(self.keep('boot'), failure)
        self.assertEqual((flash/'log').read_text(), '-t uf-keep -p daemon.err settings_read_failed file=luci\n')
        self.assertEqual((path.read_text(), note.read_bytes()), (pending, old))
        self.assertFalse((work/'luci').exists())
        self.keep('store')
        self.assertFalse((flash/'given').exists())
        self.assertEqual((flash/'luci').read_text(), code)
        # An actual deletion still brings the image's own language back.
        (flash/'luci').unlink()
        self.assertEqual(self.keep('boot'), (0, ''))
        self.assertEqual(path.read_text(), original)
        self.assertFalse(note.exists())

    def test_retry_original_settings(self):
        """An interrupted return to the image defaults must be retried at the next boot."""
        flash = self.store()
        path = GUEST/'etc/config/system'
        note = GUEST/'etc/uf-keep/system'
        work = GUEST/'tmp/uf-keep'
        original = path.read_bytes()
        self.addCleanup(write, 'etc/config/system', original)
        for folder in (work, note.parent, GUEST/'rom/etc', GUEST/'etc/config/system.new'):
            self.addCleanup(shutil.rmtree, folder, True)
        changed = b"config system\n\toption hostname 'Saved'\n"
        (flash/'system').write_bytes(base64.b64encode(changed))
        self.keep('boot')
        self.assertEqual(path.read_bytes(), changed)
        old = note.read_bytes()
        (flash/'system').unlink()
        # The original cannot be read, then it cannot be installed.
        for attempt in range(2):
            if attempt:
                write('rom/etc/config/system', original)
                (GUEST/'etc/config/system.new').mkdir()
            self.keep('boot')
            self.assertEqual(path.read_bytes(), changed)
            self.assertEqual(note.read_bytes(), old)
            self.assertFalse((work/'system').exists())
            self.assertFalse((flash/'system').exists())
        (GUEST/'etc/config/system.new').rmdir()
        self.keep('boot')
        self.assertEqual(path.read_bytes(), original)
        self.assertFalse(note.exists())
        self.assertEqual((work/'system').read_bytes(), original)

    def test_settings_that_were_brought_back(self):
        """Undo, a restored copy and an erased flash change what the next start reads. A save of the files in use must not undo that."""
        flash = self.store()
        write('etc/config/wireless', (OPENWRT/'wifi/wireless').read_bytes())
        self.addCleanup(write, 'etc/config/system', (GUEST/'etc/config/system').read_bytes())
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-keep')
        self.addCleanup(shutil.rmtree, GUEST/'etc/uf-keep', True)
        name = "config system\n\toption hostname '{}'\n".format
        kept = lambda: base64.b64decode((flash/'system').read_text()).decode() if (flash/'system').exists() else ''
        def brought_back(text):
            (flash/'system').write_text(base64.b64encode(text.encode()).decode()) if text else (flash/'system').unlink()
        (flash/'system').write_text(base64.b64encode(name('Old').encode()).decode())
        self.keep('boot')
        write('etc/config/system', name('Oops'))
        self.assertEqual(self.keep('store')[0], 0)
        notice = 'works now, but was not saved. The router first needs a restart'
        for text in (name('Old'), ''):
            brought_back(text)
            # The same file again, which is not the one in flash, and a changed one.
            self.assertEqual(self.keep('store'), (0, ''))
            self.assertNotIn(notice, self.page('/admin/system/admin'))
            write('etc/config/system', name('New'))
            code, said = self.keep('store')
            self.assertEqual((code, 'wait for a restart' in said, kept()), (3, True, text))
            self.assertIn('change on System '+notice, self.page('/admin/system/admin'))
            # A second undo brings the values in use back, and then everything is as always.
            write('etc/config/system', name('Oops'))
            brought_back(name('Oops'))
            self.assertEqual(self.keep('store'), (0, ''))
            self.assertNotIn(notice, self.page('/admin/system/admin'))
        # Another file is not in the way of this one.
        self.assertEqual(self.keep('mark')[0], 0)
        brought_back(name('Old'))
        write('etc/config/wireless', "config wifi-device 'radio0'\n")
        self.assertEqual((self.keep('store'), kept()), ((0, 'uf-keep: saved wireless\n'), name('Old')))
        # The next start-up reads it, and saves again.
        self.keep('boot')
        self.assertEqual((GUEST/'etc/config/system').read_text(), name('Old'))
        write('etc/config/system', name('New'))
        self.assertEqual((self.keep('store')[0], kept()), (0, name('New')))
        # A flash that does not answer is no reason for a restart.
        write('etc/config/system', name('Newer'))
        (flash/'silent').touch()
        self.assertEqual(self.keep('store')[0], 1)
        (flash/'silent').unlink()
        self.assertEqual((self.keep('store')[0], kept()), (0, name('Newer')))

    def test_new_pages_need_a_session(self):
        cookie, type(self).cookie = self.cookie, ''
        self.addCleanup(setattr, type(self), 'cookie', cookie)
        for path in ('network/devices', 'network/forwards', 'system/backup', 'system/reboot'):
            for data in (None, {'token': 'x', 'action': 'download', 'password': 'lab-only'}):
                self.assertIn('Status: 403', self.page('/admin/'+path+('/apply' if data else ''), data), path)
        type(self).cookie = cookie
        for path in ('network/devices', 'network/forwards', 'system/backup', 'system/reboot'):
            self.assertRegex(self.page('/admin/'+path+'/apply', {'token': 'x', 'action': 'dns'}), 'Status: 403|Invalid', path)

    def test_ciphers(self):
        """A browser that prefers AES still gets the cipher that this CPU computes fast."""
        self.assertEqual(socket.if_nameindex(), [(1, 'lo')])
        for command in (['addr', 'add', '192.168.58.1/32', 'dev', 'lo'], ['link', 'set', 'lo', 'up']):
            sp.run(['ip', *command], check=True)
        self.run_guest('/usr/sbin/px5g', *'selfsigned -der -days 30 -newkey ec -pkeyopt ec_paramgen_curve:P-256 '
                       '-keyout /tmp/uf-luci/key -out /tmp/uf-luci/cert -subj /CN=lab'.split())
        script = (GUEST/'usr/libexec/uf-luci').read_text().replace('\\\n', '').replace('"', '').replace('$dir', '/tmp/uf-luci')
        server = sp.Popen(['/qemu', *next(line for line in script.splitlines() if line.startswith('exec ')).split()[1:]],
                          preexec_fn=enter)
        self.addCleanup(server.wait, 5)
        self.addCleanup(server.terminate)
        time.sleep(1.5)
        self.assertIsNone(server.poll())
        def offer(*options):
            done = sp.run(['openssl', 's_client', '-connect', '192.168.58.1:443', *options], stdin=sp.DEVNULL,
                          capture_output=True, text=True, timeout=10)
            return (re.search(r'^New, (TLSv1\.[23]), Cipher is (\S+)', done.stdout, re.M) or [None]*3)[2]
        aes = 'TLS_AES_128_GCM_SHA256'
        self.assertEqual(offer('-tls1_3', '-ciphersuites', aes+':TLS_CHACHA20_POLY1305_SHA256'), 'TLS_CHACHA20_POLY1305_SHA256')
        self.assertEqual(offer('-tls1_2'), 'ECDHE-ECDSA-CHACHA20-POLY1305')
        self.assertEqual(offer('-tls1_2', '-cipher', 'ECDHE-ECDSA-AES128-GCM-SHA256'), 'ECDHE-ECDSA-AES128-GCM-SHA256')
        self.assertIsNone(offer('-tls1_3', '-ciphersuites', aes))
        self.assertIsNone(offer('-ciphersuites', aes, '-cipher', 'ECDHE-ECDSA-AES128-GCM-SHA256'))


if __name__ == '__main__':
    unittest.main()
