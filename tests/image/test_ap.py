"""The checks of the radio before Wi-Fi turns on, and the file with the passphrase."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT
import shared
import wan

HERE = OPENWRT/'wifi'


class Passphrase(unittest.TestCase):
    def test_private_file_access(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "synthetic"
            path.write_bytes(b'Wi-Fi password  fake-1234567890\nAdmin password  other\n')
            path.chmod(0o600)
            self.assertEqual(wan.read_wifi_key(path), b'fake-1234567890')
            path.chmod(0o644)
            with self.assertRaises(ValueError):
                wan.read_wifi_key(path)


@unittest.skipUnless(shutil.which('hexdump', path=os.defpath), 'needs hexdump')
class RadioCheck(unittest.TestCase):
    def controller(self):
        return (HERE / 'uf-ap').read_text()

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        # Replace only sysfs paths in a temporary copy of the production shell script.
        self.script = self.controller().replace('/sys/', str(root) + '/')
        self.phy = root / 'class/ieee80211/phy0'
        self.base = root / 'kernel/debug/ieee80211/phy0/mt76'
        (self.phy / 'device').mkdir(parents=True)
        (self.phy / 'device/vendor').write_text('0x14c3\n')
        (self.phy / 'device/device').write_text('0x7603\n')
        (root / 'class/net/br-lan/bridge').mkdir(parents=True)
        self.base.mkdir(parents=True)
        self.data = bytearray([1] * 1024)
        self.data[:2] = bytes.fromhex('0376')
        self.data[4:10] = bytes.fromhex('020000000001')

    def check(self, expected, actual='02:00:00:00:00:01', otp=None):
        (self.phy / 'macaddress').write_text(actual + '\n')
        (self.base / 'eeprom').write_bytes(self.data)
        (self.base / 'otp').write_bytes(self.data if otp is None else otp)
        result = subprocess.run(['bash', '-c', self.script, 'uf-ap', 'check'],
                                env={'PATH': os.defpath}, capture_output=True)
        self.assertEqual(result.returncode == 0, expected, result.stderr)

    def test_only_matching_unicast(self):
        self.check(True)
        self.check(False, '02:00:00:00:00:02')
        self.check(False, '01:00:00:00:00:01')

    def test_local_address_fallback(self):
        self.data[4] = 1
        self.check(True, 'fa:00:00:00:00:02')
        self.check(False, '04:00:00:00:00:02')
        self.check(False, 'ff:ff:ff:ff:ff:ff')
        self.data[4:10] = bytes([255] * 6)
        self.check(False)

    def test_calibration(self):
        self.check(False, otp=bytes(1024))
        for index in (0x55, 0x58, 0x5e, 0xf0, 0xf4, 0xf7):
            with self.subTest(index=index):
                self.data[index] = 0
                self.check(False)
                self.data[index] = 1
        for index in (0x56, 0x5c):
            for value in (0, 255):
                with self.subTest(index=index, value=value):
                    self.data[index:index+2] = bytes([value, value])
                    self.check(False)
                    self.data[index:index+2] = bytes([1, 1])
        self.data = self.data[:-1]
        self.check(False)


class GeneratedRadioCheck(RadioCheck):
    def controller(self):
        return shared.radio_script()


if __name__ == '__main__':
    unittest.main()
