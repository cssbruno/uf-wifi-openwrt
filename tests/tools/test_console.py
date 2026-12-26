import codecs
import os
from pathlib import Path
import subprocess
import sys
import unittest
from unittest.mock import Mock, patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common
from console import CleanDisplay, main, select_port


class Adapter(unittest.TestCase):
    adapter = Path('/dev/serial/by-id/usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_EXAMPLE-if00-port0')
    port = Path('/dev/ttyUSB90')

    def setUp(self):
        def install(mock):
            self.addCleanup(mock.stop)
            return mock.start()
        install(patch.dict(os.environ, {'UF_SERIAL': str(self.adapter)}))
        self.adapters = install(patch.object(Path, 'glob', return_value=[self.adapter]))
        install(patch.object(Path, 'is_symlink', return_value=True))
        install(patch.object(Path, 'is_char_device', return_value=True))
        self.device = install(patch.object(Path, 'resolve', return_value=self.port))
        self.access = install(patch('os.access', return_value=True))
        self.probe = install(patch('subprocess.run', return_value=subprocess.CompletedProcess([], 1, b'', b'')))

    def test_no_fallback_to_different_adapter(self):
        for adapters in ([], [self.adapter, self.adapter], [self.adapter.with_name('different')]):
            self.adapters.return_value = adapters
            with self.assertRaises(ValueError):
                select_port()
        self.adapters.return_value = [self.adapter]
        self.device.return_value = Path('/dev/ttyS0')
        with self.assertRaises(ValueError):
            select_port()
        self.device.return_value = self.port
        self.access.return_value = False
        with self.assertRaisesRegex(ValueError, 'permission'):
            select_port()
        self.probe.assert_not_called()

    def test_only_quiet_negative_probe_allows_terminal(self):
        fake = Mock(TRANSFORMATIONS={})
        with patch.dict(sys.modules, {'serial.tools': Mock(miniterm=fake)}), patch.object(sys, 'argv', ['console.py']):
            for code, out, err in ((0, b'', b''), (1, b'private-record', b''),
                                   (1, b'', b'private-record'), (2, b'', b''), (-9, b'', b'')):
                self.probe.return_value = subprocess.CompletedProcess([], code, out, err)
                with self.assertRaisesRegex(SystemExit, 'Port in use' if code == 0 else 'check') as ctx:
                    main()
                self.assertNotIn('private-record', str(ctx.exception))
            for failure in (FileNotFoundError(), subprocess.TimeoutExpired('fuser', 3)):
                self.probe.side_effect = failure
                with self.assertRaisesRegex(SystemExit, 'check'):
                    main()
            fake.main.assert_not_called()
            self.probe.side_effect = None
            self.probe.return_value = subprocess.CompletedProcess([], 1, b'', b'')
            main()
            self.probe.assert_called_with(['fuser', '-s', self.port], capture_output=True, timeout=3)
            fake.main.assert_called_once_with()
            self.assertEqual(sys.argv[-2:], [str(self.port), '115200'])
            self.assertEqual(sys.argv[-4:-2], ['-f', 'uf-clean'])
            self.assertIs(fake.TRANSFORMATIONS['uf-clean'], CleanDisplay)

    def test_recheck_after_probe_and_unset_selector(self):
        del os.environ['UF_SERIAL']
        self.assertEqual(select_port(), self.port)
        self.device.side_effect = [self.port, Path('/dev/ttyUSB91')]
        with self.assertRaisesRegex(ValueError, 'changed'):
            select_port()
        self.assertEqual(self.probe.call_count, 2)


class Display(unittest.TestCase):
    def test_split_and_join(self):
        dirty = 'a\x1b[m\x1b[31mLevel µW\x1b[0m\r\nText\r\n\x1b[1;2H> '.encode()
        for stride in range(1, len(dirty)+1):
            decoder = codecs.getincrementaldecoder('utf-8')('replace')
            parser = CleanDisplay()
            text = ''.join(parser.rx(decoder.decode(dirty[i:i+stride]))
                           for i in range(0, len(dirty), stride))
            self.assertEqual(text, 'aLevel µW\rText\r> ')

    def test_keep_invalid_byte_warning(self):
        term = CleanDisplay()
        self.assertEqual(term.rx('\ufffd\ufffd'), '[RX error]')
        self.assertEqual(term.rx('\ufffd A\ufffd\x00\x7f\r'), ' A[RX error]\r')
        self.assertEqual(term.rx('\nOK\n'), 'OK\n')
        self.assertEqual(term.tx('abc\r'), 'abc\r')

    def test_unfinished_escape_does_not_hide_prompt(self):
        term = CleanDisplay()
        self.assertEqual(term.rx('\x1b[3;2\nLogin: '), '\nLogin: ')
        self.assertNotIn('\x1b', term.rx('\x1b]0;title\x07'))


if __name__ == '__main__':
    unittest.main()
