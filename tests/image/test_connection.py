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
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_panel import GUEST, PON, STATE, Panel, write

import fiber_bank

LOG = GUEST/'tmp/uf-events'
DRIVER = GUEST/'sys/kernel/debug/uf_fiber'
READ = '''const e = require('luci.ufevents'); let s = e.read(); printf('%J', { ...s, sums: e.totals(s) });'''
CHANNEL = ('channel=sampled state=5 superframe=1 los=0 lof=0 lom=0 fec=1 rx_crc=1 tx_checks=1 us_fec=0 '
           'normal_empty=0 urgent_empty=0 suppression=0\n')
# The shell and what it starts are programs of this PC, see run() below.
TOOLS = {
    'usr/bin/uf-settings': '[ "$1" != get ] || exec cat "/tmp/flash/$2" 2>/dev/null',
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
        for name in ('bash', 'cat', 'sleep', 'wc', 'tail'):
            path = shutil.which(name)
            # Replace the actual BusyBox links. /usr/bin precedes /bin in the page's PATH.
            target = {'bash': 'bin/sh', 'tail': 'usr/bin/tail', 'wc': 'usr/bin/wc'}.get(name, 'bin/'+name)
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
            ('stop', 'signal', '5', 1), ('down', 'light', 1), ('unreported', 2), ('stop', 'signal', '3', 1),
            ('line', 'up', 1), ('up', 'pppoe', '600', 1)])
        state = self.read()
        self.assertEqual((state['drops'], state['offline'], state['trips'], state['online']), (1, 24.5, 4, True))

    def test_stop_only_explains_one_connection(self):
        self.note('10.00 line up', '11.00 up pppoe 600', '20.00 stop last=signal phase=5 trips=1',
                  '20.10 down line', '24.00 line up', '26.00 up pppoe 600', '29.00 down line')
        self.assertEqual([e[1] for e in self.events() if e[0] == 'down'], ['light', 'service'])
        page = self.shown()
        self.assertEqual(page.count('Internet lost with the fiber'), 1)
        self.assertIn('The router could not confirm what interrupted the service.', page)
        self.assertIn('29 x1 down service', self.download())

    def test_unconfirmed_shutdown_does_not_explain_a_drop(self):
        self.addCleanup(self.speak, 'en')
        self.note('10.00 line up', '11.00 up pppoe 600',
                  '19.00 stop last=signal phase=5 trips=1', '20.00 stop last=shutdown phase=0 trips=2',
                  '21.00 down line')
        self.assertEqual(self.events()[-2:], [('stop', 'shutdown', '0', 1), ('down', 'service', 1)])
        for lang, uncertain, wrong in (
                ('en', 'The router could not confirm what interrupted the service.', 'The laser stopped at the same moment.'),
                ('pt_br', 'O roteador não conseguiu confirmar o que interrompeu o serviço.', 'O laser parou no mesmo momento.')):
            self.speak(lang)
            history = self.shown().split('id="uf-history"')[1].split('</ol>')[0]
            self.assertIn(uncertain, history)
            self.assertNotIn(wrong, history)

    def test_guard_status_history(self):
        self.note('10.00 laser on', '11.00 line up', '12.00 up pppoe 600', '15.00 laser noguard',
                  '18.00 down line', '23.00 laser guardback', '25.00 laser on', '26.00 line up',
                  '30.00 stop last=burst phase=6 trips=1')
        self.assertEqual(self.events(), [('boot', 1), ('laser', 'on', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1),
                                         ('laser', 'noguard', 1), ('down', 'service', 1), ('laser', 'guardback', 1),
                                         ('stop', 'burst', '6', 1)])
        page = self.shown()
        for text in ('GPON supervision status unavailable', 'GPON supervision status is readable again',
                     'GPON transmission alarm during GPON recovery (O6)', 'The GPON controller detected a transmission alarm'):
            self.assertIn(text, page)
        self.assertNotIn('the provider changed the service', page)
        self.assertNotIn('The laser chip reported', page)
        body = self.download(fiber=True)
        self.assertIn('15.00 x1 laser noguard', body)
        self.assertIn('23.00 x1 laser guardback', body)
        self.addCleanup(self.speak, 'en')
        self.speak('pt_br')
        page = self.shown()
        for text in ('Estado da supervisão GPON indisponível', 'O roteador voltou a ler o estado da supervisão GPON',
                     'Alarme de transmissão GPON', 'O roteador não conseguiu confirmar o que interrompeu o serviço.'):
            self.assertIn(text, page)

    def test_laser_status_history(self):
        """A failed read or unconfirmed order is no evidence of a change in registration."""
        self.note('10.00 laser on', '11.00 line up', '12.00 up pppoe 600', '15.00 laser unreadable')
        state = self.read()
        self.assertEqual((state['laser'], state['registered'], state['online'], state['drops']), (True, True, True, 0))
        self.note('25.00 laser readable', '26.00 laser on', '27.00 line up',
                  '28.00 laser stopfailed', '29.00 laser on', '30.00 line up')
        self.assertEqual(self.events(), [('boot', 1), ('laser', 'on', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1),
                                         ('laser', 'unreadable', 1), ('laser', 'readable', 1), ('laser', 'stopfailed', 1)])
        text = self.shown()
        for message in ('Could not read the fiber status after several attempts', 'The router can read the fiber status again',
                        'The router skipped startup because it could not confirm that the laser was off.'):
            self.assertIn(message, text)
        self.assertNotIn('Laser startup failed', text)
        body = self.download(fiber=True)
        for event in ('15.00 x1 laser unreadable', '25.00 x1 laser readable', '28.00 x1 laser stopfailed'):
            self.assertIn(event, body)
        self.assertNotIn('x1 laser refused', body)

    def test_line_after_a_save(self):
        """The laser was off for a moment that no service saw."""
        self.note('10.00 line up', '50.00 owner save', '58.00 line up', '60.00 line up', '65.00 up pppoe 600')
        self.assertEqual(self.events(), [('boot', 1), ('line', 'up', 1), ('owner', 'save', 1), ('line', 'up', 1), ('up', 'pppoe', '600', 1)])

    def test_interruption_while_saving(self):
        self.note('10.00 line up', '11.00 up pppoe 600', '20.00 owner changing')
        self.assertTrue(self.read()['registered'])
        self.note('21.00 down ppp 5', '22.00 owner stopped', '25.00 line up', '26.00 up pppoe 600',
                  '30.00 owner changing', '31.00 owner cancel', '32.00 down line', '35.00 up pppoe 600')
        self.assertEqual(self.read()['sums']['all'], {'drops': 1, 'offline': 3})
        self.assertFalse([e for e in self.events() if e[0] == 'owner'])
        self.assertEqual([e[1] for e in self.events() if e[0] == 'line'], ['up', 'up'])

    def test_cancel_keeps_an_earlier_request_and_pending_change_expires(self):
        self.note('10.00 up pppoe 600', '20.00 owner reconnect',
                  '21.00 owner changing', '22.00 owner cancel',
                  '23.00 down ppp 5', '30.00 up pppoe 600',
                  '40.00 owner changing', '131.00 down line', '135.00 up pppoe 600')
        self.assertEqual(self.read()['sums']['all'], {'drops': 1, 'offline': 4})
        self.assertEqual([e for e in self.events() if e[0] == 'owner'], [('owner', 'reconnect', 1)])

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

    def test_renewal_duration_and_prefix_change(self):
        """Keep the connection start across history reads. At exactly 60 s a drop counts."""
        self.addCleanup(self.speak, 'en')
        self.up(100)
        self.note('10.00 up dhcp 600', '40.01 down renew')
        self.assertEqual(self.read()['sums']['all'], {'drops': 0, 'offline': 0})
        self.note('100.00 up dhcp 600', '100.00 net prefix')
        sums = self.read()['sums']
        self.assertEqual((sums['all'], sums['since']), ({'drops': 0, 'offline': 0}, 10))
        text = self.shown()
        self.assertIn('The subnet mask changed. The IPv4 address stayed the same.', text)
        self.assertNotIn('another address', text)
        # Exactly 60 seconds even though binary floating point gives just under.
        self.up(161)
        self.note('100.01 down renew', '160.01 up dhcp 600')
        sums = self.read()['sums']
        self.assertEqual((sums['all'], sums['since']), ({'drops': 1, 'offline': 60}, 160.01))
        self.speak('pt_br')
        text = self.shown()
        self.assertIn('A máscara de rede mudou. O endereço IPv4 continua o mesmo.', text)
        self.assertIn('Internet interrompida durante a renovação', text)
        self.assertNotIn('outro endereço', text)

    def test_slow_change_of_the_address(self):
        """Only after a while is it an interruption. Then its line stands at its own time."""
        self.note('10.00 up pppoe 600', '500.00 down renew', '520.00 net call 8', '600.00 up pppoe 600')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'up', 'down', 'net', 'up'])
        self.assertEqual(self.read()['sums']['all'], {'drops': 1, 'offline': 100})
        # The same while it lasts, however often someone looks, and nothing in the first minute.
        self.note('1000.00 down renew')
        for now, sums in ((1050, {'drops': 1, 'offline': 100}), (1300, {'drops': 2, 'offline': 400}), (1300, {'drops': 2, 'offline': 400})):
            self.up(now)
            state = self.read()['sums']
            self.assertEqual((state['all'], state['day']), (sums, sums))
        self.assertEqual([e[0] for e in self.events()][-1], 'down')
        self.up(1500)
        self.note('1400.00 up pppoe 600')
        self.assertEqual(self.read()['sums']['all'], {'drops': 2, 'offline': 500})
        self.assertEqual([e[0] for e in self.events()][-3:], ['up', 'down', 'up'])

    def test_rolling_day_boundary(self):
        self.note('10.00 up dhcp 600', *(line for t in range(100, 20101, 200)
                                         for line in (f'{t}.00 down fault', f'{t+10}.00 up dhcp 600')))
        for now, count, seconds in ((86600, 100, 1000), (86705, 99, 995)):
            self.up(now)
            sums = self.read()['sums']
            self.assertEqual(sums['all'], {'drops': 101, 'offline': 1010})
            self.assertEqual(sums['day'], {'drops': count, 'offline': seconds})

    def test_day_crosses_a_compacted_gap(self):
        self.note('10.00 up pppoe 600', *(line for t in range(100, 10360, 20)
                                          for line in (f'{t}.00 down fault', f'{t+10}.00 up pppoe 600')))
        self.up(86500)
        total = {'drops': 513, 'offline': 5130}
        self.assertEqual(self.read()['sums']['day'], total)
        # The cutoff is between the first two interruptions, then inside the second.
        self.up(86515)
        sums = self.read()['sums']
        self.assertEqual(sums['all'], total)
        self.assertEqual(sums['day'], {'drops': 512, 'offline': 5120})
        self.assertIn('In the last 24 hours</dt><dd>512 times, 1 h 25 min</dd>', self.shown())
        self.assertIn('interruptions: 513, offline 5130 s, last 24 h: 512, offline 5120 s', self.download())
        self.up(86525)
        self.assertEqual(self.read()['sums']['day'], {'drops': 511, 'offline': 5115})
        self.up(86530)
        self.assertEqual(self.read()['sums']['day'], {'drops': 511, 'offline': 5110})

    def test_compacted_gaps_with_fractional_times(self):
        self.note('1.00 up pppoe 600')
        gaps = [(10001 + i*2103, 10254 + i*2103 + i%137) for i in range(2300)]
        for base in range(0, len(gaps), 460):
            self.note(*(line for a, b in gaps[base:base+460]
                        for line in (f'{a/100:.2f} down fault', f'{b/100:.2f} up pppoe 600')))
            self.read()
            self.assertLessEqual((LOG/'history').stat().st_size, 48000)
        for edge in (gaps[0][0], gaps[0][0]+1, gaps[77][1], gaps[256][0], gaps[662][0]+37,
                     gaps[1144][1]+9, gaps[-1][0]+1, gaps[-1][1]):
            write('proc/uptime', f'{86400+edge/100:.2f} 1.00\n')
            sums = self.read()['sums']
            self.assertEqual(sums['all']['drops'], len(gaps))
            self.assertEqual(sums['day'], {'drops': sum(a >= edge for a, _ in gaps),
                                           'offline': sum(max(0, b-max(a, edge)) for a, b in gaps)/100}, edge)

    def test_legacy_compacted_gap(self):
        self.note('10.00 up pppoe 600', '100.00 down fault', '110.00 up pppoe 600',
                  '120.00 down fault', '130.00 up pppoe 600')
        self.up(86500)
        self.read()
        path = LOG/'history'
        state = json.loads(path.read_text())
        state['gaps'] = [[100, 130, 20, 2]]
        path.write_text(json.dumps(state))
        self.assertEqual(self.read()['sums']['day'], {'drops': 2, 'offline': 20})
        self.up(86515)
        self.assertEqual(self.read()['sums']['day'], {'minDrops': 0, 'maxDrops': 1, 'minSeconds': 5, 'maxSeconds': 15})
        self.assertIn('In the last 24 hours</dt><dd>Interruptions 0–1 · Offline 5–15 s</dd>', self.shown())
        self.addCleanup(self.speak, 'en')
        self.speak('pt_br')
        self.assertIn('Nas últimas 24 horas</dt><dd>Quedas 0–1 · Sem internet por 5–15 s</dd>', self.shown())
        self.assertIn('interruptions: 2, offline 20 s, last 24 h: Interruptions 0–1 · Offline 5–15 s', self.download())
        self.up(86530)
        self.assertEqual(self.read()['sums']['day'], {'drops': 0, 'offline': 0})

    def test_full_day_budget(self):
        """The RAM limit keeps recent events and bounds only the missing part of the day."""
        self.note('1.00 up pppoe 600')
        gaps = [(100 + 10*i, 102 + 10*i + i%3) for i in range(6000)]
        for base in range(0, len(gaps), 500):
            self.note(*(line for a, b in gaps[base:base+500]
                        for line in (f'{a}.00 down fault', f'{b}.00 up pppoe 600')))
            self.read()
            self.assertLessEqual((LOG/'history').stat().st_size, 48000)
        self.up(86500)
        state = self.read()
        self.assertEqual((len(state['list']), state['list'][-1]['last']), (200, gaps[-1][1]))
        self.assertEqual(state['sums']['day'], {'drops': 6000, 'offline': 18000})
        self.up(86505)
        self.note('86501.00 down fault')
        sums = self.read()['sums']
        self.assertEqual(sums['all'], {'drops': 6001, 'offline': 18004})
        day = sums['day']
        self.assertLessEqual(day['minDrops'], 6000)
        self.assertGreaterEqual(day['maxDrops'], 6000)
        self.assertLessEqual(day['minSeconds'], 18002)
        self.assertGreaterEqual(day['maxSeconds'], 18002)
        # The old blocks expire. Only the open interruption crosses the new cutoff.
        self.up(172903)
        self.assertEqual(self.read()['sums']['day'], {'drops': 0, 'offline': 86400})
        self.note('172903.00 up pppoe 600')
        self.assertEqual(len(self.read()['gaps']), 1)

    def test_bounds(self):
        """The newest 200 lines stay, and the sums stay right for all of them."""
        for block in range(5):
            self.note(*(line for i in range(block*100, block*100+100) for line in
                        (f'{100+i*20}.00 up pppoe 600', f'{110+i*20}.00 down ppp 16')))
            state = self.read()
        self.assertEqual((len(state['list']), state['drops'], state['offline'], len(state['gaps'])), (200, 500, 499*10, 499))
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

    def capture_event_log(self):
        # Look at the logger calls in the guest without using the host's syslog.
        path = GUEST/'usr/bin/logger'
        if path.is_symlink():
            self.addCleanup(path.symlink_to, path.readlink())
        elif path.exists():
            self.addCleanup(write, 'usr/bin/logger', path.read_bytes(), path.stat().st_mode & 0o777)
        self.addCleanup(path.unlink, True)
        trace = GUEST/'tmp/history-log'
        self.addCleanup(trace.unlink, True)
        write('usr/bin/logger', '#!/bin/sh\necho "$*" >> /tmp/history-log\n', 0o755)
        return lambda: trace.read_text().splitlines() if trace.exists() else []

    def test_history_append_warning(self):
        log = self.capture_event_log()
        self.note('10.00 up pppoe 600')
        self.read()
        (LOG/'new').mkdir()
        for _ in range(2):
            self.run_guest('/usr/bin/ucode', '-e', "require('luci.ufevents').note('owner', 'reconnect');")
        self.assertEqual(log(), ['-t uf-events event=append_failed history=incomplete'])
        self.assertTrue((LOG/'incomplete').is_dir())
        self.note('20.00 down fault', name='taken')
        self.assertTrue(self.read()['sums']['incomplete'])
        warning = 'Some connection events could not be recorded. The totals may be incomplete.'
        self.assertIn(warning, self.shown())
        self.addCleanup(self.speak, 'en')
        self.speak('pt_br')
        self.assertIn('Os totais podem estar incompletos.', self.shown())
        self.assertIn(warning, self.download())
        self.assertIn(warning, self.download(fiber=True))

    def test_history_backlog_warning(self):
        log = self.capture_event_log()
        self.up(20000)
        self.note('10.00 up pppoe 600')
        self.read()
        self.note('20.00 down fault', '30.00 up pppoe 600', *(f'{t}.00 net call 8' for t in range(40, 4500)))
        self.assertEqual((LOG/'new').stat().st_size, 92680)
        sums = self.read()['sums']
        self.assertEqual(sums['all'], {'drops': 1, 'offline': 10})
        self.assertFalse(sums['incomplete'])
        self.assertEqual(log(), [])
        for i in range(2):
            self.note('x'*140000, f'{15000+i}.00 line up')
            self.assertTrue(self.read()['sums']['incomplete'])
        self.assertEqual(log(), ['-t uf-events event=input_truncated history=incomplete retained_bytes=131072'])
        self.assertIn('The totals may be incomplete.', self.shown())
        self.assertIn('The totals may be incomplete.', self.download())
        self.assertIn('The totals may be incomplete.', self.download(fiber=True))

    def test_collector_lock_failure(self):
        log = self.capture_event_log()
        self.note('10.00 line up')
        (LOG/'lock').mkdir()
        for _ in range(2):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line'])
            self.assertTrue((LOG/'new').exists())
        (LOG/'lock').rmdir()
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line'])
        self.assertFalse((LOG/'new').exists())
        self.assertEqual(log(), ['-t uf-events event=lock_failed retry=pending', '-t uf-events event=lock_recovered'])

    def test_collector_cannot_mark_failure(self):
        # Neither the new history nor the warning directory can be created.
        log = self.capture_event_log()
        self.note('10.00 line up')
        (LOG/'history.new/x').mkdir(parents=True)
        (LOG/'deferred').touch()
        self.run_guest('/usr/bin/ucode', '-e', "const e = require('luci.ufevents'); e.read(); e.read();")
        self.assertEqual(log(), ['-t uf-events event=store_failed retry=pending'])
        self.assertTrue((LOG/'taken').is_file())
        shutil.rmtree(LOG/'history.new')
        (LOG/'deferred').unlink()
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line'])

    def test_history_missing_uptime(self):
        log = self.capture_event_log()
        write('tmp/syslog', '')
        write('tmp/kernel', '')
        self.note('10.00 up pppoe 600', '20.00 down fault')
        self.read()
        before = (LOG/'history').read_bytes()
        self.note('24.00 up pppoe 600')
        for bad in ('', 'x\n', '1.2.3 0\n'):
            write('proc/uptime', bad)
            state = self.read()
            self.assertTrue(state['sums']['incomplete'])
            self.assertIsNone(state['sums']['now'])
            self.assertIsNone(state['sums']['day'])
            self.assertEqual(state['sums']['all'], {'drops': 1, 'offline': 4})
            self.assertEqual((LOG/'history').read_bytes(), before)
            self.assertTrue((LOG/'new').exists())
        self.assertIn('<dt>Router on for</dt><dd>Reading unavailable</dd>', self.shown())
        for fiber in (True, False):
            self.assertIn('uptime: unavailable', self.download(fiber))
        self.assertEqual(log(), ['-t uf-events event=uptime_unavailable retry=pending'])
        self.up(100)
        state = self.read()
        self.assertFalse(state['incomplete'])
        self.assertEqual(state['sums']['all'], {'drops': 1, 'offline': 4})
        self.assertEqual(log()[-1], '-t uf-events event=uptime_recovered')
        self.assertFalse((LOG/'new').exists())
        write('proc/uptime', '')
        self.run_guest('/usr/bin/ucode', '-e', "require('luci.ufevents').note('owner','reconnect');")
        self.assertFalse((LOG/'new').exists())
        self.assertTrue((LOG/'incomplete').is_dir())

    def test_collector_published_before_unlink(self):
        """Recreate the narrow window after the atomic rename, for each alternating slot."""
        self.note('10.00 up pppoe 600')
        self.read()
        for turn in range(3):
            self.note(f'{20+turn*10}.00 down fault', f'{24+turn*10}.00 up pppoe 600', f'{25+turn*10}.00 net call 8')
            data = (LOG/'new').read_bytes()
            first = self.read()
            (LOG/first['published']).write_bytes(data)
            result = self.read()
            self.assertEqual(result['list'], first['list'])
            self.assertEqual(result['sums']['all'], {'drops': turn+1, 'offline': 4*(turn+1)})
            self.assertFalse((LOG/first['published']).exists())

    def test_collector_waits_for_an_open_writer(self):
        self.note('10.00 line up')
        import os
        gate = os.open(LOG, os.O_RDONLY)
        self.addCleanup(os.close, gate)
        fcntl.flock(gate, fcntl.LOCK_SH)
        with (LOG/'new').open('ab') as writer:
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line'])
            self.assertTrue((LOG/'new').exists())
            writer.write(b'\n11.00 net call 8 .')
        fcntl.flock(gate, fcntl.LOCK_UN)
        self.assertEqual(self.events(), [('boot', 1), ('line', 'up', 1), ('net', 'call', '8', 1)])
        self.assertFalse((LOG/'new').exists())
        self.run_guest('/usr/bin/ucode', '-e', "require('luci.ufevents').note('owner','reconnect');")
        self.assertEqual(self.events()[-1], ('owner', 'reconnect', 1))

    def test_collector_cut_short(self):
        """Lines that were taken but not stored are not lost, and come before the later ones."""
        self.note('10.00 line up', name='taken')
        self.note('12.00 up dhcp 600')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up'])
        # With no room for the result the page still shows everything, and nothing is thrown away.
        log = self.capture_event_log()
        (LOG/'history.new/x').mkdir(parents=True)
        self.note('20.00 down lease')
        for _ in range(2):
            self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up', 'down'])
        shutil.rmtree(LOG/'history.new')
        self.assertEqual([e[0] for e in self.events()], ['boot', 'line', 'up', 'down'])
        self.assertFalse((LOG/'taken').exists())
        self.assertEqual(log(), ['-t uf-events event=store_failed retry=pending', '-t uf-events event=store_recovered'])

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
        for title in ('Fiber signal lost', 'GPON transmission alarm', 'Taken off the line by the provider', 'Blocked by the provider',
                      'Laser turned off by the time limit', 'Management channel of the provider lost', 'The check is called "supply"'):
            self.assertIn(title, text)
        self.assertEqual(text.count('<li class="bad">'), len(names))
        # What the services can write, taken from their sources.
        overlay = fiber_bank.overlay()
        client = overlay['usr/bin/uf-ipoe'][1].decode()
        causes = set(re.findall(r'why=(\w+)', client)) | {'ppp'}
        words = [f'down {why}' for why in causes] + [f'net {word}' for word in re.findall(r'note net (\w+)', client) if word != 'call'] + \
            [f'net call {code}' for code in (1, 5, 8, 10, 16, 19)] + [f'down ppp {code}' for code in (1, 5, 15, 16, 19)] + \
            [f'laser {word}' for word in ('on', 'ended', 'stuck', 'refused', 'stopfailed', 'unreadable', 'readable', 'noguard', 'guardback')] + \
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

    def test_gpon_stop_phases(self):
        self.addCleanup(self.speak, 'en')
        self.note('10.00 stop last=supply phase=0 trips=1',
                  '11.00 stop last=signal phase=3 trips=2',
                  '12.00 stop last=signal phase=6 trips=3',
                  '13.00 stop last=watchdog phase=7 trips=4')
        for lang, registering, recovery in (
                ('en', 'while registering', 'during GPON recovery (O6)'),
                ('pt_br', 'durante o registro', 'durante a recuperação do GPON (O6)')):
            self.speak(lang)
            history = self.shown().split('id="uf-history"')[1].split('</ol>')[0]
            self.assertEqual(history.count(registering), 1)
            self.assertEqual(history.count(recovery), 1)

    def test_blocked_and_unconfirmed(self):
        self.note('28.00 stop last=shutdown phase=0 trips=1')
        text = self.shown()
        self.assertIn('The driver could not confirm that the laser is off', text)
        self.assertNotIn('Laser turned off by a check in the router', text)
        for phase in (6, 7):
            DRIVER.write_text(f'fiber=v1 state=running error=0 ended=0 restarts=1 releases=3 registration={phase} last=disabled\n')
            text = self.shown('/admin/network/wan')
            self.assertIn('<dt>Laser</dt><dd>Transmission blocked</dd>', text)

    def test_last_fault_is_not_a_current_optical_alarm(self):
        self.addCleanup(self.speak, 'en')
        self.note('10.00 stop last=signal phase=0 trips=1', '11.00 stop last=signal phase=6 trips=2')
        for lang, sync, shutdown in (
                ('en', 'GPON synchronization failed', 'Transceiver shutdown not confirmed'),
                ('pt_br', 'Falha de sincronismo GPON', 'Desligamento do transceptor não confirmado')):
            self.speak(lang)
            history = self.shown().split('id="uf-history"')[1].split('</ol>')[0]
            self.assertEqual(history.count(sync), 2)
            for cause, phase, expected in (('signal', 0, sync), ('signal', 6, sync), ('shutdown', 0, shutdown)):
                write('sys/class/net/pon0/onu_guard', f'guard=idle last={cause} phase={phase} trips=2\n')
                gpon = self.shown('/admin/network/gpon')
                self.assertIn(f'<dd>{expected} · ', gpon)
                self.assertIn(' · Total 2</dd>', gpon)

    def test_gpon_readings_are_independent(self):
        self.addCleanup(self.speak, 'en')
        # An unavailable order status and an unreadable binding do not invalidate
        # the separate service and TX samples, nor do they mean "off".
        DRIVER.write_text('')
        write('sys/class/net/pon0/onu_binding', '')
        for lang, empty, stage, attempts, service, active, encryption, tx, enabled in (
                ('en', 'No reading', 'Registration stage', 'New attempts', 'Data service',
                 'Data interface active', 'Encryption', 'TX by the driver', 'Enabled'),
                ('pt_br', 'Sem leitura', 'Etapa do registro', 'Novas tentativas', 'Serviço de dados',
                 'Interface de dados ativa', 'Criptografia', 'TX pelo driver', 'Ativado')):
            self.speak(lang)
            page = self.shown('/admin/network/gpon')
            for label, value in ((stage, empty), (attempts, empty), (service, active), (encryption, empty), (tx, enabled)):
                self.assertIn(f'<dt>{label}</dt><dd>{value}</dd>', page)
        self.speak('en')
        write('sys/class/net/pon0/onu_status', '')
        page = self.shown('/admin/network/gpon')
        for label in ('TX by the driver', 'Data service', 'Encryption'):
            self.assertIn(f'<dt>{label}</dt><dd>No reading</dd>', page)
        write('sys/class/net/pon0/onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        write('sys/class/net/pon0/onu_service', PON['onu_service'].replace('live=1', 'live=0') + '\n')
        page = self.shown('/admin/network/gpon')
        self.assertIn('<dt>TX by the driver</dt><dd>Disabled</dd>', page)
        self.assertIn('<dt>Encryption</dt><dd>No service</dd>', page)

    def test_registration_requires_a_running_session(self):
        for state, phase, level in (('waiting', 5, 'busy'), ('ended', 5, 'bad'), ('stuck', 5, 'bad'),
                                    ('running', 0, 'busy')):
            DRIVER.write_text(f'fiber=v1 state={state} error=0 ended=0 restarts=1 releases=3 registration={phase} last=none\n')
            gpon = self.shown('/admin/network/gpon')
            self.assertIn(f'id="uf-state" data-live class="uf-pill {level}"', gpon)
            self.assertNotRegex(gpon, r'Registration stage</dt><dd>O[05]</dd>')
            self.assertNotRegex(self.shown('/admin/network/wan'), r'\(O[05]\)')
        step, result, why = self.outcome()[-1]
        self.assertEqual((step, result), ('Light', 'fails here'))
        self.assertIn('GPON synchronization is not confirmed', why)
        # After an OLT unblock, a release from the previous registration remains in the counter.
        DRIVER.write_text('fiber=v1 state=running error=0 ended=0 restarts=2 releases=3 registration=2 last=disabled\n')
        self.assertIn('Transmission not yet enabled.', self.shown('/admin/network/wan'))

    def test_gpon_discards_previous_service_after_o5(self):
        # GPON reads the service before the registration stage. O5 can end
        # while the page is collecting the rest of its samples.
        wan = 'sys/class/net/pon0/onu_wan'
        self.addCleanup((GUEST/wan).unlink, True)
        write(wan, 'wan=v2 vid=600 ifindex=9 generation=2 allowed=1 up=1 carrier=1 ipv4=1 stale=0\n')
        fields = ('Management by the provider', 'Data service', 'Authorized VLANs', 'Encryption',
                  'WAN on VLAN 600', 'Automatic VLAN detection', 'TX by the driver')
        for phase in (5, 6, 7, 2, 5):
            DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', f'registration={phase}'))
            page = self.shown('/admin/network/gpon')
            self.assertIn(f'Registration stage</dt><dd>O{phase}</dd>', page)
            self.assertEqual('Data GEM 1000' in page, phase == 5)
            for label in fields:
                self.assertEqual(f'<dt>{label}</dt><dd>No reading</dd>' in page, phase != 5, label)

    def test_gpon_rechecks_phase_on_recovery(self):
        node = 'sys/class/net/pon0/'
        write(node+'onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        for old in (4, 6):
            write(node+'onu_service', f'service=waiting phase={old} omcc=0 ext=0 sync=0 rx=0 tx=0 tcont=0 gem=0 iw=0 lock=0 live=0\n')
            page = self.shown('/admin/network/gpon')
            self.assertIn('Registration stage</dt><dd>O5</dd>', page)
            self.assertIn('Management by the provider</dt><dd>No reading</dd>', page)
        # TX was read before both the service and the new registration phase.
        write(node+'onu_status', PON['onu_status'] + '\n')
        DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', 'registration=6'))
        page = self.shown('/admin/network/gpon')
        self.assertIn('Registration stage</dt><dd>O6</dd>', page)
        self.assertIn('TX by the driver</dt><dd>No reading</dd>', page)

    def test_saved_slid_unreadable(self):
        for value in ('', 'short'):
            write('tmp/flash/slid-raw', value)
            text = self.shown('/admin/network/wan')
            self.assertIn('GPON password (SLID)</dt><dd>No reading</dd>', text)
            self.assertNotIn('name="slid"', text)
        write('tmp/flash/slid-raw', 'secret1234')
        self.assertIn('name="slid"', self.shown('/admin/network/wan'))

    def test_unreadable_internet_fields(self):
        log = self.capture_event_log()
        tool = 'usr/bin/uf-settings'
        original = (GUEST/tool).read_bytes()
        self.addCleanup(write, tool, original, 0o755)
        for name in ('label', 'six', 'priority'):
            write(tool, f'#!/bin/sh\nif [ "$*" = "get {name}" ]; then echo "read failed" >&2; exit 1; fi\n'
                  + TOOLS[tool] + '\n', 0o755)
            page = self.shown('/admin/network/wan')
            self.assertIn('The flash did not answer.', page, name)
            self.assertNotIn('name="priority"', page)
            self.assertNotIn('read failed', page)
            if name == 'six':
                self.assertIn('id="uf-six" data-live>No reading', page)
        self.assertIn('VLAN priority (802.1p)</dt><dd>No reading', page)
        DRIVER.write_text('fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n')
        self.assertEqual(self.power_on(), [])
        self.assertIn('Router memory not responding.', self.calls('uf-laser.failed'))
        write(tool, original, 0o755)
        for bad in ('5', '9\n', '5\n6\n'):
            write('tmp/flash/priority', bad)
            self.assertEqual(self.power_on(), [])
        write('tmp/flash/priority', '5\n')
        self.run_guest('/usr/bin/ucode', '-e', '''global.ubus = require("ubus").connect();
            require("luci.controller.ufnet").power_on();''')
        self.assertIn('laser-on vlan=600 priority=5', self.calls())
        self.assertFalse((GUEST/'tmp/uf-laser.failed').exists())
        self.assertIn('name="priority"', self.shown('/admin/network/wan'))
        for name in ('label', 'six', 'priority'):
            self.assertEqual([line for line in log() if line.startswith('-t uf-net ') and line.endswith('field=' + name)],
                             [f'-t uf-net settings_read_{event} field={name}' for event in ('failed', 'recovered')])
        self.assertNotIn('read failed', '\n'.join(log()))

    def test_unconfirmed_internet_save(self):
        tool = 'usr/libexec/uf-saved'
        self.addCleanup(write, tool, (GUEST/tool).read_bytes(), 0o755)
        write(tool, '#!/bin/sh\ncat > /tmp/saved\nexit 1\n', 0o755)
        page = self.press('/admin/network/wan/apply', action='save', access='dhcp', vid='701', slid='')
        self.assertIn('The previous data was kept.', page)
        self.assertIn('laser-on vlan=600', self.calls())
        self.assertNotIn('laser-on vlan=701', self.calls())
        write(tool, '#!/bin/sh\ncat > /tmp/saved\n'
              'echo "settings=v1 state=saved generation=4 serial=1 mac=0 slid=0 login=1 vlan=701" > /tmp/uf-saved\n'
              'exit 2\n', 0o755)
        page = self.press('/admin/network/wan/apply', action='save', access='dhcp', vid='701', slid='')
        self.assertIn('The router could not confirm the save.', page)
        self.assertNotIn('The previous data was kept.', page)
        self.assertIn('laser-on vlan=701', self.calls())
        self.assertIn('The router could not confirm the save.', self.press('/admin/network/wan/apply', action='erase'))
        self.assertFalse([e for e in self.events() if e[0] == 'owner'])

    def test_management_wait_depends_on_registration(self):
        node = 'sys/class/net/pon0/'
        self.addCleanup(self.speak, 'en')
        write(node+'onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        for phase, en, pt in (
                (0, 'Waiting for activation', 'Aguardando a ativação'),
                *((n, 'Registration in progress', 'Registro em andamento') for n in range(1, 5)),
                (5, 'Waiting for OMCC', 'Aguardando o OMCC'),
                (6, 'Recovering the GPON connection', 'Recuperando a conexão GPON'),
                (7, 'Blocked by the provider', 'Bloqueado pela operadora')):
            DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', f'registration={phase}'))
            write(node+'onu_service', f'service=waiting phase={phase} omcc=0 ext=0 sync=0 rx=0 tx=0 tcont=0 gem=0 iw=0 lock=0 live=0\n')
            for language, text in (('en', en), ('pt_br', pt)):
                self.speak(language)
                prefix = f'O{phase} · ' if phase else ''
                self.assertIn(f'<dd>{prefix}{text}</dd>', self.shown('/admin/network/gpon'))

    def test_gpon_and_internet_report_the_same_vlan_mismatch(self):
        node = 'sys/class/net/pon0/'
        self.addCleanup(self.speak, 'en')
        self.addCleanup((GUEST/node/'onu_offers').unlink, True)
        write(node+'onu_binding', 'binding=unavailable\n')
        write(node+'onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        write(node+'onu_service', PON['onu_service'].split('tcont=')[0] + 'tcont=0 gem=0 iw=0 lock=0 live=0\n')
        write('tmp/uf-ipoe/state', 'ipoe=pending request=600\n')
        offers = 'offers=v1 connections=5 open=0 vlans=110,120 lost=-\n'
        write(node+'onu_offers', offers)
        self.note('99995.00 line up')
        self.assertIn('No data path selected', self.shown('/admin/network/gpon'))
        self.up(100006)
        for lang, text in (('en', 'The provider does not offer VLAN 600. It uses VLAN 110, 120.'),
                           ('pt_br', 'A operadora não oferece a VLAN 600. Ela usa VLAN 110, 120.')):
            self.speak(lang)
            self.assertIn(text, self.shown('/admin/network/wan'))
            self.assertIn(f'<dd>{text}</dd>', self.shown('/admin/network/gpon'))
        write(node+'onu_offers', offers.replace('110,120', '110,600'))
        self.assertIn('Nenhum caminho de dados selecionado', self.shown('/admin/network/gpon'))
        # Multiple connections can match the saved VID, even when the OLT
        # already assigned all T-CONTs. The sample does not say why none won.
        self.speak('en')
        write(node+'onu_offers', offers.replace('110,120', '110,120,140,150'))
        write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('vlan=600', 'vlan=120'))
        self.assertIn('<dd>No data path selected</dd>', self.shown('/admin/network/gpon'))
        write(node+'onu_service', PON['onu_service'].split('tcont=')[0] + 'tcont=0 gem=0 iw=0 lock=1 live=0\n')
        self.assertIn('<dd>Administrative lock</dd>', self.shown('/admin/network/gpon'))

    def test_gpon_waiting_for_tcont(self):
        node = 'sys/class/net/pon0/'
        self.addCleanup(self.speak, 'en')
        self.addCleanup((GUEST/node/'onu_offers').unlink, True)
        write(node+'onu_binding', 'binding=unavailable\n')
        write(node+'onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        write(node+'onu_service', PON['onu_service'].split('tcont=')[0] + 'tcont=0 gem=1 iw=1 lock=0 live=0\n')
        write(node+'onu_offers', 'offers=v1 connections=2 open=0 vlans=110,120 lost=-\n')
        write('tmp/uf-ipoe/state', 'ipoe=pending request=600\n')
        self.note('99980.00 line up')
        for lang, text in (('en', 'Waiting for T-CONT assignment'), ('pt_br', 'Aguardando a atribuição do T-CONT')):
            self.speak(lang)
            page = self.shown('/admin/network/gpon')
            self.assertIn(f'<dd>{text}</dd>', page)
            self.assertNotIn('VLAN 110, 120', page)
            self.assertNotIn('VLAN 110, 120', self.shown('/admin/network/wan'))

    def test_no_path_with_reserved_or_ambiguous_offers(self):
        node = 'sys/class/net/pon0/'
        self.addCleanup(self.speak, 'en')
        self.addCleanup((GUEST/node/'onu_offers').unlink, True)
        write(node+'onu_binding', 'binding=unavailable\n')
        write(node+'onu_status', PON['onu_status'].replace('enabled', 'disabled') + '\n')
        write(node+'onu_service', PON['onu_service'].split('tcont=')[0] + 'tcont=0 gem=0 iw=0 lock=0 live=0\n')
        write('tmp/uf-ipoe/state', 'ipoe=pending request=0\n')
        write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('vlan=600', 'vlan=untagged'))
        for ids, en, pt in (
                ('110', 'VLAN 110 and several GEM ports', 'VLAN 110 e várias portas GEM'),
                ('4084,4094', 'only VLANs reserved by the switch', 'apenas VLANs reservadas pelo switch'),
                ('110,120,4094', 'The provider uses VLAN 110, 120.', 'A operadora usa VLAN 110, 120.')):
            write(node+'onu_offers', f'offers=v1 connections=2 open=0 vlans={ids} lost=-\n')
            for lang, text in (('en', en), ('pt_br', pt)):
                self.speak(lang)
                for page in ('/admin/network/wan', '/admin/network/gpon'):
                    body = self.shown(page)
                    self.assertIn(text, body)
                    self.assertNotRegex(body, r'(?:VLAN |, )40(?:84|94)\b')
                    self.assertNotIn('value="use-vlan"', body)

    def test_gem_confirmation_wait(self):
        self.addCleanup(self.speak, 'en')
        binding = 'sys/class/net/pon0/onu_binding'
        sample = PON['onu_binding'].replace('encrypted=1', 'encrypted=?')
        write(binding, sample + '\n')
        reason = 'WAN: GEM encryption status unconfirmed.'
        for lang, text in [('en', 'cannot confirm the GEM encryption status'),
                           ('pt_br', 'confirmação do estado da criptografia GEM')]:
            self.speak(lang)
            self.assertIn(text, self.shown('/admin/network/wan'))
            body = self.download(fiber=True)
            self.assertIn(reason, body)
            self.assertNotIn('omcc_gem=', body)
        for invalid in (sample + ' partial', PON['onu_binding'], sample.replace('encrypted=?', 'encrypted=0')):
            write(binding, invalid + '\n')
            self.assertNotIn(reason, self.download(fiber=True))
        for state, label in ((0, 'Desativada'), (1, 'Ativada')):
            write(binding, sample + f' olt_config={state}\n')
            self.assertIn(label + ' pela OLT, configuração conferida no chip', self.shown('/admin/network/gpon'))
            body = self.download(fiber=True)
            self.assertNotIn(reason, body)
            self.assertIn(f'GEM olt_config={state} encrypted=?', body)
            self.assertNotIn('omcc_gem=', body)
        write(binding, sample + '\n')
        DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', 'registration=6'))
        self.assertNotIn(reason, self.download(fiber=True))

    def test_gtc_counters_on_both_pages_and_in_fiber_file(self):
        node = 'sys/class/net/pon0/onu_gtc'
        self.addCleanup((GUEST/node).unlink, True)
        self.addCleanup(self.speak, 'en')
        sample = 'gtc=v1 o5=4 to1=3 polled=4294967295 irq_faults=1'
        write(node, sample + '\n')
        for lang, title, timeout, cycles in (
                ('en', 'Entries into O5 since power-on', 'TO1 timeouts', 'GTC polling cycles'),
                ('pt_br', 'Entradas em O5 desde que o roteador ligou', 'Expirações de TO1', 'Ciclos de consulta do GTC')):
            self.speak(lang)
            page = self.shown()
            self.assertIn(f'<dt>{title}</dt><dd>4</dd>', page)
            self.assertIn(f'<dt>{timeout}</dt><dd>3</dd>', page)
            gpon = self.shown('/admin/network/gpon')
            self.assertIn(f'O5 4 · {timeout} 3', gpon)
            self.assertIn(f'{cycles} >=4294967295', gpon)
            self.assertIn('onu_gtc: ' + sample + '\n', self.download(fiber=True))
        write(node, sample.replace('o5=4', 'o5=4294967295') + '\n')
        self.assertIn('<dd>>=4294967295</dd>', self.shown())
        for bad in (sample.split(' irq_faults')[0], sample.replace('4294967295', '4294967296')):
            write(node, bad + '\n')
            self.assertNotIn('<dt>Expirações de TO1</dt>', self.shown())
            self.assertNotIn('O5 4 ·', self.shown('/admin/network/gpon'))
            self.assertIn('onu_gtc: no reading\n', self.download(fiber=True))

    def test_gpon_vlan_and_counter_limits(self):
        base = 'sys/class/net/pon0/'
        self.addCleanup(self.speak, 'en')
        self.addCleanup((GUEST/base/'onu_data').unlink, True)
        write(base+'onu_data', 'data=v1 posted=4294967295 completed=4294967295 discarded=0 pending=0 busy=0 faults=0\n')
        row = 'live=1 untagged=0 other=100 ' + ' '.join(f'{vid}=1' for vid in range(101, 109)) + '\n'
        write(base+'onu_vlans', row)
        for lang, label in (('pt_br', 'Quadros de outras VLANs'), ('en', 'Frames on other VLANs')):
            self.speak(lang)
            page = self.shown('/admin/network/gpon')
            self.assertIn(f'108 (1), {label} (100)', page)
        self.assertIn('Posted >=4294967295 · Completed >=4294967295 · Pending 0', page)
        write(base+'onu_vlans', row.replace('other=100', 'other=4294967295').replace('108=1', '108=4294967294'))
        self.assertIn('108 (4294967294), Frames on other VLANs (>=4294967295)', self.shown('/admin/network/gpon'))
        write(base+'onu_vlans', row.replace('other=100', 'other=0'))
        self.assertNotIn('Frames on other VLANs', self.shown('/admin/network/gpon'))
        all_vids = 'live=1 untagged=0 other=0 ' + ' '.join(f'{vid}=1' for vid in range(101, 118))
        write(base+'onu_vlans', all_vids+'\n')
        self.assertIn('116 (1), 117 (1)', self.shown('/admin/network/gpon'))
        write(base+'onu_vlans', all_vids+' 118=1\n')
        self.assertNotIn('117 (1)', self.shown('/admin/network/gpon'))

    def test_dma_counters_on_gpon_and_both_downloads(self):
        base = 'sys/class/net/pon0/'
        samples = {
            'onu_dma': 'dma=v1 rx=8 tx=2 stalled=1 stale=1 recovered=0 expired=0',
            'onu_data': 'data=v1 posted=11 completed=7 discarded=3 pending=1 busy=1 faults=2',
            'onu_ingress': 'ingress=v1 accepted=4294967295 stale=3 inactive=1 rejected=4',
        }
        for name, line in samples.items():
            self.addCleanup((GUEST/base/name).unlink, True)
            write(base + name, line + '\n')
        self.addCleanup(self.speak, 'en')
        write(base + 'onu_guard', 'guard=idle last=dma phase=5 trips=2\n')
        failure = 'GPON DMA popup check tx failed: -5'
        write('tmp/kernel', '[12.00] test pon0: ' + failure + '\n')
        write('tmp/syslog', '')
        for lang, cause, full in (('pt_br', 'Falha na verificação do DMA GPON', 'Fila cheia 1'),
                                  ('en', 'GPON DMA check failed', 'Queue full 1')):
            self.speak(lang)
            page = self.shown('/admin/network/gpon')
            self.assertIn(cause + ' · O5 · Total 2', page)
            self.assertIn('<dd>' + full + ' · ', page)
            self.assertIn('OMCI replies transmitted 2' if lang == 'en' else 'Respostas OMCI transmitidas 2', page)
            self.assertIn('Stale frames dropped 1' if lang == 'en' else 'Quadros desatualizados descartados 1', page)
        self.assertIn('Posted 11 · Completed 7 · Pending 1', page)
        self.assertIn('Accepted >=4294967295 · Rejected 4', page)
        for fiber in (False, True):
            body = self.download(fiber=fiber)
            self.assertIn('saturated_counters: onu_ingress.accepted>=4294967295\n', body)
            for name, line in samples.items():
                self.assertIn(f'{name}: {line}\n', body)
            if fiber:
                self.assertIn(failure, body)

        # An incomplete sample, an impossible TX balance and an out-of-range counter.
        write(base + 'onu_dma', samples['onu_dma'].split(' expired')[0])
        write(base + 'onu_data', samples['onu_data'].replace('posted=11', 'posted=12'))
        write(base + 'onu_ingress', samples['onu_ingress'].replace('7295', '7296'))
        page = self.shown('/admin/network/gpon')
        for title in ('Receive DMA events', 'Transmit DMA events', 'Frames received from the PON'):
            self.assertIn(f'<dt>{title}</dt><dd>No reading</dd>', page)
        for fiber in (False, True):
            body = self.download(fiber=fiber)
            self.assertNotIn('>=4294967295', body)
            for name in samples:
                self.assertIn(f'{name}: no reading\n', body)

    def test_alarms_of_the_driver(self):
        self.assertIn('<dt>Loss of signal (LOS)</dt><dd>Not active</dd>', self.shown())
        self.assertIn('<dt>PLOAM CRC filter</dt><dd>On</dd>', self.shown())
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('rx_crc=1', 'rx_crc=0'))
        self.assertIn('<dt>PLOAM CRC filter</dt><dd>Off</dd>', self.shown())
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('rx_crc=1', 'rx_crc=3'))
        self.assertNotIn('PLOAM CRC filter', self.shown())
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('los=0', 'los=1'))
        self.assertIn('<dt>Loss of signal (LOS)</dt><dd>Active now</dd>', self.shown())
        write('sys/class/net/pon0/onu_channel', 'channel=unavailable\n')
        self.assertNotIn('Loss of signal (LOS)', self.shown())

    def test_channel_sample_is_complete_and_bounded(self):
        node = 'sys/class/net/pon0/onu_channel'
        upper = CHANNEL.replace('state=5 superframe=1', 'state=15 superframe=1073741823')
        write(node, upper)
        self.assertIn('Controller receive</dt><dd>Sample available', self.shown('/admin/network/gpon'))
        self.assertIn('onu_channel: ' + upper, self.download(fiber=True))
        self.assertIn('Loss of signal (LOS)', self.shown())
        for sample in (CHANNEL.split('tx_checks')[0], upper.replace('state=15', 'state=16'),
                       upper.replace('1823', '1824'), CHANNEL.replace('rx_crc=1', 'rx_crc=3')):
            write(node, sample)
            self.assertEqual(self.outcome()[-1][:2], ('Light', 'fails here'))
            self.assertNotIn('Loss of signal (LOS)', self.shown())
            self.assertIn('Controller receive</dt><dd>No reading', self.shown('/admin/network/gpon'))
            for fiber in (False, True):
                self.assertIn('onu_channel: no reading\n', self.download(fiber=fiber))
        write(node, 'channel=unavailable\n')
        self.assertIn('onu_channel: channel=unavailable\n', self.download(fiber=True))
        self.assertNotIn('nslookup', self.calls())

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
        self.note('99990.00 line up', '99991.00 up pppoe 600')
        text = busy(None)
        self.assertIn('Nothing was saved.', text)
        self.assertIn('name="access"', text)
        self.assertIn('<dt>GPON serial number</dt><dd>TEST00000000</dd>', text)
        self.assertEqual((self.calls('saved'), self.calls()), ('', ''))
        self.assertTrue(self.read()['registered'])
        self.assertFalse([e for e in self.events() if e[0] == 'owner'])
        self.up(100060)
        self.note('100020.00 stop last=signal phase=5 trips=1', '100020.00 down line',
                  '100050.00 line up', '100050.00 up pppoe 600')
        sums = self.read()['sums']
        for period in ('day', 'all'):
            self.assertEqual(sums[period], {'drops': 1, 'offline': 30})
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
        self.assertIn('The router checks again automatically', text)
        self.assertEqual((self.calls('saved'), [line for line in self.calls().splitlines() if line.startswith('laser')]), ('', ['laser-off']))
        self.assertFalse([e for e in self.events() if e[0] == 'owner'])
        self.assertIn('Stop not confirmed. Laser blocked.', self.shown('/admin/network/gpon'))
        Connection.stuck = 0
        self.assertIn('Connecting with it now.', self.press(page, action='save', access='dhcp', vid='600', slid=''))

    def power_on(self):
        self.run_guest('/usr/bin/ucode', '-e', '''global.ubus = require("ubus").connect();
            require("luci.controller.ufnet").power_on();''')
        lines, _ = self.calls().splitlines(), (GUEST/'tmp/calls').unlink(True)
        return [line.split(' vlan=')[0] for line in lines]

    def test_power_on_stop_failed(self):
        """The service can tell whether a startup was even attempted."""
        self.addCleanup(setattr, Connection, 'stuck', 0)
        Connection.stuck = 1
        run = '''global.ubus = require("ubus").connect();
            printf("status=%d", require("luci.controller.ufnet").power_on());'''
        DRIVER.write_text('')
        self.assertIn(b'status=43', self.run_guest('/usr/bin/ucode', '-e', run))
        self.assertEqual(self.calls(), '')
        DRIVER.write_text('fiber=v1 state=ended error=0 ended=0 restarts=1 releases=0 registration=0\n')
        self.assertIn(b'status=42', self.run_guest('/usr/bin/ucode', '-e', run))
        self.assertEqual(self.calls().splitlines(), ['laser-off'])
        self.assertIn(b'status=0', self.run_guest('/usr/bin/ucode', '-e', run))
        self.assertEqual([s.split(' vlan=')[0] for s in self.calls().splitlines()], ['laser-off', 'laser-off', 'laser-on'])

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

    def test_vlan_offer_expires_on_registration_loss(self):
        self.other_vlan()
        page = '/admin/network/wan'
        self.assertIn('value="use-vlan"', self.shown(page))
        for phase in (6, 7, 3):
            DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', f'registration={phase}'))
            shown = self.shown(page)
            self.assertNotIn('did not deliver VLAN 600', shown)
            self.assertNotIn('value="use-vlan"', shown)
            self.assertIn('something else', self.press(page + '/apply', action='use-vlan', vid='100'))
            self.assertEqual(self.calls('saved'), '')
        DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'])
        self.assertIn('value="use-vlan"', self.shown(page))

    def test_previous_client_diagnosis_expires_on_registration_loss(self):
        self.addCleanup((GUEST/'tmp/test-access').unlink, True)
        for access, step, reason in (('pppoe', 'auth', 'Username or password refused'),
                                     ('dhcp', 'retry', 'No DHCP reply')):
            write('tmp/test-access', access)
            write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('login=1', 'login=' + str(int(access == 'pppoe'))))
            write('tmp/uf-ipoe/state', f'ipoe=v1 generation=2 vid=600 index=9 mode=watch phase={step}\n')
            for phase in (5, 6, 7, 5):
                DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', f'registration={phase}'))
                status = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
                internet = status['steps'][3]
                if phase == 5:
                    self.assertIn(reason, internet['text'])
                else:
                    self.assertEqual((internet['level'], internet['text']), ('idle', 'Waiting for GPON registration.'))

    def test_stopped_client_does_not_report_an_old_login_failure(self):
        # procd can report the exit before the old state file disappears.
        stopped = GUEST/'tmp/test-client-stopped'
        self.addCleanup(stopped.unlink, True)
        write('tmp/uf-ipoe/state', 'ipoe=v1 generation=2 vid=600 index=9 mode=watch phase=auth\n')
        for running in (True, False, True):
            if running:
                stopped.unlink(missing_ok=True)
            else:
                stopped.touch()
            summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            self.assertEqual('Username or password refused' in summary['headline'], running)
            self.assertEqual('Stopped' in summary['steps'][3]['text'], not running)

    def test_connection_distinguishes_missing_and_unreadable_settings(self):
        write('tmp/uf-saved', '')
        self.assertEqual(self.outcome()[-1], ('VLAN', 'fails here', 'Router memory not responding'))
        write('tmp/uf-saved', 'settings=v1 state=empty generation=0 serial=0 mac=0 slid=0 login=0 vlan=none\n')
        self.assertIn('No provider details are saved.', self.outcome()[-1][2])
        self.assertNotIn('nslookup', self.calls())

    def test_waiting_for_an_incompatible_grant(self):
        self.addCleanup((GUEST/'tmp/test-selection').unlink, True)
        self.other_vlan('110,120')
        for selection, message in [('600', 'did not deliver VLAN 600'), ('auto', 'Save the internet VLAN')]:
            write('tmp/test-selection', selection)
            saved = 'untagged' if selection == 'auto' else selection
            write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('vlan=600', 'vlan=' + saved))
            for line in ('ipoe=v1 generation=1 vid=600 index=9 mode=watch phase=waiting',
                         'ipoe=pending request=' + selection):
                write('tmp/uf-ipoe/state', line + '\n')
                name, result, why = self.outcome()[-1]
                self.assertEqual((name, result), ('VLAN', 'fails here'))
                self.assertIn(message, why)
                self.assertIn(message, self.shown('/admin/network/wan'))
        self.assertNotIn('nslookup', self.calls())

    def test_previous_ipv4_blocks_only_its_own_service(self):
        self.addCleanup(self.speak, 'en')
        for name in ('test-access', 'test-selection'):
            self.addCleanup((GUEST/'tmp'/name).unlink, True)
        self.other_vlan('600')
        reason = 'Reopening blocked · IPv4 from the previous session'
        for access in ('pppoe', 'dhcp'):
            write('tmp/test-access', access)
            saved = STATE['tmp/uf-saved'].replace('login=1', 'login=' + str(int(access == 'pppoe')))
            for selection in ('600', 'auto'):
                write('tmp/test-selection', selection)
                key = 'untagged' if selection == 'auto' else selection
                write('tmp/uf-saved', saved.replace('vlan=600', 'vlan=' + key))
                write('sys/class/net/pon0/onu_handoffs', 'handoffs=v1 generation=2 600:9:0:0:1:1\n')
                for state in ('', 'ipoe=pending request=' + selection + '\n'):
                    write('tmp/uf-ipoe/state', state)
                    self.assertEqual(self.outcome()[-1], ('VLAN', 'fails here', reason))
                    summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
                    self.assertEqual((summary['level'], summary['steps'][3]['text']), ('bad', reason))
                page = self.shown('/admin/network/wan')
                self.assertIn(reason, page)
                self.assertNotIn('Use VLAN 600', page)
        self.speak('pt_br')
        self.assertIn('Reabertura bloqueada · IPv4 da sessão anterior', self.shown('/admin/network/wan'))
        self.speak('en')
        write('tmp/test-selection', '600')
        write('tmp/uf-saved', saved)
        self.other_vlan('110,600')
        write('sys/class/net/pon0/onu_handoffs', 'handoffs=v1 generation=2 110:7:0:0:1:1 600:9:0:0:0:0\n')
        self.assertEqual(self.outcome()[-1][:2], ('Address', 'fails here'))
        self.assertNotIn('nslookup', self.calls())

    def test_blocked_automatic_vlan_change(self):
        self.addCleanup(self.speak, 'en')
        self.addCleanup((GUEST/'tmp/test-selection').unlink, True)
        write('tmp/test-selection', 'auto')
        write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('vlan=600', 'vlan=untagged'))
        self.other_vlan('120')
        report = 'tmp/uf-online.test01 (deleted)'
        fd = GUEST/'proc/321/fd/7'
        fd.parent.mkdir(parents=True, exist_ok=True)
        fd.symlink_to('/' + report)
        self.addCleanup(fd.unlink, True)
        self.addCleanup((GUEST/report).unlink, True)
        write(report, '110\n')
        reason = 'The router blocked the switch from VLAN 110 to VLAN 120.'
        self.assertIn(reason, self.shown('/admin/network/wan'))
        summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
        self.assertIn(reason, summary['steps'][3]['text'])
        self.assertEqual(summary['level'], 'bad')
        step, result, why = self.outcome()[-1]
        self.assertEqual((step, result), ('VLAN', 'fails here'))
        self.assertIn(reason, why)
        self.assertNotIn('password', why)
        write('tmp/uf-ipoe/state', 'ipoe=v1 generation=1 vid=110 index=9 mode=watch phase=waiting\n')
        self.assertIn(reason, self.outcome()[-1][2])
        self.speak('pt_br')
        write('tmp/uf-ipoe/state', 'ipoe=pending request=auto\n')
        self.assertIn('O roteador bloqueou a troca de VLAN 110 para VLAN 120.', self.shown('/admin/network/wan'))
        self.speak('en')
        self.other_vlan('-', 1)
        self.assertIn('blocked the switch from VLAN 110 to no VLAN', self.outcome()[-1][2])
        self.other_vlan('120')
        write(report, '0\n')
        self.assertIn('blocked the switch from no VLAN to VLAN 120', self.outcome()[-1][2])
        self.other_vlan('110,120')
        self.assertIn('Save the internet VLAN.', self.outcome()[-1][2])
        self.other_vlan('120')
        for value in ('120\n', '110', '4084\n', '010\n', ''):
            write(report, value)
            step, result, why = self.outcome()[-1]
            self.assertEqual((step, result), ('Address', 'fails here'))
            self.assertNotIn('password', why)
        write(report, '110\n')
        fd.unlink()
        self.assertNotIn(reason, self.shown('/admin/network/wan'))
        # A reused descriptor in a fresh supervisor is not a selection.
        write('tmp/another-file', '110\n')
        self.addCleanup((GUEST/'tmp/another-file').unlink, True)
        fd.symlink_to('/tmp/another-file')
        self.assertNotIn(reason, self.shown('/admin/network/wan'))
        self.assertNotIn('nslookup', self.calls())

    def test_vlan_that_the_provider_delivers(self):
        """The button is there only for one other service, and saves only its number."""
        button = lambda: re.findall('value="use-vlan">([^<]+)<', self.shown('/admin/network/wan'))
        self.assertEqual(button(), [])
        for case, expected in ((('100',), ['Use VLAN 100']), (('100,200',), []), (('-', 1), ['Use automatic VLAN selection']), (('100', 1), []), (('600',), [])):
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

    def test_unreadable_television_settings(self):
        self.other_vlan()
        write('tmp/flash/extras', 'broken\n')
        self.assertNotIn('value="use-vlan"', self.shown('/admin/network/wan'))
        for action in ('save', 'use-vlan'):
            page = self.press('/admin/network/wan/apply', action=action, access='dhcp', vid='100', slid='')
            self.assertIn('Router memory not responding. Nothing was changed.', page)
            self.assertEqual((self.calls('saved'), self.calls()), ('', ''))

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

    def test_untagged_offer_saves_automatic_selection(self):
        self.other_vlan('-', 1)
        self.assertIn('This saves automatic selection', self.shown('/admin/network/wan'))
        text = self.press('/admin/network/wan/apply', action='use-vlan', vid='untagged')
        self.assertIn('Data saved.', text)
        self.assertEqual(self.calls('saved'), 'vlan=untagged\n')

    def test_active_without_current_address(self):
        self.addCleanup(self.speak, 'en')
        for ip in (None, '198.51.100.7'):
            self.address(ip, 'pon0.600')
            summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            self.assertEqual((summary['level'], summary.get('address')), ('busy', None))
            self.assertNotIn('Internet address:', self.shown('/admin/network/wan'))
            name, status, why = self.outcome()[-1]
            self.assertEqual((name, status), ('Address', 'fails here'))
            self.assertIn('confirmed IPv4 address', why)
            self.assertNotIn('password', why)
        self.speak('pt_br')
        self.assertIn('confirmação do endereço IPv4', self.shown('/admin/network/wan'))
        self.assertNotIn('nslookup', self.calls())

    def test_address_on_untagged_service(self):
        for name in ('test-access', 'test-selection'):
            self.addCleanup((GUEST/'tmp'/name).unlink, True)
        write('tmp/test-access', 'dhcp')
        write('tmp/test-selection', 'auto')
        write('tmp/uf-saved', STATE['tmp/uf-saved'].replace('vlan=600', 'vlan=untagged').replace('login=1', 'login=0'))
        write('tmp/uf-ipoe/state', STATE['tmp/uf-ipoe/state'].replace('vid=600', 'vid=0'))
        write('sys/class/net/pon0/onu_binding', PON['onu_binding'].replace('untagged=0 vlans=600', 'untagged=1 vlans=-') + '\n')
        write('sys/class/net/pon0/onu_handoffs', 'handoffs=v1 generation=2 0:9:1:1:1:0\n')
        self.address('198.51.100.7', 'pon0.600')
        self.assertNotIn('Internet address:', self.shown('/admin/network/wan'))
        self.address('192.0.2.21', 'pon0')
        self.assertIn('Internet address: <strong>192.0.2.21</strong>', self.shown('/admin/network/wan'))

    def test_recovery_does_not_ask_for_registration(self):
        self.addCleanup(self.speak, 'en')
        DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', 'registration=6'))
        self.speak('pt_br')
        wan = self.shown('/admin/network/wan')
        self.assertIn('Recuperando a conexão GPON (O6)', wan)
        self.assertNotIn('Conectado à internet', wan)
        self.assertIn('Aguarde a recuperação e teste de novo.', self.press(action='test'))
        self.assertNotIn('nslookup', self.calls())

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
        for name in ('test-access', 'test-selection'):
            self.addCleanup((GUEST/'tmp'/name).unlink, True)
        write('tmp/test-access', 'dhcp')
        write('sys/class/net/pon0/onu_handoffs', 'handoffs=v1 generation=2 600:9:1:1:1:0\n')
        self.assertNotIn('Internet address:', self.shown('/admin/network/wan'))
        self.address('198.51.100.7', 'pon0.600')
        for choice in ('600', 'auto'):
            write('tmp/test-selection', choice)
            self.assertIn('198.51.100.7', self.shown('/admin/network/wan'))
        # An address that is still there while the laser is off is not in use.
        write('sys/kernel/debug/uf_fiber', 'fiber=v1 state=off error=0 ended=0 restarts=1 releases=0 registration=0\n')
        self.assertNotIn('Internet address', self.shown('/admin/network/wan'))

    def test_ipv6_summary(self):
        """The IPv4 summary can stay the same while the provider answers IPv6."""
        write('tmp/flash/six', 'on\n')
        self.addCleanup((GUEST/'tmp/uf-six/state').unlink, True)
        for phase, message in [('asking', 'Asking the provider'), ('active', 'On'), ('failed', 'Could not start. The router keeps trying')]:
            write('tmp/uf-six/state', f'six=v1 phase={phase}\n')
            summary = json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'summary'))
            self.assertEqual(summary['six'], phase)
            self.assertIn(f'<dd id="uf-six" data-live>{message}</dd>', self.shown('/admin/network/wan'))

    def test_connection_path_and_traffic(self):
        for path in ('/admin/status/connection', '/admin/network/wan'):
            text = self.shown(path)
            self.assertIn('<dt>Registration with the provider</dt><dd>Registered with the OLT (O5)</dd>', text)
            self.assertIn('<dt>Internet</dt><dd>PPPoE connected', text)
            self.assertEqual(text.count('data-traffic'), 1)
            self.assertEqual(text.count('class="uf-plot" hidden'), 1)
            self.assertIn('class="busy">', text.split('<ol class="uf-path">')[1].split('<dt>Laser</dt>')[0])
            self.assertIn('Transmission not yet enabled.', text)
        self.address(None)
        text = self.shown()
        self.assertIn('Registered with the OLT (O5)', text)
        self.assertIn('Waiting for a confirmed IPv4 address', text)
        self.assertNotIn('Connected to the internet', text)

    def test_optical_path_only_shows_confirmed_values(self):
        def path():
            text = self.shown('/admin/network/gpon')
            self.assertLess(text.index('Download fiber logs'), text.index('id="uf-summary"'))
            return text.split('class="uf-path uf-optical">')[1].split('</ol>')[0]
        self.assertIn('<dt>OMCI</dt><dd>MIB 12</dd>', path())
        self.assertIn('<dt>GEM</dt><dd>1000</dd>', path())
        self.assertIn('<dt>VLAN</dt><dd>600</dd>', path())
        write('sys/class/net/pon0/onu_binding', '')
        missing = path()
        self.assertIn('MIB 12', missing)
        self.assertIn('<dt>GEM</dt><dd>No reading</dd>', missing)
        self.assertIn('<dt>VLAN</dt><dd>No reading</dd>', missing)
        write('sys/class/net/pon0/onu_binding', PON['onu_binding']+'\n')
        DRIVER.write_text(STATE['sys/kernel/debug/uf_fiber'].replace('registration=5', 'registration=6'))
        changed = path()
        self.assertIn('<dd>O6</dd>', changed)
        self.assertNotRegex(changed, r'1000|600|MIB 12')

    def test_traffic(self):
        for name, value in (('rx_bytes', 123456789012), ('tx_bytes', 999)):
            write('sys/class/net/pon0/statistics/'+name, f'{value}\n')
        self.assertEqual(json.loads(self.run_guest('/bin/ubus', 'call', 'uf-panel', 'traffic')), {'rx': 123456789012, 'tx': 999, 'time': 100000})
        text = self.shown('/admin/network/wan')
        self.assertIn('<dt>Received since power-on</dt><dd>123 GB</dd>', text)
        self.assertIn('<dt>Sent since power-on</dt><dd>999 B</dd>', text)
        for path in (GUEST/'sys/class/net/pon0/statistics').iterdir():
            path.unlink()
        text = self.shown('/admin/network/wan')
        self.assertIn('data-traffic', text)
        self.assertIn('<dt>Received since power-on</dt><dd>–</dd>', text)
        self.assertIn('<dt>Sent since power-on</dt><dd>–</dd>', text)

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_counter_that_starts_again(self):
        """A 32-bit counter goes on after 4 GB. Any other step back gives no speed."""
        rule = re.search(r'const more = .*?;\n', (fiber_bank.HERE/'panel/uf-page.js').read_text())[0]
        cases = '[[1500, 1000], [500, 2**32 - 500], [0, 5e9], [10, 2000], [6e9, 5e9]]'
        answer = sp.check_output(['node', '-e', rule + f'console.log(JSON.stringify({cases}.map(x => more(...x))))'], text=True)
        self.assertEqual(json.loads(answer), [500, 1000, None, None, 10**9])

    @unittest.skipUnless(shutil.which('node'), 'Needs node')
    def test_traffic_window(self):
        """The chart covers measured time only and loses its baseline across gaps."""
        source = (fiber_bank.HERE/'panel/uf-page.js').read_text()
        chart = source[source.index('const tiles ='):source.rindex("L.require('rpc')")]
        result = sp.run(['node', '-e', """
const assert = require('assert').strict;
const document = { documentElement: { lang: 'pt-BR' }, addEventListener() {} };
const paused = () => false;
const nodes = {};
function node(selector) {
    return nodes[selector] ??= {
        querySelector: node, querySelectorAll: () => [{}, {}, {}].map(() => ({ setAttribute(k, v) { this[k] = v; } })),
        setAttribute(k, v) { this[k] = v; }, addEventListener() {}, children: [{}, {}],
        firstElementChild: { dataset: { failed: 'missing' }, children: [{}, {}, {}] }, lastElementChild: {}
    };
}
const page = { querySelector: node, querySelectorAll: () => [node(0), node(1), node(2), node(3)] };
(async () => {
""" + chart + """
    const tick = (time, rx, tx) => measure(async () => ({ time, rx, tx }));
    await tick(1, 1000, 2000);
    await tick(4, 4000, 2600);
    assert.equal(tiles[0].lastElementChild.textContent, '8 kbit/s');
    assert.equal(tiles[1].lastElementChild.textContent, '1,6 kbit/s');
    assert(graph.hidden);
    for (let i = 2; i <= 32; i++) await tick(1 + 3 * i, 1000 + 3000 * i, 2000 + 600 * i);
    assert(!graph.hidden);
    assert.equal(samples.length, 21);
    assert(lines[1].d.startsWith('M0,') && lines[1].d.includes('L600,'));
    await tick(100, 20, 22000);
    assert(graph.hidden && !samples.length);
    await tick(103, 20, 22000);
    await tick(106, 20, 22000);
    assert(!graph.hidden && !lines[1].d.includes('NaN'));
    await tick(130, 200, 23000);
    assert(graph.hidden && !samples.length);
    await tick(133, 300, 24000);
    await tick(1, 1000, 25000);
    assert(graph.hidden && !samples.length);
    await tick(4, -1, 27000);
    assert.equal(message.textContent, 'missing');
    assert(tiles.every(tile => tile.lastElementChild.textContent === '–'));
})().catch(e => { console.error(e); process.exitCode = 1; });
"""], capture_output=True, text=True)
        self.assertEqual(result.returncode, 0, result.stderr)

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
        write('sys/kernel/debug/uf_fiber', line.format('running', 6))
        self.assertIn('Recovering the GPON connection (O6)', self.shown('/admin/network/wan'))
        fails('Registration', 'Wait for recovery')
        write('sys/kernel/debug/uf_fiber', line.format('running', 7))
        fails('Registration', 'Blocked by the provider')
        for state in ('waiting', 'receiving'):
            write('sys/kernel/debug/uf_fiber', line.format(state, 5))
            self.assertNotIn('Connected to the internet', self.shown('/admin/network/wan'))
            fails('Light', 'GPON synchronization is not confirmed')
        write('sys/kernel/debug/uf_fiber', line.format('off', 0))
        fails('Light', 'The laser is off')
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('los=0', 'los=1'))
        fails('Light', 'GPON synchronization is not confirmed')
        write('sys/class/net/pon0/onu_channel', CHANNEL.replace('lof=0', 'lof=1'))
        fails('Light', 'GPON synchronization is not confirmed')
        write('sys/class/net/pon0/onu_channel', 'channel=unavailable\n')
        fails('Light', 'Try again')

    def test_busy_then_signal(self):
        self.addCleanup(self.speak, 'en')
        off = 'fiber=v1 state=off error=-16 ended=0 restarts=0 releases=0 registration=0 last=none\n'
        with patch.dict(STATE, {'sys/kernel/debug/uf_fiber': off}):
            DRIVER.write_text(off)
            self.power_on()
            self.assertIn('A resource is busy (error 16)', self.shown('/admin/network/wan'))
            self.speak('pt_br')
            self.assertIn('Um recurso está ocupado (erro 16)', self.shown('/admin/network/wan'))
        DRIVER.write_text('fiber=v1 state=waiting error=0 ended=0 restarts=97 releases=0 registration=1 last=signal\n')
        wan = self.shown('/admin/network/wan')
        self.assertIn('Transmissão ainda bloqueada', wan)
        self.assertIn('Falha de sincronismo GPON', wan)
        self.assertNotIn('erro 16', wan)

    def test_gmac_refusal(self):
        """The error on the board preceded registration. Other ESTALE failures keep their own message."""
        node = 'sys/class/net/eth0/uf_gmac_rings'
        self.addCleanup((GUEST/node).unlink, True)
        self.addCleanup(self.speak, 'en')
        off = 'fiber=v1 state=off error=-151 ended=0 restarts=0 releases=0 registration=0 last=none\n'
        mismatch = 'gmac=v1 shared=mismatch'
        detail = mismatch + ' field=io_cmd1 seen=30000000 expected=30010000'
        # The service saves a message in English even when the page is in Portuguese.
        with patch.dict(STATE, {'sys/kernel/debug/uf_fiber': off}):
            for reading in (mismatch, detail, mismatch + ' field=tx_base', 'gmac=v1 shared=matched',
                            mismatch + ' field=rx_base seen=12345678 expected=abcdef12', ''):
                write(node, reading + '\n')
                DRIVER.write_text(off)
                self.power_on()
                specific = reading in (mismatch, detail, mismatch + ' field=tx_base')
                words = 'Ethernet controller settings' if specific else 'The driver refused the order'
                self.assertIn(words, self.calls('uf-laser.failed'))
                self.assertIn(words, self.shown('/admin/network/wan'))
                self.assertIn(words, self.outcome()[0][2])
                expected = reading if specific or 'shared=matched' in reading else 'no reading'
                self.assertIn('uf_gmac_rings: ' + expected + '\n', self.download())
            write(node, detail + '\n')
            self.power_on()
            self.speak('pt_br')
            self.assertIn('controlador Ethernet', self.shown('/admin/network/wan'))

    def test_gmac_waits_for_traffic(self):
        node = 'sys/class/net/eth0/uf_gmac_rings'
        self.addCleanup((GUEST/node).unlink, True)
        self.addCleanup(self.speak, 'en')
        off = 'fiber=v1 state=off error=-11 ended=0 restarts=0 releases=0 registration=0 last=none\n'
        with patch.dict(STATE, {'sys/kernel/debug/uf_fiber': off}):
            for state in ('matched', 'waiting_rx'):
                write(node, 'gmac=v1 shared=' + state + '\n')
                DRIVER.write_text(off)
                self.power_on()
                words = 'first Ethernet frame' if state == 'waiting_rx' else 'The driver refused the order'
                self.assertIn(words, self.shown('/admin/network/wan'))
                self.assertIn('uf_gmac_rings: gmac=v1 shared=' + state + '\n', self.download())
            self.speak('pt_br')
            self.assertIn('primeiro pacote pela rede cabeada', self.shown('/admin/network/wan'))
            write(node, 'gmac=v1 shared=matched\n')
            self.assertIn('Recepção Ethernet confirmada', self.shown('/admin/network/wan'))
            self.speak('en')
            self.assertIn('Ethernet reception confirmed', self.shown('/admin/network/wan'))

    def test_optical_profile_before_registration(self):
        self.addCleanup(self.speak, 'en')
        live = 'fiber=v1 state={} error=0 ended=0 restarts=4 releases=0 registration={} last=profile\n'
        DRIVER.write_text(live.format('waiting', 0))
        self.note('24.00 stop last=profile phase=0 trips=4', '25.00 laser on', '25.00 line down')
        wan = self.shown('/admin/network/wan')
        self.assertIn('Optical profile check failed', wan)
        self.assertIn('Waits for the laser', wan)
        self.assertIn('Transmission is blocked before GPON registration', self.outcome()[0][2])
        log = self.shown()
        self.assertIn('The driver accepted the laser startup request', log)
        self.assertNotIn('The router turned on the laser', log)
        self.speak('pt_br')
        self.assertIn('Falha na verificação do perfil óptico', self.shown('/admin/network/wan'))
        self.speak('en')
        DRIVER.write_text(live.format('waiting', 1).replace('releases=0', 'releases=4'))
        self.assertIn('Optical profile check failed', self.shown('/admin/network/wan'))
        DRIVER.write_text(live.format('running', 3))
        self.assertNotIn('Optical profile check failed', self.shown('/admin/network/wan'))
        self.assertIn('(O3)', self.outcome()[-1][2])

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
        # Only the fake server ignores SIGXFSZ. Measure the answer on write
        # failure, before the panel unlinks it, without dumping core on the host.
        write('tmp/nc', r"""trap '' XFSZ
printf 'HTTP/1.1 200 OK\r\n%65536s' '' || wc -c < /tmp/uf-events/answer >> /tmp/calls
""")
        self.assertEqual(self.outcome()[-1][:2], ('Web', 'works'))
        # ulimit -f 32 counts 512-byte blocks in POSIX mode and KiB otherwise.
        self.assertIn(self.calls().splitlines()[-1], ('16384', '32768'))
        self.assertEqual(sorted(path.name for path in LOG.iterdir()), ['history', 'lock', 'test'])

    def test_connection_test_lock_open_failure(self):
        log = self.capture_event_log()
        (LOG/'test').mkdir(parents=True)
        for _ in range(2):
            page = self.press(action='test')
            self.assertIn('The router could not start the connection test. Try again later.', page)
            self.assertNotIn('A test is already running', page)
            self.assertNotIn('Result of the test', page)
        self.assertEqual(log(), ['-t uf-conn event=test_unavailable stage=lock_open'])
        (LOG/'test').rmdir()
        DRIVER.write_text('')
        self.assertEqual(self.outcome()[-1][:2], ('Light', 'fails here'))
        self.assertEqual(self.calls(), '')

    def test_one_at_a_time(self):
        log = self.capture_event_log()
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
        self.assertEqual(log(), [])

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

    def download(self, fiber=False):
        fields = {'token': self.token()}
        if fiber:
            fields['scope'] = 'fiber'
        name = 'gpon' if fiber else 'diagnostics'
        text = self.page('/admin/status/connection/diagnostics', fields)
        head, _, body = text.replace('\r\n', '\n').partition('\n\n')
        for line in ('Status: 200', 'Content-Type: text/plain; charset=UTF-8', f'Content-Disposition: attachment; filename="uf-wifi-{name}.txt"',
                     'Cache-Control: no-store', 'X-Content-Type-Options: nosniff'):
            self.assertIn(line.lower(), head.lower())
        return body

    def test_fiber_download(self):
        page = self.shown('/admin/network/gpon')
        form = re.search(r'<form [^>]*connection/diagnostics[^>]*>.*?</form>', page, re.S)[0]
        for item in ('method="post"', 'name="token"', 'name="scope" value="fiber"', 'data-file', 'Download fiber logs'):
            self.assertIn(item, form)
        self.addCleanup(self.speak, 'en')
        self.speak('pt_br')
        self.assertIn('Baixar logs da fibra', self.shown('/admin/network/gpon'))
        self.assertNotIn('Content-Disposition: attachment', self.page('/admin/status/connection/diagnostics', {'scope': 'fiber'}))
        self.plant()
        self.note('10.00 laser refused', '15.11 laser on', '16.00 stop last=signal phase=0 trips=1',
                  '25.00 stop last=signal phase=0 trips=4', '40.00 line up', '41.00 net private',
                  '42.00 laser private', '43.00 stop last=private phase=0 trips=5')
        for name, contents in {
            'pon0/onu_preflight': f'serial={self.SERIAL} mac={self.MAC} lane=gpon mode=0x08 reset=complete\n',
            'pon0/onu_gtc': 'gtc=v1 o5=1 to1=0 polled=0 irq_faults=0\n',
            'eth0/uf_gmac_rings': 'gmac=v1 shared=matched\n'
        }.items():
            node = 'sys/class/net/' + name
            write(node, contents)
            self.addCleanup((GUEST/node).unlink, True)
        write('tmp/kernel', f'[   12.0] rtl pon0: Light input 01f, alarms 3\n'
              f'[13.0] rtl pon0: Laser chip: comparison failed at 54.63: -5\n'
              f'[14.0] rtl pon0: PON MAC setting refused at 0002d4, reads 55555555: -5\n'
              f'[15.0] rtl pon0: Light input 01f, alarms 3 {self.SLID}\n[16.0] rtl pon0: {self.SERIAL}\n')
        write('tmp/syslog', f'uf-laser: {self.USER} {self.SECRET}\n')
        before = DRIVER.read_bytes()
        body = self.download(fiber=True)
        for word in ('UF-WIFI GPON diagnostics', 'UF-WIFI FIBER BANK 1 ', 'state=running error=0',
                     'registration=5 last=none', 'uf_gmac_rings: gmac=v1 shared=matched', 'lane=gpon mode=0x08 reset=complete',
                     'onu_gtc: gtc=v1 o5=1', 'los=0 lof=0 lom=0', '10.00 x1 laser refused',
                     '16.00 x1 stop last=signal phase=0', '25.00 x2 stop cause=unavailable',
                     '25.00 x1 stop last=signal phase=0', '40.00 x1 line up', 'Light input 01f, alarms 3',
                     'comparison failed at 54.63: -5', 'PON MAC setting refused at 0002d4'):
            self.assertIn(word, body)
        self.assertNotRegex(body, r'\b(?:serial|mac)=')
        for private in (self.SERIAL, self.MAC, self.SLID, self.USER, self.SECRET, self.SSID, 'private',
                        'onu_binding', 'alloc_id=', 'System log', '[15.0]'):
            self.assertNotIn(private, body)
        self.assertEqual(before, DRIVER.read_bytes())
        self.assertNotIn('laser-', self.calls())
        self.assertIn('25.00 x2 stop cause=unavailable', self.download(fiber=True))

    def test_fiber_current_priority_ports(self):
        node = 'sys/class/net/pon0/onu_offers'
        self.addCleanup((GUEST/node).unlink, True)
        self.addCleanup(self.speak, 'en')
        # The warning has already aged out of the kernel log window.
        write('tmp/kernel', '[12.30] rtl pon0: The GEM port 3982 of the OLT for other priorities is not carried\n'
              + '[13.00] other\n' * 300)
        sample = 'offers=v1 connections=3 open=0 vlans=1202,1203 lost='
        write(node, sample + '3982,3981\n')
        for lang, label in (('pt_br', 'Portas GEM de outras prioridades sem transporte'),
                            ('en', 'GEM ports not carried for other priorities')):
            self.speak(lang)
            self.assertIn(f'<dt>{label}</dt><dd>2</dd>', self.shown('/admin/network/gpon'))
        body = self.download(fiber=True)
        self.assertIn('onu_offers: priority_gems_not_carried=2\n', body)
        self.assertIn('No matching messages.', body)
        for value in ('3981', '3982', '1202,1203'):
            self.assertNotIn(value, body.split('== Driver ==')[1])
        write(node, sample + '-\n')
        self.assertIn(f'<dt>{label}</dt><dd>0</dd>', self.shown('/admin/network/gpon'))
        self.assertIn('onu_offers: priority_gems_not_carried=0\n', self.download(fiber=True))
        for invalid in ('', sample+'3982', sample+'3982,3982\n', sample+'4096\n', 'offers=unavailable\n'):
            write(node, invalid)
            self.assertIn(f'<dt>{label}</dt><dd>No reading</dd>', self.shown('/admin/network/gpon'))
            self.assertIn('onu_offers: no reading\n', self.download(fiber=True))
        self.speak('pt_br')
        self.assertIn('Portas GEM de outras prioridades sem transporte</dt><dd>Sem leitura</dd>',
                      self.shown('/admin/network/gpon'))

    def test_fiber_provision_summary(self):
        node = 'sys/class/net/pon0/onu_provision'
        self.addCleanup((GUEST/node).unlink, True)
        for state in ('none', 'waiting', 'any', 'exact'):
            summary = f'handoff={state} mapper=1 untagged=0'
            write(node, f'provision=v1 {summary} vlans=1202,1203\n')
            body = self.download(fiber=True)
            self.assertIn(f'onu_provision: {summary}\n', body)
            self.assertNotIn('1202,1203', body)
        write(node, 'provision=v1 handoff=exact mapper=0 untagged=0 vlans=1202 ' + self.SLID)
        body = self.download(fiber=True)
        self.assertIn('onu_provision: no reading\n', body)
        self.assertNotIn(self.SLID, body)

    def test_fiber_download_without_kernel_timestamps(self):
        prefix = 'rtl960x-switch 1b000000.ethernet-switch pon0: '
        check = 'GPON activation state=2 unassigned=1 alarms=0 clk=00 burst=0 opt=0000 iface=0 ds=020 dp=000 us=0000 up=00 proc=0'
        dma = 'GPON DMA open check rx2-clear failed: -5'
        popup = 'GPON DMA popup check tx failed: -5'
        shutdown = 'Optical shutdown unconfirmed, reattach blocked'
        provision = 'No data service for revision 3 (-62)'
        rx2 = [f'GPON DMA open check rx2-{step} failed: -145'
               for step in ('full', 'frame', 'confirm', 'event', 'silent')]
        activity = 'GPON RX activity omci=1 drop=0 crc=x pon1=1 err1=1 pos2=0 swept=0'
        armed = 'GPON OMCC TX armed, RX2 supervised'
        stop = ('GPON O5 stop=direct ms=1270 config=3 first_ms=28 alloc=0 mode=3 ignored=0 other=0 '
                'asked=0 answered=0 ack=6 pending=0')
        write('tmp/kernel', prefix + 'Light input 000, alarms a\n' +
              prefix + 'Light input 000, alarms 0\n' +
              prefix + 'Light input 100, alarms a\n' +
              prefix + 'GPON startup busy at rx2\n' +
              prefix + 'GPON startup signal check failed at receiver: -67\n' +
              prefix + check + '\n' + prefix + 'GPON activation stopped at reset\n' +
              prefix + dma + '\n' + prefix + 'GPON DMA before-ack check layout failed: -151\n' +
              prefix + popup + '\n' +
              prefix + shutdown + '\n' + prefix + shutdown + ' extra\n' +
              prefix + provision + '\n' + prefix + provision + ' extra\n' +
              ''.join(prefix + line + '\n' for line in rx2) +
              prefix + activity + '\n' + prefix + activity + ' ' + self.SECRET + '\n' +
              prefix + activity.replace('omci=1', 'omci=9') + '\n' +
              prefix + armed + '\n' + prefix + armed + ' ' + self.SERIAL + '\n' +
              prefix + armed + ', RX1 armed\n' + prefix + armed + ', RX1 unavailable\n' +
              prefix + armed + ', RX1 ' + self.SECRET + '\n' +
              prefix + stop + '\n' + prefix + stop.replace('direct', 'broadcast') + '\n' +
              prefix + stop + ' ' + self.SECRET + '\n' +
              prefix + stop.replace('direct', self.SERIAL) + '\n' +
              prefix + stop.replace('ack=6', 'ack=65536') + '\n' +
              prefix + stop.replace('pending=0', 'pending=2') + '\n' +
              prefix + stop + ' reason=7\n' + prefix + stop + ' reason=-1\n' +
              prefix + stop + ' reason=17\n' + prefix + stop + ' reason=7 ' + self.SECRET + '\n' +
              prefix + 'GPON RX1 stage=7 size=60\n' + prefix + 'GPON RX1 stage=8 size=60\n' +
              prefix + 'GPON RX2 stage=5 size=52\n' + prefix + 'GPON RX3 stage=7 size=52\n' +
              prefix + 'GPON RX2 stage=7 size=52 ' + self.SECRET + '\n' +
              prefix + 'GPON RX1 stage=3 size=60 ' + self.SLID + '\n' +
              prefix + dma.replace('rx2-clear', self.USER) + '\n' +
              prefix + dma.replace('open', self.SECRET) + '\n' + prefix + dma + ' ' + self.SLID + '\n' +
              prefix + check + ' ' + self.SLID + '\n' + prefix + check.replace('unassigned=1', 'unassigned=44') + '\n' +
              prefix + 'GPON activation stopped at ' + self.USER + '\n' +
              prefix + 'GPON startup busy at ' + self.SECRET + '\n' +
              prefix + 'GPON startup signal check failed at lane: -5 ' + self.USER + '\n' +
              prefix + 'Light input 100, alarms 0 ' + self.SLID + '\n' +
              prefix + self.SERIAL + '\n' +
              prefix.replace('pon0', 'pon1') + 'Light input 01f, alarms 3\n' +
              '[  13.50] rtl pon0: Light input 003, alarms 1\n')
        body = self.download(fiber=True)
        self.assertEqual(body.split('== Recent GPON kernel messages ==\n')[1].splitlines(), [
            'Light input 000, alarms a', 'Light input 000, alarms 0', 'Light input 100, alarms a',
            'GPON startup busy at rx2', 'GPON startup signal check failed at receiver: -67',
            check, 'GPON activation stopped at reset', dma, 'GPON DMA before-ack check layout failed: -151',
            popup, shutdown, provision, *rx2, activity, armed, armed + ', RX1 armed', armed + ', RX1 unavailable',
            stop, stop.replace('direct', 'broadcast'), stop + ' reason=7',
            stop + ' reason=-1', 'GPON RX1 stage=7 size=60', 'GPON RX2 stage=5 size=52',
            '[13.50] Light input 003, alarms 1'])

    def test_long_offer_list_only_in_general_report(self):
        node = 'sys/class/net/pon0/onu_offers'
        self.addCleanup((GUEST/node).unlink, True)
        ids = ','.join(map(str, range(100, 119)))
        for value in (ids, ids+',4094', ids+',119,119', ids+',4095', ids+',bad', ids+',99', ids+',010'):
            write(node, f'offers=v1 connections=2 open=0 vlans={value} lost=-\n')
            expected = value if value in (ids, ids+',4094') else '[hidden]'
            self.assertIn(f'onu_offers: offers=v1 connections=2 open=0 vlans={expected} lost=-', self.download())
        write(node, f'offers=v1 connections=2 open=0 vlans={ids} lost=-\n')
        self.assertNotIn(ids, self.download(fiber=True))

    def test_fiber_rx2_gmac_warnings(self):
        # RX2 is the management ring of the GMAC beneath pon0.
        gmac = 'rtl960x-gmac 18012000.ethernet eth0: '
        warnings = ['GMAC stopped, ring 2 remains claimed',
                    'GMAC IRQ retirement failed, retaining any RX2 claim']
        rows = [prefix + text for prefix in (gmac, 'eth0: ') for text in warnings]
        timed = ['[   12.300001] ' + row for row in rows]
        write('tmp/kernel', '\n'.join(rows + timed) + '\n')
        result = self.download(fiber=True).split('== Recent GPON kernel messages ==\n')[1].splitlines()
        self.assertEqual(result, warnings * 2 + ['[12.300001] ' + text for text in warnings] * 2)

        wrong = [row + ' extra' for row in rows + timed]
        prefixes = ('eth1: ', 'pon0: ', '[12.30] rtl pon0: ', gmac.replace('18012000', '18014000'), 'other ' + gmac)
        wrong += [prefix + text for prefix in prefixes for text in warnings]
        wrong += [gmac + 'Management RX ring quarantined', '[12.30] eth0: Light input 003, alarms 1',
                  gmac + 'GMAC stopped, ring 1 remains claimed', 'eth0: ' + warnings[1] + ' ' + self.SECRET]
        control = '[12.31] rtl pon0: Management RX ring quarantined'
        write('tmp/kernel', '\n'.join(wrong + [control]) + '\n')
        result = self.download(fiber=True).split('== Recent GPON kernel messages ==\n')[1].splitlines()
        self.assertEqual(result, ['[12.31] Management RX ring quarantined'])

    def test_fiber_session_kernel_messages(self):
        port = 'rtl960x-switch 1b000000.ethernet-switch pon0: '
        board = 'rtl960x-switch 1b000000.ethernet-switch: '
        known = [
            (port, 'Optical session ended (-19), a new order is required'),
            (port, 'Management RX ring quarantined'),
            (port, 'The OLT asks for a PLOAM password and none is set'),
            (board, 'UF-WIFI pon0 registration failed: -12'),
            (board, 'UF-WIFI switch IRQ unavailable: -19'),
            (port, 'Fiber line not opened, missing: calibration of the RTL8290'),
            (port, 'Fiber line stays blocked at step 10'),
            (port, 'Laser chip: its bus did not get the pins: -16'),
            (port, 'The switch ports are still not confirmed apart: -5'),
            (port, 'The data path of the last session is confirmed closed'),
            (board, 'UF-WIFI fiber shutdown unconfirmed (-5)'),
            (board, 'UF-WIFI factory data unreadable (-19), laser stays off'),
            (board, 'UF-WIFI fiber line not released, kept dark'),
            (board, 'PON packet clock reset not confirmed'),
        ]
        rows = [prefix + message for prefix, message in known]
        rows += [port + 'Receiver setting 0a1234 reads 1234abcd, expected 01020304 in ffffffff',
                 board + 'PON setting 0a1234 reads 1234abcd, expected 01020304 in ffffffff',
                 board + 'PON setting 0a1234 reads 1234abcd, needs 01020304 in ffffffff']
        bad = [row + ' extra' for row in rows] + [port + 'Fiber line stays blocked at step 11',
               '[12.30] rtl notpon0: Management RX ring quarantined',
               port + 'Optical session ended (-12345), a new order is required',
               port + 'Fiber line not opened, missing: unknown', board + 'UF-WIFI fiber shutdown unconfirmed (5)']
        write('tmp/kernel', '\n'.join(rows + ['[12.30] ' + row for row in rows] + bad) + '\n')
        result = self.download(fiber=True).split('== Recent GPON kernel messages ==\n')[1].splitlines()
        messages = [m for _, m in known]
        messages += ['Receiver setting readback mismatch.', 'PON setting readback mismatch.', 'PON setting readback mismatch.']
        self.assertEqual(result, messages + ['[12.30] ' + m for m in messages])

    def test_fiber_kernel_collection(self):
        # The dmesg fixture fails if /tmp/kernel is missing, but succeeds on an empty log.
        self.assertIn('Kernel log unavailable.', self.download(fiber=True))
        write('tmp/kernel', '')
        self.assertIn('No matching messages.', self.download(fiber=True))
        prefix = 'rtl960x-switch 1b000000.ethernet-switch pon0: '
        broadcast = 'The broadcast GEM port 3981 of the OLT is not carried'
        priority = 'The GEM port 3982 of the OLT for other priorities is not carried'
        write('tmp/kernel', prefix + broadcast + '\n[12.30] rtl pon0: ' + priority + '\n' +
              prefix + broadcast + ' extra\n' + prefix + priority + ' extra\n')
        lines = self.download(fiber=True).split('== Recent GPON kernel messages ==\n')[1].splitlines()
        self.assertEqual(lines, ['Broadcast GEM traffic not carried.', '[12.30] GEM traffic for other priorities not carried.'])

    def test_fiber_download_without_live_readings(self):
        DRIVER.write_text('')
        write('sys/class/net/pon0/onu_guard', '')
        write('tmp/kernel', '[1.0] rtl pon0: Light input 01f, alarms 3\n' + '[2.0] other\n' * 300)
        body = self.download(fiber=True)
        for word in ('laser: no reading', 'onu_guard: no reading', 'onu_offers: no reading',
                     'No recorded fiber events.', 'No matching messages.'):
            self.assertIn(word, body)
        self.assertNotIn('Light input', body)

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
                     'laser: state=running error=0', 'los=0 lof=0 lom=0 fec=1 rx_crc=1'):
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

    def test_general_log_collection(self):
        log = self.capture_event_log()
        for _ in range(2):
            body = self.download()
            self.assertIn('== System log ==\nSystem log unavailable.', body)
            self.assertIn('== Kernel log ==\nKernel log unavailable.', body)
            self.assertNotIn('lines left out', body)
        failed = '-t uf-conn event=diagnostic_collection_failed source='
        self.assertEqual(log(), [failed + 'system', failed + 'kernel'])

        write('tmp/syslog', '')
        write('tmp/kernel', '')
        body = self.download()
        self.assertNotIn('log unavailable.', body)
        self.assertEqual(body.count('(0 lines left out)'), 2)

        # Discard partial output even though the last program, tail, succeeds.
        write('tmp/syslog', 'daemon.notice kernel: source is available\n')
        self.addCleanup(write, 'bin/dmesg', '#!/bin/sh\n' + TOOLS['bin/dmesg'] + '\n', 0o755)
        write('bin/dmesg', '#!/bin/sh\necho unfinished-output\necho internal-error >&2\nexit 1\n', 0o755)
        body = self.download()
        self.assertIn('source is available', body)
        self.assertIn('Kernel log unavailable.', body)
        self.assertNotRegex(body, 'unfinished-output|internal-error')
        self.assertEqual(log(), [failed + 'system', failed + 'kernel', failed + 'kernel'])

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
