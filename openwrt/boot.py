#!/usr/bin/env python3
"""Boot a checked RAM build on a UF-WIFI rev A from its idle U-Boot prompt."""
import os
from pathlib import Path
import re
import select
import subprocess
import time
import zlib

from capture import serial_port, new_log, LOG_DIR

HERE = Path(__file__).resolve().parent


def serial_device(adapter=None):
    """Never guess which USB adapter is connected to the board."""
    path = Path(os.environ.get('UF_SERIAL', '') if adapter is None else adapter)
    if path.parent != Path('/dev/serial/by-id') or not path.is_symlink():
        raise ValueError('Set UF_SERIAL to the verified adapter path under /dev/serial/by-id/.')
    device = path.resolve(strict=True)
    if not re.fullmatch(r'/dev/ttyUSB[0-9]+', str(device)) or not device.is_char_device():
        raise ValueError('Unexpected serial adapter.')
    return device


def require_idle(port, fuser='fuser'):
    """A quiet no-match is the only usable result. This does not lock the TTY."""
    try:
        result = subprocess.run([fuser, '-s', port], capture_output=True, timeout=3)
    except (OSError, subprocess.TimeoutExpired):
        result = None
    if result is not None and result.returncode == 0:
        raise ValueError('Port in use. Close the other terminal.')
    if result is None or result.returncode != 1 or result.stdout or result.stderr:
        raise ValueError('Could not check whether the port is in use.')


PROMPT = b'9607C/9603C# '
ADDRESS = '82000000'


def require(condition, message):
    if not condition:
        raise SystemExit(message)


class Console:
    def __init__(self, fd, log):
        self.fd = fd
        self.log = log

    def receive(self, seconds, end=None):
        deadline = time.monotonic() + seconds
        buf = bytearray()
        while time.monotonic() < deadline:
            if not select.select([self.fd], [], [], max(0, deadline-time.monotonic()))[0]:
                break
            chunk = os.read(self.fd, 4096)
            require(chunk, 'Serial adapter disconnected.')
            buf.extend(chunk)
            self.log.write(chunk)
            self.log.flush()
            if end and buf.endswith(end):
                break
        return bytes(buf)

    def query(self, command, timeout=4):
        encoded = command.encode('ascii')
        os.write(self.fd, encoded+b'\r')
        response = self.receive(timeout, PROMPT)
        require(response.endswith(PROMPT) and encoded in response and
                all(8 <= c <= 126 for c in response), 'Unexpected response to '+command)
        return response

    def identify(self):
        require(not self.receive(1), 'Serial output detected. Check the U-Boot prompt.')
        os.write(self.fd, b'\x15')
        require(b'U-Boot 2011.12.NA' in self.query('version'), 'Unexpected version.')
        info = self.query('bdinfo')
        require(b'memstart    = 0x80000000' in info and b'memsize     = 0x10000000' in info,
                'Unexpected memory map.')
        require(b'"autostart" not defined' in self.query('printenv autostart'), 'Check autostart.')

    def send(self, image):
        require(b'ymodem' in self.query('help loady'), 'YMODEM unavailable.')
        os.write(self.fd, b'loady '+ADDRESS.encode()+b'\r')
        response = self.receive(1.3)
        require(b'Ready for binary (ymodem) download to 0x82000000 at 115200 bps' in response
                and PROMPT not in response, 'Unexpected YMODEM receiver.')
        subprocess.run(['sb', '-b', '-k', image.name], cwd=image.parent, stdin=self.fd,
                       stdout=self.fd, check=True, timeout=850)
        require(self.receive(8, PROMPT).endswith(PROMPT), 'Check the transfer.')

    def verify(self, data):
        reply = self.query('iminfo '+ADDRESS, 10)
        require(data[32:64].rstrip(b'\0') in reply and re.search(rb'Checksum.*OK', reply, re.I),
                'Invalid header or checksum.')
        crc = self.query(f'crc32 {ADDRESS} {len(data):x}', 10).lower()
        require(f'{zlib.crc32(data):08x}'.encode() in crc, 'RAM and file CRCs differ.')
        print('Verified U-Boot and RAM CRC.', flush=True)

    def boot(self):
        os.write(self.fd, b'bootm '+ADDRESS.encode()+b'\r')
        buf = bytearray()
        markers = [b'Starting kernel', b'Linux version 6.18.68', b'Realtek RTL9607C',
                   b'Run /init', b'mt7603', b'firmware init done', b'Kernel panic',
                   b'PCIE Link Up Failed', b'Please press Enter']
        for _ in range(75):
            buf.extend(self.receive(1))
            for marker in markers[:]:
                if marker in buf:
                    print(marker.decode(), flush=True)
                    markers.remove(marker)
            if b'Please press Enter' in buf and b'Linux version 6.18.68' in buf:
                buf.extend(self.receive(5))
                require(b'Kernel panic' not in buf, 'Kernel panic during boot.')
                require(b'UF-WIFI GPON monitor ready' in buf,
                        'Kernel log does not confirm the GPON monitor.')
                print('Monitor running in RAM. Run python3 -B openwrt/gpon/guarded.py status --save')
                print('For manual console access, open Minicom at 115200 8N1 and press Enter.')
                return
            if buf.endswith(PROMPT) or b'Kernel panic' in buf:
                break
        raise SystemExit('Check the local log before proceeding.')
