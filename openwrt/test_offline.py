"""Tests run with a pseudo-terminal only. No router or network is accessed."""
import os
from pathlib import Path
import pty
import select
import shutil
import stat
import subprocess
import tempfile
import termios
import unittest

import capture
import verify
import image as firmware


class OfflineTests(unittest.TestCase):
    def test_built_image(self):
        firmware.verify()

    def test_corruption(self):
        data = firmware.IMAGE.read_bytes()
        for i, msg in [(16, 'header CRC'), (71, 'payload CRC')]:
            with self.subTest(offset=i):
                changed = bytearray(data)
                changed[i] ^= 1
                with self.assertRaisesRegex(ValueError, msg):
                    firmware.check_image(bytes(changed),firmware.TREE.read_bytes())
        with self.assertRaisesRegex(ValueError, 'payload CRC'):
            firmware.check_image(data[:-1],firmware.TREE.read_bytes())

    def test_wrong_board(self):
        original = firmware.TREE.read_bytes()
        with self.assertRaisesRegex(ValueError, 'board'):
            verify.verify_tree(original.replace(b'ubnt,uf-wifi\0', b'ubnt,xx-wifi\0'))

    @unittest.skipUnless(shutil.which('sb') and shutil.which('rb'), 'lrzsz not installed')
    def test_local_ymodem(self):
        image = firmware.IMAGE
        with tempfile.TemporaryDirectory() as dest:
            processes = []
            rx, to_rx = os.pipe()
            tx, to_tx = os.pipe()
            try:
                try:
                    for argv, cwd, rd, wr in [
                        (['rb', '-q', '-b'], dest, rx, to_tx),
                        (['sb', '-q', '-b', '-k', image.name], image.parent, tx, to_rx),
                    ]:
                        processes.append(subprocess.Popen(argv, cwd=cwd, stdin=rd,
                                                          stdout=wr, stderr=subprocess.PIPE))
                finally:
                    for fd in (rx, to_rx, tx, to_tx):
                        os.close(fd)
                for proc in processes:
                    err = proc.communicate(timeout=20)[1]
                    self.assertEqual(proc.returncode, 0, err)
                self.assertEqual(image.read_bytes(), (Path(dest)/image.name).read_bytes())
            finally:
                for proc in processes:
                    if proc.poll() is None:
                        proc.kill()
                        proc.communicate()

    def test_rx_only(self):
        master, slave = pty.openpty()
        try:
            old = termios.tcgetattr(slave)
            packet = b'U-Boot 2011.12 (synthetic)\r\nexample-private-text\r\n' + bytes(range(256))
            with tempfile.TemporaryDirectory() as d:
                with capture.receive_port(os.ttyname(slave)) as fd, capture.new_log(Path(d)) as out:
                    params = termios.tcgetattr(fd)
                    self.assertEqual(params[4:6], [termios.B115200]*2)
                    self.assertFalse(params[2] & (termios.CRTSCTS | termios.PARENB | termios.CSTOPB))
                    self.assertEqual(params[2] & termios.CSIZE, termios.CS8)
                    os.write(master, packet)
                    events = []
                    capture.capture(fd, out, .15, events.append)
                    self.assertEqual(events, ['Serial input detected', 'U-Boot 2011.12'])
                    self.assertFalse(select.select([master], [], [], 0)[0])
                log = Path(out.name)
                self.assertEqual(stat.S_IMODE(log.stat().st_mode), 0o600)
                self.assertEqual(log.read_bytes(), packet)
                self.assertEqual(termios.tcgetattr(slave), old)
        finally:
            os.close(slave)
            os.close(master)


if __name__ == "__main__":
    unittest.main()
