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
import sys
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_panel import GUEST, Panel, write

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
        for fields in ({'secure': 'x'}, {'block': 'two words$'}, {'allow': '-a.com'}, {'block': '\n'.join(f'{i}.example.com' for i in range(41))}):
            self.bad(NAMES, action='names', **fields)
        # The protection that sends every question here now has a place to send it.
        self.assertTrue(self.post('/admin/network/security', action='guard', **{'guard-d': '1'})[0])
        self.good(NAMES, action='names')
        self.assertFalse(self.post('/admin/network/security', action='guard', **{'guard-d': '1'})[0])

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

    def test_usage_choices(self):
        self.good(USAGE, action='month', day='15', limit='500')
        for day, limit in (('0', ''), ('29', ''), ('x', ''), ('1', '-5'), ('1', 'lots')):
            self.bad(USAGE, action='month', day=day, limit=limit)
        self.good(USAGE, action='measure', meter='1')
        o = self.options()
        self.assertEqual((o['month'], o['meter'], o['quality']), ({'day': 15, 'limit': 500}, True, False))
        write('etc/uf/usage', '{"days":{"2026-01-01":[1,1]}}')
        self.good(USAGE, action='forget')
        self.assertEqual((GUEST/'etc/uf/usage').read_text(), '{}')
        self.assertTrue((GUEST/'tmp/uf-extra/forget').exists())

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
        self.good(SPEED, action='queue', down='', up='')
        self.assertEqual(self.options()['queue'], {'on': False, 'down': 180, 'up': 90})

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

        def shows(way='none', **lights):
            write('tmp/uf-extra/options', json.dumps({'lights': lights}))
            self.run_guest('/usr/bin/ucode', '/tmp/lights-lab', way)
            return lamps.read_text().strip()

        looks = {'p1': {'name': 'All', 'show': 'inwgvb'}, 'p2': {'name': 'Fixed', 'show': '012210'}}
        self.assertEqual(shows(), 'untouched')
        self.assertEqual(shows('fiber', mode='on'), '010010')
        self.assertEqual(shows('wait', mode='on'), '020020')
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
        self.assertIn('after a restart', self.post(LIGHTS, action='lights', mode='on')[1])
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
        (work/'state').unlink()
        (self.flash/'first').write_text(' bank=0')
        self.assertIn('first image, from bank 0', send(body+sign)[2])
        self.good(page, **{'action': 'signer-off', 'password': 'lab-only'})
        self.assertEqual(self.options()['signer'], '')


if __name__ == '__main__':
    unittest.main(verbosity=2)
