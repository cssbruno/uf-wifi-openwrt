"""Start the packaged WAN image on a virtual board and use it like its owner.

The guest runs the image's own start-up, panel, settings tool, firewall and
PPPoE client. Settings live in a flash file that survives a restart. Simulated:
the kernel, the GPON driver files, the provider and the LAN station.
Every login, serial and address here is fictitious.
"""
import gzip
import html
import http.client
import os
from pathlib import Path
import random
import re
import socket
import ssl
import stat
import subprocess as sp
import sys
from tempfile import TemporaryDirectory
import threading
import time
from urllib.parse import urlencode

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON
import wan

BASE = wan.ROOT.parent
VM = BASE/'wan-vm'
USER, SECRET = 'customer@test', 'a"b\\c#1\'$x'
SERIAL, MAC, SLID = 'TEST00ABCDEF', '02:00:00:00:00:77', 'ABCDE12345'
BANK, SLOTS = 0x200000, 0x210000		# Where the virtual chip keeps the two windows
IDLE = ('rtl9607c-onu-v1 serial=unset mac=random mode=0x1f rst_done=0 soft_rst=0 '
        'driver_tx=disabled registration=unsupported')
BUSY = IDLE.replace('mode=0x1f rst_done=0', 'mode=0x08 rst_done=1')
# Interfaces before the real start-up. BusyBox cannot name a veth peer.
FIRST = r'''#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
pair() { ip link add name "$1" type veth; ip link set veth0 name "$2"; }
ip link set eth0 name lan1
pair lan2 client0
ip link add lan3 type dummy
pair lan4 isp0
ip link add pon0 type dummy
exec /init.image
'''
# The driver's identity file, as two reads of one pipe.
DRIVER = r'''#!/bin/sh
dir=/tmp/pon0
serial=- mac=02:00:00:00:00:01
while :; do
    # Requests have no line end, so read reports failure.
    kind=; read -r kind a b < $dir/onu_identity
    [ -n "$kind" ] || continue
    case $kind in serial) serial=$a ;; mac) mac=$a ;; both) serial=$a mac=$b ;; esac
    echo "$kind" >> $dir/requests
    echo $mac > $dir/address
    echo "$serial $mac" > $dir/onu_identity
done
'''
# The receive test: idle until its only start order, then a fixed report.
RECEIVER = r'''#!/bin/sh
node=/tmp/pon0/uf_receive
until [ "$(cat $node)" = receive-laser-blocked ]; do sleep 1; done
echo receive >> /tmp/pon0/requests
cat > $node.new <<'R'
receive=running signal=receiving error=0 failed_at=none stop_error=0 profile_error=0
power: rx_dbm=-27.45 best_dbm=-27.40
laser: enables=off tx_dis=1 tx_signal=0
R
mv $node.new $node
'''
PREPARE = '''#!/bin/sh /etc/rc.common
START=93
start() {
    mkdir /tmp/pon0
    cd /tmp/pon0
    echo '%s' > onu_status
    echo 02:00:00:00:00:01 > address
    mknod onu_identity p
    echo receive=not-run > uf_receive
    /usr/bin/test-driver >/dev/null 2>&1 &
    /usr/bin/test-receiver >/dev/null 2>&1 &
}
''' % IDLE


def contents():
    files = dict(wan.verified_files())
    def edit(path, *changes):
        mode, body, extra = files[path]
        for before, after in changes:
            assert body.count(before) >= 1, (path, before)
            body = body.replace(before, after)
        files[path] = mode, body, extra
    # Neither the real passphrase nor the real password hash enters the guest.
    files[wan.KEY] = files[wan.KEY][0], b'a_test_passphrase\n', None
    digest = sp.check_output(['openssl', 'passwd', '-6', '-stdin'], input=b'lab-only\n').strip()
    files[wan.LOGIN] = files[wan.LOGIN][0], re.sub(
        rb"option password '[^']+'", lambda m: b"option password '" + digest + b"'", files[wan.LOGIN][1]), None
    pon = (b'/sys/class/net/pon0', b'/tmp/pon0')
    node = (b'/sys/kernel/debug/uf_receive', b'/tmp/pon0/uf_receive')
    edit('usr/libexec/uf-saved', pon, node)
    edit('usr/libexec/uf-field', node)
    edit(wan.LUCI + 'controller/ufgpon.uc', pon)
    script = stat.S_IFREG | 0o755
    files['init.image'] = files['init']
    files['init'] = script, FIRST.encode(), None
    files['usr/bin/test-driver'] = script, DRIVER.encode(), None
    files['usr/bin/test-receiver'] = script, RECEIVER.encode(), None
    files['etc/init.d/test-pon'] = script, PREPARE.encode(), None
    files['etc/rc.d/S93test-pon'] = stat.S_IFLNK | 0o777, b'../init.d/test-pon', None
    files['usr/bin/pppoe-peer'] = script, (VM/'pppoe-peer').read_bytes(), None
    return files


def archive(folder, contents=contents):
    lines, dirs = [], set('dev proc sys tmp root mnt overlay rom etc/config etc/uci-defaults etc/board.d '
                          'etc/modules.d etc/modules-boot.d'.split())
    for i, (path, (mode, body, _)) in enumerate(sorted(contents().items())):
        dirs.update(str(p) for p in Path(path).parents if str(p) != '.')
        if stat.S_ISREG(mode):
            (folder/str(i)).write_bytes(body)
            lines.append(f'file /{path} {folder/str(i)} {mode & 0o777:04o} 0 0')
        elif stat.S_ISLNK(mode):
            lines.append(f'slink /{path} {body.rstrip(bytes(1)).decode()} 0777 0 0')
    lines = [f'dir /{d} 0755 0 0' for d in sorted(dirs)] + ['nod /dev/console 0600 0 0 c 5 1'] + lines
    (folder/'files').write_text('\n'.join(lines) + '\n')
    target = folder/'guest.cpio.gz'
    target.write_bytes(gzip.compress(sp.check_output([BASE/'gen_init_cpio', folder/'files']), 6, mtime=0))
    return target


def new_flash(path, image=wan.ROOT/wan.FILENAME, at=BANK):
    chip = bytearray(b'\xff' * 0x400000)
    chip[at:at+64] = image.read_bytes()[:64]
    path.write_bytes(chip)


class Guest:
    ready = '[ -e /tmp/uf-field.log ] && [ -s /tmp/uf-saved ]'
    state = '/tmp/uf-wan/state'
    kernel = ''			# More words for the kernel's command line
    window = ''			# One more partition of the flash
    bank = f'64k@{BANK//1024}k(uf-bank1)ro'

    def __init__(self, initrd, flash):
        with socket.socket() as s:
            s.bind(('127.0.0.1', 0))
            self.port = s.getsockname()[1]
        parts = f'1e000000.flash:{self.bank},128k@{SLOTS//1024}k(uf-settings){self.window}'
        self.vm = sp.Popen([os.environ['UF_QEMU_SYSTEM_MIPS'], '-M', 'malta', '-cpu', '24Kf', '-m', '256M',
                            '-nographic', '-nodefaults', '-serial', 'stdio', '-no-reboot',
                            '-drive', f'if=pflash,format=raw,file={flash}',
                            '-netdev', 'user,id=lan,net=192.168.58.0/24,host=192.168.58.2,restrict=on,'
                                       f'hostfwd=tcp:127.0.0.1:{self.port}-192.168.58.1:443',
                            '-device', 'pcnet,netdev=lan,romfile=',
                            '-kernel', VM/'linux-6.18.68/vmlinux', '-initrd', initrd,
                            '-append', f'console=ttyS0 rdinit=/init loglevel=4 panic=-1 mtdparts={parts}' + self.kernel],
                           stdin=sp.PIPE, stdout=sp.PIPE)
        self.log, self.read_to, self.cookie = bytearray(), 0, ''
        self.news = threading.Condition()
        threading.Thread(target=self.listen, daemon=True).start()
        try:
            self.wait(rb'Please press Enter', 240)
            self.type('')
            self.wait(rb'root@\S+# ', 30)
            self.type('dmesg -n 1; while IFS= read -r line; do eval "$line"; echo "@$?@"; done')
            self.run('true')
            # The console opens before the last start-up scripts have run.
            self.until(self.ready, 120)
        except BaseException:
            self.close()
            raise

    def listen(self):
        while data := self.vm.stdout.read1(4096):
            with self.news:
                self.log += data
                self.news.notify_all()
        with self.news:
            self.vm.wait()
            self.news.notify_all()

    def type(self, text):
        self.vm.stdin.write(text.encode() + b'\n')
        self.vm.stdin.flush()

    def wait(self, pattern, timeout):
        end = time.monotonic() + timeout
        with self.news:
            while not (found := re.compile(pattern).search(self.log, self.read_to)):
                left = end - time.monotonic()
                if left <= 0 or self.vm.returncode is not None:
                    raise AssertionError(f'No {pattern} from the guest:\n' + self.log[-6000:].decode(errors='replace'))
                self.news.wait(left)
            text = bytes(self.log[self.read_to:found.start()])
            self.read_to = found.end()
            return text, found

    def run(self, command, timeout=30):
        """Exit status and output of one line. The console echoes the line first."""
        self.type(command)
        text, found = self.wait(rb'@(\d+)@\r?\n', timeout)
        return int(found[1]), text.replace(b'\r', b'').decode(errors='replace').partition('\n')[2]

    def ok(self, command, timeout=30):
        code, text = self.run(command, timeout)
        assert code == 0, (command, code, text)
        return text

    def until(self, command, timeout=60):
        end = time.monotonic() + timeout
        while self.run(command)[0]:
            if time.monotonic() > end:
                raise AssertionError('Never true: ' + command + '\n' + self.run(
                    f'logread | tail -n 30; cat /tmp/peer {self.state}; ip addr; ps w')[1])
            time.sleep(1)

    def close(self):
        self.vm.kill()
        self.vm.wait()

    def shutdown(self):
        self.type('reboot')
        self.vm.wait(60)

    # The panel, over the real HTTPS server.
    def request(self, path, data=None):
        return self.send('/cgi-bin/luci' + path, None if data is None else urlencode(data))

    def send(self, path, body=None, kind='application/x-www-form-urlencoded'):
        context = ssl.create_default_context()
        context.check_hostname, context.verify_mode = False, ssl.CERT_NONE
        for attempt in range(20):
            link = http.client.HTTPSConnection('127.0.0.1', self.port, context=context, timeout=60)
            try:
                headers = {'Cookie': self.cookie}
                if body is not None and kind:
                    headers['Content-Type'] = kind
                link.request('GET' if body is None else 'POST', path, body, headers)
                reply = link.getresponse()
                self.headers, text = reply.headers, reply.read().decode()
                return reply.status, text
            except (ConnectionError, ssl.SSLError):
                if body is not None or attempt == 19:
                    raise
                time.sleep(2)
            finally:
                link.close()

    def sign_in(self, password='lab-only'):
        assert self.request('/admin/network/wan')[0] == 403
        self.request('/admin/network/wan', {'luci_username': 'admin', 'luci_password': password})
        self.cookie = self.headers['Set-Cookie'].split(';')[0]
        assert 'sysauth_https=' in self.cookie

    def page(self, name):
        status, body = self.request('/admin/network/' + name)
        assert status == 200, (status, body)
        self.token = re.search(r'name="token" value="([^"]+)"', body)[1]
        return html.unescape(body)

    def press(self, name, action, **fields):
        self.page(name)
        status, body = self.request(f'/admin/network/{name}/apply', {'token': self.token, 'action': action, **fields})
        assert status == 200, (status, body)
        found = re.search(r'role="status" class="alert-message (success|error)">([^<]*)<', body)
        assert found, body
        for value in (USER, SECRET, SERIAL, MAC, SLID):
            assert value not in html.unescape(body), 'A saved value reached the page'
        return found[1] == 'success', html.unescape(found[2])


ONLINE = ("ip -4 addr show dev ppp-wan | grep -q 'inet 100.64.7.20 peer 100.64.0.1/32' && "
          "grep -q ' phase=active$' /tmp/uf-wan/state && [ \"$(cat /proc/sys/net/ipv4/ip_forward)\" = 0 ] && "
          "[ -z \"$(ip -4 addr | grep 'lan4')\" ] && grep -Fxq '6,203.0.113.53,203.0.113.54' /tmp/uf-router/options && "
          "ubus call network.device status '{\"name\":\"lan3\"}' | grep -q '\"gro\": false'")
OFFLINE = ("[ ! -e /sys/class/net/ppp-wan ] && ! ip route | grep -q ^default && "
           "[ \"$(cat /proc/sys/net/ipv4/conf/br-lan/forwarding)\" = 0 ] && "
           "grep -Fxq 58,15 /tmp/uf-router/options")
# After a stop the LAN also loses its gateway and name servers.
CLOSED = "[ \"$(cat /tmp/uf-router/options)\" = \"$(printf '3\\n6\\n58,15\\n')\" ]"


def provider(guest, vlan):
    """Start the simulated provider on the other end of LAN4."""
    dev = 'isp0'
    guest.ok('ip link set isp0 up; ip link set client0 up')
    if vlan:
        dev = f'isp0.{vlan}'
        guest.ok(f'[ -e /sys/class/net/{dev} ] || ip link add link isp0 name {dev} type vlan id {vlan}; ip link set {dev} up')
    guest.ok('rm -f /tmp/command; mknod /tmp/command p; '
             f'pppoe-peer {dev} client0 br-lan /tmp/command >/tmp/peer 2>&1 &')
    guest.until("grep -q 'peer: ready' /tmp/peer", 20)


def ask(guest, order, answer, count=1):
    guest.ok(f'echo {order} > /tmp/command')
    if answer:
        guest.until(f"[ \"$(grep -c '{answer}' /tmp/peer)\" -ge {count} ]", 40)


def no_leaks(guest):
    code, text = guest.run(
        "for v in 'customer@test' 'c#1' 'ABCDE12345' 'TEST00ABCDEF' '02:00:00:00:00:77'; do "
        f"{{ logread; dmesg; cat {guest.state} /tmp/uf-saved; for p in $(ls /proc | grep '^[0-9]'); do "
        "[ $p = $$ ] || tr '\\0' ' ' < /proc/$p/cmdline; tr '\\0' ' ' < /proc/$p/environ; done; } 2>/dev/null "
        "| grep -v ' grep ' | grep -F -- \"$v\" | grep -vF 'for v in'; done | wc -l", 60)
    assert text.strip() == '0', text


def scenes(folder, vlan):
    initrd, flash = archive(folder), folder/'flash'
    new_flash(flash)
    chip = bytearray(flash.read_bytes())
    say = lambda text: print(f'[{vlan or "untagged"}] {text}', flush=True)

    guest = Guest(initrd, flash)
    try:
        assert guest.ok('cat /proc/mtd') == ('dev:    size   erasesize  name\nmtd0: 00010000 00010000 "uf-bank1"\n'
                                              'mtd1: 00020000 00010000 "uf-settings"\n')
        assert guest.ok('uf-settings status').startswith('settings=v1 state=empty generation=0 ')
        assert guest.run('[ -e /tmp/uf-wan ] || [ -e /tmp/uf-pppoe/login ]')[0] == 1
        assert guest.run('dd if=/dev/zero of=/dev/mtd0 bs=64 count=1 2>/dev/null')[0] != 0
        guest.until("grep -q 'RECEIVING GPON FRAMES, -27.45 dBm' /www/fiber.html", 90)
        assert guest.ok('cat /tmp/pon0/requests') == 'receive\n'
        guest.sign_in()
        assert guest.page('wan').count('Nothing saved') == 1 and guest.page('gpon').count('Nothing saved') == 3
        say('first power-on: nothing saved, nothing dialed')

        # The fiber test keeps the driver busy, exactly as on the bench.
        guest.ok(f"echo '{BUSY}' > /tmp/pon0/onu_status")
        for fields in ({'sn': SERIAL}, {'mac': MAC.upper().replace(':', '-')}):
            good, text = guest.press('gpon', 'identity', **{'sn': '', 'mac': '', **fields})
            assert good and text == 'Data saved. Turn the router off and on to use it.', text
        assert guest.press('gpon', 'slid', slid=SLID)[0]
        assert not guest.press('gpon', 'slid', slid='short')[0]
        assert not guest.press('gpon', 'identity', sn='WRONG', mac='')[0]
        assert not guest.press('gpon', 'identity', sn='', mac='01:00:00:00:00:01')[0]
        assert guest.page('gpon').count('Saved on the router, value hidden') == 3
        assert guest.ok('cat /tmp/pon0/requests') == 'receive\n'
        assert guest.ok('cat /tmp/uf-luci/slid') == SLID
        say('serial, MAC and SLID saved while the driver is busy')

        provider(guest, vlan)
        vid = {'vid': str(vlan) if vlan else ''}
        for broken in ({'user': 'with space', 'secret': SECRET}, {'user': USER, 'secret': ''},
                       {'user': USER, 'secret': SECRET, 'vid': '4084'}):
            assert not guest.press('wan', 'start', **{**vid, **broken})[0]
        assert guest.press('wan', 'start', user=USER, secret=SECRET, **vid) == (
            True, 'Data saved and connection started. Refresh the page in a few seconds.')
        guest.until(ONLINE, 90)
        assert 'Connected. LAN1 to LAN3 and Wi-Fi have internet.' in guest.page('wan')
        ask(guest, 'forward', 'peer: forward ok')
        ask(guest, 'intrude', 'peer: intrusion blocked')
        ask(guest, 'load', 'peer: load ok')
        no_leaks(guest)
        say('PPPoE connected from the panel, NAT and MSS checked, intrusion blocked, no value leaked')

        ask(guest, 'hangup', None)
        guest.until(OFFLINE, 60)
        guest.until(ONLINE, 90)
        ask(guest, 'forward', 'peer: forward ok', 2)
        say('redial after a dropped session')

        assert guest.press('wan', 'stop') == (True, 'Connection stopped. It comes back when the router is turned on again.')
        guest.until(OFFLINE + ' && ' + CLOSED + ' && [ ! -e /tmp/uf-wan ] && [ -z "$(nft list tables)" ]', 60)
        assert guest.press('wan', 'stored')[0]
        guest.until(ONLINE, 90)
        say('stop, then connect with the saved login')
        assert guest.ok('uf-settings test').startswith('settings=v1 state=saved ')
        guest.shutdown()
    finally:
        guest.close()

    now = flash.read_bytes()
    assert now[:BANK] == chip[:BANK] and now[BANK:SLOTS] == chip[BANK:SLOTS] and now[SLOTS+0x20000:] == chip[SLOTS+0x20000:]
    guest = Guest(initrd, flash)
    try:
        guest.until("grep -q receive /tmp/pon0/requests", 90)
        assert guest.ok('cat /tmp/pon0/requests') == 'both\nreceive\n'
        assert guest.ok('cat /tmp/pon0/address') == MAC + '\n' and guest.ok('cat /tmp/uf-luci/slid') == SLID
        assert guest.ok('ls -ln /tmp/uf-luci/slid /tmp/uf-pppoe/login | cut -c1-10') == '-rw-------\n' * 2
        provider(guest, vlan)
        guest.until(ONLINE, 120)
        ask(guest, 'forward', 'peer: forward ok')
        guest.sign_in()
        assert (f'Saved, VLAN {vlan}' if vlan else 'Saved, no VLAN') in guest.page('wan')
        no_leaks(guest)
        say('second power-on: identity applied, SLID in place, connected without anyone')

        ask(guest, 'deny', None)
        ask(guest, 'hangup', None)
        guest.until("grep -q ' phase=auth$' /tmp/uf-wan/state", 90)
        assert 'Username or password refused' in guest.page('wan')
        assert guest.run(OFFLINE)[0] == 0
        say('refused password shown on the page')

        # An idle driver takes new values at once.
        good, text = guest.press('gpon', 'identity', sn='', mac='02:00:00:00:00:99')
        assert good and text == 'Data saved and already in use on the router.', text
        assert guest.press('gpon', 'forget-serial')[0] and guest.press('gpon', 'forget-slid')[0]
        assert guest.run('[ -e /tmp/uf-luci/slid ]')[0] == 1
        assert guest.page('gpon').count('Nothing saved') == 2
        assert guest.press('wan', 'erase') == (True, 'Username, password and VLAN erased from the router.')
        guest.until(OFFLINE + ' && [ ! -e /tmp/uf-wan ]', 60)
        assert guest.ok('uf-settings status').split()[-1] == 'vlan=none'
        store = flash.read_bytes()[SLOTS:SLOTS+0x20000]
        assert not any(v.encode() in store for v in (USER, SECRET, SERIAL, SLID)) and b'02:00:00:00:00:99' in store
        assert not guest.press('gpon', 'erase-all')[0]
        assert guest.press('gpon', 'erase-all', sure='yes')[0]
        assert guest.ok('uf-settings status').startswith('settings=v1 state=saved ')
        assert b'02:00' not in flash.read_bytes()[SLOTS:SLOTS+0x20000]
        say('single values and everything erased from both blocks')

        if not vlan:
            # Cut the power while a save is under way.
            assert guest.press('gpon', 'identity', sn='TEST00000001', mac='')[0]
            guest.type("printf 'serial=TEST00000002\\n' | uf-settings set")
            time.sleep(random.uniform(0, .4))
            guest.close()
            guest = Guest(initrd, flash)
            saved = guest.ok('uf-settings get serial')
            assert saved in ('TEST00000001\n', 'TEST00000002\n'), saved
            assert guest.ok("printf 'serial=TEST00000003\\n' | uf-settings set").startswith('settings=v1 state=saved ')
            say(f'power cut during a save: {saved.strip()} kept, next save works')

            # A lost address bit would show other flash. Nothing may be written.
            guest.close()
            broken = bytearray(flash.read_bytes())
            broken[BANK:BANK+64] = b'\x3c' * 64
            flash.write_bytes(broken)
            guest = Guest(initrd, flash)
            assert guest.run('uf-settings status')[0] and guest.run("printf 'serial=TEST00000004\\n' | uf-settings set")[0]
            guest.sign_in()
            assert 'Router memory not responding' in guest.page('wan')
            provider(guest, vlan)
            good, text = guest.press('wan', 'start', user=USER, secret=SECRET, vid='')
            assert not good and text.startswith('Connection started, but the data could not be saved.'), text
            guest.until(ONLINE, 90)
            assert flash.read_bytes() == bytes(broken)
            say('wrong flash window: nothing written, the connection still works')
    finally:
        guest.close()


if __name__ == '__main__':
    for vlan in [int(v) for v in sys.argv[1:]] or (600, 0):
        with TemporaryDirectory() as folder:
            scenes(Path(folder), vlan)
    print('WAN image verified on the virtual board.')
