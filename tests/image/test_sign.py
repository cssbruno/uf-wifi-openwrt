# SPDX-License-Identifier: GPL-2.0-only
"""openwrt/sign.py with a key made here. The panel's side of it is in test_more_pages.py."""
import os
from pathlib import Path
import subprocess as sp
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
sys.path.insert(0, str(OPENWRT))
import sign


@unittest.skipUnless(Path(os.environ.get('UF_USIGN', sign.USIGN)).exists(), 'Build the programs first with openwrt/stack/build.sh')
class Sign(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)
        self.key = self.folder/'own/signing.key'

    def test_an_image(self):
        public = sign.new(self.key).splitlines()[1]
        self.assertRegex(public, r'^RW[A-Za-z0-9+/]{54}$')
        self.assertEqual((self.key.stat().st_mode & 0o777, self.key.parent.stat().st_mode & 0o777), (0o600, 0o700))
        with self.assertRaises(SystemExit):
            sign.new(self.key)
        body = bytes(range(256))*300
        done = sign.signed(body, self.key)
        # Exactly as the panel cuts it: 111 bytes at the end.
        self.assertEqual((done[:-111], done[-111:-101], done[-1:]), (body, b'UF-SIGNED\n', b'\n'))
        image, note = self.folder/'image', self.folder/'image.sig'
        note.write_bytes(b'untrusted comment: UF-WIFI\n' + done[-101:])
        def good(data):
            image.write_bytes(data)
            return sp.run([os.environ.get('UF_USIGN', sign.USIGN), '-V', '-q', '-m', image, '-p', self.key.with_suffix('.pub'), '-x', note],
                          stderr=sp.DEVNULL).returncode == 0
        self.assertTrue(good(body))
        self.assertFalse(good(body[:-1] + b'x'))
        with self.assertRaises(SystemExit):
            sign.signed(done, self.key)

    def test_the_command(self):
        sign.new(self.key)
        image = self.folder/'UF-WIFI.uImage'
        image.write_bytes(b'x'*1000)
        with patch.object(sys, 'argv', ['sign.py', str(image), '--key', str(self.key)]), patch('builtins.print') as told:
            sign.main()
        out = self.folder/'UF-WIFI-signed.uImage'
        told.assert_called_once_with(out)
        self.assertEqual((image.read_bytes(), out.stat().st_size), (b'x'*1000, 1111))
        for words in ([], ['--new', str(image)], [str(image), '--key', str(self.folder/'none')]):
            with patch.object(sys, 'argv', ['sign.py', *words]), self.assertRaises(SystemExit):
                sign.main()


if __name__ == '__main__':
    unittest.main()
