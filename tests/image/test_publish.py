"""Firmware publication must keep the previous image, tree and digest together."""
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common
import bank
import publish
import router
import fiber_bank
import wan


class Publication(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = Path(tmp.name)
        self.install(b'old')
        self.old = self.contents()

    def contents(self):
        return {p.name: p.read_bytes() for p in self.folder.iterdir() if p.is_file()}

    def install(self, payload):
        tree = payload + b'tree'
        publish.install(self.folder, router.FILENAME, payload, tree, router.sums(payload, tree))

    def check_recovery(self, expected):
        replace = os.replace
        for target in self.old:
            def interrupt(src, dst):
                if dst.name == target and src.parent.name.startswith('.uf-stage-'):
                    raise InterruptedError()
                replace(src, dst)
            with self.subTest(target=target), patch('publish.os.replace', interrupt):
                with self.assertRaises(InterruptedError):
                    self.install(b'new')
                self.assertEqual(self.contents(), expected)
                self.assertEqual(len(list(self.folder.iterdir())), len(expected))

    def test_recover_at_each_replacement(self):
        self.check_recovery(self.old)

    def test_first_install(self):
        for path in self.folder.iterdir():
            path.unlink()
        self.check_recovery({})

    def test_retry_after_failed_rollback(self):
        replace = os.replace
        def broken(src, dst):
            if dst.name == 'UF-WIFI.dtb' or src.parent.name == 'failed':
                raise OSError()
            replace(src, dst)
        with patch('publish.os.replace', broken), self.assertRaises(OSError):
            self.install(b'new')
        self.assertNotEqual(self.contents(), self.old)
        # A second attempt first recovers the previous set, even if it too fails.
        self.check_recovery(self.old)
        self.install(b'next')
        self.assertEqual(self.contents()[router.FILENAME], b'next')
        self.assertEqual((self.folder/router.FILENAME).stat().st_mode & 0o777, 0o600)

    def test_bad_manifest(self):
        with self.assertRaises(ValueError):
            publish.install(self.folder, router.FILENAME, b'new', b'tree', b'bad')
        self.assertEqual(self.contents(), self.old)

    def test_installer_uses_the_verified_bytes(self):
        for profile in (fiber_bank, wan):
            with self.subTest(profile=profile.NAME), profile.identity():
                self.install(b'first')
                def finish_check(blob, tree):
                    self.assertEqual((blob, tree), (b'first', b'firsttree'))
                    self.install(b'second')
                    return b'kernel', {}
                with patch.dict(profile.OWN, check_router=finish_check):
                    blob = profile.verified_image(self.folder)
                    self.assertEqual(blob, b'first')
                self.assertEqual((self.folder/profile.FILENAME).read_bytes(), b'second')
                class Sender:
                    def send(self, path):
                        self.path, self.sent = path, path.read_bytes()
                sender = Sender()
                bank.send_verified(sender, blob, profile.FILENAME)
                self.assertEqual((sender.path.name, sender.sent), (profile.FILENAME, b'first'))
                self.assertFalse(sender.path.exists())


if __name__ == '__main__':
    unittest.main()
