# SPDX-License-Identifier: GPL-2.0-only
"""The hours without Wi-Fi, from the script of the fiber image, with a pretend clock and radio."""
from pathlib import Path
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT

RADIO = "wireless.radio0=wifi-device\nwireless.radio0.disabled='{}'\n"
PLAN = "wireless.plan=uf-plan\nwireless.plan.hours='{}'\n"
DAY = 24*60


class Hours(unittest.TestCase):
    def setUp(self):
        folder = TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.at = Path(folder.name)
        script = (OPENWRT/'fiber/uf-wifi').read_text()
        for old, new in (('/tmp/uf-wifi', f'{self.at}/wifi'), ('/tmp/uf-start', f'{self.at}/start'), ('/tmp/uf-clock', f'{self.at}/clock'), ('/usr/libexec/uf-restart was-planned', f'{self.at}/planned'),
                         ('/tmp/uf-router', str(self.at)), ('/sys/class/net', f'{self.at}/net'), ('PATH=/usr/sbin', f'PATH={self.at}/tools:/usr/sbin')):
            self.assertIn(old, script)
            script = script.replace(old, new)
        (self.at/'uf-wifi').write_text(script)
        (self.at/'start').write_text('Wi-Fi: on\n')
        (self.at/'tools').mkdir()
        self.log = self.at/'log'
        self.refuse = self.at/'refuse'
        ubus = f'''[ "$2" = network ] || echo "$3" >> {self.at}/orders
if [ -f {self.refuse} ] && [ "$3" = "$(cat {self.refuse})" ]; then
    echo "details which must not enter the log"
    exit 7
fi'''
        for name, body in {'uci': f'cat {self.at}/uci', 'logger': f'echo "$3" >> {self.log}',
                           'date': f'cat {self.at}/now', 'ubus': ubus}.items():
            (self.at/'tools'/name).write_text('#!/bin/sh\n'+body+'\n')
            (self.at/'tools'/name).chmod(0o755)
        self.planned(False)
        self.plan('')

    def planned(self, yes):
        (self.at/'planned').write_text(f'#!/bin/sh\nexit {0 if yes else 1}\n')
        (self.at/'planned').chmod(0o755)

    def plan(self, hours, off=0):
        (self.at/'uci').write_text(RADIO.format(off) + (PLAN.format(hours) if hours else ''))

    def step(self, when=None, order='apply', result=0):
        """The orders to the radio at "day hour:minute", with Monday as day 1."""
        if when is not None:
            (self.at/'now').write_text(when.replace(' ', '').replace(':', '')+'\n')
        (self.at/'orders').write_text('')
        done = sp.run(['sh', self.at/'uf-wifi', order], capture_output=True, text=True, timeout=20)
        self.assertEqual((done.returncode, done.stderr), (result, ''))
        return (self.at/'orders').read_text().split()

    def state(self):
        return (self.at/'wifi/hours').read_text().split()[0]

    def clock(self):
        (self.at/'clock').touch()

    def test_a_night(self):
        self.plan('7f22000600')
        # Nothing counts before the clock is set.
        self.assertEqual((self.step('1 23:00'), self.state()), ([], 'new'))
        self.clock()
        self.assertEqual((self.step('1 21:59'), self.state()), ([], 'out'))
        self.assertEqual((self.step('1 22:00'), self.state()), (['down'], 'off'))
        self.assertEqual(self.step('2 05:00'), [])
        # Whatever else started it again, it goes off again.
        (self.at/'net/phy0-ap0').mkdir(parents=True)
        self.assertEqual(self.step('2 05:59'), ['down'])
        self.assertEqual((self.step('2 06:00'), self.state()), (['up'], 'out'))
        self.assertEqual(self.step('2 12:00'), [])

    def test_ways_back(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 12:00')
        self.assertEqual(self.step('1 23:00'), ['down'])
        # The button, only while it is off, and until the next night.
        self.assertEqual((self.step('1 23:01', 'on'), self.state()), (['up'], 'skip'))
        self.assertEqual(self.step('2 05:00'), [])
        self.assertEqual(self.step('2 05:00', 'on'), [])
        self.assertEqual((self.step('2 07:00'), self.step('2 22:00')), ([], ['down']))
        # A restart empties /tmp.
        (self.at/'wifi/hours').unlink()
        self.assertEqual((self.step('2 23:00'), self.state()), ([], 'skip'))
        self.assertEqual((self.step('3 07:00'), self.step('3 22:00')), ([], ['down']))
        # Other hours, or none.
        self.plan('7f21000500')
        self.assertEqual((self.step('3 22:30'), self.state()), (['up'], 'skip'))
        self.assertEqual((self.step('4 06:00'), self.step('4 21:00')), ([], ['down']))
        self.plan('')
        self.assertEqual((self.step('4 21:10'), self.step('4 21:20'), self.state()), (['up'], [], 'new'))

    def test_failed_wake_is_retried(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 12:00')
        self.assertEqual(self.step('1 23:00'), ['down'])
        self.refuse.write_text('up')
        for _ in range(3):
            self.assertEqual((self.step('2 07:00', result=1), self.state()), (['up'], 'off'))
        self.refuse.unlink()
        self.assertEqual((self.step('2 07:00'), self.state()), (['up'], 'out'))
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request accepted (schedule)', 'Wi-Fi up request failed (schedule, ubus exit 7)',
            'Wi-Fi up request accepted (schedule)'])

    def test_failed_down_is_pending_until_accepted(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        self.refuse.write_text('down')
        for _ in range(3):
            self.assertEqual((self.step('1 22:00', result=1), self.state()), (['down'], 'pending'))
        self.refuse.unlink()
        self.assertEqual((self.step('1 22:01'), self.state()), (['down'], 'off'))
        # An AP that stays visible still gets the order without filling the log.
        (self.at/'net/phy0-ap0').mkdir(parents=True)
        for _ in range(3):
            self.assertEqual(self.step('1 22:02'), ['down'])
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request failed (schedule, ubus exit 7)', 'Wi-Fi down request accepted (schedule)'])
        # A new failure after recovery is reported again, even during a recheck.
        self.refuse.write_text('down')
        self.assertEqual(self.step('2 05:59', result=1), ['down'])
        self.assertEqual((self.step('2 06:00'), self.state()), (['up'], 'out'))
        self.assertEqual(self.log.read_text().splitlines()[-2:], [
            'Wi-Fi down request failed (recheck, ubus exit 7)', 'Wi-Fi up request accepted (schedule)'])

    def test_failed_manual_wake(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 12:00')
        self.step('1 23:00')
        self.refuse.write_text('up')
        self.assertEqual((self.step('1 23:01', 'on', result=1), self.state()), (['up'], 'off'))
        self.refuse.unlink()
        self.assertEqual((self.step('1 23:02', 'on'), self.state()), (['up'], 'skip'))
        self.assertEqual(self.log.read_text().splitlines()[-2:], [
            'Wi-Fi up request failed (page, ubus exit 7)', 'Wi-Fi up request accepted (page)'])

    def test_failed_reload_stops_before_the_radio_or_guests(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        problem = self.at/'wifi/problem'
        problem.write_text('previous\n')
        self.refuse.write_text('reload')
        self.assertEqual((self.step('1 22:00', result=7), self.state()), ([], 'out'))
        self.assertEqual(problem.read_text(), 'previous\n')
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi network reload failed (ubus exit 7). Settings saved. Try applying again.'])
        self.refuse.unlink()
        self.assertEqual((self.step('1 22:01'), self.state()), (['down'], 'off'))

    def test_failed_settings_read_keeps_the_night(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        self.assertEqual(self.step('1 22:00'), ['down'])
        tool = self.at/'tools/uci'
        normal = tool.read_text()
        problem = self.at/'wifi/problem'
        problem.write_text('previous\n')
        for partial in ('', 'wireless.radio0=wifi-device'):
            tool.write_text(f'#!/bin/sh\necho "{partial}"\necho DETAILS >&2\nexit 1\n')
            self.assertEqual((self.step('1 23:00', result=1), self.state()), ([], 'off'))
        self.assertEqual(problem.read_text(), 'previous\n')
        tool.write_text(normal)
        self.assertEqual((self.step('1 23:01'), self.state()), ([], 'off'))
        self.assertEqual(self.step('2 06:00'), ['up'])
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request accepted (schedule)', 'Wi-Fi schedule: could not read wireless settings. Will retry.',
            'Wi-Fi schedule check succeeded again.', 'Wi-Fi up request accepted (schedule)'])

    def test_failed_clock_read_is_not_the_end_of_the_night(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        self.assertEqual(self.step('1 22:00'), ['down'])
        for invalid in ('', '1 29:59', '1 24:00', '8 01:00'):
            self.assertEqual((self.step(invalid, result=1), self.state()), ([], 'off'))
        tool = self.at/'tools/date'
        normal = tool.read_text()
        tool.write_text(normal + 'echo DETAILS >&2\nexit 1\n')
        self.assertEqual((self.step('2 06:00', result=1), self.state()), ([], 'off'))
        tool.write_text(normal)
        self.assertEqual((self.step('2 06:01'), self.state()), (['up'], 'out'))
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request accepted (schedule)', 'Wi-Fi schedule: could not read the time. Will retry.',
            'Wi-Fi up request accepted (schedule)', 'Wi-Fi schedule check succeeded again.'])

    def test_state_write_failure_stops_orders_before_wake(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        self.assertEqual(self.step('1 22:00'), ['down'])
        blocked = self.at/'wifi/hours.new'
        blocked.mkdir()
        self.assertEqual((self.step('1 23:00', 'on', result=1), self.state()), ([], 'off'))
        for _ in range(3):
            self.assertEqual((self.step('2 06:00', result=1), self.state()), ([], 'off'))
        blocked.rmdir()
        self.assertEqual((self.step('2 06:01'), self.state()), (['up'], 'out'))
        self.assertEqual(self.step('2 06:02'), [])
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request accepted (schedule)', 'Wi-Fi schedule: could not save the radio state. Will retry.',
            'Wi-Fi up request accepted (schedule)', 'Wi-Fi schedule check succeeded again.'])

    def test_state_rename_retried_without_another_wake(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        self.assertEqual(self.step('1 22:00'), ['down'])
        move = self.at/'tools/mv'
        move.write_text('#!/bin/sh\nexit 1\n')
        move.chmod(0o755)
        self.assertEqual(self.step('2 06:00', result=1), ['up'])
        for _ in range(3):
            self.assertEqual(self.step('2 06:00', result=1), [])
        move.unlink()
        self.assertEqual((self.step('2 06:01'), self.state()), ([], 'out'))
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi down request accepted (schedule)',
            'Wi-Fi schedule: radio request accepted but could not save the radio state. Will retry.',
            'Wi-Fi schedule check succeeded again.'])

    def test_state_error_marker_unwritable(self):
        self.clock()
        self.plan('7f22000600')
        self.step('1 21:59')
        for name in ('hours.new', 'hours-error'):
            (self.at/'wifi'/name).mkdir()
        nft = self.at/'tools/nft'
        nft.write_text('#!/bin/sh\nexit 0\n')
        nft.chmod(0o755)
        script = self.at/'uf-wifi'
        source = script.read_text().replace('sleep 10', 'count=$((${count:-0}+1)); [ "$count" -lt 3 ] || exit 0')
        script.write_text(source)
        self.assertEqual(self.step('1 22:00', 'run'), [])
        self.assertEqual(self.log.read_text().splitlines(), [
            'Wi-Fi schedule: could not save the radio state. Will retry.'])

    def test_guest_bridge_without_an_address(self):
        with (self.at/'uci').open('a') as out:
            out.write("wireless.guest=wifi-iface\nwireless.guest.network='guest'\nwireless.guest.mode='ap'\nwireless.guest.isolate='1'\n")
        bridge = self.at/'net/br-guest'
        bridge.mkdir(parents=True)
        (bridge/'ifindex').write_text('9\n')
        for cmd in ('ip', 'sleep', 'nft', 'dnsmasq'):
            tool = self.at/'tools'/cmd
            tool.write_text('#!/bin/sh\n' + (f'echo called >> {self.at}/served\n' if cmd == 'dnsmasq' else 'exit 0\n'))
            tool.chmod(0o755)
        for _ in range(2):
            self.assertEqual(self.step(), ['up'])
            self.assertEqual((self.at/'wifi/problem').read_text(), 'gateway\n')
            self.assertFalse((self.at/'served').exists())

    def test_saved_in_the_middle(self):
        """Whoever saves the hours over Wi-Fi does not lose the page at once."""
        self.clock()
        self.step('1 23:00')
        self.plan('7f22000600')
        self.assertEqual((self.step('1 23:00'), self.state()), ([], 'skip'))

    def test_planned_restart(self):
        """It is not somebody who wants the Wi-Fi back, so the hours go on after it."""
        self.planned(True)
        self.plan('7f23000700')
        # The clock comes some looks after the power-on, or was there first.
        self.assertEqual((self.step('2 04:02'), self.state()), ([], 'new'))
        self.assertEqual((self.step('2 04:03'), self.state()), ([], 'new'))
        self.clock()
        self.assertEqual((self.step('2 04:04'), self.state()), (['down'], 'off'))
        self.assertEqual((self.step('2 07:00'), self.state()), (['up'], 'out'))
        (self.at/'wifi/hours').unlink()
        self.assertEqual((self.step('3 04:02'), self.state()), (['down'], 'off'))
        # The button still counts, and so do hours that are saved while they run.
        self.assertEqual((self.step('3 04:10', 'on'), self.state()), (['up'], 'skip'))
        self.assertEqual((self.step('3 05:00'), self.state()), ([], 'skip'))
        self.plan('7f23000600')
        self.assertEqual((self.step('3 05:10'), self.state()), ([], 'skip'))
        self.plan('')
        self.step('3 05:20')
        self.plan('7f23000700')
        self.assertEqual((self.step('3 05:30'), self.state()), ([], 'skip'))
        # Outside the hours it changes nothing.
        (self.at/'wifi/hours').unlink()
        self.assertEqual((self.step('3 12:00'), self.state()), ([], 'out'))

    def test_broken_hours(self):
        self.clock()
        for text in ('7f2200060', '7f220006000', 'ff22000600', '7g22000600', "7f22000600'; reboot", '$(reboot)xx', '7F22000600', '7f22600600', '7f25200600', '7f22002400'):
            self.plan(text)
            self.step('1 12:00')
            self.assertEqual(self.step('1 23:00'), [], text)
            self.assertEqual(self.state(), 'new', text)
        self.plan('7f22000600')
        self.step('1 12:00')
        for now in ('', '0 23:00', '1 2:00', 'x'):
            self.assertEqual(self.step(now, result=1), [], now)

    def test_every_half_hour_of_a_week(self):
        self.clock()
        for plan in ('7f22000600', '0113001400', '4023300030', '2500000030'):
            days, start, end = int(plan[:2], 16), int(plan[2:4])*60+int(plan[4:6]), int(plan[6:8])*60+int(plan[8:])
            length = (end-start) % DAY
            inside = {(day*DAY+start+minute) % (7*DAY) for day in range(7) if days >> day & 1 for minute in range(length)}
            self.plan(plan)
            (self.at/'wifi').mkdir(exist_ok=True)
            (self.at/'wifi/hours').write_text(f'out {plan}\n')
            for at in range(0, 7*DAY, 30):
                self.step(f'{at//DAY+1} {at//60%24:02}:{at%60:02}')
                self.assertEqual(self.state() == 'off', at in inside, (plan, at))


if __name__ == '__main__':
    unittest.main()
