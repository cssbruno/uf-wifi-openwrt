#!/usr/bin/env python3
"""Receive-only 115200 8N1 UART capture. Leave adapter TX, VCC and control wires disconnected."""
import argparse
import contextlib
import datetime
import fcntl
import os
from pathlib import Path
import re
import select
import stat
import sys
import tempfile
import termios
import time
import tty

LOG_DIR = Path(__file__).resolve().parents[1] / "private" / "serial"


def receive_port(port):
    return serial_port(port, transmit=False)


@contextlib.contextmanager
def serial_port(port, *, transmit):
    access = os.O_RDWR if transmit else os.O_RDONLY
    try:
        fd = os.open(port, access | os.O_NOCTTY | os.O_NONBLOCK)
    except PermissionError as error:
        mode = 'reading and writing' if transmit else 'reading'
        raise ValueError(f'No permission for {mode} on serial port {port}.') from error
    try:
        if not os.isatty(fd):
            raise ValueError("Expected a serial TTY")
        fcntl.flock(fd, fcntl.LOCK_EX | fcntl.LOCK_NB)
        fcntl.ioctl(fd, termios.TIOCEXCL)
        try:
            original = termios.tcgetattr(fd)
            try:
                tty.setraw(fd, termios.TCSANOW)
                params = termios.tcgetattr(fd)
                params[0] &= ~(termios.IXON | termios.IXOFF | termios.IXANY)
                params[2] &= ~(termios.CRTSCTS | termios.CSTOPB | termios.PARENB | termios.CSIZE)
                params[2] |= termios.CLOCAL | termios.CREAD | termios.CS8
                params[4:6] = [termios.B115200, termios.B115200]
                termios.tcsetattr(fd, termios.TCSANOW, params)
                active = termios.tcgetattr(fd)
                mask = termios.CRTSCTS | termios.CSTOPB | termios.PARENB | termios.CSIZE
                if (active[4:6] != params[4:6] or active[2] & mask != termios.CS8
                        or active[3] & (termios.ECHO | termios.ICANON)
                        or active[0] & (termios.IXON | termios.IXOFF)):
                    raise ValueError("Could not verify raw 115200 8N1 with flow control off")
                if transmit:
                    os.set_blocking(fd, True)
                yield fd
            finally:
                with contextlib.suppress(termios.error):
                    termios.tcsetattr(fd, termios.TCSANOW, original)
        finally:
            with contextlib.suppress(OSError):
                fcntl.ioctl(fd, termios.TIOCNXCL)
    finally:
        os.close(fd)


MARKERS = {
    b"U-Boot 2011.12": "U-Boot 2011.12",
    b"Hit any key to stop autoboot": "autoboot countdown",
    b"Starting kernel": "kernel handoff",
    b"Linux version ": "Linux startup",
    b"RTL9607C": "RTL9607C",
    b"login:": "login prompt",
    b"SysRq": "unexpected SysRq output",
    b"input overrun": "input overrun",
    b"UF-WIFI | OpenWrt in RAM": "diagnostic shell",
}


def capture(fd, output, seconds, report=None):
    end = time.monotonic() + seconds
    pending = MARKERS.copy()
    tail = b''
    seen = False
    size = output.tell()
    flush_at = 0
    while (remaining := end-time.monotonic()) > 0:
        if not select.select([fd], [], [], remaining)[0]:
            break
        try:
            packet = os.read(fd, 4096)
        except BlockingIOError:
            continue
        if not packet:
            break
        output.write(packet)
        size += len(packet)
        if report:
            progress = not seen
            if not seen:
                report('Serial input detected')
                seen = True
            # Show only recognized labels, never serial data, identifiers or secrets.
            if pending:
                window = tail + packet
                for needle in list(pending):
                    if needle in window:
                        report(pending.pop(needle))
                        progress = True
                tail = window[-64:]
            # Keep milestones visible without forcing a write for each byte.
            now = time.monotonic()
            if progress or now >= flush_at:
                output.flush()
                flush_at = now + 1
        if size >= 4 * 1024 * 1024:
            break
    if seen:
        output.flush()


def new_log(directory):
    directory.mkdir(mode=0o700, parents=True, exist_ok=True)
    info = directory.lstat()
    if not stat.S_ISDIR(info.st_mode) or info.st_uid != os.getuid() or info.st_mode & 0o077:
        raise ValueError("Unsafe log directory. Expected private directory owned by current user.")
    stamp = datetime.datetime.now().strftime("boot-%Y%m%d-%H%M%S-")
    return tempfile.NamedTemporaryFile(mode='wb', dir=directory, prefix=stamp, suffix=".log", delete=False)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('port', type=Path, help='/dev/ttyUSB… or /dev/ttyACM… for the verified adapter')
    parser.add_argument('--seconds', type=int, default=90)
    opts = parser.parse_args()
    port = opts.port.resolve(strict=True)
    if not re.fullmatch(r"/dev/tty(?:USB|ACM)\d+", str(port)) or not stat.S_ISCHR(port.stat().st_mode):
        parser.error("Select a USB serial adapter explicitly.")
    if not 1 <= opts.seconds <= 300:
        parser.error("Duration must be 1 to 300 seconds.")
    os.umask(0o077)
    with receive_port(port) as fd, new_log(LOG_DIR) as output:
        print(f"Listening on {port} at 115200 8N1, flow control off. Private log {output.name}", flush=True)
        try:
            capture(fd, output, opts.seconds, lambda status: print(status, flush=True))
        except KeyboardInterrupt:
            pass
        finally:
            output.flush()
            os.fsync(output.fileno())
            count = output.tell()
            print(f"Captured {count} bytes.")
    if not count:
        raise SystemExit("No serial data received. Stop and check hardware identification.")


if __name__ == '__main__':
    try:
        main()
    except (OSError, ValueError, termios.error) as exc:
        sys.exit(str(exc))
