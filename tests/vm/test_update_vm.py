#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""A new image from the panel, on a virtual board: sent, checked, written, stopped half way and cut by a power failure.

The images here are made up and small, because the virtual flash is. The page, the upload, the tools and the restart
are the ones of the packaged image. Each scene stands alone, so several can run at once.
"""
import http.client
from pathlib import Path
import random
import re
import ssl
import struct
import sys
from tempfile import TemporaryDirectory
import time
import zlib

from test_fiber_bank_vm import BANK, DATA, Guest, board, contents, fiber_bank, new_flash

HERE = Path(__file__).resolve().parents[2]
ROOM = board.SLOTS - BANK
PAGE = '/admin/system/update'
STEP = int(re.search('const step = ([0-9]+)', (HERE/'openwrt/panel/uf-update.js').read_text())[1])
HELD = 'could not confirm the image in flash'


def image(seed, size):
    data = random.Random(seed).randbytes(size)
    head = lambda crc: struct.pack('>7I4B32s', 0x27051956, crc, 0, size, 0x81000000, 0x81000000, zlib.crc32(data), 5, 5, 2, 0, fiber_bank.NAME)
    return head(zlib.crc32(head(0))) + data


OLD, NEW = image(1, 1500000), image(2, 1200000)
crc = lambda data: f'{zlib.crc32(data):08x}'


class Board:
    def __init__(self, folder, name):
        self.flash = folder/'flash'
        self.archive = board.archive(folder, contents)
        new_flash(self.flash)
        chip = bytearray(self.flash.read_bytes())
        chip[BANK:BANK+len(OLD)] = OLD
        self.flash.write_bytes(chip)
        self.before = bytes(chip)
        self.say = lambda text: print(f'[{name}] {text}', flush=True)

    def start(self):
        guest = Guest(self.archive, self.flash)
        guest.sign_in()
        return guest

    def holds(self, data):
        return self.flash.read_bytes()[BANK:board.SLOTS] == data.ljust(ROOM, b'\xff')


def upload(guest, data, path='/tmp/uf-update/part00', session=None, seconds=0):
    """As uf-update.js sends a part of the file. Status and answer."""
    session = guest.cookie.partition('=')[2] if session is None else session
    parts = b''.join(f'--uf\r\nContent-Disposition: form-data; name="{name}"\r\n\r\n{value}\r\n'.encode()
                     for name, value in (('sessionid', session), ('filename', path), ('filemode', '0600')))
    body = parts + b'--uf\r\nContent-Disposition: form-data; name="filedata"; filename="x.uImage"\r\n' \
                   b'Content-Type: application/octet-stream\r\n\r\n' + data + b'\r\n--uf--\r\n'
    context = ssl.create_default_context()
    context.check_hostname, context.verify_mode = False, ssl.CERT_NONE
    link = http.client.HTTPSConnection('127.0.0.1', guest.port, context=context, timeout=90)
    try:
        link.putrequest('POST', '/cgi-bin/cgi-upload')
        link.putheader('Content-Type', 'multipart/form-data; boundary=uf')
        link.putheader('Content-Length', str(len(body)))
        link.endheaders()
        step = 16384
        for at in range(0, len(body), step):
            link.send(body[at:at+step])
            time.sleep(seconds * step / len(body))
        reply = link.getresponse()
        return reply.status, reply.read().decode()
    finally:
        link.close()


def order(guest, action, page=PAGE, **fields):
    token = re.search('name="token" value="([0-9a-f]+)"', guest.request('/admin/system/backup')[1])[1]
    status, body = guest.request(page+'/apply', {'token': token, 'action': action, **fields})
    assert status == 200, (status, body)
    return body


def send(guest, data, **more):
    assert 'id="uf-image"' in guest.request(PAGE)[1]
    parts = [data[at:at+STEP] for at in range(0, len(data), STEP)]
    for i, part in enumerate(parts):
        status, answer = upload(guest, part, f'/tmp/uf-update/part{i:02d}', **more)
        assert status == 200 and f'"size": {len(part)}' in answer, (status, answer)
    return order(guest, 'check', parts=str(len(parts)))


def begin(guest, data):
    """Up to the first blocks, and there it stands still."""
    assert 'data-state="writing"' in order(guest, 'write', crc=crc(data), sure='yes')
    guest.until('[ $(cat /tmp/uf-update/progress 2>/dev/null | wc -l) -gt 3 ] && kill -STOP $(pidof uf-image)', 20)


def gone(guest):
    guest.vm.wait(90)


def files(self):
    guest = self.start()
    try:
        body = guest.request(PAGE)[1]
        assert crc(OLD) in body and 'id="uf-image"' in body and 'value="write"' not in body, body
        # What does not begin.
        for refused in upload(guest, NEW, session='0'*32), upload(guest, NEW, path='/etc/passwd'), upload(guest, NEW, path='/tmp/uf-update/state'):
            assert '"size"' not in refused[1] and 'denied' in refused[1], refused
        assert guest.run('[ -e /tmp/uf-update/image ]')[0] == 1
        for data, says in ((b'hello', 'not an image'), (NEW[:-1], 'incomplete'), (NEW[:-9]+b'123456789', 'incomplete'), (OLD, 'already has'),
                           (fiber_bank.bank.FIBER.join(NEW.split(fiber_bank.bank.FIBER, 1)).replace(b'FIBER', b'RADIO', 1), 'not an image')):
            body = send(guest, data)
            assert says in body and 'Nothing was changed.' in body and 'value="write"' not in body, body
            assert guest.run('[ -e /tmp/uf-update/image ]')[0] == 1
        body = send(guest, NEW)
        assert crc(NEW) in body and crc(OLD) in body and 'value="write"' in body, body
        assert 'Tick the confirmation' in order(guest, 'write', crc=crc(NEW))
        assert 'Invalid option' in order(guest, 'write', crc='$(reboot)', sure='yes')
        assert guest.run('[ -e /tmp/uf-update/state ]')[0] == 1 and self.holds(OLD)
        # The file is another one by the time of the order.
        assert 'data-state="writing"' in order(guest, 'write', crc='00000000', sure='yes')
        guest.until('grep -q refused /tmp/uf-update/state', 20)
        assert 'not the one from before' in guest.request(PAGE)[1] and self.holds(OLD)
        for count in '0', '2', '21', 'x':
            assert 'did not arrive' in order(guest, 'check', parts=count)
        assert self.holds(OLD)
    finally:
        guest.close()
    self.say('files that are not good, and orders that do not fit, change nothing')


def good(self):
    guest = self.start()
    try:
        guest.ok('echo mine > /root/note')
        assert guest.press('wan', 'save', access='dhcp', vid='600', slid='k3y')[0]
        # The server ends a program after 25 seconds, and a slow connection takes longer for all of it.
        body = send(guest, NEW, seconds=14)
        assert 'value="write"' in body and 'not the one from before' not in body, body
        begin(guest, NEW)
        # The others know, and nothing can restart the router meanwhile.
        body = guest.request(PAGE)[1]
        assert 'data-state="writing"' in body, (body, guest.run('ps w | grep uf-; grep . /tmp/uf-update/state /tmp/uf-update/error; tail -n 2 /tmp/uf-update/progress'))
        assert 'Do not unplug it' in guest.request('/admin/network/wan')[1]
        assert guest.run('/usr/libexec/uf-restart now')[0] == 1
        assert guest.run('echo vlan=700 | uf-settings set')[0] == 1 and guest.ok('uf-settings get vlan') == '600\n'
        guest.ok('kill -CONT $(pidof uf-image)')
        gone(guest)
    finally:
        guest.close()
    now = self.flash.read_bytes()
    assert self.holds(NEW) and now[:BANK] == self.before[:BANK]
    self.say('a good file is in flash after the restart')
    guest = self.start()
    try:
        assert crc(NEW) in guest.request(PAGE)[1]
        assert guest.ok('cat /root/note; uf-settings get vlan') == 'mine\n600\n'
    finally:
        guest.close()
    self.say('the router comes back with it, with the settings and files of before')


def broken(self):
    guest = self.start()
    try:
        for victim in 'uf-image', 'uf-update':
            assert 'value="write"' in send(guest, NEW)
            begin(guest, NEW)
            guest.ok(f'kill -9 $(pgrep -f "[u]f-update write") $(pidof uf-image)' if victim == 'uf-update' else 'kill -9 $(pidof uf-image)')
            guest.until('! pidof uf-image && ! pgrep -f "[u]f-update write"', 15)
            body = guest.request(PAGE)[1]
            assert HELD in body and crc(NEW) in body and 'No whole image' in body and 'value="write"' in body and 'id="uf-image"' in body, body
            assert HELD in guest.request('/admin/network/wan')[1]
            assert 'Restart is blocked' in order(guest, 'restart', page='/admin/system/reboot')
            assert guest.run('/usr/libexec/uf-restart now')[0] == 1
        # The same file again, without sending it.
        order(guest, 'write', crc=crc(NEW), sure='yes')
        gone(guest)
    finally:
        guest.close()
    assert self.holds(NEW)
    self.say('a write that was stopped is told on every page, blocks the restart, and a second one ends it')


def power(self):
    guest = self.start()
    try:
        assert 'value="write"' in send(guest, NEW)
        assert 'data-state="writing"' in order(guest, 'write', crc=crc(NEW), sure='yes')
        guest.until('[ $(wc -l < /tmp/uf-update/progress) -gt 6 ] && kill -STOP $(pidof uf-image)', 30)
    finally:
        guest.close()
    now = self.flash.read_bytes()
    size = fiber_bank.bank.BLOCK
    # The serial installer knows this state, see bank.recognize().
    assert now[BANK:BANK+size] == fiber_bank.bank.MARK and now[:BANK] == self.before[:BANK] and now[board.SLOTS:DATA] == self.before[board.SLOTS:DATA]
    self.say('a power cut leaves the mark that the serial installer continues from')


SCENES = {'files': files, 'good': good, 'broken': broken, 'power': power}
if __name__ == '__main__':
    for name in sys.argv[1:] or SCENES:
        with TemporaryDirectory() as folder:
            SCENES[name](Board(Path(folder), name))
    print('The update from the panel verified on the virtual board.')
