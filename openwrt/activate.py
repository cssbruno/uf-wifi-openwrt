#!/usr/bin/env python3
"""Start UFiber-AP on the RAM image without logging the passphrase."""
import hashlib
import os
import re
import stat
import subprocess

from image import verify, WIFI
from verify import MODEL
from boot import Console, HERE, serial_device, require, serial_port

SHELL = b'root@uf-wifi-ram:~# '
ASK = b'WPA2 passphrase (12 to 63 letters, digits, _ or -): '
KEYFILE = HERE.parent / 'private' / 'UFiber-AP.txt'


def read_wifi_key(path):
    with os.fdopen(os.open(path, os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK), 'rb') as f:
        meta = os.fstat(f.fileno())
        require(stat.S_ISREG(meta.st_mode) and meta.st_uid == os.getuid() and
                not (meta.st_mode & 0o077) and meta.st_size < 4096,
                'Check the owner and permissions of the private file.')
        matches = re.findall(rb'^Wi-Fi password  ([A-Za-z0-9_-]{12,63})$', f.read(4096), re.M)
        require(len(matches) == 1, 'Unexpected Wi-Fi passphrase format.')
        return matches[0]


def activate(c):
    def run(command, timeout=4):
        os.write(c.fd, command + b'\r')
        response = c.receive(timeout, SHELL)
        require(response.endswith(SHELL), 'Check the UF-WIFI Linux console.')
        return response

    initial = c.receive(0.6)
    require(b'U-Boot' not in initial and b'9607C/9603C#' not in initial and
            b'login:' not in initial, 'Boot the UF-WIFI image in RAM first.')
    run(b'', 6)
    info = run(b'cat /proc/device-tree/model; echo; uname -r')
    require(MODEL in info and b'6.18.68' in info,
            'Unexpected system image.')
    # Only activate the unmodified, initially disabled radio profile.
    hashes = run(b'sha256sum /usr/bin/uf-ap /etc/config/wireless')
    for local, remote in [('uf-ap', '/usr/bin/uf-ap'), ('wireless', '/etc/config/wireless')]:
        digest = hashlib.sha256((WIFI / local).read_bytes()).hexdigest()
        require((digest + '  ' + remote).encode() in hashes,
                'The profile or control script changed. Check the console.')
    require(b'Found MT7603, basic calibration data and br-lan.' in run(b'uf-ap check'),
            'Check the calibration, bridge and radio with uf-check.')
    key = read_wifi_key(KEYFILE)
    os.write(c.fd, b'uf-ap on --default\r')
    prompt = c.receive(6, ASK)
    require(prompt.endswith(ASK), 'No passphrase prompt. Check the local Wi-Fi identity and BR country setting.')
    os.write(c.fd, key + b'\r')
    del key
    result = c.receive(23, SHELL)
    require(result.endswith(SHELL) and b'UFiber-AP is active on br-lan with WPA2-CCMP.' in result
            and b'type AP' in result and b'channel 1 (2412 MHz)' in result,
            'Could not verify AP startup. Check uf-check and iw dev.')
    print('UFiber-AP is running in RAM, BR, channel 1, WPA2-CCMP.')
    for i in range(1, 5):
        data = run(f'cat /sys/class/net/lan{i}/carrier'.encode())
        state = re.search(rb'\r?\n([01])\r?\n', data)
        require(state, 'Check port status with uf-check.')
        print(f'lan{i}', 'link up' if state[1] == b'1' else 'link down')


def main():
    verify()
    device = serial_device()
    require(re.fullmatch('/dev/ttyUSB[0-9]+', str(device)), 'Unexpected adapter.')
    require(subprocess.run(['fuser', '-s', device]).returncode == 1, 'Serial port busy.')
    with serial_port(device, transmit=True) as fd, open(os.devnull, 'wb') as no_log:
        activate(Console(fd, no_log))


if __name__ == '__main__':
    main()
