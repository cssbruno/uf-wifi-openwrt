#!/usr/bin/env python3
"""Boot a checked RAM build on a UF-WIFI rev A from its idle U-Boot prompt."""
import argparse
import os
from pathlib import Path
import re
import select
import subprocess
import sys
import time
import zlib

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from capture import serial_port, new_log, LOG_DIR


def serial_device():
    """Never guess which USB adapter is connected to the board."""
    value = os.environ.get('UF_SERIAL', '')
    path = Path(value)
    if path.parent != Path('/dev/serial/by-id') or not path.is_symlink():
        raise ValueError('Defina UF_SERIAL com o caminho verificado em /dev/serial/by-id/.')
    device = path.resolve(strict=True)
    if not re.fullmatch(r'/dev/ttyUSB[0-9]+', str(device)) or not device.is_char_device():
        raise ValueError('Adaptador serial inesperado.')
    return device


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
            require(chunk, 'Serial desconectada.')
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
                all(8 <= c <= 126 for c in response), 'Resposta inesperada a '+command)
        return response

    def identify(self):
        require(not self.receive(1), 'Saida na serial. Confira o prompt do U-Boot.')
        os.write(self.fd, b'\x15')
        require(b'U-Boot 2011.12.NA' in self.query('version'), 'Versao inesperada.')
        info = self.query('bdinfo')
        require(b'memstart    = 0x80000000' in info and b'memsize     = 0x10000000' in info,
                'Mapa de memoria inesperado.')
        require(b'"autostart" not defined' in self.query('printenv autostart'), 'Verifique autostart.')

    def send(self, image):
        require(b'ymodem' in self.query('help loady'), 'YMODEM ausente.')
        os.write(self.fd, b'loady '+ADDRESS.encode()+b'\r')
        response = self.receive(1.3)
        require(b'Ready for binary (ymodem) download to 0x82000000 at 115200 bps' in response
                and PROMPT not in response, 'Receptor YMODEM inesperado.')
        subprocess.run(['sb', '-b', '-k', image.name], cwd=image.parent, stdin=self.fd,
                       stdout=self.fd, check=True, timeout=850)
        require(self.receive(8, PROMPT).endswith(PROMPT), 'Verifique a transferencia.')

    def verify(self, data):
        reply = self.query('iminfo '+ADDRESS, 10)
        require(data[32:64].rstrip(b'\0') in reply and re.search(rb'Checksum.*OK', reply, re.I),
                'Cabecalho ou checksum invalido.')
        crc = self.query(f'crc32 {ADDRESS} {len(data):x}', 10).lower()
        require(f'{zlib.crc32(data):08x}'.encode() in crc, 'CRC da RAM diverge do arquivo.')
        print('U-Boot e CRC da RAM conferidos.', flush=True)

    def boot(self, *, monitor=False):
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
                self.receive(5)
                if monitor:
                    require(b'UF-WIFI GPON monitor ready' in buf,
                            'Sem confirmação do monitor GPON no log do kernel.')
                    if monitor == 'v3':
                        print('Monitor v3 em RAM. Use python3 -B openwrt/gpon/guarded.py status --save')
                    else:
                        print('Monitor em RAM. Consulte python3 -B openwrt/gpon/serial_test.py.')
                else:
                    print('Para ligar o Wi-Fi, execute python3 -B openwrt/ap/activate.py.')
                print('Para usar o console manualmente, abra o Minicom em 115200 8N1 e pressione Enter.')
                return
            if buf.endswith(PROMPT) or b'Kernel panic' in buf:
                break
        raise SystemExit('Confira o log local antes de prosseguir.')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--already-loaded', action='store_true', help='verificar imagem ja enviada')
    parser.add_argument('--compact', action='store_true', help='usar a imagem compacta')
    opts = parser.parse_args()
    variant = ['--compact'] if opts.compact else []
    image = HERE/'compact/UF-WIFI-AP-compact.uImage' if opts.compact else HERE/'UF-WIFI-AP-RAM.uImage'
    subprocess.run([sys.executable, '-B', HERE/'image.py', 'verify', *variant], check=True)
    data = image.read_bytes()
    device = serial_device()
    require(re.fullmatch('/dev/ttyUSB[0-9]+', str(device)), 'Adaptador inesperado.')
    require(subprocess.run(['fuser', '-s', device]).returncode == 1, 'Porta ocupada.')
    os.umask(0o077)
    with serial_port(device, transmit=True) as fd, new_log(LOG_DIR) as log:
        print('Log privado', log.name, flush=True)
        console = Console(fd, log)
        console.identify()
        if not opts.already_loaded:
            console.send(image)
        console.verify(data)
        console.boot()


if __name__ == '__main__':
    main()
