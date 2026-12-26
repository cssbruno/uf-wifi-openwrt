#!/usr/bin/env python3
"""Interactive CP2102 terminal. No log, automatic keystrokes or changes to the board."""
import os
from pathlib import Path
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str((HERE if (HERE / 'openwrt/boot.py').is_file() else HERE.parent) / 'openwrt'))
import boot

CP2102 = 'usb-Silicon_Labs_CP2102_USB_to_UART_Bridge_Controller_*-if00-port0'


class CleanDisplay:
    """Filter on receive only. The miniterm decoder and escape sequences span reads."""
    def __init__(self):
        self.escape = ''
        self.invalid = self.cr = False

    def rx(self, text):
        result = []
        for ch in text:
            if ch == '\ufffd':
                if not self.invalid:
                    result.append('[RX error]')
                self.escape = ''
                self.invalid, self.cr = True, False
                continue
            self.invalid = False
            if ch == '\x1b':
                self.escape = ch
                continue
            if self.escape:
                if self.escape == '\x1b' and ch == '[':
                    self.escape += ch
                    continue
                if self.escape.startswith('\x1b['):
                    if ' ' <= ch <= '?' and len(self.escape) < 64:
                        self.escape += ch
                        continue
                    if '@' <= ch <= '~':
                        self.escape = ''
                        continue
                self.escape = ''
            if ch == '\n' and self.cr:
                self.cr = False
                continue
            self.cr = ch == '\r'
            if ch in '\r\n\t' or ch.isprintable():
                result.append(ch)
        return ''.join(result)

    def tx(self, text):
        return text

    def echo(self, text):
        return text


def select_port():
    adapters = list(Path('/dev/serial/by-id').glob(CP2102))
    if len(adapters) != 1:
        raise ValueError('Connect a single CP2102 to the PC.')
    if 'UF_SERIAL' in os.environ and Path(os.environ['UF_SERIAL']) != adapters[0]:
        raise ValueError('The connected CP2102 does not match UF_SERIAL.')
    port = boot.serial_device(adapters[0])
    if not os.access(port, os.R_OK | os.W_OK):
        raise ValueError('No read and write permission on the serial port.')
    boot.require_idle(port)
    if boot.serial_device(adapters[0]) != port:
        raise ValueError('The adapter changed during the check.')
    return port


def main():
    if len(sys.argv) != 1:
        sys.exit('Usage: python3 scripts/console.py')
    from serial.tools import miniterm
    try:
        port = select_port()
    except ValueError as error:
        sys.exit(str(error))
    except (OSError, RuntimeError):
        sys.exit('Could not confirm the USB adapter.')
    miniterm.TRANSFORMATIONS['uf-clean'] = CleanDisplay
    sys.argv[1:] = ['--eol', 'CR', '--encoding', 'UTF-8', '-f', 'uf-clean', str(port), '115200']
    miniterm.main()


if __name__ == '__main__':
    main()
