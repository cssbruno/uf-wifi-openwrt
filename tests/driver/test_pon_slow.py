# SPDX-License-Identifier: GPL-2.0-only
"""An upload on a slow line, with and without openwrt/gpon/pon-slow.patch, the
queue in front of it before and after pon-queue.patch, and the short frames of
others with and without pon-short.patch."""
import re, subprocess, unittest
from pathlib import Path

import test_pon_tx as ring


class SlowUpstream(unittest.TestCase):
    setUp = ring.PonTransmit.setUp
    build = ring.PonTransmit.build
    BEFORE = {'plain': 'pon-slow', 'patched': None}

    def run_model(self, name):
        binary = self.build('cc', name, Path(__file__).with_suffix('.c'), '-fsanitize=undefined',
                            '-fsanitize-undefined-trap-on-error')
        out = subprocess.run([binary], check=True, capture_output=True, text=True, timeout=60).stdout
        rows = re.findall(r'^rate (\d+) open (\d) wait (\d+) ms frames (\d+) idle (\d+) closed (\d+) ms$',
                          re.sub(r'^back .*\n', '', out, flags=re.M), re.M)
        self.assertEqual([int(row[0]) for row in rows], [300, 1000, 3000, 6000, 10000, 20000, 50000, 100000, 300000])
        self.flows = {(int(rate), int(rtt)): tuple(map(int, rest)) for rate, rtt, *rest in
                      re.findall(r'^flow (\d+) rtt (\d+) used (\d+) wait (\d+) worst (\d+)$', out, re.M)}
        return {int(rate): dict(zip(('open', 'wait', 'frames', 'idle', 'closed'), map(int, rest)))
                for rate, *rest in rows}

    def test_before(self):
        """The fault: a share of the ring that needs more than a second closed the service."""
        rows = self.run_model('plain')
        self.assertEqual([rate for rate, row in rows.items() if not row['open']], [300, 1000, 3000, 6000])
        self.assertGreater(rows[10000]['wait'], 600)

    def test_after(self):
        rows = self.run_model('patched')
        for rate, row in rows.items():
            with self.subTest(rate=rate):
                self.assertTrue(row['open'])
                self.assertEqual(row['idle'], 0)		# The line always had a frame to send
                # A line that stops still closes the service in time.
                self.assertLessEqual(row['closed'], 1001)
                self.assertGreater(row['closed'], 900)
        # An OMCI answer behind the data still has its second on these lines, and
        # fast ones keep the whole share.
        self.assertTrue(all(row['wait'] < 900 for rate, row in rows.items() if rate >= 3000))
        before = self.run_model('plain')
        for rate in (100000, 300000):
            self.assertEqual([rows[rate][key] for key in ('wait', 'frames')], [before[rate][key] for key in ('wait', 'frames')])
        print({rate: row['wait'] for rate, row in rows.items()})


class ShortQueue(SlowUpstream):
    BEFORE = {'plain': 'pon-queue', 'patched': None}
    test_before = test_after = None

    def test_one_upload(self):
        """One CUBIC upload fills the line as before, and others wait less behind it."""
        self.run_model('plain')
        before = self.flows
        self.run_model('patched')
        after = self.flows
        self.assertEqual(len(after), 24)
        print('kbit/s, ms to the server: used per mille and mean wait in ms, before and after')
        for key, (used, wait, worst) in after.items():
            with self.subTest(line=key):
                print(*key, *before[key][:2], used, wait)
                self.assertGreaterEqual(used, before[key][0]-1)
                self.assertLessEqual(wait, before[key][1])
                self.assertLess(worst, 130)
                if key[0] <= 20000:
                    self.assertLess(wait*2, before[key][1])


class ShortFrames(unittest.TestCase):
    BEFORE = {'plain': 'pon-short', 'patched': None}
    setUp = ring.PonTransmit.setUp
    build = ring.PonTransmit.build

    def lines(self, name):
        binary = self.build('cc', name, Path(__file__).with_name('test_pon_short.c'), '-Wno-sign-compare',
                            '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error')
        out = subprocess.run([binary], check=True, capture_output=True, text=True, timeout=120).stdout
        rows = re.findall(r'^line (\d+) uploads (\d+) used (\d+) sent (\d+) lost (\d+) worst (\d+)$', out, re.M)
        return {(int(rate), int(uploads)): tuple(map(int, rest)) for rate, uploads, *rest in rows}

    def test_beside_uploads(self):
        """A lookup or a call beside uploads. Nothing of it is lost, and the line stays full."""
        before, after = self.lines('plain'), self.lines('patched')
        self.assertEqual(len(after), 16)
        self.assertEqual(before.keys(), after.keys())
        print('kbit/s, uploads (0 is a sender 20% too fast): short frames lost before and after in %, worst wait in ms')
        for key, (used, sent, lost, worst) in after.items():
            with self.subTest(line=key):
                print(*key, f'{before[key][2]*100/before[key][1]:.2f} {lost*100/sent:.2f} {worst}')
                self.assertEqual(lost, 0)
                self.assertLess(worst, 130)
                self.assertGreaterEqual(used, before[key][0]-1)
        self.assertTrue(all(before[rate, uploads][2] for rate in (5000, 20000) for uploads in (0, 1, 4, 10)))


if __name__ == '__main__':
    unittest.main()
