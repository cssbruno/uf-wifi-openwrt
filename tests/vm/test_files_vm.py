#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""The owner's files in flash: what stays after a power cut, a bad start, an update, a full flash and "Erase everything".

It runs the image's own start-up on a virtual board. Each scene stands alone, so several can run at once.
"""
from pathlib import Path
import random
import re
import sys
from tempfile import TemporaryDirectory
import time

from test_fiber_bank_vm import DATA, END, SECRET, USER, Guest, board, contents, new_flash

STATE = 'cat /etc/uf-files'
SERVICE = '''#!/bin/sh /etc/rc.common
START=99
start() { date > /tmp/mine; }
'''


class Board:
    def __init__(self, folder, name):
        self.folder, self.flash = folder, folder/'flash'
        self.image = board.archive(folder, contents)
        new_flash(self.flash)
        self.say = lambda text: print(f'[{name}] {text}', flush=True)

    def start(self):
        return Guest(self.image, self.flash)

    def changed(self, name, change):
        """Another image with other files."""
        def files():
            found = contents()
            change(found)
            return found
        folder = self.folder/name
        folder.mkdir()
        return board.archive(folder, files)

    def newer(self):
        """The next image, which brings another banner and lacks a program."""
        def change(found):
            for path, body in ('etc/uf-image', b'NEXT IMAGE 1\n'), ('etc/banner', b'next\n'):
                found[path] = found[path][0], body, None
            del found['usr/bin/uf-check']
        self.image = self.changed('next', change)

    def data(self):
        return self.flash.read_bytes()[DATA:END]


def tell(guest, text):
    """A small file as the owner would write it."""
    path, body = text
    guest.ok(f"mkdir -p $(dirname {path}); printf '%b' '" + ''.join(f'\\0{byte:03o}' for byte in body.encode()) + f"' > {path}")


def erase(guest, page, action):
    status, body = guest.request(page)
    token = re.search('name="token" value="([0-9a-f]+)"', body)[1]
    assert 'Tick' in guest.request(page+'/apply', {'token': token, 'action': action})[1] or action == 'erase'
    status, body = guest.request(page+'/apply', {'token': token, 'action': action, 'sure': 'yes'})
    assert status == 200 and 'class="alert-message success"' in body, body


def keep(board):
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'flash\n', guest.run('dmesg | tail -n 20; cat /proc/mounts')
        tell(guest, ('/etc/init.d/mine', SERVICE))
        guest.ok('chmod 755 /etc/init.d/mine; /etc/init.d/mine enable')
        for text in ('/root/note', 'mine\n'), ('/usr/bin/own', '#!/bin/sh\necho own\n'), ('/etc/profile.d/own.sh', 'x=1\n'), ('/srv/deep/er/file', 'deep\n'):
            tell(guest, text)
        guest.ok('chmod 755 /usr/bin/own; ln -s /root/note /root/link; rm /usr/bin/uf-check; mv /etc/banner /etc/banner.old; mkdir /etc/banner')
        guest.ok("uci set network.own=interface; uci set network.own.proto=none; uci commit network")
        guest.ok("echo '5 4 * * * true' >> /etc/crontabs/root")
        guest.ok('head -c 300000 /dev/urandom > /root/large; sha256sum /root/large > /root/large.sum', 90)
    finally:
        guest.close()			# The power goes, a moment after the last change
    seen = []
    for start in range(3):
        guest = board.start()
        try:
            assert guest.ok(STATE) == 'flash\n'
            guest.until('[ -s /tmp/mine ]', 30)
            assert guest.ok('own; cat /root/link /srv/deep/er/file; ls -A /etc/banner; uci get network.own.proto') == 'own\nmine\ndeep\nnone\n'
            guest.ok('sha256sum -c /root/large.sum && [ ! -e /usr/bin/uf-check ] && grep -q true /etc/crontabs/root')
            guest.ok('sleep 5; /usr/libexec/uf-root good')
            if start == 2:
                changed = guest.ok('cd /overlay/upper; find . -type f -newer /proc/1/cmdline | head -n 20')
        finally:
            guest.close()
        seen.append(board.data())
    # A start-up without a change of the owner's writes the counter of the starts, and hardly more.
    moved = sum(a != b for a, b in zip(seen[1], seen[2]))
    assert moved < 4096, (moved, changed)
    board.say(f'programs, services, settings, deleted and renamed files survive power cuts, and a start-up changes {moved} bytes of flash')


def bad_starts(board):
    guest = board.start()
    try:
        tell(guest, ('/root/note', 'mine\n'))
        guest.until('/usr/libexec/uf-root ready')
        # Leave the HTTPS listener alone. Neither a missing DHCP owner nor
        # a missing dispatcher should allow the boot counter to clear.
        for path, status in (('/tmp/uf-router/dnsmasq.pid', 2), ('/www/cgi-bin/luci', 3)):
            guest.ok(f'mv {path} /tmp/held')
            try:
                assert guest.run('/usr/libexec/uf-root good')[0] == status
                assert guest.ok('cat /overlay/tries') == '1\n'
            finally:
                guest.ok(f'mv /tmp/held {path}')
        guest.until('/usr/libexec/uf-root ready')
        assert guest.ok('cat /overlay/tries') == '1\n'
        guest.shutdown()
    finally:
        guest.close()
    # A restart in good order is no bad start. Three power cuts within the first minutes are.
    for tries in 1, 2, 3:
        guest = board.start()
        try:
            assert guest.ok('cat /overlay/tries /root/note') == f'{tries}\nmine\n'
        finally:
            guest.close()
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'safe\n' and guest.run('[ -e /root/note ]')[0] == 1
        guest.sign_in()
        assert 'three starts in a row' in guest.request('/admin/network/wan')[1]
        body = guest.request('/admin/system/packages')[1]
        assert 'value="erase"' in body and 'value="install"' not in body and 'value="update"' not in body
    finally:
        guest.close()
    guest = board.start()
    try:
        assert guest.ok(STATE + ' /root/note') == 'flash\nmine\n'
        guest.sign_in()
        assert 'three starts in a row' not in guest.request('/admin/network/wan')[1]
        guest.until('[ ! -e /overlay/tries ]', 120)
    finally:
        guest.close()
    board.say('after three starts that did not finish, one goes without the programs and files, and the next has them again')


def update(board):
    guest = board.start()
    try:
        for text in ('/etc/banner', 'changed\n'), ('/usr/bin/own', '#!/bin/sh\necho own\n'), ('/usr/bin/uf-check', '#!/bin/sh\necho changed\n'), ('/etc/own.conf', 'x\n'):
            tell(guest, text)
        guest.ok('chmod 755 /usr/bin/own; rm /usr/bin/uf-ap; rm /etc/rc.d/S99cron')
        guest.ok("uci set network.own=interface; uci set network.own.proto=none; uci commit network")
        guest.shutdown()
    finally:
        guest.close()
    board.newer()
    # The power also goes in the first moments with the new image.
    for moment in 3, 4.5:
        vm = Guest.__new__(Guest)
        vm.wait = lambda *rest: (time.sleep(moment), (_ for _ in ()).throw(InterruptedError))
        try:
            vm.__init__(board.image, board.flash)
        except InterruptedError:
            pass
    guest = board.start()
    try:
        assert guest.ok(STATE + ' /overlay/image') == 'flash\nNEXT IMAGE 1\n'
        found = guest.run('cat /etc/banner /etc/own.conf; own; uci get network.own.proto; echo /usr/bin/uf-ap*; [ ! -e /usr/bin/uf-check ] || uf-check')[1]
        assert found == 'next\nx\nown\nnone\n/usr/bin/uf-ap\nchanged\n', found
        # The start-up links are the owner's choice.
        assert guest.run('[ -e /etc/rc.d/S99cron ]')[0] == 1
    finally:
        guest.close()
    board.say("a new image brings its own programs, and the owner's settings and files stay")


def erasing(board):
    secret = random.Random(4).randbytes(64).hex()
    guest = board.start()
    try:
        guest.sign_in()
        tell(guest, ('/root/note', secret))
        guest.ok('head -c 500000 /dev/urandom > /root/large', 120)
        erase(guest, '/admin/system/admin', 'erase-all')
        guest.shutdown()
    finally:
        guest.close()
    before = board.data()
    assert any(before[at:at+4096].count(0xff) < 100 for at in range(0, len(before), 4096))
    # The power goes just before the first block is erased, then while it erases.
    held = board.changed('held', lambda files: files.update({'usr/libexec/uf-root': (
        files['usr/libexec/uf-root'][0], files['usr/libexec/uf-root'][1].replace(b'uf-settings wipe &&', b'sleep 1000 &&'), None)}))
    for image, moment in (held, 12), *((board.image, moment) for moment in (2, 2.6, 3.2, 3.8)):
        vm = Guest.__new__(Guest)
        vm.wait = lambda *rest: (time.sleep(moment), (_ for _ in ()).throw(InterruptedError))
        try:
            vm.__init__(image, board.flash)
        except InterruptedError:
            pass
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'flash\n' and guest.run('[ -e /root/note ] || [ -e /root/large ]')[0] == 1
        time.sleep(5)
    finally:
        guest.close()
    now = board.data()
    left = sum(1 for at in range(0, len(now), 4096) if before[at:at+4096] == now[at:at+4096] and now[at:at+4096].count(0xff) < 3000)
    assert not left, f'{left} pages of the old files are still in flash'
    board.say('"Erase everything" leaves nothing of them in flash, also when the power goes in between')

    # Something else is in that place. It is not touched until the owner says so.
    chip = bytearray(board.flash.read_bytes())
    chip[DATA:END] = random.Random(5).randbytes(END - DATA)
    board.flash.write_bytes(chip)
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'other\n' and board.data() == bytes(chip[DATA:END])
        guest.sign_in()
        assert 'space in flash did not open' in guest.request('/admin/network/wan')[1]
        erase(guest, '/admin/system/packages', 'erase')
        guest.shutdown()
    finally:
        guest.close()
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'flash\n'
        guest.sign_in()
        body = guest.request('/admin/system/packages')[1]
        assert 'value="erase"' not in body and 'Free space in flash' in body
    finally:
        guest.close()
    board.say('unknown data is left alone until the owner erases it on the Software page')


def full(board):
    guest = board.start()
    try:
        guest.sign_in()
        guest.run('dd if=/dev/urandom of=/root/large bs=4k 2>/dev/null; dd if=/dev/urandom of=/root/more bs=64 2>/dev/null', 120)
        assert guest.run('echo x | dd of=/root/last bs=4k conv=fsync 2>/dev/null; head -c 9000 /dev/urandom > /root/last')[0], 'Still room'
        # The settings have a place of their own.
        answer = guest.press('wan', 'save', access='pppoe', vid='600', user=USER, secret=SECRET, slid='k3y')
        assert answer[0], answer
    finally:
        guest.close()
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'flash\n' and guest.ok('uf-settings get vlan') == '600\n'
        assert guest.run("grep -q '^overlay / overlay rw,' /proc/mounts")[0] == 0
        guest.ok('rm /root/large /root/more; echo again > /root/note; grep again /root/note')
        code, result = guest.run('dd if=/dev/urandom of=/root/large bs=4k 2>&1', 120)
        assert code and 'No space left on device' in result, (code, result)
        guest.ok('test -s /root/large')
        guest.sign_in()
        erase(guest, '/admin/system/admin', 'erase-all')
        guest.shutdown()
    finally:
        guest.close()
    guest = board.start()
    try:
        assert guest.ok(STATE) == 'flash\n' and guest.run('[ -e /root/note ] || [ -e /root/large ]')[0] == 1
    finally:
        guest.close()
    board.say('with a full flash the router starts, takes settings, and can delete and erase')


SCENES = {'keep': keep, 'starts': bad_starts, 'update': update, 'erase': erasing, 'full': full}
if __name__ == '__main__':
    for name in sys.argv[1:] or SCENES:
        with TemporaryDirectory() as folder:
            SCENES[name](Board(Path(folder), name))
    print("The owner's files verified on the virtual board.")
