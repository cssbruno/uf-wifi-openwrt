# SPDX-License-Identifier: GPL-2.0-only
"""The Wi-Fi page of the fiber image with its own MIPS programs. Every name and password here is made up.

Runs with test_panel.py in the private test namespace.
"""
import base64
import html
import json
from pathlib import Path
import re
import shutil
import sys
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_panel import GUEST, Panel, write

PAGE = '/admin/network/wifi'
WORD = 'old;pass,word:"1"\\'
CONFIG = f'''
config wifi-device 'radio0'
	option type 'mac80211'
	option channel '1'
	option disabled '0'

config wifi-iface 'ufiber'
	option device 'radio0'
	option mode 'ap'
	option network 'lan'
	option ssid 'My; "home"'
	option encryption 'psk2+ccmp'
	option key '{WORD}'
'''


class Wifi(Panel):
    def setUp(self):
        self.flash = self.store()
        self.config(CONFIG)
        # Each test starts with a new settings store and matching local notes.
        self.addCleanup(shutil.rmtree, GUEST/'etc/uf-keep', True)
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-keep')
        self.assertEqual(self.keep('mark')[0], 0)

    def config(self, text=None):
        if text is not None:
            write('etc/config/wireless', text)
        return (GUEST/'etc/config/wireless').read_text()

    def option(self, section, name):
        part = re.search(rf"^config \S+ '{section}'\n((?:\t.*\n)*)", self.config(), re.M)
        found = part and re.search(rf"^\toption {name} '(.*)'$", part[1], re.M)
        return found and found[1]

    def kept(self):
        return base64.b64decode((self.flash/'wireless').read_text()).decode()

    def test_name_and_password(self):
        first = self.page(PAGE)
        self.assertIn('value="My; &#34;home&#34;"', first)
        for secret in ('old;', 'pass,word', html.escape(WORD)):
            self.assertNotIn(secret, first)
        done, answer, body = self.post(PAGE, action='home', name=' Café <b>', password='new password 1')
        self.assertTrue(done, answer)
        self.assertEqual((self.option('ufiber', 'ssid'), self.option('ufiber', 'key')), ('Café <b>', 'new password 1'))
        self.assertEqual(self.kept(), self.config())
        for text in (body, self.page(PAGE)):
            self.assertNotIn('new password 1', text)
            self.assertNotIn('Café <b>', text)
        # Without a password the old one stays.
        self.assertTrue(self.post(PAGE, action='home', name='Other', password='')[0])
        self.assertEqual((self.option('ufiber', 'ssid'), self.option('ufiber', 'key')), ('Other', 'new password 1'))
        before = self.config()
        for name, word in (('', ''), ('x'*33, ''), ('é'*17, ''), ('a\tb', ''), ('a\nb', ''), ('ok', 'x'*7), ('ok', 'x'*64),
                           ('ok', ' 12345678'), ('ok', '12345678 '), ('ok', 'senhaç123'), ('ok', '12345\n6789'), ('ok', '1234567\x7f')):
            done, answer, body = self.post(PAGE, action='home', name=name, password=word)
            self.assertFalse(done, (name, word))
            if len(word) > 6:
                self.assertNotIn(word, body)
        self.assertEqual(self.config(), before)
        self.assertTrue(self.post(PAGE, action='home', name='é'*16, password='x'*63)[0])

    def test_no_change_or_failed_launch(self):
        marker = GUEST/'tmp/uf-wifi.applied'
        marker.unlink(missing_ok=True)
        answer = self.post(PAGE, action='home', name='My; "home"', kind='wpa2', password='')
        self.assertEqual(answer[:2], (True, 'Nothing was changed.'))
        self.assertFalse(marker.exists())
        helper = 'usr/libexec/uf-wifi'
        self.addCleanup(write, helper, (GUEST/helper).read_bytes(), 0o755)
        write(helper, '#!/bin/sh\nexit 1\n', 0o755)
        self.assertEqual(self.post(PAGE, action='wake')[:2], (False, 'The Wi-Fi did not start. Try again.'))
        self.assertFalse(marker.exists())
        (GUEST/helper).unlink()
        waiting = GUEST/'tmp/uf-restart.needed'
        self.addCleanup(waiting.unlink, True)
        self.assertEqual(self.post(PAGE, action='home', name='New', password='')[:2],
                         (False, 'Saved. Restart the router to apply the Wi-Fi settings.'))
        self.assertTrue(waiting.exists())
        self.assertFalse(marker.exists())

    def test_nothing_changes_without_the_flash(self):
        before = self.config()
        (self.flash/'refuse').touch()
        self.assertEqual(self.post(PAGE, action='home', name='New', password='')[1], 'Could not save. The previous settings were kept.')
        self.assertEqual(self.config(), before)
        self.assertNotIn('could not save it', self.page(PAGE))
        (self.flash/'refuse').unlink()
        (GUEST/'tmp/uf-keep/wireless').unlink()
        self.assertIn('still starting', self.post(PAGE, action='home', name='New', password='')[1])
        self.assertEqual(self.config(), before)
        self.assertEqual(self.keep('mark')[0], 0)

    def test_rollback_failure(self):
        """If the rollback file cannot be created, the form must not claim success or retry the save."""
        (self.flash/'refuse').touch()
        blocked = GUEST/'etc/config/wireless.back'
        blocked.mkdir()
        self.addCleanup(blocked.rmdir)
        ok, message, _ = self.post(PAGE, action='home', name='Pending', password='')
        self.assertFalse(ok)
        self.assertIn('could not restore', message)
        self.assertEqual(self.option('ufiber', 'ssid'), 'Pending')
        self.assertTrue((GUEST/'tmp/uf-keep/missed').exists())
        self.assertFalse((self.flash/'wireless').exists())

    def test_after_an_undo(self):
        """The flash has the Wi-Fi of before and the radio still has the other one. No save says that it worked, and none is lost."""
        # Simulate a fresh overlay. With a persistent one CONFIG itself is
        # recoverable even before it reaches the settings store.
        write('etc/uf-files', 'none\n')
        self.addCleanup(write, 'etc/uf-files', 'flash\n')
        old = "config wifi-device 'radio0'\n\toption old '1'\n"
        self.assertEqual((self.keep('wireless')[0], self.keep('mark')[0]), (1, 0))
        self.assertTrue(self.post(PAGE, action='home', name='Oops', password='')[0])
        now = self.config()
        for text in (old, ''):
            (self.flash/'wireless').write_text(base64.b64encode(text.encode()).decode())
            for fields in (dict(action='home', name='Oops', password=''), dict(action='home', name='Other', password=''),
                           dict(action='hours', **{'from': '22:00', 'to': '06:00', 'day0': '1'})):
                done, answer, body = self.post(PAGE, **fields)
                self.assertFalse(done)
                self.assertIn('needs a restart first', answer)
                self.assertEqual((self.kept(), self.config()), (text, now))
            self.assertNotIn('was not saved', self.page(PAGE))
        # The second undo.
        (self.flash/'wireless').write_text(base64.b64encode(now.encode()).decode())
        self.assertTrue(self.post(PAGE, action='home', name='Other', password='')[0])
        self.assertEqual(self.kept(), self.config())

    def test_card_only_on_request(self):
        for action in ('home', 'x', 'suggest'):
            self.assertNotIn('data-code', self.post(PAGE, action=action, name='', password='')[2])
        self.assertNotIn('data-code', self.page(PAGE))
        def shown(**changes):
            text = CONFIG
            for name, value in changes.items():
                text = re.sub(rf"option {name} '.*'", lambda _: f"option {name} '{value}'", text)
            self.config(text + ("\toption hidden '1'\n" if 'hidden' in changes else ''))
            body = self.post(PAGE, action='show', which='home')[2]
            found = re.search('data-code="([^"]*)"', body)
            self.assertIn('no-store', body.split('\r\n\r\n')[0].replace('\n', ' '))
            return found and html.unescape(found[1]), html.unescape(body)
        code, body = shown()
        self.assertEqual(code, r'WIFI:T:WPA;S:My\; \"home\";P:old\;pass\,word\:\"1\"\\;;')
        self.assertIn(WORD, body)
        for kind, start in {'sae': 'SAE', 'sae-mixed': 'WPA', 'psk-mixed+ccmp': 'WPA', 'psk2': 'WPA'}.items():
            self.assertTrue(shown(encryption=kind)[0].startswith(f'WIFI:T:{start};S:'), kind)
        code, body = shown(encryption='none')
        self.assertEqual(code, r'WIFI:T:nopass;S:My\; \"home\";;')
        self.assertNotIn(WORD, body)
        self.assertIn('has no password', self.page(PAGE))
        self.assertEqual(shown(ssid='x', key='12345678', hidden=1)[0], 'WIFI:T:WPA;S:x;P:12345678;H:true;;')
        self.assertIsNone(shown(encryption='wpa2')[0])
        # A password for an open network makes it a protected one.
        shown(encryption='none')
        self.assertTrue(self.post(PAGE, action='home', name='x', password='12345678')[0])
        self.assertEqual(self.option('ufiber', 'encryption'), 'psk2+ccmp')

    def test_protection(self):
        chosen = lambda name: re.search('value="([^"]*)" selected', self.page(PAGE).split(f'<select id="{name}"')[1].split('</select>')[0])
        for kind, option in {'both': 'sae-mixed', 'wpa3': 'sae', 'wpa2': 'psk2+ccmp'}.items():
            self.assertTrue(self.post(PAGE, action='home', name='x', password='', kind=kind)[0])
            self.assertEqual((self.option('ufiber', 'encryption'), chosen('kind')[1]), (option, kind))
        self.assertEqual(self.option('ufiber', 'key'), WORD)
        self.assertEqual(self.kept(), self.config())
        before = self.config()
        for kind in ('sae', 'none', '3', 'WPA3'):
            self.assertFalse(self.post(PAGE, action='home', name='x', password='', kind=kind)[0], kind)
        self.assertEqual(self.config(), before)
        # What the standard page set stays, also when the name or the password changes.
        self.config(CONFIG.replace('psk2+ccmp', 'psk-mixed+tkip'))
        self.assertEqual(chosen('kind'), None)
        self.assertIn('As set on the Wireless page', self.page(PAGE))
        self.assertTrue(self.post(PAGE, action='home', name='y', password='12345678', kind='')[0])
        self.assertEqual(self.option('ufiber', 'encryption'), 'psk-mixed+tkip')
        self.config(CONFIG.replace('psk2+ccmp', 'sae-mixed') + "\toption ieee80211w '0'\n")
        self.assertTrue(self.post(PAGE, action='home', name='y', password='', kind='both')[0])
        self.assertEqual(self.option('ufiber', 'ieee80211w'), '0')
        self.assertTrue(self.post(PAGE, action='home', name='y', password='', kind='wpa3')[0])
        self.assertIsNone(self.option('ufiber', 'ieee80211w'))
        # An open network looks like one, and nothing protects it without a password.
        self.config(CONFIG.replace('psk2+ccmp', 'none'))
        self.assertEqual(chosen('kind')[1], 'open')
        for kind in ('wpa2', 'both', 'wpa3'):
            self.assertIn('Choose a password', self.post(PAGE, action='home', name='y', password='', kind=kind)[1])
        self.assertTrue(self.post(PAGE, action='home', name='Still open', password='', kind='open')[0])
        self.assertEqual((self.option('ufiber', 'encryption'), self.option('ufiber', 'ssid')), ('none', 'Still open'))
        self.assertTrue(self.post(PAGE, action='home', name='y', password='12345678', kind='wpa3')[0])
        self.assertNotIn('value="open"', self.page(PAGE))
        self.assertFalse(self.post(PAGE, action='home', name='y', password='', kind='open')[0])
        self.assertEqual(self.option('ufiber', 'encryption'), 'sae')
        self.assertTrue(self.post(PAGE, action='guest', name='Visitors', password='guest pass 1', hours='', kind='both')[0])
        self.assertEqual((self.option('guest', 'encryption'), chosen('guest-kind')[1]), ('sae-mixed', 'both'))

    def test_suggested_password(self):
        seen = set()
        for _ in range(4):
            body = self.post(PAGE, action='suggest', name='Typed', password='')[2]
            word = re.search('name="password" type="text" [^>]* value="([^"]*)"', body)[1]
            self.assertRegex(word, '^([a-hjkmnp-z2-9]{4}-){3}[a-hjkmnp-z2-9]{4}$')
            self.assertIn('value="Typed"', body)
            seen.add(word)
        self.assertEqual(len(seen), 4)
        self.assertEqual(self.option('ufiber', 'key'), WORD)

    def test_on_and_off(self):
        # Start from a fresh application, independent of any previous test's timing.
        write('tmp/uf-wifi.applied', '')
        self.addCleanup((GUEST/'tmp/uf-wifi.applied').unlink, True)
        self.assertIn('class="uf-pill busy">Starting', self.page(PAGE).replace(' data-live', ''))
        write('sys/class/net/phy0-ap0/operstate', 'up\n')
        self.addCleanup(shutil.rmtree, GUEST/'sys/class/net/phy0-ap0')
        self.assertIn('class="uf-pill good">On<', self.page(PAGE))
        self.assertTrue(self.post(PAGE, action='off')[0])
        self.assertEqual(self.option('radio0', 'disabled'), '1')
        self.assertIn("option disabled '1'", self.kept())
        body = self.page(PAGE)
        self.assertIn('class="uf-pill idle">Off<', body)
        self.assertIn('value="on"', body)
        self.assertTrue(self.post(PAGE, action='on')[0])
        self.assertEqual(self.option('radio0', 'disabled'), '0')
        # Turned off on the standard page, or removed there.
        self.config(CONFIG + "\toption disabled '1'\n")
        self.assertTrue(self.post(PAGE, action='on')[0])
        self.assertNotIn("disabled '1'", self.config())
        self.config(CONFIG.split("\nconfig wifi-iface")[0])
        self.assertEqual(self.post(PAGE, action='on')[1], 'Set up the network first.')
        self.assertFalse(self.post(PAGE, action='home', name='Again', password='')[0])
        self.assertTrue(self.post(PAGE, action='home', name='Again', password='12345678')[0])
        self.assertEqual([self.option('ufiber', name) for name in ('device', 'mode', 'network', 'ssid', 'encryption', 'key')],
                         ['radio0', 'ap', 'lan', 'Again', 'psk2+ccmp', '12345678'])

    def test_guest_timer_failure(self):
        logs = self.capture_service_log()
        guest = dict(action='guest', name='Visitors', password='guest pass 1', hours='1')
        before = self.config()
        until = GUEST/'tmp/uf-wifi/until'
        until.mkdir(parents=True, exist_ok=True)
        self.addCleanup(shutil.rmtree, until.parent, True)
        ok, message, _ = self.post(PAGE, **guest)
        self.assertFalse(ok)
        self.assertIn('Could not set the guest network time limit', message)
        self.assertEqual((self.config(), (self.flash/'wireless').exists()), (before, False))
        # A delayed network reload from the previous form can also log here.
        # There is no netifd in this guest. Count every timer diagnostic.
        self.assertEqual([line for line in logs() if 'guest_timer' in line],
                         ['-t uf-wifi event=guest_timer_failed stage=write'])
        until.rmdir()
        self.assertTrue(self.post(PAGE, **guest)[0])
        saved = self.config()
        self.assertEqual(until.read_text(), '3700\n')
        (self.flash/'refuse').touch()
        self.assertFalse(self.post(PAGE, **{**guest, 'hours': '4'})[0])
        self.assertEqual((until.read_text(), self.config(), self.kept()), ('3700\n', saved, saved))

    def test_guest_network(self):
        """What the page writes is what uf-wifi needs to let the network start."""
        guest = dict(action='guest', name='Visitors', password='guest pass 1', hours='')
        body = self.page(PAGE)
        self.assertIn('Guest network<span class="label">Off<', body)
        self.assertNotIn('value="guest-off"', body)
        for change, reason in (({'password': ''}, 'Choose a password'), ({'name': ''}, 'A network name'), ({'name': 'My; "home"'}, 'name of its own'),
                               ({'password': WORD}, 'another password'), ({'password': 'short'}, 'A password has'), ({'hours': '2'}, 'how long')):
            done, answer, body = self.post(PAGE, **{**guest, **change})
            self.assertEqual((done, reason in answer), (False, True), (change, answer))
            self.assertNotIn('guest pass 1', body)
        self.assertNotIn("'guest'", self.config())
        self.assertTrue(self.post(PAGE, **guest)[0])
        wanted = dict(device='radio0', mode='ap', network='guest', isolate='1', disabled='0', ssid='Visitors',
                      encryption='psk2+ccmp', key='guest pass 1', timed=None)
        self.assertEqual({name: self.option('guest', name) for name in wanted}, wanted)
        self.assertEqual((self.option('ufiber', 'ssid'), self.option('ufiber', 'key'), self.option('ufiber', 'network')), ('My; "home"', WORD, 'lan'))
        self.assertEqual(self.kept(), self.config())
        body = self.page(PAGE)
        self.assertIn('Guest network<span class="label success">Starting<', body)
        self.assertIn('id="uf-guest-state" data-live>', body)
        self.assertNotIn('guest pass 1', body)
        self.assertIn('WIFI:T:WPA;S:Visitors;P:guest pass 1;;', html.unescape(self.post(PAGE, action='show', which='guest')[2]))
        (GUEST/'sys/class/net/br-guest').mkdir()
        self.addCleanup((GUEST/'sys/class/net/br-guest').rmdir)
        self.assertIn('label success">On<', self.page(PAGE))

        # For some hours, counted from now. A restart, which empties /tmp, ends them.
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-wifi')
        self.assertTrue(self.post(PAGE, **{**guest, 'password': '', 'hours': '4'})[0])
        self.assertEqual((self.option('guest', 'timed'), self.option('guest', 'key')), ('4', 'guest pass 1'))
        self.assertEqual((GUEST/'tmp/uf-wifi/until').read_text(), f'{100+4*3600}\n')
        body = self.page(PAGE)
        self.assertIn('label success">On for another 4 h 0 min<', body)
        self.assertIn('<option value="4" selected>', body)
        write('proc/uptime', f'{100+4*3600-42}.50 1.00\n')
        try:
            body = self.page(PAGE)
            controls = ['uf-guest-state', 'uf-guest-save', 'uf-guest-actions']
            for name in controls:
                self.assertIn(f'id="{name}" data-live="42"', body)
            write('proc/uptime', f'{100+4*3600}.50 1.00\n')
            body = self.page(PAGE)
            self.assertIn('label">Off<', body)
            self.assertIn('value="guest">Turn on<', body)
            self.assertNotIn('value="guest-off"', body)
            for name in controls:
                self.assertNotIn(f'id="{name}" data-live', body)
        finally:
            write('proc/uptime', '100.00 100.00\n')
        (GUEST/'tmp/uf-wifi/until').unlink()
        self.assertIn('label">Off<', self.page(PAGE))
        self.assertTrue(self.post(PAGE, **{**guest, 'password': '', 'hours': ''})[0])
        self.assertIsNone(self.option('guest', 'timed'))

        write('tmp/uf-wifi/problem', 'clash\n')
        self.assertIn('your provider uses the same addresses', self.page(PAGE))
        write('tmp/uf-wifi/problem', '\n')
        self.assertTrue(self.post(PAGE, action='guest-off')[0])
        self.assertEqual(self.option('guest', 'disabled'), '1')
        self.assertIn('label">Off<', self.page(PAGE))
        self.assertFalse(self.post(PAGE, action='home', name='Visitors', password='')[0])
        # Whoever has the password of the guests must not get into the home.
        done, answer, body = self.post(PAGE, action='home', name='x', password='guest pass 1')
        self.assertEqual((done, 'Another network' in answer, 'guest pass 1' in body), (False, True, False))
        self.assertEqual(self.option('ufiber', 'key'), WORD)
        smart = "\nconfig wifi-iface 'smart'\n\toption device 'radio0'\n\toption mode 'ap'\n\toption network 'smart'\n\toption ssid 'Things'\n\toption key 'smart pass 1'\n"
        before = self.config()
        self.config(before + smart)
        self.assertIn('name of its own', self.post(PAGE, **{**guest, 'name': 'Things', 'password': ''})[1])
        self.assertIn('Another network', self.post(PAGE, action='home', name='x', password='smart pass 1')[1])
        self.config(before)
        # Whatever the standard page did to it, turning it on here sets it right.
        for before, after in (("option isolate '1'", "option isolate '0'"), ("option network 'guest'", "option network 'lan'"),
                              ("option network 'guest'", "option network 'guest lan'")):
            self.config(self.config().replace(before, after).replace("option disabled '1'", "option disabled '0'"))
            self.assertIn('Changed on the Wireless page', self.page(PAGE))
            self.assertTrue(self.post(PAGE, **{**guest, 'password': ''})[0])
            self.assertEqual({name: self.option('guest', name) for name in wanted}, wanted)
        self.assertTrue(self.post(PAGE, action='off')[0])
        self.assertIn('label">Off<', self.page(PAGE))
        self.assertEqual(self.post(PAGE, **guest)[1], 'Turn the Wi-Fi on first.')

    def test_accepted_wake_with_pending_rename(self):
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-wifi', True)
        self.addCleanup(shutil.rmtree, GUEST/'sys/class/net/phy0-ap0', True)
        write('tmp/uf-wifi/hours', 'off 7f22000600\n')
        write('tmp/uf-wifi/hours.new', 'out 7f22000600\n')
        self.assertIn('Off by hours', self.page(PAGE))
        (GUEST/'tmp/uf-wifi/accepted').mkdir()
        write('sys/class/net/phy0-ap0/operstate', 'up\n')
        self.assertIn('class="uf-pill good">On<', self.page(PAGE))
        (GUEST/'tmp/uf-wifi/hours.new').replace(GUEST/'tmp/uf-wifi/hours')
        self.assertIn('class="uf-pill good">On<', self.page(PAGE))

    def test_hours(self):
        hours = {'action': 'hours', 'from': '23:00', 'to': '06:30', 'day0': '1', 'day6': '1'}
        self.assertIn('label">Never<', self.page(PAGE))
        for change in ({'from': ''}, {'to': '23:00'}, {'from': '24:00'}, {'day0': '', 'day6': ''}, {'to': "06:30'"}):
            self.assertFalse(self.post(PAGE, **{**hours, **change})[0], change)
        self.assertNotIn('uf-plan', self.config())
        self.assertTrue(self.post(PAGE, **hours)[0])
        # Two hex digits for the days, Monday first, as uf-wifi reads them.
        self.assertEqual(self.option('plan', 'hours'), '4123000630')
        self.assertEqual(self.kept(), self.config())
        body = self.page(PAGE)
        self.assertIn('label success">23:00 to 06:30<', body)
        self.assertIn('do not count for now', body)
        self.assertIn('only opens with a LAN cable', body)
        self.assertEqual(re.findall(r'type="time" value="([^"]*)"', body), ['23:00', '06:30'])
        self.assertEqual(re.findall(r'name="(day\d)" value="1" checked', body), ['day0', 'day6'])
        write('tmp/uf-clock', '')
        self.addCleanup((GUEST/'tmp/uf-clock').unlink)
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-wifi')
        self.assertNotIn('do not count for now', self.page(PAGE))
        self.assertNotIn('value="wake"', self.page(PAGE))
        write('tmp/uf-wifi/hours', 'off 4123000630\n')
        body = self.page(PAGE)
        self.assertIn('class="uf-pill idle">Off by hours<', body)
        self.assertIn('value="wake"', body)
        write('tmp/uf-wifi/hours', 'skip 4123000630\n')
        body = self.page(PAGE)
        self.assertIn('stays on this time', body)
        self.assertNotIn('Off by hours', body)
        self.assertTrue(self.post(PAGE, **{**hours, 'from': '', 'to': ''})[0])
        self.assertNotIn('plan', self.config())
        self.assertIn('label">Never<', self.page(PAGE))

    def test_best_channel(self):
        """Only a scan on request, a reason, and nothing changes without the second button."""
        def around(*networks):
            write('tmp/radio/scan.phy0-ap0', json.dumps({'results': [
                {'ssid': '<b>neighbor', 'channel': channel, 'signal': signal} for channel, signal in networks]}))
        def look():
            body = self.post(PAGE, action='scan')[2]
            self.assertNotIn('neighbor', body)
            advice = re.search(r'<p><strong>([^<]*)</strong> ([^<]*)</p>', body)
            return advice.groups(), re.findall(r'data-title="(?:Channel|Other networks|Strongest)">(?:<strong>)?([^<]*)', body), body

        self.assertEqual(self.post(PAGE, action='scan')[1], 'Turn the Wi-Fi on first.')
        write('sys/class/net/phy0-ap0/operstate', 'up\n')
        self.addCleanup(shutil.rmtree, GUEST/'sys/class/net/phy0-ap0')
        self.addCleanup(shutil.rmtree, GUEST/'tmp/radio', True)
        self.assertIn('could not look around', self.post(PAGE, action='scan')[1])
        before = self.config()
        around()
        advice, table, body = look()
        self.assertEqual(advice, ('Stay on channel 1.', 'No other network disturbs it.'))
        self.assertEqual(table, ['1', 'None', '-', '6', 'None', '-', '11', 'None', '-'])
        self.assertNotIn('value="channel"', body)
        around((1, -45), (1, -60), (3, -50), (6, -40), (11, -80), (36, -20), (1, 'x'))
        advice, table, body = look()
        self.assertEqual(advice, ('Channel 11 looks better.', 'The other networks on it are fewer or weaker.'))
        # Channel 3 reaches both of its neighbors, and 36 is another band.
        self.assertEqual(table, ['1', '3', '-45 dBm', '6', '2', '-40 dBm', '11', '1', '-80 dBm'])
        self.assertIn('name="channel" value="11"', body)
        # A small difference is no reason to change.
        around((1, -80), (6, -40), (11, -92))
        self.assertEqual(look()[0], ('Stay on channel 1.', 'No other channel is clearly better.'))
        around((1, -30), (6, -30))
        self.assertEqual(look()[0], ('Channel 11 looks better.', 'No other network disturbs it.'))
        self.assertEqual(self.config(), before)
        for wrong in ('', '2', '14', 'auto', "11'", '36'):
            self.assertFalse(self.post(PAGE, action='channel', channel=wrong)[0], wrong)
        self.assertEqual(self.config(), before)
        self.assertTrue(self.post(PAGE, action='channel', channel='11')[0])
        self.assertEqual((self.option('radio0', 'channel'), self.kept()), ('11', self.config()))
        self.assertIn('Channel<span class="label">11<', self.page(PAGE))

    def test_in_portuguese(self):
        """Every state in the other language: the same codes, the same escapes and no English left."""
        words = self.words()
        def look(action=None, **fields):
            body = self.post(PAGE, action=action, **fields)[2] if action else self.page(PAGE)
            shown = self.seen(body)
            self.assertEqual([one for one, _ in words if one in shown], [], action)
            return html.unescape(re.search('id="uf-state"[^>]*class="([^"]*)"', body)[1]), shown, body
        shown_days = lambda body: set(re.findall(r'type="checkbox" name="day\d"[^>]*> ([^<]*)<', body))
        def badges(body):
            return re.findall('<span class="label( success)?">([^<]*)<', body)

        self.speak('pt_br')
        self.addCleanup(self.speak, 'en')
        level, shown, body = look()
        self.assertEqual((level, badges(body)), ('uf-pill busy', [('', 'Desligado'), ('', 'Nunca'), ('', '1')]))
        self.assertIn('Iniciando', shown)
        write('sys/class/net/phy0-ap0/operstate', 'up\n')
        self.addCleanup(shutil.rmtree, GUEST/'sys/class/net/phy0-ap0')
        level, shown, body = look()
        self.assertEqual(level, 'uf-pill good')
        self.assertTrue({'Ligado', 'Wi-Fi avançado', 'Wi-Fi de convidados'} <= shown)
        # The card, with a name and a password that need care.
        body = look('show', which='home')[2]
        card = body.split('id="uf-card"')[1].split('</section>')[0]
        self.assertIn('<dt>Rede Wi-Fi</dt><dd>My; "home"</dd>\n<dt>Senha</dt>', html.unescape(card))
        self.assertIn(r'data-code="WIFI:T:WPA;S:My\; \"home\";P:old\;pass\,word\:\"1\"\\;;"', html.unescape(card))
        self.config(CONFIG.replace('My; "home"', '<b>%s&').replace(WORD, '<i>%d&amp;'))
        body = look('show', which='home')[2]
        self.assertNotIn('<b>%s', body)
        self.assertNotIn('<i>%d', body)
        self.assertIn('<b>%s&', html.unescape(body))
        self.config(CONFIG)
        # Refused, then with a time limit, and a password that is only suggested.
        guest = dict(name='Visitas', password='guest pass 1', hours='4')
        self.assertIn('A senha dos convidados precisa ser diferente da senha da sua rede.', look('guest', **{**guest, 'password': WORD})[1])
        self.assertRegex(look('suggest', name='x', password='')[2], 'type="text" [^>]* value="[a-z0-9-]{19}"')
        (GUEST/'sys/class/net/br-guest').mkdir()
        self.addCleanup((GUEST/'sys/class/net/br-guest').rmdir)
        self.addCleanup(shutil.rmtree, GUEST/'tmp/uf-wifi')
        look('guest', **guest)
        self.assertEqual(badges(look()[2])[0], (' success', 'Ligado, termina em 4 h 0 min'))
        write('proc/uptime', f'{100+4*3600-30}.00 1.00\n')
        try:
            self.assertEqual(badges(look()[2])[0], (' success', 'Ligado, termina em menos de um minuto'))
        finally:
            write('proc/uptime', '100.00 100.00\n')
        write('tmp/uf-wifi/problem', 'clash\n')
        self.assertIn('Desligado, porque a sua operadora usa os mesmos endereços', look()[1])
        self.assertNotIn('guest pass 1', look()[2])
        self.assertIn('WIFI:T:WPA;S:Visitas;P:guest pass 1;;', html.unescape(look('show', which='guest')[2]))
        self.config(self.config().replace("option isolate '1'", "option isolate '0'"))
        self.assertIn('Alterado na página Wi-Fi avançado', look()[1])
        # The hours
        self.assertFalse('wake' in look('hours', **{'from': '23:00', 'to': '06:30', 'day0': '1'})[2])
        self.assertEqual(badges(look()[2])[1], (' success', '23:00 às 06:30'))
        self.assertTrue({'seg', 'dom'} <= shown_days(look()[2]))
        write('tmp/uf-wifi/hours', 'off 0123000630\n')
        level, shown, body = look()
        self.assertEqual((level, 'Desligado pelo horário' in shown, 'value="wake"' in body), ('uf-pill idle', True, True))
        write('tmp/uf-wifi/hours', 'skip 0123000630\n')
        write('tmp/uf-clock', '')
        self.addCleanup((GUEST/'tmp/uf-clock').unlink)
        self.assertIn('Desta vez o Wi-Fi fica ligado. O horário volta a valer na próxima vez.', look()[1])
        # The channel
        self.addCleanup(shutil.rmtree, GUEST/'tmp/radio', True)
        self.assertIn('O rádio não conseguiu procurar outras redes. Tente de novo em um minuto.', look('scan')[1])
        write('tmp/radio/scan.phy0-ap0', json.dumps({'results': [{'channel': 1, 'signal': -45}, {'channel': 6, 'signal': -40}]}))
        level, shown, body = look('scan')
        self.assertIn('O canal 11 parece melhor.', shown)
        self.assertIn('name="channel" value="11"', body)
        self.assertIn('Mudando para o canal 11. O Wi-Fi para por alguns segundos, e os aparelhos voltam sozinhos.', look('channel', channel='11')[1])
        look('off')
        self.assertIn('Desligado', look()[1])

    def test_session(self):
        cookie, type(self).cookie = self.cookie, ''
        self.addCleanup(setattr, type(self), 'cookie', cookie)
        for data in (None, {'token': 'x', 'action': 'show', 'which': 'home'}):
            body = self.page(PAGE+('/apply' if data else ''), data)
            self.assertIn('Status: 403', body)
            self.assertNotIn('data-code', body)
        type(self).cookie = cookie
        self.assertNotIn('data-code', self.page(PAGE+'/apply', {'token': 'x', 'action': 'show', 'which': 'home'}))


if __name__ == '__main__':
    unittest.main()
