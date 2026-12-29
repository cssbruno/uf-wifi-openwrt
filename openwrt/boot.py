"""The serial console of a UF-WIFI rev A at its U-Boot prompt, for the installer."""
import os
from pathlib import Path
import re
import select
import subprocess
import time
import zlib

from capture import serial_port, new_log, LOG_DIR  # noqa: F401, for bank.py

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
        """Hand the file to the loader. Nothing starts from there, and bank.py writes it to flash."""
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
        require(f'{zlib.crc32(data):08x}'.encode() in crc, 'The file did not arrive whole.')
        print('Transfer verified.', flush=True)


TICK = b'Hit any key to stop autoboot'
BANNER = b'U-Boot 2011.12.NA'
SOC = b'RTL9607C'
FLASH = b'MXIC/C22019/'
STOP = (b'Starting kernel', b'Kernel panic', b'login:', b'Linux version ', b'SysRq')


def countdown(buf):
    start = buf.rfind(BANNER)
    if start < 0:
        return False
    segment = buf[start:]
    pos = segment.find(TICK)
    return (0 < pos < 1200 and SOC in segment[:pos] and FLASH in segment[:pos]
            and all(m not in segment for m in (*STOP,PROMPT))
            and re.fullmatch(rb': +1 *',segment[pos+len(TICK):]) is not None)


def listen(console, seconds, interrupt):
    print('Listening for serial output.',flush=True)
    end = time.monotonic()+seconds
    buf = b''
    total = 0
    markers = [BANNER,SOC,FLASH,TICK,PROMPT,*STOP,b'Please press Enter']
    while time.monotonic() < end:
        chunk = console.receive(0.06)
        if not chunk:
            continue
        total += len(chunk)
        buf = (buf+chunk)[-4096:]
        for marker in markers[:]:
            if marker in buf:
                print(marker.decode().strip(),flush=True)
                markers.remove(marker)
        if interrupt and countdown(buf):
            require(os.write(console.fd, b' ') == 1, 'Serial port unavailable')
            require(console.receive(4,PROMPT).endswith(PROMPT), 'The router did not react to the key, and nothing was written. '
                    'Its text arrives here, so check the other wire: TX of the adapter to RX of the router.')
            print('U-Boot identified. No file sent.',flush=True)
            return 0
        if buf.endswith(PROMPT) or b'login:' in buf or b'Please press Enter' in buf:
            return 0
        if b'Kernel panic' in buf or b'SysRq' in buf:
            return 1
        if total >= 1024*1024:
            break
    print('Capture complete. Bytes received',total,flush=True)
    return 2
