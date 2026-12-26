# SPDX-License-Identifier: GPL-2.0-only
"""The Connection page of the fiber image with its own MIPS programs: history, test, buttons and diagnostics.

Runs with test_panel.py in the private test namespace. Every secret here is made up.
"""
import base64
import fcntl
import html
import json
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import threading
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_panel import GUEST, PON, STATE, Panel, write

import fiber_bank

LOG = GUEST/'tmp/uf-events'
DRIVER = GUEST/'sys/kernel/debug/uf_fiber'
READ = '''const e = require('luci.ufevents'); let s = e.read(); printf('%J', { ...s, sums: e.totals(s) });'''
CHANNEL = ('channel=sampled state=5 superframe=1 los=0 lof=0 lom=0 fec=1 rx_crc=3 tx_checks=9 us_fec=0 '
           'normal_empty=0 urgent_empty=0 suppression=0\n')
# The shell and what it starts are programs of this PC, see run() below.
TOOLS = {
    'usr/bin/uf-settings': 'cat "/tmp/flash/$2" 2>/dev/null',
    'usr/libexec/uf-saved': 'echo "saved $*" >> /tmp/calls; [ "$1" != set ] || cat >> /tmp/saved',
    'etc/init.d/uf-ipoe': 'echo "client $*" >> /tmp/calls', 'etc/init.d/uf-laser': 'echo "laser $*" >> /tmp/calls',
    'sbin/logread': 'cat /tmp/syslog', 'bin/dmesg': 'cat /tmp/kernel',
    'usr/bin/nslookup': 'echo "nslookup $*" >> /tmp/calls; exec /bin/sh /tmp/nslookup',
    'usr/bin/nc': 'echo "nc $*" >> /tmp/calls; cat >> /tmp/asked; exec /bin/sh /tmp/nc',
    'usr/bin/killall': 'echo "killall $*" >> /tmp/calls',
}
FOUND = "printf 'Server:\\t\\t203.0.113.53\\nAddress:\\t203.0.113.53:53\\n\\nNon-authoritative answer:\\n" \
        "Name:\\texample.com\\nAddress: 192.0.2.10\\nName:\\texample.com\\nAddress: 192.0.2.11\\n'\n"
ANSWER = "printf 'HTTP/1.1 200 OK\\r\\nServer: x\\r\\n\\r\\nhello'\n"


class Connection(Panel):
    @classmethod
    def setUpClass(cls):
        super().setUpClass()
        # The emulator cannot start a second MIPS program. Lend the guest a shell.
        for name in ('bash', 'cat', 'sleep', 'yes', 'tail'):
            path = shutil.which(name)
            # Replace the actual BusyBox links. /usr/bin precedes /bin in the page's PATH.
            target = {'bash': 'bin/sh', 'tail': 'usr/bin/tail', 'yes': 'usr/bin/yes'}.get(name, 'bin/'+name)
            write(target, Path(path).read_bytes(), 0o755)
            for library in re.findall(r'(/lib\S+|/usr/lib\S+) \(', sp.check_output(['ldd', path], text=True)):
                write('lib64/'+Path(library).name, Path(library).read_bytes(), 0o755)
        for name, body in TOOLS.items():
            write(name, f'#!/bin/sh\n{body}\n', 0o755)
        for name in ('tmp/flash', 'proc/net', 'proc/sys/kernel', 'sys/class/net/pon0/statistics', 'sys/class/net/lan1'):
            (GUEST/name).mkdir(parents=True, exist_ok=True)
        cls.closing, Connection.stuck = False, 0
        thread = threading.Thread(target=cls.driver, daemon=True)
        thread.start()
        cls.addClassCleanup(thread.join, 5)
        cls.addClassCleanup(lambda: setattr(Connection, 'closing', True))

    @classmethod
    def driver(cls):
        """The fiber driver: takes an order and then shows the new state."""
        while not Connection.closing:
            try:
                text = DRIVER.read_text()
            except FileNotFoundError:
                text = ''
            if text.startswith('laser-'):
                with (GUEST/'tmp/calls').open('a') as calls:
                    calls.write(text)
                stuck, Connection.stuck = text.startswith('laser-off') and Connection.stuck > 0, Connection.stuck - 1
                DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'] if text.startswith('laser-on') else
                                  'fiber=v1 state=stuck error=0 ended=0 restarts=1 releases=0 registration=0\n' if stuck else
                                  'fiber=v1 state=off error=0 ended=0 restarts=1 releases=1 registration=0\n')
            time.sleep(.02)

    def setUp(self):
        if LOG.exists():
            shutil.rmtree(LOG) if LOG.is_dir() else LOG.unlink()
        for name in ('calls', 'saved', 'asked', 'syslog', 'kernel', 'uf-clock', 'uf-laser.changed', 'uf-laser.failed'):
            (GUEST/'tmp'/name).unlink(missing_ok=True)
        for path in (GUEST/'tmp/flash').iterdir():
            path.unlink()
        write('tmp/flash/serial', 'TEST00000000\n')
        write('tmp/flash/slid-raw', 'secret1234')
        for name, value in STATE.items():
            write(name, value)
        for name, value in PON.items():
            write('sys/class/net/pon0/'+name, value+'\n')
        write('sys/class/net/pon0/onu_channel', CHANNEL)
        write('tmp/nslookup', FOUND)
        write('tmp/nc', ANSWER)
        self.up(100000)
        self.address('100.64.7.20', 'ppp-wan')

    def address(self, ip, dev='ppp-wan'):
        for name in ('ppp-wan', 'pon0.600'):
            sp.run(['ip', 'link', 'del', name], capture_output=True)
        self.addCleanup(sp.run, ['ip', 'link', 'del', dev], capture_output=True)
        if ip:
            sp.run(['ip', 'link', 'add', dev, 'type', 'dummy'], check=True)
            sp.run(['ip', 'addr', 'add', ip+'/32' if dev == 'ppp-wan' else ip+'/24', 'dev', dev], check=True)

    def up(self, seconds):
        write('proc/uptime', f'{seconds}.00 1.00\n')

    def note(self, *lines, name='new'):
        LOG.mkdir(mode=0o700, exist_ok=True)
        with (LOG/name).open('a') as log:
            log.write(''.join(f'\n{line} .' for line in lines))

    def read(self):
        return json.loads(self.run_guest('/usr/bin/ucode', '-e', READ))

    def events(self):
        return [(e['code'], *e['args'], e['n']) for e in self.read()['list']]

    def shown(self, path='/admin/status/connection', data=None):
        return html.unescape(self.page(path, data))

    def token(self):
        return re.search('name="token" value="([0-9a-f]+)"', self.page('/admin/status/connection'))[1]

    def press(self, page='/admin/status/connection/apply', **fields):
        return self.shown(page, {'token': self.token(), **fields})

    def calls(self, name='calls'):
        path = GUEST/'tmp'/name
        return path.read_bytes().decode() if path.exists() else ''

    # ---- The history ----

    def test_two_services_one_event(self):
        """The slow one repeats what the fast one said, and the driver's own number tells apart new stops."""
        self.note('10.00 laser on', '10.00 line down', '12.00 line up', '15.00 up pppoe 600', '20.00 line up', '20.00 laser on',
                  '100.00 stop last=signal phase=5 trips=1', '100.50 down line', '107.00 stop last=signal phase=5 trips=1', '107.00 line down',
                  '110.00 stop last=signal phase=3 trips=4', '117.00 line up', '119.00 line up', '125.00 up pppoe 600')
        self.assertEqual(self.events(), [('boot', 1), ('laser', 'on', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1),
            ('stop', 'signal', '5', 1), ('down', 'light', 1), ('stop', 'signal', '3', 3), ('line', 'up', 1), ('up', 'pppoe', '600', 1)])
        state = self.read()
        self.assertEqual((state['drops'], state['offline'], state['trips'], state['online']), (1, 24.5, 4, True))

    def test_line_after_a_save(self):
        """The laser was off for a moment that no service saw."""
        self.note('10.00 line up', '50.00 owner save', '58.00 line up', '60.00 line up', '65.00 up pppoe 600')
        self.assertEqual(self.events(), [('boot', 1), ('line', 'up', 1), ('owner', 'save', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1)])

    def test_out_of_order(self):
        self.note('30.00 up dhcp 0', '20.00 line up', '10.00 laser on')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'laser', 'line', 'up'])
        self.note('70.00 up dhcp 0', '60.00 down lease')
        self.assertEqual((self.read()['drops'], self.read()['online'], self.read()['offline']), (1, True, 10))

    def test_repeats_are_one_line(self):
        self.note('10.00 line up', *(f'{20+15*i}.00 net call 8' for i in range(500)))
        self.note(*(f'{9000+i}.00 net call 8' for i in range(7)))
        last = self.read()['list'][-1]
        self.assertEqual((last['first'], last['last'], last['n']), (20, 9006, 507))
        self.assertIn('No answer from the PPPoE server · 507 times', self.shown())

    def test_interruptions_and_their_time(self):
        """What the owner did does not count, nor a quick change of the address."""
        self.note('50.00 up pppoe 600',
                  '1000.00 owner reconnect', '1001.00 down stop', '1010.00 up pppoe 600',
                  '1030.00 down ppp 16', '1035.00 up pppoe 600',
                  '2000.00 owner erase', '2001.00 down ppp 5', '5000.00 up pppoe 600',
                  '6000.00 down renew', '6002.00 up pppoe 600', '6002.00 net address',
                  '7000.00 down ppp 16', '7030.00 up pppoe 600',
                  '20000.00 down fault', '20100.00 up pppoe 600', '90000.00 clear', '90010.00 up pppoe 600',
                  '99000.00 down line')
        sums = self.read()['sums']
        self.assertEqual((sums['all'], sums['online'], sums['since']), ({'drops': 5, 'offline': 5+30+100+10+1000}, False, 99000))
        self.assertEqual(sums['day'], {'drops': 3, 'offline': 100+10+1000})
        self.up(99000 + 86400 + 500)
        sums = self.read()['sums']
        self.assertEqual((sums['all']['offline'], sums['day']), (145 + 86900, {'drops': 0, 'offline': 86400}))
        self.assertIn('service', self.events()[-1])

    def test_slow_change_of_the_address(self):
        """Only after a while is it an interruption. Then its line stands at its own time."""
        self.note('10.00 up pppoe 600', '500.00 down renew', '520.00 net call 8', '600.00 up pppoe 600')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'up', 'down', 'net', 'up'])
        self.assertEqual(self.read()['sums']['all'], {'drops': 1, 'offline': 100})

    def test_bounds(self):
        """The newest 200 lines stay, and the sums stay right for all of them."""
        for block in range(5):
            self.note(*(line for i in range(block*100, block*100+100) for line in
                        (f'{100+i*20}.00 up pppoe 600', f'{110+i*20}.00 down ppp 16')))
            state = self.read()
        self.assertEqual((len(state['list']), state['drops'], state['offline'], len(state['gaps'])), (200, 500, 499*10, 100))
        self.assertEqual(sum(gap[3] for gap in state['gaps']), 499)
        self.assertLess((LOG/'history').stat().st_size, 48000)
        # A service that writes without an end costs no more memory than this.
        self.note(*(f'{20000+i}.00 net call {i % 7}' for i in range(20000)))
        self.assertEqual(self.read()['list'][-1]['args'], ['call', str(19999 % 7)])
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock'])
        self.assertLess(sum(path.stat().st_size for path in LOG.iterdir()), 48000)

    def test_damaged_lines(self):
        """Only whole lines with known words count. None of the rest reaches the page."""
        self.note('8.00 line', '9.00 line unknown', '9.50 line up extra',
                  '10.00 line up', '11.00 up pppoe <script>', '12.00 up pppoe 600', '13.00 down ppp 16 1 2 3 4', '14 down ppp 16',
                  '15.00 owner <b>', '16.00 stop last=signal phase=9 trips=1', '17.00 stop last=signal', '18.00 other thing',
                  '19.00 net call '+'9'*30, 'x'*5000, '20.00 owner nobody')
        with (LOG/'new').open('ab') as log:
            log.write(b'\n21.00 down \xff\0 .\n22.00 down pp')
        self.note('23.00 net silent')
        self.assertEqual(self.events(), [('boot', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1), ('owner', 'nobody', 1), ('net', 'silent', 1)])
        text = self.shown()
        self.assertIn('No answer to the request for an address', text)
        for word in ('nobody', '<script>', 'null'):
            self.assertNotIn(word, text[text.index('id="uf-history"'):text.index('id="uf-alarms"')])

    def test_damaged_or_missing_files(self):
        good = '20000.00 up pppoe 600'
        self.note('10.00 line up', '12.00 up pppoe 600', '15.00 down ppp 16')
        whole = self.read()
        kept = (LOG/'history').read_text()
        for text in ('', 'x', '{}', 'null', '[]', kept[:-20], kept.replace('"drops": 1', '"drops": "1"'), kept.replace('"n": 1', '"n": null', 1),
                     kept.replace('"gaps": [ ]', '"gaps": [ [ 1, 2 ] ]'), '{"v":1,"list":[]}'):
            (LOG/'history').write_text(text)
            self.note(good)
            state = self.read()
            self.assertEqual([e['code'] for e in state['list']], ['lost', 'up'], text)
            self.assertEqual((state['from'], state['online']), (20000, True), text)
            self.assertIn('The history begins here', self.shown())
        # Gone altogether, hours after the power-on.
        shutil.rmtree(LOG)
        self.assertEqual([e['code'] for e in self.read()['list']], ['lost'])
        # Something else under the names.
        for name in ('history', 'new', 'taken'):
            shutil.rmtree(LOG)
            LOG.mkdir(mode=0o700)
            (LOG/name).mkdir()
            self.read()
            self.note('100000.00 up pppoe 600')
            self.assertEqual(self.events()[-1], ('up', 'pppoe', '600', 1), name)
            self.assertTrue((LOG/'history').is_file(), name)
        shutil.rmtree(LOG)
        LOG.write_text('x')
        self.assertIn('Status: 200', self.shown())
        self.assertTrue(LOG.is_dir())
        self.assertEqual(whole['drops'], 1)

    def test_collector_cut_short(self):
        """Lines that were taken but not stored are not lost, and come before the later ones."""
        self.note('10.00 line up', name='taken')
        self.note('12.00 up dhcp 600')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        # With no room for the result the page still shows everything, and nothing is thrown away.
        (LOG/'history.new/x').mkdir(parents=True)
        self.note('20.00 down lease')
        for _ in range(2):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up', 'down'])
        shutil.rmtree(LOG/'history.new')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up', 'down'])
        self.assertFalse((LOG/'taken').exists())

    def test_collector_cut_short_with_large_backlog(self):
        """A second batch still needs to reach history after the first one is recovered."""
        self.note('10.00 line up', name='taken')
        self.note('x' * 131072, '12.00 up dhcp 600')
        for _ in range(3):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock'])

    def test_overflow_during_failed_store(self):
        self.note('10.00 line up', name='taken')
        self.note('x' * 131072, '12.00 up dhcp 600')
        (LOG/'history.new/x').mkdir(parents=True)
        for _ in range(2):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        self.note('14.00 down lease')
        shutil.rmtree(LOG/'history.new')
        for _ in range(4):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up', 'down'])
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock'])

    def test_clock_that_jumps(self):
        """Only the uptime is stored, so a date is right once the clock is, also for older events."""
        self.up(7300)
        self.note('100.00 up dhcp 600')
        text = self.shown()
        self.assertIn('2 h 0 min ago', text)
        self.assertIn('Dates appear once', text)
        self.assertNotRegex(text, r'ago · 20\d\d-')
        write('tmp/uf-clock', '')
        text = self.shown()
        shown = re.search(r'2 h 0 min ago · (\d{4}-\d\d-\d\d \d\d:\d\d)', text)[1]
        expected = [time.strftime('%Y-%m-%d %H:%M', time.gmtime(time.time() - 7200 - late)) for late in (0, 60)]
        self.assertIn(shown, expected)
        self.assertNotIn('Dates appear once', text)

    def test_every_cause_has_its_words(self):
        """Each cause of the driver and each code of the client gets a line in plain English."""
        names = re.findall(r'\[UF_TRIP_\w+\] = "(\w+)"', (fiber_bank.HERE/'gpon/rtl9607c_controller.c').read_text())
        self.assertIn('burst', names)
        names.remove('none')
        lines = [f'{100+i}.00 stop last={name} phase=5 trips={i+1}' for i, name in enumerate(names)]
        self.note(*lines)
        text = self.shown()
        for title in ('Fiber signal lost', 'Laser turned off by its own alarm', 'Taken off the line by the provider', 'Blocked by the provider',
                      'Laser turned off by the time limit', 'Management channel of the provider lost', 'The check is called "supply"'):
            self.assertIn(title, text)
        self.assertEqual(text.count('<li class="bad">'), len(names))
        # What the services can write, taken from their sources.
        overlay = fiber_bank.overlay()
        client = overlay['usr/bin/uf-ipoe'][1].decode()
        causes = set(re.findall(r'why=(\w+)', client)) | {'ppp'}
        words = [f'down {why}' for why in causes] + [f'net {word}' for word in re.findall(r'note net (\w+)', client) if word != 'call'] + \
            [f'net call {code}' for code in (1, 5, 8, 10, 16, 19)] + [f'down ppp {code}' for code in (1, 5, 15, 16, 19)] + \
            [f'laser {word}' for word in ('on', 'ended', 'stuck', 'refused')] + \
            [f'owner {word}' for word in ('save', 'erase', 'reconnect')]
        self.assertLess(20, len(set(words)))
        for word in words:
            shutil.rmtree(LOG)
            self.note('5.00 line up', '10.00 up pppoe 600', f'4000.00 {word}', *(['4100.00 up pppoe 600'] if word == 'down renew' else []))
            listed = self.shown().split('id="uf-history"')[1].split('</ol>')[0]
            self.assertEqual(listed.count('<li '), 5 if word == 'down renew' else 4, word)
            self.assertNotRegex(listed, 'null|undefined', word)

    def test_planned_restart(self):
        """The router says minutes after its start that the start was planned. The history then begins with that."""
        self.note('10.00 laser on', '12.00 line up')
        self.assertIn('<strong>The router started<', self.shown())
        self.note('240.00 restart planned')
        self.assertEqual(self.events(), [('boot', 'planned', 1), ('laser', 'on', 1), ('line', 'up', 1)])
        text = self.shown()
        self.assertIn('<strong>The router restarted at the planned time<', text)
        self.assertNotIn('The router started<', text)
        # A history that lost its beginning does not know when the router started.
        shutil.rmtree(LOG)
        self.note('90000.00 line up')
        self.assertEqual(self.events()[0], ('lost', 1))
        self.note('90001.00 restart planned')
        self.assertEqual(self.events()[0], ('lost', 1))

    def test_sentence(self):
        self.note('10.00 line up', '90000.00 up pppoe 600')
        text = self.shown()
        self.assertIn('Connected to the internet for 2 h 46 min.', text)
        write('tmp/uf-ipoe/state', 'ipoe=v1 generation=2 vid=600 index=9 mode=watch phase=retry\n')
        # The history does not know of it yet, so there is no time to tell.
        self.assertIn('<p>Connecting.</p>', self.shown())
        self.note('99940.00 down ppp 16')
        self.assertIn('Connecting. Offline for 1 min.', self.shown())

    def test_alarms_of_the_driver(self):
        self.assertIn('<dt>No light (LOS)</dt><dd>Not active</dd>', self.shown())
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('los=0', 'los=1'))
        self.assertIn('<dt>No light (LOS)</dt><dd>Active now</dd>', self.shown())
        write('sys/class/net/pon0/onu_channel', 'channel=unavailable\n')
        self.assertNotIn('No light (LOS)', self.shown())

    # ---- The buttons ----

    def test_only_with_the_token(self):
        for page in ('/admin/status/connection/apply', '/admin/status/connection/diagnostics'):
            for data in ({'action': 'reconnect'}, {'action': 'reconnect', 'token': '0'*32}):
                self.assertNotIn('Status: 200', self.page(page, data))
            self.assertNotIn('Status: 200', self.page(page))
            mine, Connection.cookie = self.cookie, ''
            try:
                self.assertNotIn('Status: 200', self.page(page, {'action': 'reconnect', 'token': '0'*32}))
            finally:
                Connection.cookie = mine
        self.assertEqual(self.calls(), '')
        self.assertIn('Invalid option.', self.press(action='other'))

    def test_reconnect(self):
        """Only the internet client starts again. The laser gets no order."""
        text = self.press(action='reconnect')
        self.assertIn('Connecting again.', text)
        self.assertIn('<title>UF-WIFI | Connection</title>', text)
        self.assertEqual(self.calls(), 'client restart\n')
        self.assertEqual(self.events()[-1][:2], ('owner', 'reconnect'))
        write('tmp/uf-saved', 'settings=v1 state=empty generation=0 serial=0 mac=0 slid=0 login=0 vlan=none\n')
        self.assertIn('Fill in the provider details first.', self.press(action='reconnect'))
        self.assertEqual(self.calls(), 'client restart\n')

    def test_history_of_the_buttons(self):
        """An order that the driver does not take is told as such."""
        page, details = '/admin/network/wan/apply', dict(action='save', access='dhcp', vid='600', slid='')
        self.assertIn('Connecting with it now.', self.press(page, **details))
        self.assertEqual([line for line in self.calls().splitlines() if line.startswith('laser-')], ['laser-off', 'laser-on vlan=600 password='+b'secret1234'.hex()])
        (GUEST/'tmp/flash/serial').unlink()		# The driver has another one than the flash, so the laser stays off
        text = self.press(page, **details)
        self.assertIn('Data saved. Connecting with it now. The driver did not take the saved serial number or MAC. The laser is still off. The router keeps trying.', text)
        self.assertIn('did not take the saved serial number', self.calls('uf-laser.failed'))
        write('tmp/flash/serial', 'TEST00000000\n')
        self.press(page, action='erase')
        self.assertEqual(self.calls('uf-laser.failed'), '')
        self.assertEqual([e[1] for e in self.events()[1:]], ['save', 'erase'])

    def test_no_switch_for_the_laser(self):
        """The panel has no way to turn the laser off, not even for a form of an older page."""
        for action in 'laser-off', 'laser-on':
            self.assertIn('Invalid option.', self.press('/admin/network/wan/apply', action=action))
        self.assertEqual((self.calls(), 'laser-o' in self.shown('/admin/network/wan')), ('', False))

    def test_busy_driver(self):
        """The driver does not answer for some seconds. That loses no form."""
        page, off = '/admin/network/wan/apply', 'fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n'
        orders = lambda: [line for line in self.calls().splitlines() if line.startswith('laser-')]
        fields = dict(token=self.token(), action='save', access='dhcp', vid='700', slid='')

        def busy(then, **data):
            DRIVER.unlink()
            if then:
                timer = threading.Timer(3, DRIVER.write_text, (then,))
                timer.start()
                self.addCleanup(timer.join)
            return self.shown(page, {**fields, **data})
        self.assertIn('Connecting with it now.', busy(STATE['sys/kernel/debug/uf_fiber']))
        self.assertEqual((self.calls('saved').split()[0], [order[:9] for order in orders()]), ('vlan=700', ['laser-off', 'laser-on ']))

        self.setUp()
        self.assertIn('Connecting with it now.', busy(off))
        self.assertEqual([order[:9] for order in orders()], ['laser-on '])

        # No answer at all: nothing is saved, no order is given, and the form is still there.
        self.setUp()
        text = busy(None)
        self.assertIn('Nothing was saved.', text)
        self.assertIn('name="access"', text)
        self.assertIn('<dt>GPON serial number</dt><dd>TEST00000000</dd>', text)
        self.assertEqual((self.calls('saved'), self.calls()), ('', ''))
        (GUEST/'sys/class/net/pon0/onu_identity').unlink()
        for path in ('wan', 'gpon'):
            self.assertIn('<dt>GPON serial number</dt><dd>No reading</dd>', self.shown('/admin/network/'+path))
        write('sys/class/net/pon0/onu_identity', '- 02:00:00:00:00:01\n')
        self.assertIn('<dt>GPON serial number</dt><dd>Not set</dd>', self.shown('/admin/network/wan'))

    def test_hang_up_before_the_laser(self):
        """The client learns that this end of the call was wanted, before pppd ends."""
        mark = GUEST/'tmp/uf-pppoe/hangup'
        mark.parent.mkdir(exist_ok=True)
        self.addCleanup(mark.unlink, True)
        write('usr/bin/killall', '#!/bin/sh\n[ ! -e /tmp/uf-pppoe/hangup ] || echo "marked $*" >> /tmp/calls\n', 0o755)
        self.addCleanup(write, 'usr/bin/killall', f'#!/bin/sh\n{TOOLS["usr/bin/killall"]}\n', 0o755)
        for name in ('ppp-wan', None):
            mark.unlink(True)
            self.setUp()
            if name:
                (GUEST/'sys/class/net/ppp-wan').mkdir()
            self.press('/admin/network/wan/apply', action='erase')
            self.assertEqual(('marked pppd\n' in self.calls(), mark.exists()), (bool(name), bool(name)))
            if name:
                (GUEST/'sys/class/net/ppp-wan').rmdir()

    def test_stop_that_is_not_confirmed(self):
        """Nothing is saved and the laser is not turned on again. uf-laser goes on, and the page says so."""
        page = '/admin/network/wan/apply'
        self.addCleanup(setattr, Connection, 'stuck', 0)
        Connection.stuck = 1
        text = self.press(page, action='save', access='dhcp', vid='600', slid='')
        self.assertRegex(text, 'Stop not confirmed[^<]* Nothing was saved[.]<')
        self.assertIn('The router checks again within a minute', text)
        self.assertEqual((self.calls('saved'), [line for line in self.calls().splitlines() if line.startswith('laser')]), ('', ['laser-off']))
        self.assertIn('Stop not confirmed. Laser blocked.', self.shown('/admin/network/gpon'))
        Connection.stuck = 0
        self.assertIn('Connecting with it now.', self.press(page, action='save', access='dhcp', vid='600', slid=''))

    def power_on(self):
        self.run_guest('/usr/bin/ucode', '-e', '''global.ubus = require("ubus").connect();
            require("luci.controller.ufnet").power_on();''')
        lines, _ = self.calls().splitlines(), (GUEST/'tmp/calls').unlink(True)
        return [line.split(' vlan=')[0] for line in lines]

    def test_orders_cut_short(self):
        """uf-laser finds what a page left behind when it was killed, and ends it."""
        off = 'fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n'
        self.assertEqual(self.power_on(), [])				# On, as it should be
        write('sys/kernel/debug/uf_fiber', off)			# Between off and on
        self.assertEqual(self.power_on(), ['laser-on'])
        write('sys/kernel/debug/uf_fiber', off)			# The client still has the data of before
        write('tmp/uf-laser.changed', '')
        self.assertEqual(self.power_on(), ['client restart', 'laser-on'])
        self.assertFalse((GUEST/'tmp/uf-laser.changed').exists())
        self.assertEqual(self.power_on(), [])
        write('sys/kernel/debug/uf_fiber', off.replace('=off', '=stuck'))	# Closed first
        self.assertEqual(self.power_on(), ['laser-off', 'laser-on'])

    def test_one_order_at_a_time(self):
        page, orders = '/admin/network/wan/apply', lambda: [line[:9] for line in self.calls().splitlines() if line.startswith('laser-')]
        fields = dict(action='save', access='dhcp', vid='700', slid='')
        token = self.token()
        lock = (GUEST/'tmp/uf-laser.lock').open('w')
        self.addCleanup(lock.close)
        fcntl.flock(lock, fcntl.LOCK_EX)
        self.assertIn('still busy with another order.', self.shown(page, dict(token=token, **fields)))
        self.assertEqual((self.calls('saved'), orders()), ('', []))
        # One that waits takes the state after the other one, not in the middle of it.
        DRIVER.write_text('fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n')
        timer = threading.Timer(2, fcntl.flock, (lock, fcntl.LOCK_UN))
        timer.start()
        self.assertIn('Connecting with it now.', self.shown(page, dict(token=token, **fields)))
        timer.join()
        self.assertEqual(orders(), ['laser-on '])

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_second_press(self):
        """The browser sends a form once. A download, or half a minute, opens it again."""
        source = (fiber_bank.HERE/'panel/uf-page.js').read_text()
        part = source[source.index('let sent ='):source.index('const paused =')]
        answer = sp.check_output(['node', '-e', '''const on = {}, timers = []; let busy = false;
const document = { addEventListener: (name, f) => { on[name] = f; } }, window = document, setTimeout = (f, ms) => timers.push([ f, ms ]);
const clearTimeout = id => { timers[id - 1] = null; };
''' + part + '''const out = [], press = (dataset, defaultPrevented) => {
    let stopped = false;
    on.submit({ target: { dataset }, defaultPrevented, preventDefault: () => { stopped = true; } });
    out.push([ !stopped, busy ]);
};
press({}, true); press({}); press({}); on.pageshow({ persisted: true }); press({});
if (timers[0] !== null || timers[1][1] !== 30000) throw Error('stale submit timeout');
timers[1][0](); press({ file: '' }); press({ file: '' }); console.log(JSON.stringify(out));'''], text=True)
        self.assertEqual(json.loads(answer), [[True, False], [True, True], [False, True], [True, True], [True, False], [False, False]])

    def other_vlan(self, vlans='100', untagged=0):
        write('sys/class/net/pon0/onu_binding', PON['onu_binding'].replace('vlans=600', 'vlans='+vlans).replace('untagged=0', f'untagged={untagged}')+'\n')
        rows = ['0:7:1:1:0:0']*untagged + [f'{vid}:0:0:0:0:0' for vid in vlans.split(',') if vid != '-']
        write('sys/class/net/pon0/onu_handoffs', f"handoffs=v1 generation=2 {' '.join(rows)}\n")
        (GUEST/'tmp/uf-ipoe/state').unlink(missing_ok=True)

    def test_vlan_that_the_provider_delivers(self):
        """The button is there only for one other service, and saves only its number."""
        button = lambda: re.findall('value="use-vlan">([^<]+)<', self.shown('/admin/network/wan'))
        self.assertEqual(button(), [])
        for case, expected in ((('100',), ['Use VLAN 100']), (('100,200',), []), (('-', 1), ['Connect without a VLAN']), (('100', 1), []), (('600',), [])):
            self.other_vlan(*case)
            self.assertEqual(button(), expected, case)
        self.other_vlan()
        write('tmp/flash/vlans', 'auto,100:0:\n')		# The owner uses it for something else
        self.assertEqual(button(), [])
        self.assertIn('something else', self.press('/admin/network/wan/apply', action='use-vlan', vid='100'))
        (GUEST/'tmp/flash/vlans').unlink()
        for vid in ('200', '600', '', '100x', '4084'):
            self.assertIn('something else', self.press('/admin/network/wan/apply', action='use-vlan', vid=vid))
        self.assertEqual(self.calls('saved'), '')
        text = self.press('/admin/network/wan/apply', action='use-vlan', vid='100')
        self.assertIn('Data saved.', text)
        self.assertEqual(self.calls('saved'), 'vlan=100\n')
        self.assertIn('client restart', self.calls())
        self.assertEqual(self.events()[-1][:2], ('owner', 'save'))

    def fields(self, text):
        """What the forms of a page would send."""
        found = {name: value for name, value in re.findall(r'<input (?=[^>]*name="(\w+)")(?=[^>]*value="([^"]*)")', text)}
        for name, body in re.findall(r'<select[^>]* name="(\w+)".*?>(.*?)</select>', text, re.S):
            found[name] = (re.findall(r'value="(\w+)" ?selected', body) or re.findall(r'value="(\w+)"', body))[0]
        return found

    def test_refused_forms_keep_their_fields(self):
        """One wrong field does not empty the others. The password never comes back."""
        page = '/admin/network/wan/apply'
        good = dict(access='pppoe', vid='701', priority='3', label='Home <b>', user='some"one@isp', slid='abc')
        for wrong in ({'slid': 'far too long'}, {'vid': '9999'}, {'user': 'some one'}, {'priority': '8'}, {'label': 'x'*81}):
            form = {**good, **wrong}
            raw = self.page(page, dict(token=self.token(), action='save', secret='do-not-show', **form))
            self.assertIn('alert-message error', raw)
            self.assertNotIn('do-not-show', raw)
            self.assertNotIn('Home <b>', raw)
            shown = {name: html.unescape(value) for name, value in self.fields(raw).items()}
            expected = {**form, **({'priority': '0'} if form['priority'] == '8' else {})}
            self.assertEqual({name: shown[name] for name in form}, expected, wrong)
            self.assertRegex(raw, r'id="uf-provider" data-part data-open>')
            self.assertIn('Type the password again.', raw)
        self.assertEqual((self.calls('saved'), self.calls()), ('', ''))
        # What was pasted with a space around it.
        text = self.press(page, action='save', secret='pass', **{**good, 'user': ' someone@isp ', 'slid': 'abc '})
        self.assertIn('Data saved.', text)
        self.assertLessEqual({'user=someone@isp', 'secret=pass', 'slid='+b'abc'.ljust(10, b'\0').hex()}, set(self.calls('saved').splitlines()))
        self.assertEqual(self.fields(self.page('/admin/network/wan'))['user'], '')

        page = '/admin/network/gpon/apply'
        rows = dict(policy='manual', vid0='30', name0='TV "1"', priority0='4', vid1='31x', name1='', priority1='0', vid2='', name2='', priority2='0')
        raw = self.page(page, dict(token=self.token(), action='vlans', **rows))
        self.assertIn('alert-message error', raw)
        shown = self.fields(raw)
        self.assertEqual({name: html.unescape(shown[name]) for name in rows}, rows)
        self.assertRegex(raw, r'id="uf-advanced" data-part data-open>')
        raw = self.page(page, dict(token=self.token(), action='identity', sn='TEST0000', mac='02:00:00:00:00:02'))
        self.assertEqual([self.fields(raw)[name] for name in ('sn', 'mac')], ['TEST0000', '02:00:00:00:00:02'])
        self.assertNotIn('data-open', raw)

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_patterns_of_the_fields(self):
        """The browser refuses what the router would, before anything is sent."""
        raw = self.page('/admin/network/wan')
        rules = {name: html.unescape(re.search(rf'<input id="{name}"[^>]* pattern="([^"]*)"', raw)[1]) for name in ('user', 'secret', 'slid')}
        cases = [('user', 'a@b', True), ('user', ' a@b ', True), ('user', 'a b', False), ('user', 'é', False), ('secret', '!~-', True), ('secret', 'a ', False),
                 ('slid', 'abc', True), ('slid', '0123456789', True), ('slid', '0123456789a', False), ('slid', '0f'*10, True), ('slid', 'a b', False)]
        answer = sp.check_output(['node', '-e', f'console.log(JSON.stringify({json.dumps([(rules[name], text) for name, text, _ in cases])}'
                                  '.map(x => new RegExp("^(?:" + x[0] + ")$", "v").test(x[1]))))'], text=True)
        self.assertEqual(json.loads(answer), [good for *_, good in cases])

    def test_internet_vlan_of_the_television(self):
        """The bridge of the television would keep the internet out."""
        tv = {'tv': 100, 'ports': {'lan1': 'home', 'lan2': 'tv'}}
        write('tmp/flash/extras', base64.b64encode(json.dumps(tv).encode()).decode()+'\n')
        fields = dict(action='save', access='dhcp', slid='')
        self.assertIn('VLAN 100 carries the television.', self.press('/admin/network/wan/apply', vid='100', **fields))
        self.other_vlan()
        self.assertNotIn('value="use-vlan"', self.shown('/admin/network/wan'))
        self.assertIn('something else', self.press('/admin/network/wan/apply', action='use-vlan', vid='100'))
        self.assertEqual((self.calls('saved'), self.calls()), ('', ''))
        # Without a socket for it the number is free.
        write('tmp/flash/extras', base64.b64encode(json.dumps({'tv': 100}).encode()).decode()+'\n')
        self.assertIn('Data saved.', self.press('/admin/network/wan/apply', vid='100', **fields))

    def test_internet_vlan_of_the_list(self):
        """A VLAN cannot be the internet and one of the others, whichever came first."""
        write('tmp/flash/vlans', 'manual,700:5:\n')
        fields = dict(action='save', access='dhcp', slid='')
        self.assertIn('VLAN 700 is in the list of extra VLANs.', self.press('/admin/network/wan/apply', vid='700', **fields))
        self.assertEqual((self.calls('saved'), self.calls()), ('', ''))
        self.assertIn('Data saved.', self.press('/admin/network/wan/apply', vid='70', **fields))
        self.assertIn('Data saved.', self.press('/admin/network/wan/apply', vid='', **fields))

    def test_address_and_its_kind(self):
        for ip, notice in (('100.64.0.1', 'shares this address'), ('100.127.255.254', 'shares this address'), ('10.1.2.3', 'private address'),
                           ('172.16.0.9', 'private address'), ('172.31.9.9', 'private address'), ('192.168.1.2', 'private address'),
                           ('100.63.0.1', None), ('100.128.0.1', None), ('172.32.0.1', None), ('203.0.113.9', None)):
            self.address(ip)
            text = self.shown('/admin/network/wan')
            self.assertIn(f'Internet address: <strong>{ip}</strong>', text)
            self.assertEqual('Port forwarding' in text, bool(notice), ip)
            if notice:
                self.assertIn(notice, text)
            summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            self.assertEqual(summary['address']['ip'], ip)
        self.address('198.51.100.7', 'pon0.600')
        self.assertIn('198.51.100.7', self.shown('/admin/network/wan'))
        # An address that is still there while the laser is off is not in use.
        write('sys/kernel/debug/uf_fiber', 'fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n')
        self.assertNotIn('Internet address', self.shown('/admin/network/wan'))

    def test_traffic(self):
        for name, value in (('rx_bytes', 123456789012), ('tx_bytes', 999)):
            write('sys/class/net/pon0/statistics/'+name, f'{value}\n')
        self.assertEqual(json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'traffic')), {'rx': 123456789012, 'tx': 999, 'time': 100000})
        text = self.shown('/admin/network/wan')
        self.assertIn('<dt>Received since power-on</dt><dd>123 GB</dd>', text)
        self.assertIn('<dt>Sent since power-on</dt><dd>999 B</dd>', text)
        for path in (GUEST/'sys/class/net/pon0/statistics').iterdir():
            path.unlink()
        self.assertNotIn('Received since', self.shown('/admin/network/wan'))

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_counter_that_starts_again(self):
        """A 32-bit counter goes on after 4 GB. Any other step back gives no speed."""
        rule = re.search(r'const more = .*?;\n', (fiber_bank.HERE/'panel/uf-page.js').read_text())[0]
        cases = '[[1500, 1000], [500, 2**32 - 500], [0, 5e9], [10, 2000], [6e9, 5e9]]'
        answer = sp.check_output(['node', '-e', rule + f'console.log(JSON.stringify({cases}.map(x => more(...x))))'], text=True)
        self.assertEqual(json.loads(answer), [500, 1000, None, None, 10**9])

    # ---- The test in steps ----

    def outcome(self):
        text = self.press(action='test')
        return re.findall(r'<strong>([^·<]+) · (works|fails here)</strong><span>([^<]*)', text)

    def test_steps_in_order(self):
        steps = self.outcome()
        self.assertEqual([(name, end) for name, end, _ in steps],
                         [(name, 'works') for name in ('Light', 'Registration', 'VLAN', 'Address', 'Names (DNS)', 'Web')])
        self.assertEqual(self.calls(), 'nslookup -type=a example.com\nnc 192.0.2.10 80\n')
        self.assertEqual(self.calls('asked'), 'GET / HTTP/1.1\r\nHost: example.com\r\nConnection: close\r\n\r\n')
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock', 'test'])

        def fails(name, words):
            steps = self.outcome()
            self.assertEqual((steps[-1][:2], {end for _, end, _ in steps[:-1]} - {'works'}), ((name, 'fails here'), set()), steps)
            self.assertIn(words, steps[-1][2])
            self.setUp()
        write('tmp/nc', 'exit 1\n')
        fails('Web', 'the test page did not answer')
        self.outcome()
        write('tmp/nc', 'echo SSH-2.0\n')
        fails('Web', 'the test page did not answer')
        write('tmp/nslookup', "printf 'Server:\\t\\t203.0.113.53\\nAddress:\\t203.0.113.53:53\\n\\n** server can not find it\\n'; exit 1\n")
        fails('Names (DNS)', 'name servers')
        write('tmp/uf-ipoe/state', 'ipoe=v1 generation=2 vid=600 index=9 mode=watch phase=auth\n')
        fails('Address', 'Username or password refused')
        self.other_vlan()
        fails('VLAN', 'did not deliver VLAN 600. It delivered VLAN 100.')
        line = 'fiber=v1 state={} error=0 ended=0 restarts=1 releases=0 registration={}\n'
        write('sys/kernel/debug/uf_fiber', line.format('running', 3))
        fails('Registration', '(O3)')
        write('sys/kernel/debug/uf_fiber', line.format('off', 0))
        fails('Light', 'The laser is off')
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('los=0', 'los=1'))
        fails('Light', 'No usable light')

    def test_multiple_addresses_for_one_name(self):
        write('tmp/nslookup', FOUND.replace('Name:\\texample.com\\nAddress: 192.0.2.11', 'Address: 192.0.2.11'))
        self.addCleanup((GUEST/'tmp/tried').unlink, True)
        write('tmp/nc', 'if [ ! -f /tmp/tried ]; then : >/tmp/tried; exit 1; fi\n' + ANSWER)
        self.assertEqual(self.outcome()[-1][:2], ('Web', 'works'))
        self.assertEqual(self.calls().splitlines()[-2:], ['nc 192.0.2.10 80', 'nc 192.0.2.11 80'])

    def test_time_and_size_have_a_limit(self):
        write('tmp/nslookup', 'exec sleep 60\n')
        begin = time.monotonic()
        self.assertEqual(self.outcome()[-1][:2], ('Names (DNS)', 'fails here'))
        self.assertLess(time.monotonic() - begin, 9)
        write('tmp/nslookup', FOUND)
        write('tmp/nc', 'exec sleep 60\n')
        begin = time.monotonic()
        self.assertEqual(self.outcome()[-1][:2], ('Web', 'fails here'))
        self.assertLess(time.monotonic() - begin, 14)
        self.assertEqual(sp.run(['pgrep', '-x', 'sleep'], capture_output=True).stdout, b'')
        write('tmp/nc', 'printf "HTTP/1.1 200 OK\\r\\n"; exec yes\n')
        largest, over = 0, threading.Event()

        def watch():
            nonlocal largest
            while not over.wait(.005):
                for path in LOG.glob('*'):
                    try:
                        largest = max(largest, path.stat().st_size)
                    except FileNotFoundError:
                        pass
        thread = threading.Thread(target=watch)
        thread.start()
        try:
            self.assertEqual(self.outcome()[-1][:2], ('Web', 'works'))
        finally:
            over.set()
            thread.join()
        self.assertLessEqual(largest, 32*1024)
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock', 'test'])

    def test_one_at_a_time(self):
        write('tmp/nslookup', 'exec sleep 3\n')
        token, answers = self.token(), []
        first = threading.Thread(target=lambda: answers.append(self.page('/admin/status/connection/apply', {'token': token, 'action': 'test'})))
        first.start()
        limit = time.monotonic() + 20
        while 'nslookup' not in self.calls() and time.monotonic() < limit:
            time.sleep(.05)
        self.assertIn('A test is already running', self.page('/admin/status/connection/apply', {'token': token, 'action': 'test'}))
        first.join()
        self.assertIn('Names (DNS)', answers[0])
        self.assertEqual(self.calls().count('nslookup'), 1)

    # ---- The diagnostics ----

    SERIAL, MAC, SLID = 'UBNT1A2B3C4D', '02:5a:77:10:fe:3c', 'sl!dPa55'
    USER, SECRET = 'Joao.Souza@provider.example', 'p4"ss\\wOrd'
    SSID, KEY, PHONE = 'Casa da Vo', 'correct horse 9', 'moto-g84-joao'
    VISITORS, VISIT, FRIEND = 'Visitas da Vo', 'chave da visita 7', 'iphone-da-bia'
    TOKEN = '8f3c5e0a9b7d4c2e1f6a8b0c3d5e7f90'

    def plant(self):
        """One made-up secret of each kind in every source that the file is made from."""
        flash = {'serial': self.SERIAL, 'mac': self.MAC, 'user': self.USER, 'secret': self.SECRET, 'label': b'Neighbour'.hex(),
                 'slid-raw': self.SLID+'\0\0', 'vlans': f"auto,100:0:{b'Grandma TV'.hex()}"}
        for name, value in flash.items():
            write('tmp/flash/'+name, value + ('' if name == 'slid-raw' else '\n'))
        write('sys/class/net/pon0/onu_identity', f'{self.SERIAL} {self.MAC}\n')
        write('sys/class/net/lan1/address', '02:11:22:33:44:55\n')
        write('tmp/uf-pppoe/login', f'{self.USER}\n{self.SECRET}\n')
        write('etc/uf-field/passphrase', 'first passphrase\n')
        write('tmp/dhcp.leases', f'1700000000 02:aa:bb:cc:dd:01 192.168.58.120 {self.PHONE} 01:02:aa:bb:cc:dd:01\n')
        write('etc/config/wireless', f"config wifi-iface 'home'\n\toption ssid '{self.SSID}'\n\toption key '{self.KEY}'\n"
                                     "config wifi-iface 'b'\n\toption ssid 'Zé'\n\toption key 'k3y'\n"
                                     f"config wifi-iface 'guest'\n\toption ssid '{self.VISITORS}'\n\toption key '{self.VISIT}'\n")
        write('tmp/dhcp.guests', f'1700000000 02:aa:bb:cc:dd:02 192.168.59.120 {self.FRIEND} *\n')
        self.addCleanup((GUEST/'tmp/dhcp.guests').unlink)
        self.addCleanup((GUEST/'etc/config/wireless').unlink)
        self.addCleanup((GUEST/'tmp/dhcp.leases').unlink)
        self.addCleanup((GUEST/'etc/uf-field/passphrase').unlink)

    def forms(self, value):
        raw = value.encode()
        yield from (value, value.lower(), value.upper(), raw.hex(), raw.hex().upper(), raw.hex(' '), raw.hex(':'), raw.hex('-'),
                    '0x' + raw.hex(' ').replace(' ', ' 0x'), base64.b64encode(raw).decode())
        plain = re.sub('[^A-Za-z0-9]', '', value)
        yield from (plain, plain.lower(), '-'.join(re.findall('..?', plain)), ' '.join(re.findall('.{1,4}', plain)), '.'.join(re.findall('.{1,4}', plain)))

    def download(self):
        text = self.page('/admin/status/connection/diagnostics', {'token': self.token()})
        head, _, body = text.replace('\r\n', '\n').partition('\n\n')
        for line in ('Status: 200', 'Content-Type: text/plain; charset=UTF-8', 'Content-Disposition: attachment; filename="uf-wifi-diagnostics.txt"',
                     'Cache-Control: no-store', 'X-Content-Type-Options: nosniff'):
            self.assertIn(line.lower(), head.lower())
        return body

    def test_nothing_private_leaves(self):
        self.plant()
        private = [self.SERIAL, self.MAC, self.SLID, self.USER, self.SECRET, self.SSID, self.KEY, self.PHONE, 'first passphrase', 'Neighbour',
                   'Grandma TV', '02:11:22:33:44:55', '02:aa:bb:cc:dd:01', '02:aa:bb:cc:dd:02',
                   self.VISITORS, self.VISIT, self.FRIEND]
        others = ['203.0.113.77', '100.64.7.20', '2001:db8:1:2::9', 'fe80::1ff:fe23:4567:890a', self.TOKEN, 'GPON00C0FFEE', '0a:1b:2c:3d:4e:5f',
                  '0A-1B-2C-3D-4E-5F', '0a1b.2c3d.4e5f', '$5$salt$hashhashhash', 'someone@else.example']
        lines = [f'said {form} here' for value in private for form in self.forms(value)] + [f'said {value} here' for value in others]
        lines += ['password=hunter2', 'WPA key: letmein', 'user "bob" login: bob', 'token=abc', 'ssid=Another', 'said Zé and K3Y here',
                  'calibration 12 34 56 78 9a bc de f0']
        stamp = 'Thu Dec 25 14:03:11 2026 daemon.notice '
        write('tmp/syslog', ''.join(f'{stamp}{tag}: {line}\n' for tag in ('pppd[77]', 'uf-ipoe[9]', 'kernel') for line in lines) +
              f'{stamp}dnsmasq-dhcp[5]: DHCPACK(br-lan) 192.168.58.120 02:aa:bb:cc:dd:01 {self.PHONE}\n'
              f'{stamp}hostapd: phy0-ap0: STA aa:aa:aa:aa:aa:aa WPA: x\n{stamp}uhttpd[1]: a visit\n'
              f'{stamp}uf-ipoe[9]: IPv4 lease, default route and DNS installed on ppp-wan.\n')
        write('tmp/kernel', ''.join(f'[   12.345678] {line}\n' for line in lines) +
              '[   13.000000] rtl9607c pon0: Light input 01f, alarms 3\n<6>[14.0] \x1b[31mred\xff\n')
        write('proc/net/dev', f'Inter-|\n face |\n  pon0: {" ".join(map(str, range(1, 17)))}\n{self.PHONE}: {" ".join(["5"]*16)}\n')
        write('proc/meminfo', f'MemTotal:  125000 kB\nMemFree:  60000 kB\nOther: {self.SECRET}\n')
        self.note('10.00 up pppoe 600', f'11.00 net {self.SERIAL}')
        body = self.checked(private, others)
        # What helps is still there.
        for word in ('UF-WIFI FIBER BANK 1 ', 'MemTotal:  125000 kB', 'Connected to the internet', 'address: shared', 'installed on ppp-wan.',
                     'Light input 01f, alarms 3', 'pon0 1 2 3 4 9 10 11 12', 'onu_guard: guard=running last=none phase=0 trips=0', '10 x1 up pppoe 600',
                     'laser: state=running error=0', 'los=0 lof=0 lom=0 fec=1 rx_crc=3'):
            self.assertIn(word, body)
        # The files of the driver should never hold any of this. Do not count on it.
        for name in PON:
            write('sys/class/net/pon0/'+name, f'{PON[name]} sn={self.SERIAL} state={self.SERIAL} mode={self.MAC} vid={self.SLID} {self.SECRET} 7=8\n')
        self.assertIn('state=[hidden] 7=8', self.checked(private, others))

    def checked(self, private, others):
        """A download, without one of the secrets in any of their forms."""
        body = self.download()
        flat = body.lower()
        bare = re.sub('[^a-z0-9\n]', '', flat)
        for value in private:
            for form in self.forms(value):
                self.assertNotIn(form.lower(), flat)
                if len(re.sub('[^a-z0-9]', '', form.lower())) > 3:
                    self.assertNotIn(re.sub('[^a-z0-9]', '', form.lower()), bare)
        for word in (*others, 'hunter2', 'letmein', 'bob', 'abc', 'another', 'zé', 'k3y', '12 34 56', 'dnsmasq', 'hostapd', 'a visit'):
            self.assertNotIn(word.lower(), flat)
        self.assertEqual(re.sub('[\n -~]', '', body), '')
        return body

    def test_two_logs_and_no_more(self):
        """The file has a limit, and the newest lines are the ones that stay."""
        write('tmp/kernel', ''.join(f'[{i}.0] line number {i}.\n' for i in range(3000)))
        body = self.download()
        self.assertIn('line number 2999.', body)
        self.assertNotIn('line number 2000.', body)
        self.assertLess(len(body), 60000)

    def test_page_says_what_the_file_holds(self):
        text = self.shown()
        for word in ('memory', 'fiber driver', 'history', 'system and kernel logs', 'Serial number', 'MAC and IP addresses', 'Read it before you send it'):
            self.assertIn(word, text)


if __name__ == '__main__':
    unittest.main()
