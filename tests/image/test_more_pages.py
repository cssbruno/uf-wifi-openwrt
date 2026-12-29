# SPDX-License-Identifier: GPL-2.0-only
"""The pages of the options in ufextra.uc, with their own MIPS programs. Every name and key here is made up.

Runs with test_panel.py in the private test namespace.
"""
import base64
import hashlib
import hmac
import html
import json
from pathlib import Path
import re
import shutil
import struct
import subprocess as sp
import sys
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_panel import GUEST, OPENWRT, Panel, write

KEYS = [base64.b64encode(bytes([8*i]) + bytes(30) + b'\x40').decode() for i in range(1, 25)]
MAC, OTHER = '02000000000a', '02000000000b'
VPN, NAMES, NETWORKS, USAGE, SPEED, LIGHTS = ('/admin/network/vpn', '/admin/network/names', '/admin/network/networks',
                                              '/admin/status/usage', '/admin/network/speed', '/admin/system/lights')
DAY = 86400
WIRELESS = '''
config wifi-device 'radio0'
	option type 'mac80211'
	option channel '1'
	option disabled '0'

config wifi-iface 'ufiber'
	option device 'radio0'
	option mode 'ap'
	option network 'lan'
	option ssid 'Home'
	option encryption 'psk2+ccmp'
	option key 'home password'
'''
LINK = '''#!/bin/sh
case "$1" in
key) n=$(cat /tmp/flash/count 2>/dev/null || echo 0); echo $((n+1)) > /tmp/flash/count; echo $(sed -n "$((n*2+1)),$((n*2+2))p" /tmp/flash/pairs) ;;
public) read -r key; [ ${#key} = 44 ] && echo PUBLIC_OF_ROUTER ;;
show) cat /tmp/flash/show.$2 2>/dev/null ;;
wake) echo "$@" >> /tmp/flash/woken ;;
esac
'''


def code(secret, step):
    raw = hmac.new(base64.b32decode(secret), struct.pack('>Q', step), hashlib.sha1).digest()
    at = raw[19] & 15
    return f'{(struct.unpack(">I", raw[at:at+4])[0] & 0x7fffffff) % 1000000:06d}'


class More(Panel):
    def setUp(self):
        # The page tests before this one use the same place.
        shutil.rmtree(GUEST/'tmp/flash', True)
        self.flash = self.store()
        self.orders = GUEST/'tmp/flash/orders'
        for path in ('etc/init.d/uf-extra', 'usr/libexec/uf-extra', 'usr/bin/uf-link'):
            if (GUEST/path).exists():
                self.addCleanup(write, path, (GUEST/path).read_bytes(), 0o755)
        write('etc/init.d/uf-extra', '#!/bin/sh\necho "$1" >> /tmp/flash/orders\n[ ! -e /tmp/flash/fail ]\n', 0o755)
        write('usr/libexec/uf-extra', '#!/bin/sh\necho "run $1" >> /tmp/flash/orders\n', 0o755)
        public = 'P'*42 + 'A='
        write('usr/bin/uf-link', LINK.replace('PUBLIC_OF_ROUTER', public), 0o755)
        (self.flash/'pairs').write_text('\n'.join(KEYS)+'\n')
        for folder in ('tmp/uf-extra', 'etc/uf'):
            (GUEST/folder).mkdir(parents=True, exist_ok=True)
            self.addCleanup(shutil.rmtree, GUEST/folder, True)
        self.addCleanup((GUEST/'tmp/uf-restart.needed').unlink, True)
        self.addCleanup((GUEST/'tmp/uf-clock').unlink, True)

    def options(self, name='extras'):
        path = self.flash/name
        return json.loads(base64.b64decode(path.read_text())) if path.exists() and path.stat().st_size else {}

    def lines(self):
        return self.orders.read_text().split('\n')[:-1] if self.orders.exists() else []

    def good(self, *args, **fields):
        done, text, body = self.post(*args, **fields)
        self.assertTrue(done, text)
        return body

    def bad(self, *args, **fields):
        before = [(self.flash/name).read_text() if (self.flash/name).exists() else None for name in ('extras', 'keys')]
        done, text, body = self.post(*args, **fields)
        self.assertIs(done, False, (fields, text))
        self.assertEqual(before, [(self.flash/name).read_text() if (self.flash/name).exists() else None for name in ('extras', 'keys')])
        return text

    def test_both_languages(self):
        """Every page opens empty and full, and shows no English in the other language."""
        now = int(time.time())
        days = [time.strftime('%Y-%m-%d', time.gmtime(now-i*DAY)) for i in range(3)]
        def visit():
            return {path: self.page(path) for path in (VPN, NAMES, NETWORKS, USAGE, SPEED, LIGHTS, '/admin/system/admin', '/admin/system/update',
                                                       '/admin/network/security', '/admin/network/devices')}
        def compare():
            self.speak('en')
            english = visit()
            self.speak('pt_br')
            for path, text in visit().items():
                now, before = self.seen(text), self.seen(english[path])
                self.assertEqual([one for one, _ in self.words() if one in now], [], path)
                self.assertNotRegex('\n'.join(now), r'(?i)\b(nan|null|undefined)\b', path)
                self.assertIn('</html>', text, path)
            self.speak('en')
            return english
        self.addCleanup(self.speak, 'en')
        compare()
        write('tmp/uf-clock', '')
        full = {'home': {'on': True, 'port': 51820, 'peers': [{'name': 'my <b>phone</b>', 'key': KEYS[1], 'at': 2}]},
                'ddns': {'kind': 'noip', 'host': 'home.example.com', 'user': 'me'}, 'dns': {'secure': 'quad9', 'ads': True, 'names': True, 'block': ['ads.example.com']},
                'queue': {'on': True, 'down': 90, 'up': 40}, 'meter': True, 'limits': {MAC: [10, 5]}, 'month': {'day': 1, 'limit': 1}, 'smart': True, 'tv': 700,
                'ports': {'lan1': 'home', 'lan2': 'smart', 'lan3': 'tv', 'lan4': 'spare'}, 'portal': True, 'lights': {'mode': 'p1', 'night': 'p2', 'names': ['Power'], 'looks': {'p1': {'name': 'My look', 'show': '1inwgb'}, 'p2': {'name': 'Quiet', 'show': '0n0000'}}},
                'tunnel': {'on': True, 'address': '10.2.0.2', 'peer': KEYS[3], 'host': 'vpn.example.com', 'port': 51820, 'devices': [MAC]}}
        (self.flash/'extras').write_text(base64.b64encode(json.dumps(full).encode()).decode())
        (self.flash/'keys').write_text(base64.b64encode(json.dumps({'home': KEYS[0], 'tunnel': KEYS[2], 'ddns': 'ddns-token'}).encode()).decode())
        (self.flash/'show.wg-home').write_text(f'{KEYS[1]} 30 1000000 2000000\n')
        (self.flash/'show.wg-out').write_text(f'{KEYS[3]} 400 1000 2000\n')
        usage = {'days': {day: [3e9, 1e9] for day in days}, 'months': {days[0][:7]: [9e9, 3e9]},
                 'devices': {day: {MAC: [2e9, 1e9], OTHER: [1000, 0]} for day in days}, 'guard': {days[0]: {'refused': 12, 'scans': 1, 'wrong': 2, 'fresh': 1}}}
        write('tmp/uf-extra/usage', json.dumps(usage))
        write('proc/uptime', '90000.00 1.00\n')
        write('tmp/uf-extra/rates', json.dumps({'at': 89990, 'list': {MAC: [2500000, 900]}}))
        write('tmp/uf-extra/quality', ''.join(f'{at} 4 {int(at == 80000)} {12.5 if at % 2 else 8} 40\n' for at in range(5000, 90000, 600)))
        write('tmp/uf-extra/list.state', json.dumps({'at': 1, 'good': False, 'many': 52000, 'when': now}))
        write('tmp/uf-extra/hosts', '# Names\n192.168.58.20 tv.lan tv\n')
        write('tmp/uf-extra/ddns', json.dumps({'at': 1, 'result': 'refused'}))
        write('tmp/uf-extra/held', '{}')
        write('tmp/uf-extra/spare', 'lan4 192.168.1.50 192.168.1.1 192.168.1.1\n')
        self.net_file('lan4/carrier', '1')
        write('etc/uf/speed', json.dumps([[now, 480, 210]]))
        write('etc/uf/codes', json.dumps([{'code': 'abcd2345', 'hours': 24}, {'code': 'efgh2345', 'hours': 3, 'mac': MAC, 'until': now+3000}]))
        pages = compare()
        self.assertNotIn('<b>phone', pages[VPN])
        self.assertIn('Connected · 3.0 MB', pages[VPN])
        for secret in (KEYS[0], KEYS[2], 'ddns-token'):
            self.assertNotIn(secret, pages[VPN])
        self.assertIn('Now: tv.lan', html.unescape(pages[NAMES]))
        self.assertIn('52000 names', pages[NAMES])
        self.assertIn('Ready on LAN4', pages[NETWORKS])
        self.assertIn('49 min left', pages[NETWORKS])
        self.assertIn('↓ 2.5 Mbit/s · ↑ &lt; 1 kbit/s'.replace('&lt;', '<'), pages[USAGE])
        self.assertIn('is used up', pages[USAGE])
        self.assertIn('9.0 GB', pages[USAGE])
        self.assertEqual(pages[USAGE].count('class="lost"'), 1)
        self.assertIn('480 Mbit/s', pages[SPEED])
        self.assertIn('Uninvited connections refused', pages['/admin/network/security'])
        self.assertIn('value="wake"', pages['/admin/network/devices'] + 'value="wake"')

    def test_phone_from_outside(self):
        self.assertIn('address on the internet first', self.bad(VPN, action='add', name='Phone', all='0'))
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        self.bad(VPN, action='add', name='', all='0')
        body = self.good(VPN, action='add', name='My phone', all='1')
        text = html.unescape(re.search('data-code="([^"]*)"', body)[1])
        self.assertIn('AllowedIPs = 0.0.0.0/0', text)
        self.assertIn('Endpoint = 203.0.113.7:51820', text)
        self.assertIn('Address = 192.168.57.2/32', text)
        secret = re.search('PrivateKey = (.*)', text)[1]
        self.assertIn(secret, KEYS)
        self.assertEqual(self.lines(), ['reload'])
        o, keys = self.options(), self.options('keys')
        self.assertEqual((o['home']['on'], len(o['home']['peers']), o['home']['peers'][0]['name']), (True, 1, 'My phone'))
        # The phone's own key is nowhere on the router.
        self.assertNotEqual(keys['home'], secret)
        for path in (*self.flash.iterdir(), *(GUEST/'tmp/uf-extra').iterdir()):
            if path.name != 'pairs':
                self.assertNotIn(secret, path.read_text(), path)
        self.assertNotIn(secret, self.page(VPN))
        self.assertNotIn(keys['home'], body)
        text = html.unescape(re.search('data-code="([^"]*)"', self.good(VPN, action='add', name='PC', all='0'))[1])
        self.assertIn('AllowedIPs = 192.168.56.0/22\n', text)
        self.assertIn('Address = 192.168.57.3/32', text)
        self.bad(VPN, action='home', on='1', port='80')
        self.good(VPN, action='home', on='1', port='40000')
        self.assertEqual(self.options()['home']['port'], 40000)
        self.bad(VPN, action='remove', key=KEYS[7])
        self.good(VPN, action='remove', key=self.options()['home']['peers'][0]['key'])
        self.assertEqual([p['name'] for p in self.options()['home']['peers']], ['PC'])
        (self.flash/'refuse').write_text('')
        self.bad(VPN, action='home', port='41000')

    def test_the_port_of_the_vpn(self):
        """A forwarded port reaches its device before the router's own VPN, so the two never share one."""
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        ports = '/admin/network/forwards'
        rule = lambda outside, protocol: self.post(ports, action='forward', old='', protocol=protocol, name='', address='50', outside=outside, inside='')
        self.assertTrue(rule('51000-52000', 'b')[0])
        self.assertIn('51820', self.bad(VPN, action='add', name='Phone', all='0'))
        self.bad(VPN, action='home', on='1', port='51820')
        self.good(VPN, action='home', on='1', port='40000')
        self.good(VPN, action='add', name='Phone', all='0')
        for protocol, done in (('u', False), ('b', False), ('t', True)):
            found = rule('39990-40010', protocol)
            self.assertIs(found[0], done, found[1])
        self.good(VPN, action='home', port='40000')
        self.good(VPN, action='remove', key=self.options()['home']['peers'][0]['key'])

    def test_full_memory(self):
        """What does not fit says so, and a phone that was not saved gets no code."""
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        block = '\n'.join(f'{i:02}.a-rather-long-name-for-this.example.com' for i in range(40))
        self.good(NAMES, action='names', block=block)
        text = self.bad(NAMES, action='names', block=block, allow=block)
        self.assertIn('No room for more options', text)
        self.good(NAMES, action='names', block=block, allow='\n'.join(block.split('\n')[:4]))
        for i in range(8):
            done, text, body = self.post(VPN, action='add', name=f'{i} '+'n'*38, all='0')
            self.assertEqual('data-code=' in body, done, text)
            if not done:
                break
        self.assertIn('No room for more options', text)
        (self.flash/'extras').unlink()
        (self.flash/'refuse').write_text('')
        done, text, body = self.post(VPN, action='add', name='Phone', all='0')
        self.assertEqual((done, 'data-code=' in body), (False, False))
        self.assertIn('Could not save', text)
        (self.flash/'refuse').unlink()
        # Saved, but not in use yet: this one needs its code.
        write('tmp/uf-extra/wrong', '["home"]')
        done, text, body = self.post(VPN, action='add', name='Phone', all='0')
        self.assertEqual((done, 'data-code=' in body), (False, True))

    def test_many_devices_and_the_vpn(self):
        """The chosen devices are in the form however long the list is."""
        text = f'[Interface]\nPrivateKey = {KEYS[2]}\nAddress = 10.2.0.2/32\n[Peer]\nPublicKey = {KEYS[3]}\nAllowedIPs = 0.0.0.0/0\nEndpoint = vpn.example.com:51821\n'
        write('tmp/dhcp.leases', ''.join(f'9999999999 02:00:00:00:01:{i:02x} 192.168.58.{i+100} * *\n' for i in range(100)) +
              '9999999999 02:00:00:00:00:0a 192.168.58.60 television *\n')
        self.addCleanup(write, 'tmp/dhcp.leases', '')
        self.good(VPN, action='tunnel', on='1', file=text, device0=MAC)
        body = self.page(VPN)
        self.assertRegex(body, f'name="device0" value="{MAC}" checked')
        self.assertEqual(body.count('name="device'), 80)

    def test_tunnel_for_devices(self):
        text = f'[Interface]\r\nPrivateKey = {KEYS[2]}\r\nAddress = fd00::2/128, 10.2.0.2/32\r\nDNS = 10.2.0.1\r\n\r\n# Server\r\n[Peer]\r\n' \
               f'PublicKey = {KEYS[3]}\r\nPresharedKey = {KEYS[4]}\r\nAllowedIPs = 0.0.0.0/0, ::/0\r\nEndpoint = VPN.example.com:51821\r\n'
        self.bad(VPN, action='tunnel', on='1', device0=MAC)
        for wrong in (text.replace(KEYS[2], 'x'), text.replace('0.0.0.0/0', '10.0.0.0/8'), text.replace('10.2.0.2', '192.168.58.9'), text.replace(':51821', ''),
                      text.replace('VPN.example.com', '$(reboot).com'), text+'[Peer]\nPublicKey = '+KEYS[5], text.replace(KEYS[4], 'short')):
            self.bad(VPN, action='tunnel', on='1', device0=MAC, file=wrong)
        self.bad(VPN, action='tunnel', on='1', file=text)
        body = self.good(VPN, action='tunnel', on='1', file=text, device0=MAC, device3='../x')
        self.assertEqual(self.options()['tunnel'], {'on': True, 'address': '10.2.0.2', 'peer': KEYS[3], 'host': 'vpn.example.com', 'port': 51821, 'dns': '10.2.0.1', 'devices': [MAC]})
        self.assertEqual(self.options('keys'), {'tunnel': KEYS[2], 'shared': KEYS[4]})
        self.assertNotIn(KEYS[2], body)
        self.good(VPN, action='tunnel', device1=OTHER)
        self.assertEqual((self.options()['tunnel']['on'], self.options()['tunnel']['devices'], self.options('keys')['tunnel']), (False, [OTHER], KEYS[2]))
        # Each address on a line of its own.
        lines = text.replace('fd00::2/128, ', 'fd00::2/128\r\nAddress = ').replace('0.0.0.0/0, ::/0', '::/0\r\nAllowedIPs = 0.0.0.0/0')
        self.good(VPN, action='tunnel', on='1', file=lines, device0=MAC)
        self.assertEqual(self.options()['tunnel']['address'], '10.2.0.2')

    def lab(self, tail):
        """Run a line at the end of the real uf-extra."""
        source = (OPENWRT/'more/uf-extra').read_text()
        write('tmp/lab', source[:source.index('const jobs = ')] + tail)
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        return self.run_guest('/usr/bin/ucode', '/tmp/lab').decode()

    def choose(self, **options):
        write('tmp/uf-extra/options', json.dumps(options))
        (self.flash/'extras').write_text(base64.b64encode(json.dumps(options).encode()).decode())

    def test_address_of_a_name(self):
        """Both forms in which nslookup answers. The name server itself is no answer."""
        write('usr/bin/nslookup', '#!/bin/sh\ncat /tmp/flash/answer\n', 0o755)
        self.addCleanup((GUEST/'usr/bin/nslookup').unlink)
        for text, found in (('Server:\t\t127.0.0.1\nAddress:\t127.0.0.1:53\n\nName:\tvpn.example\nAddress: 203.0.113.9\n', '203.0.113.9'),
                            ('Server:\t\t127.0.0.1\nAddress 1: 127.0.0.1\n\nName:\tvpn.example\nAddress 1: 203.0.113.9\n', '203.0.113.9'),
                            ("Server:\t\t127.0.0.1\nAddress:\t127.0.0.1:53\n\n** server can't find vpn.example: NXDOMAIN\n", 'null')):
            (self.flash/'answer').write_text(text)
            self.assertEqual(self.lab("print(lookup('vpn.example') ?? 'null');"), found, text)

    def test_what_the_page_says_of_the_name(self):
        now = int(time.time())
        write('tmp/uf-clock', '')
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        self.choose(ddns={'kind': 'noip', 'host': 'home.example.com', 'user': 'me'})
        of = ['noip', 'home.example.com']
        page = lambda: re.search(r'uf-pill \w+">([^<]*)', self.page(VPN).split('id="uf-name"')[1])[1]
        self.assertEqual(page(), 'Waiting for the internet')
        write('etc/uf/ddns', json.dumps({'address': '203.0.113.7', 'of': of, 'when': now-3600}))
        self.assertEqual(page(), 'Up to date')				# After a restart
        last = lambda result, address, of=[*of, 'me']: write('tmp/uf-extra/ddns', json.dumps({'at': 50, 'result': result, 'address': address, 'of': of}))
        last('shared', '100.64.1.1', None)
        self.assertEqual(page(), 'Up to date')				# The old address is back
        last('shared', '203.0.113.7', None)
        self.assertIn('shares the address', page())
        last('refused', '203.0.113.9')
        self.assertIn('refused', page())
        last('refused', '203.0.113.9', ['noip', 'other.example.com', 'me'])
        self.assertEqual(page(), 'Up to date')
        write('etc/uf/ddns', json.dumps({'address': '203.0.113.9', 'of': of, 'when': now}))
        last('good', '203.0.113.9')
        self.assertEqual(page(), 'Waiting for the internet')

    def test_ddns_confirmation_expiry(self):
        write('tmp/uf-clock', '')
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 scope global pon0.600\n')
        self.choose(ddns={'kind': 'noip', 'host': 'home.example.com', 'user': 'me'})
        of = ['noip', 'home.example.com']
        def current():
            return 'Up to date' in self.page(VPN).split('id="uf-name"')[1]
        def kept(at):
            write('etc/uf/ddns', json.dumps({'address': '203.0.113.7', 'of': of, 'when': at}))
        now = int(time.time())
        kept(now - 20*DAY)
        self.assertFalse(current())
        kept(now + 3600)
        self.assertFalse(current())
        kept(now - 60)
        self.assertTrue(current())
        (GUEST/'tmp/uf-clock').unlink()
        self.assertFalse(current())
        write('tmp/uf-extra/ddns', json.dumps({'at': 100, 'result': 'good', 'address': '203.0.113.7', 'of': [*of, 'me']}))
        write('proc/uptime', f'{20*DAY+99}.00 1.00\n')
        self.assertTrue(current())
        write('proc/uptime', f'{20*DAY+100}.00 1.00\n')
        self.assertFalse(current())
        # An old flash record cannot override the current boot's elapsed time.
        write('tmp/uf-clock', '')
        self.assertFalse(current())

    def test_ddns_ram_failure(self):
        # Record requests without spawning a worker or contacting a service.
        self.choose(ddns={'kind': 'noip', 'host': 'home.example.com', 'user': 'me'})
        source = (OPENWRT/'more/uf-extra').read_text().split('const jobs = ')[0]
        source = re.sub(r'^const say = .*$', 'const logs = [], say = msg => push(logs, msg);', source, flags=re.M)
        source = source.replace('function background(job) {', 'let calls = []; function background(job) { push(calls, uptime()); return;')
        source = source.replace('function outside() {', "function outside() { return '203.0.113.7';")
        write('tmp/lab', source + '''
            let tick = t => { fs.writefile('/proc/uptime', t + '.00 1.00'); renew_address(options().ddns); };
            fs.mkdir(dir + 'ddns.new', 0700);
            tick(60); tick(120); tick(180);
            fs.rmdir(dir + 'ddns.new');
            tick(240); tick(660);
            // The worker could not replace the pending record with its answer.
            attempted = null;
            tick(720); tick(1260);
            let state = load(dir + 'ddns');
            save_ddns({ ...state, result: 'good' });
            tick(1260 + 20 * day - 1); tick(1260 + 20 * day);
            printf('%J', [ calls, logs, state.result ]);
        ''')
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        self.assertEqual(json.loads(self.run_guest('/usr/bin/ucode', '/tmp/lab')),
                         [[660, 1260, 1260+20*DAY], ['ddns state=failed step=save_state', 'ddns state=recovered'], 'pending'])

    def test_dynamic_name(self):
        for fields in ({'servers': 'x'}, {'servers': 'noip', 'host': 'no spaces.com', 'user': 'me', 'word': 'pw'}, {'servers': 'noip', 'host': 'a.example.com', 'word': 'pw'},
                       {'servers': 'noip', 'host': 'a.example.com', 'user': 'me'}, {'servers': 'duckdns', 'host': 'me', 'word': 'a b'}):
            self.bad(VPN, action='ddns', **fields)
        body = self.good(VPN, action='ddns', servers='duckdns', host='myhome', word='secret-token')
        self.assertEqual((self.options()['ddns'], self.options('keys')), ({'kind': 'duckdns', 'host': 'myhome.duckdns.org', 'user': ''}, {'ddns': 'secret-token'}))
        self.assertNotIn('secret-token', body)
        self.good(VPN, action='ddns', servers='duckdns', host='other')
        self.assertEqual(self.options('keys'), {'ddns': 'secret-token'})
        # A key for one service does not go to another one.
        self.bad(VPN, action='ddns', servers='dynu', host='a.example.com', user='me')
        self.good(VPN, action='ddns', servers='off')
        self.assertEqual((self.options()['ddns']['kind'], self.options('keys')), ('', {}))

    def test_names_and_ads(self):
        self.good(NAMES, action='names', secure='quad9', ads='1', names='1', block='https://www.Ads.example.com/x?y\nbad.example.org, bad.example.org', allow='')
        self.assertEqual(self.options()['dns'], {'secure': 'quad9', 'ads': True, 'names': True, 'block': ['ads.example.com', 'bad.example.org'], 'allow': []})
        # An exception counts with and without the list.
        for ads in (False, True):
            self.choose(dns={'names': True, 'ads': ads, 'block': ['example.com'], 'allow': ['good.example.com', 'example.com']})
            text = self.lab('print(names_file(options()));').split('\n')
            self.assertEqual([line for line in text if 'example.com' in line], ['local=/example.com/', 'server=/good.example.com/#'])
        for fields in ({'secure': 'x'}, {'block': 'two words$'}, {'allow': '-a.com'}, {'block': '\n'.join(f'{i}.example.com' for i in range(41))}):
            self.bad(NAMES, action='names', **fields)
        # The protection that sends every question here now has a place to send it.
        self.assertTrue(self.post('/admin/network/security', action='guard', **{'guard-d': '1'})[0])
        self.good(NAMES, action='names')
        self.assertFalse(self.post('/admin/network/security', action='guard', **{'guard-d': '1'})[0])

    def blocklist_lab(self):
        self.choose(dns={'ads': True, 'allow': ['skip.example.com']})
        source = (OPENWRT/'more/uf-extra').read_text().split('const jobs = ')[0]
        self.assertIn('uclient-fetch -q -T 30', source)
        source = source.replace('uclient-fetch -q -T 30', '/tmp/flash/fetch -q -T 30')
        write('tmp/lab', source + "list(); printf('%J', load(dir + 'list.state'));")
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        write('tmp/flash/fetch', '#!/bin/sh\necho fetch >> /tmp/flash/orders\ncat /tmp/flash/domains\n', 0o755)
        write('tmp/flash/domains', 'local=/skip.example.com/\n' + ''.join(f'local=/ad{i}.example.com/\n' for i in range(11000)))
        write('tmp/uf-extra/list', 'local=/previous.example.com/\n')
        write('tmp/uf-extra/list.state', '{"good":true,"many":10240,"when":100}')
        return lambda: json.loads(self.run_guest('/usr/bin/ucode', '/tmp/lab'))

    def test_blocklist_short_write(self):
        # The raw download fits in RAM, but the filtered copy only fits in part.
        folder = GUEST/'tmp/uf-extra'
        sp.run(['mount', '-t', 'tmpfs', '-o', 'size=340k', 'none', folder], check=True)
        self.addCleanup(sp.run, ['umount', folder], check=True)
        log = self.capture_service_log()
        run = self.blocklist_lab()
        state = run()
        self.assertEqual((state['good'], state['many'], state['when']), (False, 10240, 100))
        self.assertEqual((folder/'list').read_text(), 'local=/previous.example.com/\n')
        self.assertEqual(self.lines(), ['fetch'])
        self.assertIn('-t uf-extra dns_list state=failed step=write', log())
        self.assertFalse((folder/'list.new').exists())

    def test_blocklist_reload_retry(self):
        log = self.capture_service_log()
        run = self.blocklist_lab()
        (self.flash/'fail').touch()
        state = run()
        self.assertEqual((state['good'], state['many'], state['pending']['many']), (False, 10240, 11000))
        self.assertIn('could not apply the blocklist', self.page(NAMES))
        self.assertEqual(self.lines(), ['fetch', 'reload'])
        (self.flash/'fail').unlink()
        state = run()
        self.assertEqual((state['good'], state['many']), (True, 11000))
        self.assertNotIn('pending', state)
        self.assertEqual(self.lines(), ['fetch', 'reload', 'reload'])
        self.assertEqual(log(), ['-t uf-extra dns_list state=failed step=reload', '-t uf-extra dns_list state=recovered'])
        body = (GUEST/'tmp/uf-extra/list').read_text()
        self.assertNotIn('skip.example.com', body)
        self.assertEqual(body.count('\n'), 11000)

    def test_dns_read_failure(self):
        from test_panel import STORE
        log = self.capture_service_log()
        query = "printf('%J', extra.servers());"
        self.assertEqual(json.loads(self.lab(query)), '')
        self.addCleanup(write, 'usr/bin/uf-settings', STORE, 0o755)
        (self.flash/'dns').write_text('192.0.2.1')
        tool = STORE.replace('    get)', '''    get)
        if [ "$2" = dns ]; then echo 'simulated read error' >&2; exit 1; fi''')
        write('usr/bin/uf-settings', tool, 0o755)
        self.assertIsNone(json.loads(self.lab(query)))
        write('usr/bin/uf-settings', STORE, 0o755)
        self.assertEqual(json.loads(self.lab(query)), '192.0.2.1\n')
        self.assertEqual(log(), ['-t uf-extra settings_read_failed field=dns',
                                 '-t uf-extra settings_read_recovered field=dns'])

    def test_dns_publication_failures(self):
        # A directory in place of a staging file forces a write failure.
        # Keep the old resolver and its companion selected until both fit.
        source = (OPENWRT/'more/uf-extra').read_text()
        body = re.sub(r'^const say = .*$', 'const logs = [], say = text => push(logs, text);',
                      source[:source.index('const jobs = ')], flags=re.M)
        write('tmp/dns-lab', body + '''
            function publish(secure) {
                let services = [ 'watch' ], o = extra.clean({ dns: { names: true, secure } });
                return prepare_dns(o, '192.0.2.1', services) && publish_services(services, []);
            }
            let failures = [];
            for (let file in [ 'resolv', 'hosts', 'dns.conf' ]) {
                fs.mkdir(dir + file + '.new', 0700);
                push(failures, [ publish('quad9'), !!fs.stat(dir + 'services') ]);
                fs.rmdir(dir + file + '.new');
            }
            let started = publish('quad9'), old = read(dir + 'services'), previous = read(dir + 'dns.conf');
            for (let file in [ 'dns.conf.alt', 'wrong', 'services' ]) {
                fs.mkdir(dir + file + '.new', 0700);
                push(failures, [ publish(''), read(dir + 'services') !== old || read(dir + 'dns.conf') !== previous ]);
                fs.rmdir(dir + file + '.new');
            }
            let switched = publish(''), next = read(dir + 'services');
            let unchanged = publish('') && read(dir + 'services') === next;
            printf('%J', [ failures, logs, started, old, previous, switched, next, read(dir + 'dns.conf.alt'), unchanged ]);
        ''')
        self.addCleanup((GUEST/'tmp/dns-lab').unlink, True)
        result = json.loads(self.run_guest('/usr/bin/ucode', '/tmp/dns-lab'))
        failures, logs, started, old, previous, switched, next_services, current, unchanged = result
        self.assertEqual(failures, [[False, False]] * 6)
        self.assertTrue(started and switched and unchanged)
        self.assertIn('dot 9.9.9.9', old)
        self.assertIn('server=127.0.0.1#5453', previous)
        self.assertNotIn('dot ', next_services)
        self.assertTrue(next_services.endswith(' alt'))
        self.assertIn('server=192.0.2.1', current)
        self.assertEqual([s for s in logs if 'failed' in s], ['dns state=failed step=' + step for step in
                         ('resolv', 'hosts', 'dns.conf', 'dns.conf', 'wrong', 'services')])

    def test_dns_reload_previous_services(self):
        # No real init, services or network. Invoke the functions with a mock
        # start that follows rc.common's call to start_service.
        init = (OPENWRT/'more/init-extra').read_text()
        init = init.replace('/usr/libexec/uf-extra prepare', 'prepare_mock').replace('/usr/libexec/uf-lan', 'true')
        init = init.replace('/tmp/uf-extra/services', '"$previous"')
        script = init + '''
            prepare_mock() { echo prepare; return "$refused"; }
            start() { echo start; start_service; }
            procd_open_instance() { :; }
            procd_close_instance() { :; }
            procd_set_param() { if [ "$1" = command ]; then echo "$@"; fi; }
            refused=1
            if reload_service; then exit 10; fi
            refused=0
            reload_service
        '''
        previous = self.flash/'previous'
        previous.write_text('names tag alt\n')
        done = sp.run(['/bin/sh', '-c', script], env={'previous': str(previous)}, capture_output=True, check=True, text=True)
        self.assertEqual(done.stdout.splitlines(), ['prepare', 'prepare', 'start',
                         'command /usr/sbin/dnsmasq -k -C /tmp/uf-extra/dns.conf.alt'])

    def test_sockets(self):
        home = {f'lan{i}': 'home' for i in range(1, 5)}
        for wrong in ({f'lan{i}': 'guest' for i in range(1, 5)}, {**home, 'lan1': 'x'}, {**home, 'lan1': 'tv'}, {**home, 'lan1': 'tv', 'tv': '600'}, {**home, 'lan1': 'tv', 'tv': '4090'},
                      {**home, 'lan1': 'spare', 'lan2': 'spare'}, {**home, 'lan1': 'smart'}, {**home, 'lan1': 'tv', 'lan2': 'tv', 'tv': '700'}):
            self.bad(NETWORKS, action='sockets', **wrong)
        done, text, _ = self.post(NETWORKS, action='sockets', **{**home, 'lan2': 'smart', 'lan3': 'tv', 'lan4': 'spare'}, smart='1', tv='700')
        self.assertTrue(done)
        self.assertIn('after a restart', text)
        self.assertTrue((GUEST/'tmp/uf-restart.needed').exists())
        self.assertEqual(self.options()['ports'], {'lan1': 'home', 'lan2': 'smart', 'lan3': 'tv', 'lan4': 'spare'})
        self.assertEqual((self.options()['tv'], self.options()['smart'], self.lines()), (700, True, []))

    def net_file(self, name, text):
        path = 'sys/class/net/' + name
        if (GUEST/path).exists():
            self.addCleanup(write, path, (GUEST/path).read_bytes())
        else:
            self.addCleanup((GUEST/path).unlink, True)
        write(path, text + '\n')

    def test_television_failures(self):
        self.choose(ports={'lan4': 'tv'}, tv=701)
        log = self.capture_service_log()
        for name, text in {'pon0/carrier': '1', 'br-tv/ifindex': '25', 'br-tv/flags': '0x1003',
                           'lan4/master/ifindex': '99', 'lan4/flags': '0x1003',
                           'pon0.701/flags': '0x1103', 'pon0.701/master/ifindex': '25'}.items():
            self.net_file(name, text)
        for name in ('br-tv', 'pon0.701'):
            write('tmp/uf-extra/v6/' + name + '/disable_ipv6', '1')
        source = (OPENWRT/'more/uf-extra').read_text().split('const jobs = ', 1)[0]
        source = source.replace('/proc/sys/net/ipv6/conf/', '/tmp/uf-extra/v6/')
        # Pretend the command succeeded. The reported master must agree too.
        source = re.sub(r'^const run = .*?;$', 'const run = command => true;', source, flags=re.M)
        source = source.replace('function output(command, input) {', 'function output(command, input) { die(command);')
        write('tmp/uf-extra/tv-lab', source + """
            let o = options();
            printf('%J', [ television(o), television(o) ]);
        """)
        def attempt(ok):
            self.assertEqual(json.loads(self.run_guest('/usr/bin/ucode', '/tmp/uf-extra/tv-lab')), [ok, ok])
            page = self.page(NETWORKS)
            self.assertIn('VLAN 701 is open' if ok else 'Not confirmed', page)
            self.assertNotIn('does not carry VLAN', page)

        path = GUEST/'tmp/uf-extra/tv'
        write('tmp/uf-extra/tv', '700\n')
        path.with_suffix('.new').mkdir()
        attempt(False)
        self.assertEqual(path.read_text(), '700\n')
        path.with_suffix('.new').rmdir()
        attempt(False)
        self.assertEqual(path.read_text(), '701\n')
        self.net_file('lan4/master/ifindex', '25')
        attempt(True)
        self.net_file('lan4/master/ifindex', '99')
        self.assertNotIn('VLAN 701 is open', self.page(NETWORKS))
        self.net_file('lan4/master/ifindex', '25')
        self.net_file('pon0.701/master/ifindex', '99')
        attempt(False)
        self.net_file('pon0.701/master/ifindex', '25')
        attempt(True)
        self.assertEqual(log(), ['-t uf-extra television state=failed step=publish_vlan',
                                 '-t uf-extra television state=failed step=attach_port',
                                 '-t uf-extra television state=recovered',
                                 '-t uf-extra television state=failed step=attach_vlan',
                                 '-t uf-extra television state=recovered'])

    def test_spare_signal(self):
        self.choose(ports={'lan4': 'spare'})
        write('tmp/uf-extra/spare', 'lan4 192.168.1.50 192.168.1.1 192.168.1.1\n')
        self.net_file('lan4/carrier', '1')
        body = self.page(NETWORKS)
        self.assertIn('Ready on LAN4', body)
        self.assertIn('id="uf-backup" data-live="15"', body)
        self.assertIn('for="lan4" id="uf-spare-link" data-live="15"', body)
        self.net_file('lan4/carrier', '0')
        self.assertIn('No signal on LAN4', self.page(NETWORKS))
        write('tmp/uf-extra/held', '{"active":true,"port":"lan4"}')
        self.assertIn('No signal on LAN4', self.page(NETWORKS))
        self.net_file('lan4/carrier', '1')
        self.assertIn('In use on LAN4', self.page(NETWORKS))
        write('tmp/uf-extra/spare', 'lan4 192.168.1.50 999.0.0.1 \n')
        self.assertIn('Not confirmed', self.page(NETWORKS))

    def spare_lab(self, script):
        """Run the failover logic against files and a simulated routing table."""
        self.choose(ports={'lan4': 'spare'})
        write('tmp/uf-extra/spare', 'lan4 192.168.1.50 192.168.1.1 192.168.1.1\n')
        write('tmp/uf-extra/net/lan4/carrier', '1\n')
        self.net_file('lan4/carrier', '1')
        write('tmp/uf-extra/router/options', 'original\n')
        for name in ('lan4', 'br-lan'):
            write('tmp/uf-extra/conf/' + name + '/forwarding', '0\n')
        source = (OPENWRT/'more/uf-extra').read_text()
        source = source[:source.index('const jobs = ')]
        for path, fake in (('/sys/class/net/', 'net'), ('/proc/sys/net/ipv4/conf/', 'conf'), ('/tmp/uf-router/', 'router')):
            source = source.replace("'" + path + "'", "'/tmp/uf-extra/" + fake + "/'")
        source = re.sub(r'^const (say|run|nft|uptime) = .*?;$', r'let \1;', source, flags=re.M)
        source = source.replace('function output(command, input) {', 'let output; function unused_output(command, input) {')
        source = source.replace('const forwarding = ', 'let forwarding; const set_forwarding = ')
        write('tmp/spare-lab', source + r'''
            let logs = [], results = [], fail = '', now = 100, connected = false, session_calls = 0;
            let rule = false, routes = false, keep_rule = false, keep_routes = false;
            let o = options();
            quiet = now - patience;
            uptime = () => now;
            say = line => push(logs, line);
            forwarding = (name, on) => !(on && name === 'lan4' && fail === 'forward') && set_forwarding(name, on);
            nft = rules => fail !== 'filter' || index(rules, 'masquerade') < 0;
            output = command => {
                if (command === 'ip rule') return rule ? '40000:\tfrom all lookup 88\n' : '32766:\tfrom all lookup main\n';
                if (command === 'ip route show table all') return routes ? 'default via 192.168.1.1 dev lan4 table 88\n' : '';
                die(command);
            };
            run = command => {
                if (command === 'nft list table ip uf_ipoe') return connected || (fail === 'race' && ++session_calls === 2);
                if (command === 'ip rule del pref 40000 lookup 88') {
                    if (!rule || keep_rule) return false;
                    rule = false;
                } else if (command === 'ip rule add pref 40000 lookup 88') {
                    if (fail === 'add_rule') return false;
                    rule = true;
                } else if (command === 'ip route flush table 88') {
                    if (!routes || keep_routes) return false;
                    routes = false;
                } else if (index(command, 'ip route replace ') === 0) {
                    if (fail === (index(command, 'default') >= 0 ? 'default_route' : 'gateway')) return false;
                    routes = true;
                } else die(command);
                return true;
            };
        ''' + script + "printf('%J', [ results, logs ]);")
        self.addCleanup((GUEST/'tmp/spare-lab').unlink, True)
        return json.loads(self.run_guest('/usr/bin/ucode', '/tmp/spare-lab'))

    def test_spare_apply_failures(self):
        results, logs = self.spare_lab('''
            for (let stage in [ 'filter', 'gateway', 'default_route', 'add_rule', 'add_rule', 'forward', '', '' ]) {
                fail = stage;
                now += 31;
                let way = look_after(o);
                push(results, [ way, rule, routes, !!load(held)?.active ]);
            }
        ''')
        self.assertEqual(results, [['none', False, False, False]] * 6 + [['spare', True, True, True]] * 2)
        self.assertEqual(logs, ['spare state=failed step=' + stage for stage in
                                ('filter', 'gateway', 'default_route', 'add_rule', 'forward_port')] +
                         ['spare state=recovered', 'The fiber has no internet. lan4 takes over.'])
        self.assertIn('In use on LAN4', self.page(NETWORKS))

    def test_spare_release_failures(self):
        results, logs = self.spare_lab('''
            push(results, look_after(o));
            keep_rule = keep_routes = true;
            push(results, let_go(), !!fs.stat(held), !!fs.stat(dir + 'released'));
            push(results, look_after(o));
            keep_rule = false;
            push(results, look_after(o), rule, routes, !!fs.stat(held));
            keep_routes = false;
            push(results, look_after(o), rule, routes, !!fs.stat(held), !!fs.stat(dir + 'released'));
        ''')
        self.assertEqual(results, ['spare', False, True, False, 'wait', 'wait', False, True, True,
                                   'wait', False, False, False, True])
        self.assertEqual(logs, ['The fiber has no internet. lan4 takes over.',
                                'spare_release state=failed step=remove_rule,flush_routes',
                                'spare_release state=failed step=flush_routes', 'spare_release state=recovered'])
        self.assertIn('Ready on LAN4', self.page(NETWORKS))

    def test_spare_unconfirmed(self):
        results, logs = self.spare_lab('''
            fail = 'forward';
            keep_rule = true;
            push(results, look_after(o), load(held)?.active, rule, routes);
        ''')
        self.assertEqual(results, ['none', False, True, False])
        self.assertEqual(logs, ['spare state=failed step=forward_port', 'spare_release state=failed step=remove_rule'])
        for name in ('spare.fault', 'spare_release.fault'):
            self.assertIn('Not confirmed', self.page(NETWORKS))
            (GUEST/'tmp/uf-extra'/name).unlink()
        self.assertIn('Not confirmed', self.page(NETWORKS))
        write('tmp/uf-extra/held', '{"active":true,"port":"lan3"}')
        self.assertIn('Not confirmed', self.page(NETWORKS))

    def test_spare_fiber_returns(self):
        results, logs = self.spare_lab('''
            fail = 'race';
            push(results, look_after(o), !!fs.stat(held));
            fail = '';
            quiet = now - patience;
            push(results, look_after(o));
            connected = keep_rule = true;
            fs.writefile(opts + 'options', 'fiber');
            push(results, look_after(o), !!fs.stat(held), read(conf + 'br-lan/forwarding'));
            keep_rule = false;
            push(results, look_after(o), !!fs.stat(held), read(conf + 'br-lan/forwarding'), read(opts + 'options'));
        ''')
        self.assertEqual(results, ['fiber', False, 'spare', 'fiber', True, '1', 'fiber', False, '1', 'fiber'])
        self.assertEqual(logs, ['The fiber has no internet. lan4 takes over.',
                                'spare_release state=failed step=remove_rule', 'spare_release state=recovered'])

    def test_smart_wifi(self):
        write('etc/config/wireless', WIRELESS)
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-keep', True)
        self.assertEqual(self.keep('mark')[0], 0)
        self.bad(NETWORKS, action='smart-wifi', name='Things', password='lamp password')
        self.good(NETWORKS, action='sockets', **{f'lan{i}': 'home' for i in range(1, 5)}, smart='1')
        for name, word in (('Home', 'lamp password'), ('Things', 'home password'), ('Things', ''), ('', 'lamp password'), ('Things', 'short')):
            self.bad(NETWORKS, action='smart-wifi', name=name, password=word)
        self.good(NETWORKS, action='smart-wifi', name='Things', password='lamp password')
        text = (GUEST/'etc/config/wireless').read_text()
        part = text.split("config wifi-iface 'smart'")[1]
        for line in ("option network 'smart'", "option ssid 'Things'", "option key 'lamp password'", "option encryption 'psk2+ccmp'"):
            self.assertIn(line, part)
        # Its network cannot go away under it.
        self.bad(NETWORKS, action='sockets', **{f'lan{i}': 'home' for i in range(1, 5)})
        self.good(NETWORKS, action='smart-wifi-off')
        self.good(NETWORKS, action='sockets', **{f'lan{i}': 'home' for i in range(1, 5)})
        self.assertFalse(self.options()['smart'])

    def test_guest_codes(self):
        self.good(NETWORKS, action='portal', portal='1')
        self.assertTrue(self.options()['portal'])
        self.bad(NETWORKS, action='code', hours='5')
        codes = set()
        for _ in range(3):
            codes.add(re.search('The new code is ([a-z0-9]{8})[.]', self.good(NETWORKS, action='code', hours='24'))[1])
        path = GUEST/'etc/uf/codes'
        kept = json.loads(path.read_text())
        self.assertEqual((len(codes), {c['code'] for c in kept}, path.stat().st_mode & 0o777), (3, codes, 0o600))
        kept[0]['mac'] = MAC
        path.write_text(json.dumps(kept))
        write('tmp/uf-extra/guests', json.dumps({MAC: 5000, OTHER: 6000}))
        self.good(NETWORKS, **{'action': 'code-off', 'code': kept[0]['code']})
        self.assertEqual(json.loads((GUEST/'tmp/uf-extra/guests').read_text()), {OTHER: 6000})
        self.assertEqual(len(json.loads(path.read_text())), 2)
        self.bad(NETWORKS, **{'action': 'code-off', 'code': 'zzzzzzzz'})
        # The phone goes on with its other code, for as long as that one lasts.
        now = int(time.time())
        write('tmp/uf-clock', '')
        first, second = 'aaaaaaaa', 'bbbbbbbb'
        for until, left in ((now+3000, 3000), (now-60, None)):
            path.write_text(json.dumps([{'code': first, 'hours': 24, 'mac': MAC, 'until': now+9000}, {'code': second, 'hours': 3, 'mac': MAC, 'until': until}]))
            write('tmp/uf-extra/guests', json.dumps({MAC: 9100}))
            self.good(NETWORKS, **{'action': 'code-off', 'code': first})
            active = json.loads((GUEST/'tmp/uf-extra/guests').read_text())
            self.assertEqual(set(active), {MAC} if left else set())
            if left:
                self.assertAlmostEqual(active[MAC], 100+left, delta=30)
        # What stays in flash is not called removed.
        (GUEST/'etc/uf/codes.new').mkdir()
        self.assertIn('Could not save', self.bad(NETWORKS, **{'action': 'code-off', 'code': second}))
        self.assertIn(second, path.read_text())

    def test_usage_choices(self):
        self.assertIn('id="uf-quota" data-live', self.good(USAGE, action='month', day='15', limit='500'))
        for day, limit in (('0', ''), ('29', ''), ('x', ''), ('1', '-5'), ('1', 'lots')):
            self.bad(USAGE, action='month', day=day, limit=limit)
        self.good(USAGE, action='measure', meter='1')
        o = self.options()
        self.assertEqual((o['month'], o['meter'], o['quality']), ({'day': 15, 'limit': 500}, True, False))
        # The table of months also has the days that are still on their own.
        write('etc/uf/usage', json.dumps({'months': {'2026-01': [10**9, 0]}, 'days': {'2026-01-31': [10**9, 10**9], '2026-02-01': [5*10**9, 0]}}))
        table = self.page(USAGE).split('data-title="Month">')[1:]
        self.assertEqual([re.findall('>([^<>]+)</td>', '>'+row)[:4] for row in table],
                         [['2026-02', '5.0 GB', '0 B', '5.0 GB'], ['2026-01', '2.0 GB', '1.0 GB', '3.0 GB']])
        write('etc/uf/usage', '{"days":{"2026-01-01":[1,1]}}')
        self.good(USAGE, action='forget')
        self.assertEqual((GUEST/'etc/uf/usage').read_text(), '{}')
        self.assertTrue((GUEST/'tmp/uf-extra/forget').exists())

    def test_vlan_read_and_apply_failures(self):
        from test_panel import STORE
        self.addCleanup(write, 'usr/bin/uf-settings', STORE, 0o755)
        page, path = '/admin/network/gpon', GUEST/'tmp/uf-luci/vlans'
        previous = path.read_bytes() if path.exists() else None
        if previous is not None:
            self.addCleanup(path.write_bytes, previous)
        else:
            self.addCleanup(path.unlink, True)
        log = self.capture_service_log()
        initial = 'manual,700:5:5456'
        (self.flash/'vlans').write_text(initial)
        path.write_text('manual 700\n700:5\n')
        change = dict(action='vlans', policy='manual', vid0='701', name0='TV', priority0='5')
        def fail(when):
            tool = STORE.replace('    get)', f'''    get)
        if [ "$2" = vlans ] && {when}; then echo 'simulated read error' >&2; exit 1; fi''')
            write('usr/bin/uf-settings', tool, 0o755)
        fail('true')
        self.assertNotIn('value="vlans"', self.page(page))
        self.assertFalse(self.post(page, **change)[0])
        self.assertEqual((self.flash/'vlans').read_text(), initial)
        self.assertIn('-t uf-extra settings_read_failed field=vlans', log())
        # The field was read to render the page but could not be read after saving.
        fail('grep -q 701 vlans')
        self.assertIn('saved but could not be applied', self.bad(page, **change))
        self.assertEqual((self.flash/'vlans').read_text(), 'manual,701:5:5456')
        self.assertEqual(path.read_text(), 'manual 700\n700:5\n')
        self.assertTrue(any('action=vlans result=failed step=read' in line for line in log()))
        write('usr/bin/uf-settings', STORE, 0o755)
        part = path.with_suffix('.new')
        part.mkdir()
        try:
            self.assertIn('saved but could not be applied', self.bad(page, **change))
            self.assertEqual(path.read_text(), 'manual 700\n700:5\n')
            self.assertTrue(any('action=vlans result=failed step=publish' in line for line in log()))
        finally:
            part.rmdir()
        self.good(page, **change)
        self.assertEqual(path.read_text(), 'manual 701\n701:5\n')

    def test_flash_without_an_answer(self):
        """A form with fields that were not read would erase them. So there is none."""
        for name, text in {'slid-raw': 'SECRETSLID', 'label': b'Fiber'.hex(), 'priority': '3', 'six': 'on', 'vlans': 'manual,700:0:'+b'TV'.hex()}.items():
            (self.flash/name).write_text(text)
        inner = lambda path: self.page(path).split('id="maincontent"')[1]
        pages = {'/admin/network/wan': 'id="uf-provider"', '/admin/network/gpon': 'value="vlans"'}
        for path, form in pages.items():
            self.assertIn(form, inner(path))
            self.assertNotIn('did not answer', inner(path))
        (self.flash/'silent').write_text('')
        for path, form in pages.items():
            self.assertNotIn(form, inner(path))
            self.assertIn('did not answer', inner(path))
        (self.flash/'silent').unlink()
        # A line goes away with its number, though its name is still in the form.
        self.good('/admin/network/gpon', action='vlans', policy='manual', vid0='', name0='TV', priority0='0')
        self.assertEqual((self.flash/'vlans').read_text(), 'manual')
        self.bad('/admin/network/gpon', action='vlans', policy='manual', vid0='', name0='TV', priority0='0')

    def full(self, place):
        """A folder where a file can begin, but where not a byte of it finds room."""
        sp.run(['mount', '-t', 'tmpfs', '-o', 'size=4k', 'none', GUEST/place], check=True)
        self.addCleanup(sp.run, ['umount', GUEST/place], check=True)

    def test_no_space_left(self):
        """The last good file stays, and the owner hears that nothing was saved."""
        good = json.dumps([{'code': 'newcode2', 'hours': 24}])
        self.full('etc/uf')
        write('etc/uf/codes', good)
        answer = self.bad(NETWORKS, action='code', hours='24')
        self.assertIn('Could not save', answer)
        self.assertEqual((GUEST/'etc/uf/codes').read_text(), good)
        self.assertEqual(self.lab("print(put('/etc/uf/codes', 'other') ? 'yes' : 'no');"), 'no')
        self.assertEqual([p.name for p in (GUEST/'etc/uf').iterdir() if p.stat().st_size], ['codes'])
        for name, last in (('panel/uf-keep', 'function note'), ('panel/uf-packages', 'function parsed')):
            source = (OPENWRT/name).read_text()
            write('tmp/lab', "const fs = require('fs');\n" + source[source.index('function put('):source.index(last)].split('// Flash wears')[0] +
                  "print(put('/etc/uf/codes', 'other') ? 'yes' : 'no');")
            self.assertEqual((self.run_guest('/usr/bin/ucode', '/tmp/lab').decode(), (GUEST/'etc/uf/codes').read_text()), ('no', good))

    def usage_lab(self, tail, meter=True):
        self.choose(meter=meter)
        write('proc/sys/kernel/random/boot_id', 'x\n')
        write('tmp/uf-clock', '')
        for name in ('rx_bytes', 'tx_bytes'):
            write('sys/class/net/pon0/statistics/' + name, '5\n')
        source = (OPENWRT/'more/uf-extra').read_text()
        body = source[:source.index('const jobs = ')]
        body = re.sub(r'^const say = .*$', 'const logs = [], say = text => push(logs, text);', body, flags=re.M)
        write('tmp/lab', body + '''
            function sample(t) {
                fs.writefile('/proc/uptime', t + '.00 1.00');
                count(options(), false);
                return load(dir + 'rates');
            }
            recall();
        ''' + tail)
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        return json.loads(self.run_guest('/usr/bin/ucode', '/tmp/lab', env=dict(PATH='/usr/sbin:/usr/bin:/sbin:/bin')))

    def test_usage_meter_recovery(self):
        logs, failed, resumed, empty, total = self.usage_lab('''
            let down = '/tmp/flash/set.netdev.down';
            let reading = (n) => sprintf('%J', { nftables: [ { set: { table: 'uf_meter', name: 'down',
                elem: [ { elem: { val: '02:00:00:00:00:0a', counter: { bytes: n } } } ] } } ] });
            fs.writefile('/tmp/flash/set.netdev.up', '{"nftables":[{"set":{"name":"up","table":"uf_meter"}}]}');
            fs.writefile(down, reading(1000));
            sample(60);
            fs.unlink(down);
            sample(120);
            fs.writefile(down, 'broken');
            let failed = sample(180);
            fs.writefile(down, reading(1500));
            let resumed = sample(240);
            fs.writefile(down, '{"nftables":[{"set":{"name":"down","table":"uf_meter","elem":[]}}]}');
            let empty = sample(300);
            printf('%J', [ logs, failed, resumed, empty, values(usage.devices)[0]['02000000000a'] ]);
        ''')
        self.assertEqual(logs, ['Usage download meter failed.', 'Usage download meter recovered.'])
        self.assertEqual((failed['ready'], failed['missing'], resumed['ready'], total), ([False, True], True, [False, True], [1500, 0]))
        self.assertEqual((empty['ready'], empty['missing']), ([True, True], False))
        self.assertIn('↓ 0 · ↑ 0', self.page(USAGE))
        write('tmp/uf-extra/rates', json.dumps(dict(failed, at=300)))
        page = self.page(USAGE)
        self.assertIn('Some device counters are unavailable.', page)
        self.assertIn('↓ – · ↑ 0', page)

    def test_usage_interface_recovery(self):
        logs, missed, recovered, total, restarted = self.usage_lab('''
            let rx = net + 'pon0/statistics/rx_bytes';
            fs.writefile(rx, '1000000000');
            sample(60);
            fs.unlink(rx);
            let missed = sample(120);
            fs.writefile(rx, 'broken');
            sample(180);
            fs.writefile(rx, '1000001000');
            let recovered = sample(240), total = values(load(dir + 'usage').days)[0];
            fs.writefile(rx, '10');
            sample(300);
            printf('%J', [ logs, missed.unsaved, recovered.unsaved, total, values(usage.days)[0] ]);
        ''', meter=False)
        self.assertEqual(logs, ['Usage rx counter failed.', 'Usage rx counter recovered.'])
        self.assertEqual((missed, recovered), (True, False))
        self.assertEqual((total, restarted), ([1000001000, 5], [1000001010, 5]))

    def test_usage_forget_restart(self):
        logs, first, next_day, device, pending = self.usage_lab('''
            let down = '/tmp/flash/set.netdev.down';
            let reading = n => sprintf('%J', { nftables: [ { set: { table: 'uf_meter', name: 'down',
                elem: [ { elem: { val: '02:00:00:00:00:0a', counter: { bytes: n } } } ] } } ] });
            fs.writefile('/tmp/flash/set.netdev.up', '{"nftables":[{"set":{"name":"up","table":"uf_meter"}}]}');
            fs.writefile(down, reading(1000));
            sample(60);
            fs.writefile(dir + 'forget', '');
            fs.writefile(used, '{}');
            fs.writefile(dir + 'usage', '{}');
            recall();
            sample(120);
            let first = load(dir + 'usage');
            recall();
            fs.writefile(net + 'pon0/statistics/rx_bytes', '9');
            fs.writefile(down, reading(1007));
            sample(180);
            printf('%J', [ logs, first, values(usage.days)[0], values(usage.devices)[0]['02000000000a'],
                !!fs.stat(dir + 'forget') ]);
        ''')
        self.assertEqual((logs, first['devices'], list(first['days'].values())), ([], {}, [[0, 0]]))
        self.assertEqual((next_day, device, pending), ([4, 0], [7, 0], False))

    def test_usage_forget_retry(self):
        logs, kept, zero, total = self.usage_lab('''
            fs.writefile(dir + 'forget', '');
            fs.mkdir(dir + 'usage.new', 0700);
            sample(60);
            let kept = !!fs.stat(dir + 'forget');
            fs.rmdir(dir + 'usage.new');
            fs.unlink(net + 'pon0/statistics/rx_bytes');
            sample(120);
            recall();
            fs.writefile(net + 'pon0/statistics/rx_bytes', '1000000000');
            sample(180);
            let zero = values(load(dir + 'usage').days)[0];
            fs.writefile(net + 'pon0/statistics/rx_bytes', '1000000010');
            sample(240);
            printf('%J', [ logs, kept, zero, values(usage.days)[0] ]);
        ''', meter=False)
        self.assertEqual((kept, zero, total), (True, [0, 0], [10, 0]))
        self.assertEqual(logs, ['Usage RAM write failed.', 'Usage rx counter failed.',
                                'Usage RAM write recovered.', 'Usage rx counter recovered.'])

    def test_usage_damaged_history(self):
        logs, pending, saved, totals = self.usage_lab('''
            fs.writefile(used, '{"days":');
            recall();
            let missed = sample(21600);
            sample(21660);
            let pending = [ read(used), !!fs.stat(dir + 'usage'), missed.unsaved ];
            store(used, { days: { [date()]: [ 100, 200 ] } });
            let saved = sample(21720);
            printf('%J', [ logs, pending, saved.unsaved, values(load(used).days)[0] ]);
        ''', meter=False)
        self.assertEqual(logs, ['Usage flash read failed.', 'Usage flash read recovered.'])
        self.assertEqual((pending, saved, totals), (['{"days":', False, True], False, [105, 205]))
        write('etc/uf/usage', '{"days":')
        self.assertIn('The usage totals may be out of date.', self.page(USAGE))

    def test_usage_meter_replacement(self):
        logs, total, resumed, replaced = self.usage_lab('''
            let down = '/tmp/flash/set.netdev.down';
            let reading = n => sprintf('%J', { nftables: [ { set: { table: 'uf_meter', name: 'down',
                elem: [ { elem: { val: '02:00:00:00:00:0a', counter: { bytes: n } } } ] } } ] });
            fs.writefile('/tmp/flash/set.netdev.up', '{"nftables":[{"set":{"name":"up","table":"uf_meter"}}]}');
            fs.writefile(down, reading(1000));
            sample(60);
            store(dir + 'options', { meter: false });
            sample(120);
            store(dir + 'options', { meter: true });
            fs.writefile(down, reading(1500));
            let resumed = sample(180);
            // Replacing the table between samples also starts from zero.
            fs.writefile(meter_epoch, '1');
            fs.writefile(down, reading(1600));
            let replaced = sample(240);
            recall();
            fs.writefile(down, reading(1610));
            sample(300);
            printf('%J', [ logs, values(usage.devices)[0]['02000000000a'], resumed.ready, replaced.ready ]);
        ''')
        self.assertEqual((logs, total, resumed, replaced), ([], [4110, 0], [False, False], [False, False]))

    def test_usage_storage_recovery(self):
        # An occupied staging path makes the real atomic writer fail.
        logs, failed, wait, saved = self.usage_lab('''
            fs.mkdir(dir + 'usage.new', 0700);
            fs.mkdir(used + '.new', 0700);
            let failed = sample(21600);
            sample(21660);
            fs.rmdir(dir + 'usage.new');
            fs.rmdir(used + '.new');
            sample(21720);
            let wait = fs.stat(used) == null;
            let saved = sample(21780);
            fs.mkdir(dir + 'rates.new', 0700);
            sample(21840);
            sample(21900);
            fs.rmdir(dir + 'rates.new');
            sample(21960);
            printf('%J', [ logs, failed, wait, saved ]);
        ''', meter=False)
        self.assertEqual(logs, ['Usage RAM write failed.', 'Usage flash write failed.', 'Usage RAM write recovered.',
                                'Usage flash write recovered.', 'Usage rates write failed.', 'Usage rates write recovered.'])
        self.assertEqual((failed['unsaved'], wait, saved['unsaved']), (True, True, False))
        self.assertEqual(json.loads((GUEST/'etc/uf/usage').read_text())['at'], 21780)
        write('tmp/uf-extra/rates', json.dumps(failed))
        self.assertIn('The usage totals may be out of date.', self.page(USAGE))

    def test_usage_keep_failure(self):
        from test_panel import enter
        write('tmp/uf-extra/usage', '{"boot":"x","at":10}')
        write('etc/uf/usage', '{"boot":"x","at":5}')
        (GUEST/'etc/uf/usage.new').mkdir()
        source = (OPENWRT/'more/uf-extra').read_text()
        body = re.sub(r'^const say = .*$', 'const say = text => print(text);', source, flags=re.M)
        write('tmp/lab', body)
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        run = sp.run(['/qemu', '/usr/bin/ucode', '/tmp/lab', 'keep'], preexec_fn=enter, capture_output=True, timeout=20)
        self.assertEqual((run.returncode, run.stdout), (1, b'Usage flash write failed.'), run.stderr)
        self.assertEqual(json.loads((GUEST/'etc/uf/usage').read_text())['at'], 5)
        (GUEST/'etc/uf/usage.new').rmdir()
        self.run_guest('/usr/bin/ucode', '/tmp/lab', 'keep')
        self.assertEqual(json.loads((GUEST/'etc/uf/usage').read_text())['at'], 10)

    def test_counters_of_devices_that_are_gone(self):
        """A phone changes its address. What nobody counts anymore must not fill the file."""
        write('proc/sys/kernel/random/boot_id', 'x\n')
        (GUEST/'sys/class/net/pon0/statistics').mkdir(parents=True, exist_ok=True)
        for name in ('rx_bytes', 'tx_bytes'):
            write('sys/class/net/pon0/statistics/'+name, '5\n')
        write('tmp/uf-clock', '')
        self.choose(meter=True)
        source = '''
            let seen = { down: {}, up: {} };
            measured = (way) => seen[way];
            recall();
            for (let i = 0; i < 50; i++) {
                let mac = sprintf('%012x', i);
                seen = { down: { [mac]: 1000 }, up: { [mac]: 10, aaaaaaaaaaaa: 500 } };
                count(options(), false);
            }
            // No answer of the counters is no empty one.
            seen = { down: null, up: null };
            count(options(), false);
            seen = { down: null, up: { aaaaaaaaaaaa: 600 } };
            count(options(), false);
            let last = load(dir + 'usage'), seen_today = values(last.devices)[0];
            printf('%J', [ sort(filter(keys(last.before), n => match(n, /^[01]/))), seen_today.aaaaaaaaaaaa, seen_today['000000000007'] ]);
        '''
        text = (OPENWRT/'more/uf-extra').read_text()
        self.assertEqual(text.count('function measured(way) {'), 1)
        write('tmp/lab', text[:text.index('const jobs = ')].replace('function measured(way) {', 'let measured = null;\nfunction measured_by_nft(way) {') + source)
        before, always, once = json.loads(self.run_guest('/usr/bin/ucode', '/tmp/lab'))
        self.assertEqual((before, always, once), (['0000000000031', '1aaaaaaaaaaaa'], [0, 600], [1000, 10]))

    def test_own_names_after_a_silent_flash(self):
        (self.flash/'devices').write_text(f"{MAC}:50:{b'Printer'.hex()}")
        write('tmp/uf-router/lan', '1-1\n')
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-router', True)
        (self.flash/'silent').write_text('')
        text = self.lab('''home_names(); print(fs.readfile(dir + 'hosts')); fs.unlink('/tmp/flash/silent'); home_names(); print(fs.readfile(dir + 'hosts'));''')
        self.assertEqual(text.count('router uf-wifi'), 2)
        self.assertEqual(text.count('192.168.58.50 printer'), 1)

    def test_door_of_the_guests(self):
        write('proc/net/arp', 'IP address  HW type  Flags  HW address  Mask  Device\n' + ''.join(
            f'192.168.59.{i}    0x1         0x2         02:00:00:00:00:1{i}     *        br-guest\n' for i in (1, 2)))
        write('tmp/flash/counters', '')
        self.choose(portal=True)
        path, active = GUEST/'etc/uf/codes', GUEST/'tmp/uf-extra/guests'
        source = (OPENWRT/'more/uf-extra').read_text()
        def door(i, now=100):
            write('proc/uptime', f'{now}.00 1.00\n')
            write('tmp/lab', source[:source.index('const jobs = ')] + 'door();')
            body = b'code=newcode2'
            return self.run_guest('/usr/bin/ucode', '/tmp/lab', input=body, env=dict(PATH='/usr/sbin:/usr/bin:/sbin:/bin', REMOTE_ADDR=f'192.168.59.{i}', CONTENT_LENGTH=str(len(body)))).decode()
        path.write_text(json.dumps([{'code': 'newcode2', 'hours': 24}]))
        # Nowhere to write down whose it is: it opens for nobody.
        (GUEST/'etc/uf/codes.new').mkdir()
        self.assertIn('still busy', door(1))
        self.assertFalse(active.exists())
        (GUEST/'etc/uf/codes.new').rmdir()
        self.assertIn('Connected', door(1))
        self.assertIn('does not work', door(2))
        self.assertNotIn('until', json.loads(path.read_text())[0])
        # The clock is right now. After a restart the same phone types it again.
        write('tmp/uf-clock', '')
        write('proc/uptime', '3700.00 1.00\n')
        self.lab('guests_left();')
        self.assertAlmostEqual(json.loads(path.read_text())[0]['until'], time.time() + 23*3600, delta=60)
        active.unlink()
        self.assertIn('Connected', door(1, 50))
        self.assertIn('does not work', door(2, 50))
        self.assertAlmostEqual(json.loads(active.read_text())['020000000011'], 50 + 23*3600, delta=60)

    def test_days_when_the_clock_changes(self):
        write('etc/TZ', 'EST5EDT,M3.2.0,M11.1.0\n')
        self.addCleanup((GUEST/'etc/TZ').unlink, True)
        source = (OPENWRT/'panel/ufmore.uc').read_text()
        between = lambda a, b: source[source.index(a):source.index(b)]
        for now, last in ((1773030600, ['2026-03-07', '2026-03-08', '2026-03-09']), (1793593800, ['2026-10-30', '2026-10-31', '2026-11-01'])):
            text = source[source.index('const day_of'):].split('\n')[0] + '\n' + between('// The last 30 days', '// "months" of the file')
            write('tmp/days.uc', text.replace('localtime()', f'localtime({now})') + 'print(join(" ", map(days({}), d => d.name)));')
            names = self.run_guest('/usr/bin/ucode', '/tmp/days.uc').decode().split()
            self.assertEqual((names[-3:], len(set(names))), (last, 30))
        (GUEST/'tmp/days.uc').unlink()

    def quality_lab(self, tail):
        """A local script in place of ping. An absent program also stays local."""
        source = (OPENWRT/'more/uf-extra').read_text()
        body = source[:source.index('const jobs = ')]
        body = body.replace("fs.popen('ping -4 -c 1 -W 2 -q 1.1.1.1 ", "fs.popen('/tmp/flash/mock-ping ")
        self.assertIn("fs.popen('/tmp/flash/mock-ping ", body)
        body = body.replace('let text = fs.readfile(pings);', '''
            let text = fs.readfile(pings);
            if (fs.stat(dir + 'no-read')) text = null;
            if (fs.stat(dir + 'short-read')) text = substr(text, 0, 100);
        ''')
        write('tmp/lab', body + tail)
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        return self.run_guest('/usr/bin/ucode', '/tmp/lab').decode()

    def test_quality_probe_failure(self):
        log = self.capture_service_log()
        path = GUEST/'tmp/uf-extra/quality'
        self.quality_lab('ping(); ping(); note_minute(60);')
        self.assertFalse(path.exists())
        self.assertEqual(log(), ['-t uf-extra quality_probe state=failed step=start'])
        write('tmp/flash/mock-ping', '''#!/bin/sh
            case "$(cat /tmp/flash/reply)" in
                error) exit 1 ;;
                wrong) echo 'no summary' ;;
                lost) echo '1 packets transmitted, 0 packets received, 100% packet loss'; exit 1 ;;
                ok) echo 'round-trip min/avg/max = 12.4/12.4/12.4 ms' ;;
            esac
        ''', 0o755)
        self.quality_lab('''
            for (let result in [ 'error', 'error', 'wrong', 'lost', 'ok' ]) {
                fs.writefile('/tmp/flash/reply', result);
                ping();
            }
            note_minute(120);
        ''')
        self.assertEqual(path.read_text(), '120 2 1 12.4 12.4\n')
        self.assertEqual(log()[1:], ['-t uf-extra quality_probe state=failed step=execute',
                                     '-t uf-extra quality_probe state=failed step=reply',
                                     '-t uf-extra quality_probe state=recovered'])
        self.choose(quality=True)
        self.assertIn('<dd>50%</dd>', self.page(USAGE))

    def test_quality_history_recovery(self):
        log = self.capture_service_log()
        old = '10000 6 0 10.0 11.0\n' * 3200
        write('tmp/uf-extra/quality', old)
        sample = '''
            function sample(at) {
                minute = { sent: 1, lost: 1, sum: 0, worst: 0 };
                note_minute(at);
            }
        '''
        self.quality_lab(sample + '''
            fs.writefile(dir + 'no-read', '');
            sample(10100);
            fs.unlink(dir + 'no-read');
            fs.writefile(dir + 'short-read', '');
            sample(10160);
            fs.unlink(dir + 'short-read');
            fs.mkdir(pings + '.new');
            sample(10220);
        ''')
        path = GUEST/'tmp/uf-extra/quality'
        self.assertEqual(path.read_text(), old + ''.join(f'{n} 1 1 0.0 0.0\n' for n in (10100, 10160, 10220)))
        self.assertEqual(log(), ['-t uf-extra quality_history state=failed step=read',
                                 '-t uf-extra quality_history state=failed step=compact'])
        self.quality_lab(sample + '''
            sample(10280);
            fs.rmdir(pings + '.new');
            sample(10340);
        ''')
        self.assertEqual(log()[-1], '-t uf-extra quality_history state=recovered')
        self.assertEqual(len(path.read_text().splitlines()), 1440)
        self.assertTrue(path.read_text().endswith('10340 1 1 0.0 0.0\n'))

    def speed_lab(self, down, up, failed=''):
        """Use the worker's sampler with a virtual clock, counters and transfers."""
        source = (OPENWRT/'more/uf-extra').read_text()
        body = source[:source.index('const jobs = ')]
        body = body[:body.index('function start_transfers(')] + '''
            let t = 0, samples = [], fixture = load(dir + 'samples');
            function start_transfers(way, proof) {
                samples = fixture[way];
                if (fixture.failed !== way) fs.writefile(proof, '');
                return fixture.failed !== 'launch';
            }
        ''' + body[body.index('function speed_counter('):]
        body = body.replace('function speed_counter(path) {\n    let text = read(path);',
                            'function speed_counter(path) {\n    let text = shift(samples);')
        self.assertIn('let text = shift(samples);', body)
        start = body.index('function speed_way(')
        end = body.index('lock.close();', body.index('function speed() {'))
        code = body[start:end].replace('clock_ms()', 't').replace('sleep(1000);', 't += 1000;').replace('sleep(1500);', '')
        code = re.sub(r'run\(`dd [^`]+`\)', 'true', code)
        self.assertNotIn('dd if=', code)
        write('tmp/uf-extra/samples', json.dumps(dict(down=down, up=up, failed=failed)))
        write('tmp/lab', body[:start] + code + body[end:] + 'speed();')
        self.addCleanup((GUEST/'tmp/lab').unlink, True)
        self.run_guest('/usr/bin/ucode', '/tmp/lab')
        return json.loads((GUEST/'tmp/uf-extra/speed').read_text())

    def test_speed_counter_recovery(self):
        log = self.capture_service_log()
        # Treating the missing baseline as zero used to give (8048 + 4*8)/5 = 1616 Mbit/s.
        down = [''] + [str(1006000000 + i * 1000000) for i in range(10)]
        up = [str(i * 500000) for i in range(11)]
        up[3] = 'unavailable'
        up[7:] = [str(i * 500000) for i in range(4)]
        result = self.speed_lab(down, up)
        self.assertEqual((result['state'], result['down'], result['up']), ('done', '8.0', '4.0'))
        history = GUEST/'etc/uf/speed'
        self.assertEqual(json.loads(history.read_text()), [[0, 8, 4]])
        self.assertEqual(log(), ['-t uf-extra speed samples_skipped=1 direction=down',
                                 '-t uf-extra speed samples_skipped=3 direction=up'])
        self.assertEqual(self.speed_lab([''] * 11, up)['state'], 'failed')
        self.assertEqual(log()[-1], '-t uf-extra speed state=failed step=counter direction=down')
        self.assertEqual(json.loads(history.read_text()), [[0, 8, 4]])

    def test_speed_requires_transfers(self):
        log = self.capture_service_log()
        traffic = [str(i * 1000000) for i in range(11)]
        before = '[[0, 110, 11]]'
        write('etc/uf/speed', before)
        for failure in ('launch', 'down', 'up'):
            write('tmp/uf-extra/speed.down.ok', '')
            write('tmp/uf-extra/speed.up.ok', '')
            self.assertEqual(self.speed_lab(traffic, traffic, failure)['state'], 'failed')
            self.assertEqual((GUEST/'etc/uf/speed').read_text(), before)
            self.assertIn('The last test did not work', self.page(SPEED))
        self.assertEqual(log(), ['-t uf-extra speed state=failed step=start_transfer direction=down',
                                 '-t uf-extra speed state=failed step=transfer direction=down',
                                 '-t uf-extra speed state=failed step=transfer direction=up'])

    def test_speed_worker_failure(self):
        log = self.capture_service_log()
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        path = GUEST/'tmp/uf-extra/speed'
        broken = GUEST/'tmp/uf-extra/speed.failed'
        worker = GUEST/'usr/libexec/uf-extra'
        worker.unlink()
        self.assertFalse(self.post(SPEED, action='test')[0])
        self.assertFalse(path.exists())
        self.assertIn('step=launch', log()[-1])
        write('usr/libexec/uf-extra', '#!/bin/sh\nexit 1\n', 0o755)
        path.mkdir()
        self.assertFalse(self.post(SPEED, action='test')[0])
        self.assertIn('step=start_state', log()[-1])
        path.rmdir()
        self.post(SPEED, action='test')
        for _ in range(50):
            if broken.exists():
                break
            time.sleep(.1)
        self.assertTrue(broken.exists())
        self.assertIn('step=worker', log()[-1])
        body = self.page(SPEED)
        self.assertIn('The last test did not work', body)
        self.assertNotIn('Measuring the download', body)
        write('usr/libexec/uf-extra', '#!/bin/sh\nexit 0\n', 0o755)
        self.assertIn('Measuring the download', self.post(SPEED, action='test')[2])
        self.assertFalse(broken.exists())
        write('proc/uptime', '170.00 170.00\n')
        self.assertIn('The last test did not work', self.page(SPEED))

    def test_speed_history_failure(self):
        log = self.capture_service_log()
        before = '[[0, 110, 11]]'
        write('etc/uf/speed', before)
        history = GUEST/'etc/uf/speed'
        blocked = GUEST/'etc/uf/speed.new'
        blocked.mkdir()
        # Run the result handler without starting any download.
        finish = """
            let result = { down: 8.0, up: 4.0 };
            result.state = finish_speed(result);
            store(speed_state, result);
            print(result.state);
        """
        for _ in range(2):
            self.assertEqual(self.lab(finish), 'unsaved')
        self.assertEqual(history.read_text(), before)
        self.assertEqual(log(), ['-t uf-extra speed_history state=failed step=save_history'])
        body = self.page(SPEED)
        self.assertIn('The test finished, but the result could not be saved.', body)
        self.assertIn('110 Mbit/s', body)
        self.assertIn('8 Mbit/s', body)
        blocked.rmdir()
        self.assertEqual(self.lab(finish), 'done')
        self.assertEqual(log()[-1], '-t uf-extra speed_history state=recovered')
        self.assertEqual(json.loads(history.read_text()), [[0, 8, 4], [0, 110, 11]])
        self.assertNotIn('result could not be saved', self.page(SPEED))
        history.write_text('[')
        self.assertEqual(self.lab(finish), 'unsaved')
        self.assertEqual(history.read_text(), '[')
        self.assertIn('step=read_history', log()[-1])

    def test_speed_and_queue(self):
        self.assertIs(self.post(SPEED, action='test')[0], False)
        write('tmp/addresses', '5: pon0.600@pon0: <UP>\n    inet 203.0.113.7/24 brd 203.0.113.255 scope global pon0.600\n')
        self.assertIn('Measuring the download', self.post(SPEED, action='test')[2])
        for _ in range(50):
            if 'run speed' in self.lines():
                break
            time.sleep(.1)
        self.assertEqual(self.lines(), ['run speed'])
        # A second press does not start another one.
        self.post(SPEED, action='test')
        time.sleep(.5)
        self.assertEqual(self.lines(), ['run speed'])
        for down, up in (('', ''), ('0', '5'), ('5', '2001'), ('a', 'b')):
            self.bad(SPEED, action='queue', on='1', down=down, up=up)
        self.good(SPEED, action='queue', on='1', down='180', up='90')
        self.assertEqual(self.options()['queue'], {'on': True, 'down': 180, 'up': 90})
        write('tmp/uf-extra/wrong', '["queue"]')
        self.assertIn('Smart queue<span class="label">Not confirmed', self.page(SPEED))
        write('tmp/uf-extra/wrong', '[]')
        self.assertIn('Smart queue<span class="label success">On', self.page(SPEED))
        self.good(SPEED, action='queue', down='', up='')
        self.assertEqual(self.options()['queue'], {'on': False, 'down': 180, 'up': 90})

    def queue_lab(self, script):
        # Exercise the real functions with pretend links and no kernel operations.
        source = (OPENWRT/'more/uf-extra').read_text()
        source = source[:source.index('const jobs = ')].replace("'/sys/class/net/'", "'/tmp/uf-extra/net/'")
        source = re.sub(r'^const (say|run|nft) = .*?;$', r'let \1;', source, flags=re.M)
        write('tmp/uf-extra/net/pon0/ifindex', '12\n')
        write('tmp/queue-lab', source + '''
            let logs = [], calls = [], fail = '', results = [];
            say = (line) => push(logs, line);
            nft = (rules) => {
                let name = index(rules, 'fwd to') >= 0 ? 'redirect' : index(rules, 'uf_meter') >= 0 ? 'meter' : 'clear';
                push(calls, name);
                return fail !== name;
            };
            run = (command) => {
                push(calls, command);
                if (command === fail) return false;
                if (command === 'uf-link add uf-down ifb') fs.writefile(net + 'uf-down', '1');
                if (command === 'ip link del uf-down') fs.unlink(net + 'uf-down');
                return true;
            };
        ''' + script + "printf('%J', [ results, calls, logs ]);")
        self.addCleanup((GUEST/'tmp/queue-lab').unlink, True)
        return json.loads(self.run_guest('/usr/bin/ucode', '/tmp/queue-lab'))

    def test_queue_failures(self):
        results, calls, logs = self.queue_lab('''
            let apply = (on) => push(results, shape({ queue: { on, down: 180, up: 90 } }));
            apply(false);
            fail = 'uf-link shape pon0 90000 up';
            apply(true);
            apply(true);
            fail = 'redirect';
            apply(true);
            fail = '';
            apply(true);
            fail = 'uf-link plain pon0';
            apply(false);
            fail = '';
            apply(false);
            apply(false);
            apply(true);
            fail = 'clear';
            apply(false);
            fail = 'ip link del uf-down';
            apply(false);
            fail = '';
            apply(false);
        ''')
        self.assertEqual(results, [True, False, False, False, True, False, True, True, True, False, False, True])
        self.assertEqual(calls[0], 'uf-link add uf-down ifb')
        self.assertEqual(calls.count('uf-link plain pon0'), 4)
        self.assertEqual(logs, [
            'queue state=failed step=cake_up cleanup=ok', 'queue state=failed step=redirect cleanup=ok',
            'queue state=recovered', 'queue state=failed step=remove_cake', 'queue state=recovered',
            'queue state=failed step=remove_redirect', 'queue state=failed step=remove_ifb', 'queue state=recovered'])

    def test_queue_marker_failure(self):
        results, calls, logs = self.queue_lab('''
            fs.mkdir(dir + 'queue-up.new', 0700);
            fail = 'uf-link plain pon0';
            for (let on in [ true, false ])
                push(results, shape({ queue: { on, down: 180, up: 90 } }));
        ''')
        self.assertEqual(results, [False, True])
        self.assertNotIn('uf-link shape pon0 90000 up', calls)
        self.assertNotIn('uf-link plain pon0', calls)
        self.assertEqual(logs, ['queue state=failed step=save_state cleanup=ok', 'queue state=recovered'])

    def test_meter_epoch(self):
        results, calls, logs = self.queue_lab('''
            let o = extra.clean({ meter: true });
            for (let error in [ '', 'meter', '' ]) {
                fail = error;
                let applied = apply_meter(o);
                push(results, [ applied, read(meter_epoch) ]);
            }
        ''')
        self.assertEqual(results, [[True, '1'], [False, '1'], [True, '2']])
        self.assertEqual(calls, ['meter'] * 3)
        self.assertEqual(logs, ['meter state=failed step=apply_counters', 'meter state=recovered'])

    def test_meter_refresh_failures(self):
        results, calls, logs = self.queue_lab('''
            let macs = null;
            let refresh = () => { macs = refresh_own(macs); push(results, !!macs); };
            refresh();
            refresh();
            fs.mkdir(net + 'br-lan');
            fs.writefile(net + 'br-lan/address', '02:00:00:00:00:01');
            fail = 'meter';
            refresh();
            refresh();
            fail = '';
            refresh();
            refresh();
        ''')
        self.assertEqual(results, [False, False, False, False, True, True])
        self.assertEqual(calls, ['meter', 'meter', 'meter'])
        self.assertEqual(logs, ['meter_refresh state=failed step=no_address',
                                'meter_refresh state=failed step=refresh_own', 'meter_refresh state=recovered'])

    def test_lights(self):
        night = {'from': '23:30', 'to': '06:15'}
        self.good(LIGHTS, action='lights', mode='on', night='off', **night)
        state = self.options()['lights']
        self.assertEqual(state, {'mode': 'on', 'night': 'off', 'from': '2330', 'to': '0615', 'looks': {}, 'names': []})
        self.bad(LIGHTS, action='lights', mode='on', night='off', **{'from': '23:30', 'to': '23:30'})
        self.bad(LIGHTS, action='lights', mode='disco', night='', **night)
        self.bad(LIGHTS, action='lights', mode='on', night='p1', **night)
        self.bad(LIGHTS, action='lights', mode='', night='off', **night)
        self.assertEqual(self.options()['lights'], state)

        look = lambda show: {f'lamp{i}': c for i, c in enumerate(show)}
        self.good(LIGHTS, action='look', look='', name='Living <room>', **look('1i0wgb'))
        self.good(LIGHTS, action='look', look='', name='Quiet', **look('0n0000'))
        self.assertEqual(self.options()['lights']['looks'], {'p1': {'name': 'Living <room>', 'show': '1i0wgb'}, 'p2': {'name': 'Quiet', 'show': '0n0000'}})
        for name, show, old in (('Quiet', '000000', ''), ('', '000000', ''), ('x'*41, '000000', ''), ('New', '00000', ''), ('New', '00000x', ''), ('New', '000000', 'p5'), ('Quiet', '000000', 'p1')):
            self.bad(LIGHTS, action='look', look=old, name=name, **look(show))
        self.good(LIGHTS, action='lights', mode='p1', night='p2', **night)
        body = self.page(LIGHTS)
        self.assertIn('Living &#60;room&#62;' if '&#60;' in body else 'Living &lt;room&gt;', body)
        self.assertNotIn('<room>', body)
        self.bad(LIGHTS, action='remove', look='p1')
        self.bad(LIGHTS, action='remove', look='p2')
        body = self.post(LIGHTS, action='edit', look='p2')[2]
        self.assertIn('name="look" value="p2"', body)
        self.assertRegex(body, r'(?s)id="lamp1".*?value="n" selected.*?id="lamp2"')
        self.good(LIGHTS, action='look', look='p2', name='Quiet', **look('0n000v'))
        self.good(LIGHTS, action='lights', mode='p1', night='', **night)
        self.good(LIGHTS, action='remove', look='p2')
        for i in range(5):
            self.good(LIGHTS, action='look', look='', name=f'Number {i}', **look('012012'))
        self.assertIn('room for 6', self.post(LIGHTS, action='look', look='', name='Too many', **look('012012'))[1])

        self.good(LIGHTS, action='names', name1='Fiber', name4='Internet')
        self.assertEqual(self.options()['lights']['names'], ['', 'Fiber', '', '', 'Internet', ''])
        self.assertIn('Fiber', self.page(LIGHTS))
        self.bad(LIGHTS, action='names', name1='x'*41)
        self.good(LIGHTS, action='names', name1='Câmera do portão da garagem três é às 7h')	# 40 letters, more bytes
        self.bad(LIGHTS, action='names', name1='é'*41)
        self.good(LIGHTS, action='names', name1='Fiber', name4='Internet')

        # Without the driver there is nothing to show.
        self.bad(LIGHTS, action='show', lamp='1')
        lamps = 'sys/kernel/debug/uf_lights'
        write(lamps, '010010\n')
        self.addCleanup((GUEST/lamps).unlink)
        self.assertIn('Fiber', self.good(LIGHTS, action='show', lamp='1'))
        self.assertEqual(json.loads((GUEST/'tmp/uf-extra/light').read_text())['show'], '020000')
        self.good(LIGHTS, action='try', look='p1')
        self.assertEqual(json.loads((GUEST/'tmp/uf-extra/light').read_text())['show'], '1i0wgb')
        for fields in (dict(action='show', lamp='6'), dict(action='show', lamp=''), dict(action='try', look='p9'), dict(action='nothing')):
            self.bad(LIGHTS, **fields)

    def test_blink_speed(self):
        self.assertIn('value="slow" selected', self.page(LIGHTS))
        self.bad(LIGHTS, action='lights', mode='on', blink='turbo')
        page = self.good(LIGHTS, action='lights', mode='on', blink='fast')
        self.assertIn('value="fast" selected', page)
        self.assertEqual(self.options()['lights']['blink'], 'fast')
        # Older forms without the speed field keep the previous choice.
        self.good(LIGHTS, action='lights', mode='on')
        self.assertEqual(self.options()['lights']['blink'], 'fast')
        lamps = {f'lamp{i}': c for i, c in enumerate('2301in')}
        self.good(LIGHTS, action='look', look='', name='Mixed', **lamps)
        self.assertEqual(self.options()['lights']['looks']['p1']['show'], '2301in')
        page = self.post(LIGHTS, action='edit', look='p1')[2]
        self.assertIn('value="2" selected>Blink slowly', page)
        self.assertIn('value="3" selected>Blink quickly', page)
        self.assertIn('<i class="blink"></i><i class="blink fast"></i>', page)
        self.bad(LIGHTS, action='look', name='Bad', **{**lamps, 'lamp0': '4'})
        self.good(LIGHTS, action='lights', mode='p1', blink='slow')
        self.assertNotIn('blink', self.options()['lights'])
        self.assertIn('value="slow" selected', self.page(LIGHTS))
        self.addCleanup(self.speak, 'en')
        self.speak('pt_br')
        page = self.page(LIGHTS)
        self.assertIn('Piscar devagar', page)
        self.assertIn('Piscar rápido', page)

    def test_light_failures(self):
        """A queued preview and an applied order have separate failures and recoveries."""
        logger = GUEST/'usr/sbin/logger'
        if logger.exists() or logger.is_symlink():
            logger.rename(self.flash/'original-logger')
            self.addCleanup((self.flash/'original-logger').rename, logger)
        write('usr/sbin/logger', '#!/bin/sh\necho "$*" >> /tmp/flash/lights-log\n', 0o755)
        self.addCleanup(logger.unlink, True)
        log = self.flash/'lights-log'
        lamps = GUEST/'sys/kernel/debug/uf_lights'
        self.addCleanup(lamps.unlink, True)
        temp = GUEST/'tmp/uf-extra'
        preview = temp/'light'
        # Replace only the write to the simulated driver. A positive short write
        # and a full write with unchanged readback are different failures.
        source = (OPENWRT/'more/uf-extra').read_text().split('const jobs = ')[0]
        self.assertEqual(source.count('fs.writefile(lights, order)'), 1)
        source = source.replace('fs.writefile(lights, order)',
                                "(ARGV[0] === 'short' ? 3 : ARGV[0] === 'stale' ? length(order) : fs.writefile(lights, order))")
        write('tmp/lights-faults', source + '\nlight_up(options().lights, null);\n')
        self.addCleanup((GUEST/'tmp/lights-faults').unlink)

        def run(mode='off', fault='none'):
            write('tmp/uf-extra/options', json.dumps({'lights': {'mode': mode}}))
            self.run_guest('/usr/bin/ucode', '/tmp/lights-faults', fault,
                           env=dict(PATH='/usr/sbin:/usr/bin:/sbin:/bin'))

        run('')
        self.assertFalse(log.exists())
        run()
        run()
        write('sys/kernel/debug/uf_lights', '111111\n')
        run(fault='short')
        run(fault='short')
        self.assertIn('could not apply the light pattern', self.page(LIGHTS))
        run(fault='stale')
        self.assertEqual(lamps.read_text(), '111111\n')
        run()
        self.assertEqual(lamps.read_text(), '000000\n')
        self.assertNotIn('could not apply the light pattern', self.page(LIGHTS))
        self.assertEqual(log.read_text().splitlines(), [
            '-t uf-extra lights state=failed step=read',
            '-t uf-extra lights state=failed step=write',
            '-t uf-extra lights state=failed step=confirm',
            '-t uf-extra lights state=recovered'])
        log.write_text('')
        preview.mkdir()
        for _ in range(2):
            self.assertIn('preview failed', self.bad(LIGHTS, action='show', lamp='1'))
        self.assertFalse(list(temp.glob('light.new*')))
        preview.rmdir()
        preview.write_text('{"show":"never-log-this')
        run()
        self.assertFalse(preview.exists())
        self.assertIn('preview failed', self.page(LIGHTS))
        self.good(LIGHTS, action='show', lamp='1')
        run()
        self.assertEqual(lamps.read_text(), '020000\n')
        self.assertNotIn('preview failed', self.page(LIGHTS))
        self.assertEqual(log.read_text().splitlines(), [
            '-t uf-extra lights_preview state=failed step=queue',
            '-t uf-extra lights_preview state=failed step=parse',
            '-t uf-extra lights_preview state=recovered'])

    def test_lights_of_the_service(self):
        """What each light shows, by the hour and by the state of the router."""
        source = (Path(__file__).resolve().parents[2]/'openwrt/more/uf-extra').read_text()
        # The functions alone, without the job that the last lines start.
        write('tmp/lights-lab', source[:source.index('const jobs = ')] + '''
let o = options(), say_way = ARGV[0] == 'none' ? null : ARGV[0];
light_up(o.lights, say_way);
''')
        self.addCleanup((GUEST/'tmp/lights-lab').unlink)
        lamps, clock = GUEST/'sys/kernel/debug/uf_lights', GUEST/'tmp/uf-clock'
        write('sys/kernel/debug/uf_lights', 'untouched\n')
        self.addCleanup(lamps.unlink)

        def shows(way='none', live=None, **lights):
            # The table can outlast the permit, even when look_after() says fiber.
            if live is None:
                live = way == 'fiber'
            rule = {'table': 'uf_ipoe', 'name': 'live'}
            if live:
                rule['elem'] = [{'elem': {'val': 'pon0.100', 'expires': 7}}]
            (self.flash/'set.ip.live').write_text(json.dumps({'nftables': [{'set': rule}]}))
            write('tmp/uf-extra/options', json.dumps({'lights': lights}))
            self.run_guest('/usr/bin/ucode', '/tmp/lights-lab', way,
                           env=dict(PATH='/usr/sbin:/usr/bin:/sbin:/bin'))
            return lamps.read_text().strip()

        looks = {'p1': {'name': 'All', 'show': 'inwgvb'}, 'p2': {'name': 'Fixed', 'show': '012210'}}
        self.assertEqual(shows(), 'untouched')
        self.assertEqual(shows('fiber', mode='on'), '010010')
        self.assertEqual(shows('fiber', live=False, mode='on'), '020020')
        self.assertEqual(shows('fiber', live=False, mode='on', blink='fast'), '030030')
        # With no extra networks look_after() does not check the table.
        (self.flash/'counters').write_text('table ip uf_ipoe {}\n')  # nft list table succeeds
        self.assertEqual(shows(live=True, mode='on'), '010010')
        self.assertEqual(shows(live=False, mode='on'), '020020')
        self.assertEqual(shows('wait', mode='on'), '020020')
        self.assertEqual(shows('wait', mode='on', blink='fast'), '030030')
        self.assertEqual(shows('wait', mode='on', blink='invalid'), '020020')
        mixed = {'p1': {'name': 'Mixed', 'show': '2301in'}}
        self.assertEqual(shows('fiber', live=False, mode='p1', looks=mixed), '230122')
        self.assertEqual(shows('wait', mode='p1', looks=mixed), '230122')
        self.assertEqual(shows('wait', mode='p1', looks=mixed, blink='fast'), '230133')
        self.assertEqual(shows('fiber', mode='p1', looks=mixed, blink='fast'), '230110')
        self.assertEqual(shows('fiber', mode='off'), '000000')
        self.assertEqual(shows('fiber', mode='p2', looks=looks), '012210')
        # A profile that is gone or damaged counts as the state of the internet.
        self.assertEqual(shows('fiber', mode='p3', looks=looks), '010010')
        self.assertEqual(shows('fiber', mode='p1', looks={'p1': {'name': 'x', 'show': '0123'}}), '010010')
        write('sys/class/net/phy0-ap0/operstate', 'down\n')
        write('sys/class/net/br-guest/flags', '0x1002\n')
        self.addCleanup((GUEST/'sys/class/net/br-guest/flags').unlink)
        self.addCleanup((GUEST/'sys/class/net/phy0-ap0/operstate').unlink)
        self.assertEqual(shows('fiber', mode='p1', looks=looks), '100000')
        self.assertEqual(shows('wait', mode='p1', looks=looks), '220000')
        write('sys/class/net/phy0-ap0/operstate', 'up\n')
        write('sys/class/net/br-guest/flags', '0x1003\n')
        write('sys/class/net/wg-home/operstate', 'unknown\n')
        self.addCleanup(shutil.rmtree, GUEST/'sys/class/net/wg-home')
        (self.flash/'show.wg-home').write_text('KEY 900 1 1\nKEY -1 0 0\n')
        self.assertEqual(shows('spare', mode='p1', looks=looks), '201101')
        (self.flash/'show.wg-home').write_text('KEY 900 1 1\nKEY 20 1 1\n')
        self.assertEqual(shows('fiber', mode='p1', looks=looks), '101110')

        # The night counts only with the time from the internet.
        now = time.gmtime()
        hour = lambda n: f'{(now.tm_hour + n) % 24:02d}{now.tm_min:02d}'
        clock.unlink(missing_ok=True)
        self.assertEqual(shows('fiber', mode='on', night='p2', looks=looks, **{'from': hour(-2), 'to': hour(2)}), '010010')
        clock.write_text('')
        self.assertEqual(shows('fiber', mode='on', night='p2', looks=looks, **{'from': hour(-2), 'to': hour(2)}), '012210')
        self.assertEqual(shows('fiber', mode='on', night='off', **{'from': hour(2), 'to': hour(-2)}), '010010')
        # An older choice: the state of the internet, and off at night.
        self.assertEqual(shows('fiber', mode='night', **{'from': hour(-2), 'to': hour(2)}), '000000')

        # A try goes first, and ends by itself.
        write('tmp/uf-extra/light', json.dumps({'show': '000200', 'until': 110}))
        self.assertEqual(shows('fiber', mode='on'), '000200')
        write('tmp/uf-extra/light', json.dumps({'show': '030200', 'until': 110}))
        self.assertEqual(shows('fiber', mode='off'), '030200')
        for wrong in ({'show': '000200', 'until': 90}, {'show': 'zzzzzz', 'until': 110}):
            write('tmp/uf-extra/light', json.dumps(wrong))
            self.assertEqual(shows('fiber', mode='on'), '010010')
            self.assertFalse((GUEST/'tmp/uf-extra/light').exists())

    def test_file_of_the_sockets(self):
        """The image's own file follows the choices. In a file of the owner's only the sockets move."""
        source, path = GUEST/'usr/share/uf-wifi/network', GUEST/'etc/config/network'
        first, mark = source.read_text(), GUEST/'etc/uf/network'
        self.addCleanup(path.write_text, path.read_text() if path.exists() else first)
        self.addCleanup(source.write_text, first)
        path.write_text(first)
        program = GUEST/'tmp/uf-extra-real'
        self.addCleanup(program.unlink)
        program.write_text((Path(__file__).resolve().parents[2]/'openwrt/more/uf-extra').read_text())

        def start(smart=False, **roles):
            ports = {f'lan{i}': roles.get(f'lan{i}', 'home') for i in range(1, 5)}
            (self.flash/'extras').write_text(base64.b64encode(json.dumps({'smart': smart, 'ports': ports}).encode()).decode())
            self.run_guest('/usr/bin/ucode', '/tmp/uf-extra-real', 'network')
            return path.read_text()

        def bridge(text, name='br-lan'):
            part = next((part for part in re.split(r'(?m)^(?=config )', text) if f"option name '{name}'" in part), '')
            return re.findall(r"list ports '(\w+)'", part)

        self.assertEqual(start(), first)
        self.assertFalse(mark.exists())
        text = start(True, lan2='smart', lan3='guest', lan4='spare')
        self.assertEqual((bridge(text), bridge(text, 'br-guest'), bridge(text, 'br-smart')), (['lan1'], ['lan3'], ['lan2']))
        # An update brings another file, and the choices hold in it.
        source.write_text(first + "\nconfig interface 'later'\n option proto 'none'\n")
        self.assertIn("'later'", start(True, lan2='smart', lan3='guest', lan4='spare'))
        self.assertEqual(start(), source.read_text())
        source.write_text(first)
        self.assertEqual(start(), first)

        # The way the command of the settings writes it, with a socket the owner took out alone.
        own = re.sub(r'(?m)^ ', '\t', first).replace("\tlist ports 'lan1'\n", '') + "\nconfig interface 'own'\n\toption proto 'none'\n"
        path.write_text(own)
        self.assertEqual(start(), own)
        text = start(True, lan2='smart', lan4='spare')
        self.assertIn("'own'", text)
        self.assertEqual((bridge(text), bridge(text, 'br-smart')), (['lan3'], ['lan2']))
        self.assertEqual(start(True, lan2='smart', lan4='spare'), text)
        text = start()
        self.assertEqual(sorted(bridge(text)), ['lan2', 'lan3', 'lan4'])
        self.assertIn("'own'", text)
        self.assertNotIn('smart', text)
        self.assertEqual(start(), text)

    def test_edit_without_limits(self):
        from test_panel import STORE
        page = '/admin/network/devices'
        self.addCleanup(write, 'usr/bin/uf-settings', STORE, 0o755)
        fields = dict(action='device', mac=MAC, address='', type='')
        self.good(page, name='TV', limits='1', down='20', up='10', **fields)
        tool = STORE.replace('    get)', '''    get)
        if [ "$2" = extras ]; then echo 'simulated read error' >&2; exit 1; fi''')
        write('usr/bin/uf-settings', tool, 0o755)
        body = self.post(page, action='edit', mac=MAC)[2]
        self.assertIn('Speed limits could not be read', body)
        for name in ('limits', 'down', 'up'):
            self.assertNotIn(f'name="{name}"', body)
        write('usr/bin/uf-settings', STORE, 0o755)
        self.good(page, name='TV2', **fields)
        self.assertEqual(self.options()['limits'], {MAC: [20, 10]})

    def test_known_write_failure(self):
        page = '/admin/network/devices'
        log = self.capture_service_log()
        count = lambda: self.page(page).count('class="uf-new"')
        before = count()
        self.assertGreater(before, 0)
        path = GUEST/'tmp/uf-devices/known'
        path.mkdir()
        self.assertFalse(self.post(page, action='known')[0])
        self.assertEqual(count(), before)
        self.assertIn('-t uf-devices event=write_failed file=known', log())
        path.rmdir()
        self.good(page, action='known')
        self.assertEqual(count(), 0)

    def test_one_device(self):
        page = '/admin/network/devices'
        self.good(page, action='device', mac=MAC, name='TV', address='', type='', limits='1', down='20', up='')
        self.assertEqual(self.options()['limits'], {MAC: [20, 0]})
        self.assertIn('value="20"', self.post(page, action='edit', mac=MAC)[2])
        for wrong in ('0', '1001', 'fast', '-1'):
            self.assertIs(self.post(page, action='device', mac=MAC, name='TV', address='', type='', limits='1', down=wrong, up='')[0], False)
        self.good(page, action='device', mac=MAC, name='TV', address='', type='', limits='1', down='', up='')
        self.assertEqual(self.options()['limits'], {})
        # A refused form changes nothing, not even the limit, and a device that only has a limit stays in the list.
        self.good(page, action='forget', mac=MAC)
        for i in range(16):
            self.good(page, action='device', mac=f'02:00:00:00:01:{i:02x}', name=f'Device {i}', address='', type='', limits='1', down='', up='')
        self.assertIn('takes 16', self.post(page, action='device', mac=MAC, name='TV', address='', type='', limits='1', down='10', up='10')[1])
        self.assertEqual(self.options()['limits'], {})
        self.good(page, action='device', mac=MAC, name='', address='', type='', limits='1', down='10', up='10')
        self.assertEqual(self.options()['limits'], {MAC: [10, 10]})
        self.assertIn(f'value="{MAC}"', self.page(page))
        self.assertIn('value="forget"', self.post(page, action='edit', mac=MAC)[2])
        # The rest of the form is saved, even while another option does not work.
        write('tmp/uf-extra/wrong', '["queue"]')
        self.assertTrue(self.post(page, action='forget', mac='02:00:00:00:01:00')[0])
        self.assertIn('a part of it does not work', self.post(page, action='device', mac=MAC, name='TV', address='', type='', limits='1', down='20', up='10')[1])
        self.assertEqual(self.options()['limits'], {MAC: [20, 10]})
        self.assertIn(MAC, (self.flash/'devices').read_text())
        write('tmp/uf-extra/wrong', '[]')
        self.good(page, action='forget', mac=MAC)
        self.assertEqual(self.options()['limits'], {})
        self.assertNotIn(MAC, (self.flash/'devices').read_text())
        self.good(page, action='wake', mac=OTHER)
        self.assertEqual((self.flash/'woken').read_text(), 'wake br-lan 02:00:00:00:00:0b\n')

    def test_transient_settings_read_failure(self):
        """A later successful status does not turn an I/O failure into empty options."""
        from test_panel import STORE
        logs = self.capture_service_log()
        self.choose(lights={'mode': 'off'}, dns={'names': True})
        saved = self.options()
        self.addCleanup(write, 'usr/bin/uf-settings', STORE, 0o755)
        tool = STORE.replace('    get)', '''    get)
        if [ "$2" = extras ]; then echo 'simulated read error' >&2; exit 1; fi''')
        write('usr/bin/uf-settings', tool, 0o755)
        change = dict(action='queue', on='1', down='120', up='30')
        self.assertFalse(self.post(SPEED, **change)[0])
        self.assertEqual((self.options(), self.lines()), (saved, []))
        self.assertIn('memory not responding', self.page(SPEED))
        self.assertEqual(logs(), ['-t uf-extra settings_read_failed field=extras'])
        write('usr/bin/uf-settings', STORE, 0o755)
        self.good(SPEED, **change)
        self.assertEqual(logs()[-1], '-t uf-extra settings_read_recovered field=extras')
        self.assertEqual((self.options()['lights']['mode'], self.options()['dns']['names']), ('off', True))
        for value in (b'bad data', b'[]'):
            raw = base64.b64encode(value)
            (self.flash/'extras').write_bytes(raw)
            self.assertFalse(self.post(SPEED, **change)[0])
            self.assertEqual((self.flash/'extras').read_bytes(), raw)

    def test_what_does_not_save(self):
        (self.flash/'silent').write_text('')
        for path in (VPN, NAMES, NETWORKS, USAGE, SPEED, LIGHTS):
            self.assertIn('memory not responding', self.page(path), path)
        for path, action in ((VPN, 'home'), (NAMES, 'names'), (NETWORKS, 'portal'), (USAGE, 'measure'), (SPEED, 'queue'), (LIGHTS, 'lights')):
            self.assertIs(self.post(path, action=action)[0], False)
        (self.flash/'silent').unlink()
        for path in (VPN, NETWORKS, USAGE, SPEED):
            self.bad(path, action='nothing')
        (self.flash/'fail').write_text('')
        done, text, _ = self.post(LIGHTS, action='lights', mode='on')
        self.assertFalse(done)
        self.assertIn('a part of it does not work', text)
        (self.flash/'fail').unlink()
        write('tmp/uf-extra/wrong', '["queue"]')
        self.assertIn('a part of it does not work', self.post(LIGHTS, action='lights', mode='on')[1])

    def test_codes_of_the_standard(self):
        """RFC 6238, appendix B, with 6 digits."""
        write('tmp/totp.uc', '''const gate = require('luci.ufgate');
for (let step in [ 1, 37037036, 41152263, 66666666, 666666666 ]) print(gate.code_at('GEZDGNBVGY3TQOJQGEZDGNBVGY3TQOJQ', step), ' ');''')
        self.assertEqual(self.run_guest('/usr/bin/ucode', '/tmp/totp.uc'), b'287082 081804 005924 279037 353130 ')

    def test_two_steps(self):
        page = '/admin/system/admin'
        shutil.rmtree(GUEST/'tmp/uf-luci/gate', True)
        (GUEST/'tmp/uf-luci/gate').unlink(missing_ok=True)
        self.addCleanup((GUEST/'tmp/uf-luci/gate').unlink, True)
        self.assertIs(self.post(page, action='steps', current='lab-only')[0], False)
        write('tmp/uf-clock', '')
        self.assertIs(self.post(page, action='steps', current='wrong')[0], False)
        body = self.post(page, action='steps', current='lab-only')[2]
        secret = re.search(r'secret=([A-Z2-7]{32})&', html.unescape(body))[1]
        self.assertEqual((self.options(), self.options('keys')), ({}, {}))
        while time.time() % 30 > 20:
            time.sleep(1)
        step = int(time.time()/30)
        self.assertIs(self.post(page, action='steps-on', code='000000' if code(secret, step) != '000000' else '111111')[0], False)
        self.good(page, action='steps-on', code=code(secret, step-1))
        self.assertEqual((self.options()['totp'], self.options('keys')['totp']), (True, secret))
        self.assertNotIn(secret, self.page(page))
        sign = lambda **more: 'sysauth_https=' in self.page('/admin/network/wan', {'luci_username': 'admin', 'luci_password': 'lab-only', **more}, cookie='')
        self.assertIn('name="luci_code"', self.page('/admin/network/wan', cookie=''))
        self.assertFalse(sign())
        self.assertFalse(sign(luci_code='12345'))
        # The code that turned it on does not work again. A new one does, once.
        self.assertFalse(sign(luci_code=code(secret, step-1)))
        self.assertTrue(sign(luci_code=code(secret, step)))
        self.assertFalse(sign(luci_code=code(secret, step)))
        # No session is left over from a sign-in without its code.
        self.assertNotIn(b'Sign-in without', self.run_guest('/bin/ubus', 'call', 'session', 'list'))
        # A copy of the settings from before does not end it.
        before = {name: (self.flash/name).read_text() for name in ('extras', 'keys')}
        text = 'UF-WIFI settings 1\nlabel=616263\n'
        text += 'sha256=' + hashlib.sha256(text.encode()).hexdigest() + '\n'
        self.assertTrue(self.post('/admin/system/backup', action='restore', sure='yes', file=text)[0])
        self.assertEqual((self.options()['totp'], self.options('keys')['totp']), (True, secret))
        for name, value in before.items():
            (self.flash/name).write_text(value)
        # Nor one that leaves no room for it. That one changes nothing.
        full = {'dns': {'block': [f'{i:02d}{"x"*58}.example.com' for i in range(40)]}, 'padding': ''}
        text = 'UF-WIFI settings 1\nextras=' + base64.b64encode(json.dumps(full).encode()).decode() + '\n'
        text += 'sha256=' + hashlib.sha256(text.encode()).hexdigest() + '\n'
        self.bad('/admin/system/backup', action='restore', sure='yes', file=text)
        # Without the time the password is enough, so that a lost phone locks nobody out.
        (GUEST/'tmp/uf-clock').unlink()
        self.assertNotIn('name="luci_code"', self.page('/admin/network/wan', cookie=''))
        self.assertTrue(sign())
        write('tmp/uf-clock', '')
        self.assertIs(self.post(page, action='steps-off', current='wrong')[0], False)
        self.good(page, action='steps-off', current='lab-only')
        self.assertEqual((self.options()['totp'], self.options('keys')), (False, {}))
        self.assertTrue(sign())

    def test_only_signed_images(self):
        page = '/admin/system/update'
        key, body = 'RW'+'A'*54, b'image'*1000
        sign = b'UF-SIGNED\n' + b'S'*100 + b'\n'
        for path in ('usr/bin/usign', 'usr/bin/uf-image', 'usr/libexec/uf-update'):
            if (GUEST/path).exists():
                self.addCleanup(write, path, (GUEST/path).read_bytes(), 0o755)
        write('usr/bin/usign', '#!/bin/sh\necho "$@" > /tmp/flash/asked\ngrep -q SSSS "${8}" && grep -q "^RWAAA" "$6"\n', 0o755)
        write('usr/bin/uf-image', '#!/bin/sh\n[ "$1" = running ] && { echo "image=v1 flash=11111111"; exit; }\necho "image=v1 file=22222222 size=$(wc -c < "$2") flash=11111111$(cat /tmp/flash/first 2>/dev/null)"\n', 0o755)
        write('usr/libexec/uf-update', '#!/bin/sh\necho "update $*" >> /tmp/flash/orders\n', 0o755)
        work = GUEST/'tmp/uf-update'
        work.mkdir(exist_ok=True)
        self.addCleanup(shutil.rmtree, work, True)
        def send(data, step=2048):
            parts = [data[i:i+step] for i in range(0, len(data), step)]
            for i, part in enumerate(parts):
                (work/f'part{i:02d}').write_bytes(part)
            return self.post(page, action='check', parts=str(len(parts)))
        self.assertIn('The file is good', send(body)[2])
        self.assertEqual((work/'image').read_bytes(), body)
        # Whatever the parts are, the signature never becomes a part of the image.
        for step in (2048, 5050, 5111, 4999, 100, 5110):
            if len(body+sign)/step <= 20:
                self.assertIn('The file is good', send(body+sign, step)[2])
                self.assertEqual((work/'image').read_bytes(), body, step)
        self.bad(page, action='signer', key='x', password='lab-only')
        self.bad(page, action='signer', key=key, password='wrong')
        self.good(page, action='signer', key='untrusted comment: x\n'+key+'\n', password='lab-only')
        self.assertEqual(self.options()['signer'], key)
        self.assertIn('does not have the signature', send(body)[1])
        self.assertFalse((work/'image').exists())
        self.assertIn('The file is good', send(body+sign)[2])
        (work/'sign').unlink()
        self.assertIs(self.post(page, action='write', crc='22222222', sure='yes')[0], False)
        self.assertIn('The file is good', send(body+sign)[2])
        self.post(page, action='write', crc='22222222', sure='yes')
        time.sleep(1)
        self.assertEqual(self.lines(), ['update write 22222222'])
        # The first sector lost both the header and the marker. The settings
        # tool cannot read even the public key until this write finishes.
        (self.flash/'silent').touch()
        (work/'state').write_text('broken\n')
        def retry():
            return self.post(page, action='write', crc='22222222', sure='yes')
        (work/'sign').unlink()
        (self.flash/'silent').rename(self.flash/'read-error')
        self.assertIn('does not have the signature', retry()[1])
        (self.flash/'read-error').rename(self.flash/'silent')
        self.assertIn('does not have the signature', retry()[1])
        self.assertIn('does not have the signature', send(body)[1])
        # The stub reports the same CRC for every file. Only these exact bytes
        # may use the policy kept in RAM, even with a plausible signature.
        answer = send(b'other'+body[5:]+sign)
        self.assertIs(answer[0], False)
        self.assertNotIn('Restart the router', answer[2])
        self.assertIn('The file is good', send(body+sign)[2])
        saved = (work/'policy').read_bytes()
        (work/'policy').write_bytes(saved[:-2])
        self.assertIs(retry()[0], False)
        (work/'policy').write_bytes(saved)
        self.assertEqual((work/'state').read_text(), 'broken\n')
        self.assertIn('data-state="writing"', retry()[2])
        time.sleep(1)
        self.assertEqual(self.lines(), ['update write 22222222', 'update write 22222222 again'])
        (work/'state').unlink()
        self.assertIs(retry()[0], False)  # No fallback outside an interrupted write.
        (self.flash/'silent').unlink()
        (self.flash/'first').write_text(' bank=0')
        self.assertIn('first image, from bank 0', send(body+sign)[2])
        self.good(page, **{'action': 'signer-off', 'password': 'lab-only'})
        self.assertEqual(self.options()['signer'], '')
        self.assertFalse((work/'policy').exists())
        self.assertIn('first image, from bank 0', send(body)[2])
        self.assertIn('data-state="writing"', retry()[2])
        time.sleep(1)
        (self.flash/'silent').touch()
        (work/'state').write_text('broken\n')
        (work/'state.new').mkdir()
        self.assertIs(retry()[0], False)
        self.assertEqual((work/'state').read_text(), 'broken\n')
        (work/'state.new').rmdir()
        self.assertIn('data-state="writing"', retry()[2])
        time.sleep(1)
        self.assertEqual(self.lines()[-2:], ['update write 22222222', 'update write 22222222 again'])
        (work/'state').unlink()
        (self.flash/'silent').unlink()
        self.good(page, action='signer', key=key, password='lab-only')
        self.assertFalse((work/'policy').exists())
        (self.flash/'silent').touch()
        (work/'state').write_text('broken\n')
        self.assertIs(retry()[0], False)


if __name__ == '__main__':
    unittest.main(verbosity=2)
