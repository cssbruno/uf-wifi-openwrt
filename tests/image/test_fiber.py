"""Checks of the fiber image. The page parts run the image's own programs in
the private namespace of tests/run.sh --fiber. No laser and no device."""
import os
import re
import stat
import struct
import subprocess as sp
import unittest
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON

import fiber
import test_luci

LINE = 'fiber=v1 state={} error={} ended={} restarts=2 releases=1 registration={} last=none\n'
OFF = LINE.format('off', 0, 0, 1)
PAGE = '/admin/network/ipoe'


@unittest.skipUnless((fiber.ROOT/fiber.FILENAME).exists(), 'Build the image first')
class Image(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = fiber.verified_files()
        cls.tree = (fiber.ROOT/fiber.image.TREE.name).read_bytes()

    def test_changed_files_are_refused(self):
        for path in (*fiber.overlay(), 'usr/bin/uf-ipoe', 'usr/libexec/uf-router', 'etc/config/network'):
            mode, body, extra = self.files[path]
            for changed in ({**self.files, path: (mode, body + b'x', extra)},
                            {k: v for k, v in self.files.items() if k != path}):
                with self.assertRaises((ValueError, KeyError), msg=path):
                    fiber.check_files(changed)

    def test_changed_tree_is_refused(self):
        fiber.check_tree(self.tree)
        pin = lambda *cells: struct.pack('>III', 0x100, *cells)
        reserved = struct.pack('>6I', 0, 2, 3, 1, 8, 2)
        for before, after in ((pin(2, 0), pin(3, 0)), (pin(2, 0), pin(2, 1)), (pin(4, 1), pin(4, 0)),
                              (pin(30, 0), pin(30, 1)), (reserved, struct.pack('>6I', 0, 2, 3, 1, 9, 1))):
            self.assertEqual(self.tree.count(before), 1)
            with self.assertRaises(ValueError):
                fiber.check_tree(self.tree.replace(before, after))
        with self.assertRaises(ValueError):
            fiber.check_tree(fiber.image.TREE.read_bytes())

    def test_other_images_have_no_switch(self):
        """The recorded monitor, and the checks of the plain router."""
        kernel = fiber.image.verified_image()[1]
        for text in fiber.SWITCH:
            self.assertNotIn(text, kernel)
        with self.assertRaises(ValueError):
            fiber.router.check_router((fiber.ROOT/fiber.FILENAME).read_bytes(), self.tree)

    def test_nothing_orders_the_laser_by_itself(self):
        users = [path for path, (mode, body, _) in self.files.items()
                 if stat.S_ISREG(mode) and (b'uf_fiber' in body or b'laser-on' in body)]
        self.assertEqual(sorted(users), sorted(fiber.LUCI+name for name in
                                               ('uflaser.uc', 'template/laser.ut', 'controller/ufipoe.uc')))


@unittest.skipUnless(os.environ.get('UF_FIBER') == '1', 'Use tests/run.sh --fiber')
class Page(test_luci.LuCI):
    test_browser = None		# The router's own suite covers the other pages

    def setUp(self):
        super().setUp()
        self.node = self.root/'sys/kernel/debug/uf_fiber'
        self.node.parent.mkdir(parents=True, exist_ok=True)
        self.node.write_text(OFF)

    def login(self):
        self.assertNotIn('Turn on the laser', self.request(PAGE))
        reply = self.request(data={'luci_username': 'admin', 'luci_password': 'lab-only'})
        self.cookie = re.search(r'Set-Cookie: (sysauth_https=\w+);', reply, re.I)[1]
        return re.search(r'name="token" value="(\w+)"', self.request(PAGE))[1]

    def test_page(self):
        token = self.login()
        for state, shown, button in ((OFF, '<dt>Laser</dt><dd>Off</dd>', 'laser-on'),
                                     (LINE.format('running', 0, 0, 5), 'Registered with the OLT', 'laser-off'),
                                     (LINE.format('running', 0, 0, 3), 'Registration in progress', 'laser-off'),
                                     (LINE.format('receiving', 0, 0, 1), 'Checking the fiber signal', 'laser-off'),
                                     (LINE.format('waiting', 0, 0, 1), 'next attempt', 'laser-off'),
                                     (LINE.format('ended', 0, -5, 1), 'Attempts ended', 'laser-off'),
                                     (LINE.format('stuck', -5, 0, 1), 'Stop not confirmed', 'laser-off'),
                                     (LINE.format('other', 0, 0, 1), 'Reading unavailable', None),
                                     ('', 'Reading unavailable', None)):
            self.node.write_text(state)
            page = self.request(PAGE)
            self.assertIn(shown, page)
            self.assertIn('IPv4 connection', page)
            self.assertEqual(re.findall(r'name="action" value="(laser-\w+)"', page), [button] if button else [])
        def post(expected, answer, **form):
            self.node.write_text(OFF)
            page = self.request(PAGE+'/apply', {'token': token, **form})
            self.assertIn(answer, page)
            self.assertEqual(self.node.read_text(), expected)
        on = dict(action='laser-on', pon_ready='yes')
        post(OFF, 'Confirm that the provider', action='laser-on')
        for vid in ('0', '01', '4084', '-1', '1 ', '6e2', '1\n'):
            post(OFF, 'Enter a VLAN from', **on, pon_vid=vid)
        for secret in ('elevenchars', 'a b', 'é', '0'*19, '0'*21):
            post(OFF, 'The GPON password has', **on, pon_secret=secret)
        # The stand-in is a plain file, so what stays in it is the order.
        busy = 'busy or unavailable'
        post('laser-on vlan=0\n', busy, **on)
        post('laser-on vlan=600\n', busy, **on, pon_vid='600', pon_secret='')
        post('laser-on vlan=600 password=6162630000000000000000'[:-2] + '\n', busy, **on, pon_vid='600', pon_secret='abc')
        post('laser-on vlan=0 password=00ff3031323334353637\n', busy, **on, pon_secret='00FF3031323334353637')
        post('laser-off\n', busy, action='laser-off')
        self.node.write_text(OFF)
        self.request(PAGE+'/apply', {'token': 'wrong', **on})
        self.assertEqual(self.node.read_text(), OFF)
        self.request(PAGE+'/apply?action=laser-on&pon_ready=yes&token='+token)
        self.assertEqual(self.node.read_text(), OFF)

        self.check_answers()

    def check_answers(self):
        """What the page says for each answer of the driver."""
        script = '''const fs = require('fs'); let write = fs.writefile, answer;
fs.writefile = function(path, text) { return write(path, answer); };
const laser = require('luci.uflaser');
for (let step in ARGV) { let p = split(step, '|'); answer = p[1] + '\\n';
 let r = laser.order(p[0], '', '', 'yes'); print(r[0] ? 1 : 0, ' ', r[1], '\\n'); }'''
        (self.root/'tmp/answers.uc').write_text(script)
        cases = [('laser-on', ('receiving', 0, 0, 1), '1 Order accepted'), ('laser-on', ('off', -61, 0, 1), '0 The driver refused the order (error 61)'),
                 ('laser-on', ('off', 0, 0, 1), '0 The laser is still off'), ('laser-off', ('off', 0, 0, 1), '1 Laser off'),
                 ('laser-off', ('stuck', -5, 0, 1), '0 The driver refused the order (error 5)'), ('laser-off', ('running', 0, 0, 5), '0 Stop not confirmed')]
        out = sp.run([*self.runner, '/usr/bin/ucode', '-L', '/usr/share/ucode/*.uc', '-R', '/tmp/answers.uc',
                      *(action+'|'+LINE.format(*state).strip() for action, state, _ in cases)],
                     preexec_fn=self.enter, stdout=sp.PIPE, text=True, timeout=8, check=True).stdout.splitlines()
        self.assertEqual(len(out), len(cases))
        for line, (_, _, expected) in zip(out, cases):
            self.assertTrue(line.startswith(expected), line)


if __name__ == '__main__':
    unittest.main()
