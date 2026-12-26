"""Tests on the host only. No access to serial, stock data or radio hardware."""
import os
import hashlib
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from unittest.mock import Mock, patch
import zlib
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

import boot
import image
import activate
import candidate

HERE = image.WIFI


class BoardImage(unittest.TestCase):
    @common.requires_dtb
    def test_wrong_pcie_reset(self):
        tree = image.TREE.read_bytes()
        from verify import read_tree
        gpio = read_tree(tree)['/pcie@18b20000']['reset-gpios']
        broken = tree.replace(gpio, gpio[:-1] + b'\x00')
        with self.assertRaisesRegex(ValueError, 'GPIO 40'):
            image.verify_tree(broken)

    @common.requires_ram
    def test_wrong_station_link(self):
        from verify import read_cpio, get_initramfs, verify_rootfs
        _, kernel = image.verified_image()
        files = read_cpio(get_initramfs(kernel))
        path = 'usr/sbin/wpa_supplicant'
        mode, _, device = files[path]
        # This link still resolves to an executable, but selects the wrong applet.
        files[path] = (mode, b'iw', device)
        with self.assertRaisesRegex(ValueError, 'wpad link'):
            verify_rootfs(files)

    def test_serial_checksum_gate(self):
        # The console checks the name at bytes 32 to 63 and the CRC of the whole file.
        data = image.IMAGE.read_bytes() if image.IMAGE.exists() else bytes(32) + image.NAME.ljust(32, b'\0') + b'payload'
        c = boot.Console(None, None)
        valid = image.NAME + b'\r\nVerifying Checksum ... OK'
        crc = ('%08x' % zlib.crc32(data)).encode()
        for header, value in [(valid, crc), (valid, b'ffffffff'),
                              (b'Other board: Checksum ... OK', crc), (b'bad', crc)]:
            c.query = Mock(side_effect=[header, value])
            if header == valid and value == crc:
                c.verify(data)
            else:
                with self.assertRaises(SystemExit):
                    c.verify(data)

    def test_no_transfer_to_unexpected_receiver(self):
        c = boot.Console(None, None)
        c.query = Mock(return_value=b'ymodem')
        c.receive = Mock(return_value=b'Unknown command\r\n' + boot.PROMPT)
        with patch('boot.os.write') as write, patch('boot.subprocess.run') as run:
            with self.assertRaises(SystemExit):
                c.send(image.IMAGE)
            write.assert_called_once_with(None, b'loady 82000000\r')
            run.assert_not_called()


class Activation(unittest.TestCase):
    def test_unconfirmed_console_never_opens(self):
        with patch.object(activate, 'verify'), patch.object(activate, 'serial_device', return_value=Path('/dev/ttyUSB90')), \
                patch('subprocess.run', side_effect=subprocess.TimeoutExpired('fuser', 3)), \
                patch.object(activate, 'serial_port') as uart, self.assertRaisesRegex(ValueError, 'check'):
            activate.main()
        uart.assert_not_called()

    def test_require_identified_usb_adapter(self):
        for path in ('', '/dev/ttyUSB0', '/tmp/ttyUSB0', '/dev/serial/by-id/../other'):
            with self.subTest(path=path), patch.dict(os.environ, UF_SERIAL=path), self.assertRaises(ValueError):
                boot.serial_device()

    def test_check_resolved_target(self):
        with patch.dict(os.environ, UF_SERIAL='/dev/serial/by-id/example'), \
             patch.object(Path, 'is_symlink', return_value=True), \
             patch.object(Path, 'resolve', return_value=Path('/dev/ttyUSB7')) as resolve, \
             patch.object(Path, 'is_char_device', return_value=True) as char:
            self.assertEqual(boot.serial_device(), Path('/dev/ttyUSB7'))
            char.return_value=False
            with self.assertRaises(ValueError):
                boot.serial_device()
            char.return_value=True
            resolve.return_value=Path('/dev/ttyS0')
            with self.assertRaises(ValueError):
                boot.serial_device()

    def test_private_file_access(self):
        with tempfile.TemporaryDirectory() as root:
            path = Path(root) / "synthetic"
            path.write_bytes(b'Wi-Fi password  fake-1234567890\nAdmin password  other\n')
            path.chmod(0o600)
            self.assertEqual(activate.read_wifi_key(path), b'fake-1234567890')
            path.chmod(0o644)
            with self.assertRaises(SystemExit):
                activate.read_wifi_key(path)

    def checked_console(self):
        shell = activate.SHELL
        return [b'', shell, activate.MODEL + b'\n6.18.68\n' + shell,
                b''.join(hashlib.sha256((HERE / name).read_bytes()).hexdigest().encode()
                         + b'  ' + dest + b'\n' for name, dest in
                         [('uf-ap', b'/usr/bin/uf-ap'), ('wireless', b'/etc/config/wireless')])
                + shell, b'Found MT7603, basic calibration data and br-lan.' + shell]

    def test_prompt_matches_embedded_controller(self):
        radio = Mock()
        radio.fd = 42
        shell = activate.SHELL
        controller = (HERE / 'uf-ap').read_bytes()
        self.assertIn(b"printf '" + activate.ASK + b"'", controller)
        success = b'UFiber-AP is active on br-lan with WPA2-CCMP.'
        self.assertIn(success, controller)
        radio.receive.side_effect = self.checked_console() + [
            activate.ASK, success + b'\ntype AP\nchannel 1 (2412 MHz)\n' + shell,
            *([b'\r\n0\r\n' + shell] * 4)]
        with patch('activate.read_wifi_key',return_value=b'fake-1234567890'), \
             patch('activate.os.write') as send, patch('builtins.print') as output:
            activate.activate(radio)
        sent = [c.args[1] for c in send.call_args_list]
        self.assertIn(b'uf-ap on --default\r', sent)
        self.assertEqual(sent.count(b'fake-1234567890\r'), 1)
        self.assertNotIn('fake-', str(output.call_args_list))

    def test_no_key_until_matching_password_prompt(self):
        radio = Mock()
        shell = activate.SHELL
        verified = self.checked_console()
        for idx in (1, 2, 3, 4, 5):
            radio.receive.side_effect = verified[:idx] + [b'wrong' + shell] + [b'']
            with patch('activate.os.write') as w, patch('activate.read_wifi_key',
                                                      return_value=b'fake-1234567890'):
                with self.assertRaises(SystemExit):
                    activate.activate(radio)
                for call in w.call_args_list:
                    self.assertNotIn(b'fake-', call.args[1])


@unittest.skipUnless(shutil.which('hexdump'), 'needs hexdump')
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
        return candidate.radio_script()


if __name__ == '__main__':
    unittest.main()
