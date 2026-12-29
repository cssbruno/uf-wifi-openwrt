# SPDX-License-Identifier: GPL-2.0-only
"""What the internet client of the fiber image writes down for the history, on the pretend board."""
import json
import os
from pathlib import Path
import re
import shutil
import subprocess as sp
import sys
import tempfile
import unittest

os.environ['UF_FIBER_BANK'] = '1'
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_sharing import CALL, KINDS, LEASE, MOVED, RENEWED, SHORT, Lab, board
from common import OPENWRT

NOTE = (OPENWRT/'fiber/uf-note').read_text()
AWAY = 'command rm -rf "$W/sys/class/net/ppp-wan"'
# The driver's own record, as "uf-lease status" passes it on.
GUARD = 'echo "guard=running last={} phase=5 trips={}"'


class Client(Lab):
    def life(self, kind, timeline, code=0, args=None, binding=None, prepare=None):
        """The words of one life. The board stays for a second one in self.lab."""
        self.lab = lab = board(self, kind)
        lab.args = args or lab.args
        if prepare:
            prepare(lab)
        self.assertEqual(lab.start(timeline, binding=binding), code, lab.describe())
        self.assertEqual(lab.read('broken'), '', lab.describe())
        return self.notes()

    def notes(self):
        found = self.lab.read('tmp/uf-events/new').split('\n')
        self.assertEqual(found[0], '')
        lines = [re.fullmatch(r'(\d+[.]\d\d) ([a-z0-9=_ ]+) [.]', line) for line in found if line]
        self.assertTrue(all(lines), found)
        times = [float(line[1]) for line in lines]
        self.assertEqual(times, sorted(times))
        return [line[2] for line in lines]

    def test_dhcp(self):
        self.assertEqual(self.life('dhcp', KINDS['dhcp'][2]), [
            'line up', 'up dhcp 600', 'down renew', 'up dhcp 600', 'down line', 'line up', 'up dhcp 600', 'down stop'])
        self.assertEqual(self.life('dhcp', {2: LEASE, 7: RENEWED, 12: 'stop'}), ['line up', 'up dhcp 600', 'down stop'])
        self.assertEqual(self.life('dhcp', {2: 'dhcp leasefail - - 0', 4: 'dhcp leasefail - - 0', 6: LEASE, 9: 'dhcp deconfig - - 0', 12: 'stop'}),
                         ['line up', 'net silent', 'net silent', 'up dhcp 600', 'down lease'])

    def test_address_that_changes(self):
        """It is only told that it changed. No line holds an address."""
        moved = MOVED.replace('198.51.100.20', '198.51.100.21')
        words = self.life('dhcp', {2: LEASE, 7: moved, 12: 'stop'})
        self.assertEqual(words, ['line up', 'up dhcp 600', 'down renew', 'up dhcp 600', 'net address', 'down stop'])
        words = self.life('pppoe', {2: CALL, 8: 'hangup 16', 25: CALL.replace('100.64.7.20', '100.64.9.33'), 30: 'stop'})
        self.assertEqual(words[-4:], ['down ppp 16', 'up pppoe 600', 'net address', 'down stop'])
        self.assertNotRegex(self.lab.read('tmp/uf-events/new'), r'100[.]64|198[.]51|203[.]0')

    def test_prefix_change_keeps_the_address(self):
        renewed = 'DHCP_MASK=255.255.255.128 ' + RENEWED
        words = self.life('dhcp', {2: LEASE, 7: renewed, 12: renewed,
                                   17: renewed.replace('198.51.100.20', '198.51.100.21'), 22: 'stop'})
        self.assertEqual(words, ['line up', 'up dhcp 600', 'down renew', 'up dhcp 600', 'net prefix',
                                 'down renew', 'up dhcp 600', 'net address', 'down stop'])
        self.assertNotRegex(self.lab.read('tmp/uf-events/new'), r'198[.]51|255[.]255')

    def test_pppoe(self):
        """The code of pppd says why a call failed or a session ended."""
        words = self.life('pppoe', {2: 'hangup 8', 20: 'hangup 19', 85: CALL, 95: 'hangup 15', 115: CALL, 120: AWAY, 140: CALL, 150: 'stop'})
        self.assertEqual(words, ['line up', 'net call 8', 'net call 19', 'up pppoe 600', 'down ppp 15', 'up pppoe 600',
                                 'down ppp 5', 'up pppoe 600', 'down stop'])
        self.assertNotRegex(self.lab.read('tmp/uf-events/new'), 'customer|a"b')

    def test_wrong_service(self):
        """A grant without the saved VLAN, before and after the client starts."""
        other = 'binding=v1 epoch=2 revision=4 generation=9 state=5 onu_id=42 omcc_gem=427 alloc_id=1451 tcont=32769 gem=1724 ' \
                'queue_us=32770 queue_ds=35 omci=basic encrypted=0 untagged=0 vlans=100\n'
        self.assertEqual(self.life('dhcp', {60: 'stop'}, 1, binding=other), ['net service'])
        self.assertEqual(self.life('dhcp', {4: f'printf %s "{other.strip()}" > "$W/binding"', 60: 'stop'}, 1, ('await', '600'),
                                   'binding=unavailable\n'), ['net service'])

    def test_laser_stop(self):
        """The driver's record changes only with a stop. Each one is written once, before what follows from it."""
        def record(lab):
            fakes = lab.root/'fakes'
            text = fakes.read_text()
            line = "echo 'guard=running last=none phase=0 trips=0'"
            self.assertEqual(text.count(line), 1)
            fakes.write_text(text.replace(line, 'command cat "$W/guard"'))
            lab.write('guard', 'guard=running last=none phase=0 trips=0\n')
        stop = lambda cause, trips: GUARD.format(cause, trips) + ' > "$W/guard"'
        self.assertEqual(self.life('dhcp', {2: LEASE, 6: stop('signal', 1)+'; grant 0', 9: 'grant 10', 12: LEASE, 16: stop('burst', 2),
                                            20: 'stop'}, prepare=record),
                         ['line up', 'up dhcp 600', 'stop last=signal phase=5 trips=1', 'down line', 'line up', 'up dhcp 600',
                          'stop last=burst phase=5 trips=2', 'down stop'])

    def test_client_that_is_killed_or_fails(self):
        self.assertEqual(self.life('dhcp', {2: LEASE, 6: 'kill -KILL $$'}, -9), ['line up', 'up dhcp 600'])
        self.assertEqual(self.lab.start({2: LEASE, 5: 'echo 99 > "$W/sys/class/net/br-lan/ifindex"', 60: 'stop'}), 1)
        self.assertEqual(self.notes()[2:], ['clear', 'line up', 'up dhcp 600', 'down fault'])
        self.assertEqual(self.life('dhcp', {2: 'echo nameserver > "$W/tmp/resolv.conf.d/resolv.conf.auto"', 60: 'stop'}, 1), ['line up', 'net fault'])

    def test_history_that_cannot_be_written(self):
        """A separate history warning must not change the client's own messages."""
        def folder(lab):
            (lab.root/'tmp/uf-events').mkdir()
            return lab.root/'tmp/uf-events/new'
        def full(lab):
            folder(lab).symlink_to('/dev/full')
        def taken(lab):
            lab.write('tmp/uf-events', 'x')
        def another(lab):
            folder(lab).mkdir()
        for kind in ('dhcp', 'pppoe'):
            log = None
            for prepare in (None, full, taken, another):
                lab = board(self, kind)
                lab.write('usr/libexec/uf-note', lab.read('usr/libexec/uf-note') + '\nlogger() { :; }\n')
                if prepare:
                    prepare(lab)
                self.assertEqual(lab.start(KINDS[kind][2]), 0, lab.describe())
                self.assertEqual((lab.read('broken'), lab.leftovers()), ('', []), lab.describe())
                log = log or lab.read('log')
                self.assertEqual(lab.read('log'), log)

    def test_no_program_for_a_line(self):
        """Quiet seconds start nothing for it, and a line of the history starts at most the folder's mkdir."""
        lab = board(self, 'dhcp')
        self.assertEqual(lab.start(SHORT['dhcp']), 0)
        with_notes = [line.split(' ', 1)[1] for line in lab.read('trace').splitlines()]
        self.assertEqual(sum('uf-events' in line for line in with_notes), 1)
        plain = board(self, 'dhcp')
        (plain.root/'usr/libexec/uf-note').write_text('note() { :; }\n')
        self.assertEqual(plain.start(SHORT['dhcp']), 0)
        tidy = lambda lines: [re.sub(r'/tmp/tmp\w+|session\.\w+|\d{4,}', '', line) for line in lines if 'uf-events' not in line]
        # How often the client looks depends on the load of this PC, so compare what it starts.
        self.assertEqual(set(tidy(with_notes)), set(tidy(line.split(' ', 1)[1] for line in plain.read('trace').splitlines())))


@unittest.skipUnless(shutil.which('ucode'), 'requires host ucode')
class History(unittest.TestCase):
    def test_rolling_day(self):
        """Reload a v1 history before the cutoff moves between and through gaps."""
        script = (OPENWRT/'fiber/ufevents.uc').read_text().rsplit('return { note,', 1)[0]
        script += '''
            let s = fresh(0);
            found(s, 10, []);
            for (let t = 100; t <= 20100; t += 200) {
                lost(s, t, 'fault', []);
                found(s, t + 10, []);
            }
            s = json(sprintf('%J', s));
            printf('%J', [ valid(s), s.drops, s.offline, sums(s, 86600), sums(s, 86705) ]);
        '''
        result = sp.check_output(['ucode', '-e', script], text=True, timeout=10)
        self.assertEqual(json.loads(result), [True, 101, 1010, {'drops': 100, 'offline': 1000}, {'drops': 99, 'offline': 995}])


class Note(unittest.TestCase):
    def test_append_warning(self):
        """Writers share one marker. If the folder itself is lost, each writer warns only once."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            events, warnings = root/'uf-events', root/'warnings'
            events.mkdir()
            (events/'new').symlink_to('/dev/full')
            text = NOTE.replace('/tmp/', folder+'/') + '''
set -eu
warnings="$1"
logger() { echo "$*" >> "$warnings"; }
note laser refused
note line up
[ "$notes" -eq 0 ]
wait
'''
            def writer():
                result = sp.run(['bash', '--posix', '-c', text, 'writer', warnings],
                                capture_output=True, text=True, timeout=5, check=True)
                self.assertEqual((result.stdout, result.stderr), ('', ''))
            warning = '-t uf-events event=append_failed history=incomplete\n'
            writer()
            writer()
            self.assertTrue((events/'incomplete').is_dir())
            self.assertEqual(warnings.read_text(), warning)
            (events/'new').unlink()
            (events/'incomplete').rmdir()
            events.rmdir()
            events.write_text('unavailable')
            writer()
            self.assertEqual(warnings.read_text(), warning * 2)

    def test_line_cut_short(self):
        """The next line stands alone, whatever the one before looks like. Every sixteenth calls the collector."""
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root/'uf-events').mkdir()
            (root/'uf-events/new').write_text('\n12.00 up dh')
            (root/'collect').write_text(f'#!/bin/sh\necho x >> {root}/collected\n')
            (root/'collect').chmod(0o755)
            text = NOTE.replace('/tmp/', folder+'/').replace('/usr/libexec/uf-events', f'{root}/collect')
            done = sp.run(['bash', '--posix', '-c', text+'\nset -eu\nfor i in $(seq 40); do note net silent; [ "$notes" -eq $((i % 16)) ] || exit 1; done; wait'],
                          capture_output=True, text=True, timeout=20)
            self.assertEqual((done.returncode, done.stdout, done.stderr), (0, '', ''))
            lines = (root/'uf-events/new').read_text().split('\n')
            self.assertEqual(lines[1], '12.00 up dh')
            self.assertEqual(len(lines), 42)
            self.assertTrue(all(re.fullmatch(r'\d+[.]\d\d net silent [.]', line) for line in lines[2:]), lines)
            self.assertEqual((root/'collected').read_text(), 'x\n'*2)


if __name__ == '__main__':
    unittest.main()
