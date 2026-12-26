# SPDX-License-Identifier: GPL-2.0-only
"""The serial console of the installer, on a pretend board. No serial port is opened."""
from contextlib import redirect_stdout
import io
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import Mock, patch
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common  # noqa: F401, the folders
import bank
import boot

NAME = bank.FIBER


class Adapter(unittest.TestCase):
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

    def test_no_port_open_if_occupancy_unknown(self):
        for probe in (subprocess.CompletedProcess([], 1, b'', b'incomplete'), subprocess.CompletedProcess([], 0, b'', b'')):
            with patch.object(boot, 'serial_device', return_value=Path('/dev/ttyUSB90')), \
                    patch.object(boot, 'serial_port') as uart, patch('subprocess.run', return_value=probe), \
                    self.assertRaisesRegex(ValueError, 'in use'):
                bank.bench(b'', Path('image'))
            uart.assert_not_called()


class Transfer(unittest.TestCase):
    def test_serial_checksum_gate(self):
        # The console checks the name at bytes 32 to 63 and the CRC of the whole file.
        data = bytes(32) + NAME.ljust(32, b'\0') + b'payload'
        c = boot.Console(None, None)
        valid = NAME + b'\r\nVerifying Checksum ... OK'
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
                c.send(Path('image'))
            write.assert_called_once_with(None, b'loady 82000000\r')
            run.assert_not_called()


class Listening(unittest.TestCase):
    def test_pause_only_in_confirmed_countdown(self):
        start = b'\n'.join([boot.BANNER,boot.SOC,boot.FLASH,boot.TICK])
        body = start+b':  1 '
        self.assertTrue(boot.countdown(body))
        for incomplete in [start,body.replace(boot.FLASH,b'?'),body.replace(boot.SOC,b''),
                           body.replace(boot.BANNER,b''),body+b'\b\b\b 0 ',body+boot.PROMPT,
                           body+b'\r\nStarting kernel',body+b'login:']:
            self.assertFalse(boot.countdown(incomplete))

    def test_passive_watch_never_sends(self):
        c=Mock()
        banner=b'\n'.join([boot.BANNER,boot.SOC,boot.FLASH,boot.TICK])+b':  1 '
        c.receive.side_effect=[banner,b'\nLinux version 3.18.24\nlogin:']
        with patch('boot.os.write') as write, redirect_stdout(io.StringIO()):
            self.assertEqual(boot.listen(c,1,False),0)
            write.assert_not_called()

    def test_watch_only_one_space(self):
        c=Mock()
        c.receive.side_effect=[boot.BANNER,boot.SOC,boot.FLASH,boot.TICK,b':  1 ',boot.PROMPT]
        with patch('boot.os.write',return_value=1) as write, redirect_stdout(io.StringIO()):
            self.assertEqual(boot.listen(c,1,True),0)
            write.assert_called_once_with(c.fd,b' ')


if __name__ == '__main__':
    unittest.main()
