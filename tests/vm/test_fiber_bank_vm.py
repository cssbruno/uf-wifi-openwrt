"""Start the packaged fiber image for bank 1 on a virtual board and use it like its owner.

The guest runs the image's own start-up, page, settings tool, firewall and
PPPoE client. Simulated: the kernel, the GPON driver with its laser switch, the
operator and the LAN station. Every login, serial and address is fictitious.
"""
from pathlib import Path
import hashlib
import json
import stat
import subprocess as sp
import html
import re
import socket
import ssl
import sys
import threading
import time
from tempfile import TemporaryDirectory
from urllib.parse import urlencode

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, OPENWRT
import fiber_bank
import test_wan_vm as board
import wan
from test_wan_vm import IDLE, MAC, OFFLINE, SECRET, SERIAL, USER, ask, no_leaks, provider

DATA, END = board.SLOTS + 0x20000, 0x3f0000	# The owner's programs and files. The rest of the virtual chip belongs to nobody.
BANK = 0x10000				# The space of the image, smaller than on the router
KEY = 'k3y#$'				# Shorter than ten, so the rest is zero bytes
ORDER = 'laser-on vlan={} password=' + KEY.encode().hex().ljust(20, '0')
OFF = 'fiber=v1 state=off error=0 ended=0 restarts=0 releases=0 registration=1 last=none'
# The PON is a cable to the simulated operator, and LAN4 stays with the family.
FIRST = board.FIRST.replace('pair lan4 isp0\nip link add pon0 type dummy', 'ip link add lan4 type dummy\npair pon0 isp0')
assert FIRST != board.FIRST
# The laser switch: the order, then what a registration looks like from here.
LASER = r'''#!/bin/sh
cd /tmp/pon0
say() { echo "fiber=v1 state=$1 error=0 ended=0 restarts=0 releases=0 registration=$2 last=none" > uf_fiber.new; mv uf_fiber.new ${3:-uf_fiber}; }
publish() { echo "$2" > $1.new; mv $1.new $1; }
resting='s/mode=0x08 rst_done=1/mode=0x1f rst_done=0/; s/driver_tx=enabled registration=managed/driver_tx=disabled registration=unsupported/'
order=$1
echo "${order}" >> orders
case "$order" in
    laser-off*)
        rm -f lit grant
        ip link set pon0 down
        publish onu_binding binding=unavailable
        publish onu_guard 'guard=idle last=none phase=0 trips=0'
        publish onu_service service=detached
        publish onu_status "$(sed "$resting" onu_status)"
        # The real file does not answer for a moment after an order.
        rm -f uf_fiber; say off 1 uf_fiber.next
        if [ -e pause-off ]; then
            touch paused-off
            while [ -e pause-off ]; do sleep 1; done
        fi ;;
    laser-on*)
        [ ! -e refuse ] || { rm refuse; echo 'fiber=v1 state=off error=-67 ended=0 restarts=0 releases=0 registration=1 last=none' > uf_fiber; exit; }
        touch lit
        rm -f uf_fiber; say receiving 1 uf_fiber.next
        echo $$ > grant ;;
esac
'''
# The operator grants six seconds after the last order. It runs outside the
# start-up service, because procd ends everything that a service leaves.
OLT = LASER[:LASER.index('resting=')] + r'''managed='s/mode=0x1f rst_done=0/mode=0x08 rst_done=1/; s/driver_tx=disabled registration=unsupported/driver_tx=enabled registration=managed/'
while :; do sleep 1; [ ! -e uf_fiber.next ] || mv uf_fiber.next uf_fiber; done &
while :; do
    sleep 1
    # Nothing to grant before the test has written the service of this run.
    [ -s service ] && order=$(cat grant 2>/dev/null) || continue
    sleep 5
    [ -e lit ] && [ "$(cat grant)" = "$order" ] || continue
    rm grant
    generation=$(($(cat generation 2>/dev/null || echo 0) + 1)); echo $generation > generation
    say running 5
    # The driver opens its interface with the first grant.
    ip link set pon0 up
    publish onu_guard 'guard=running last=none phase=5 trips=0'
    publish onu_status "$(sed "$managed" onu_status)"
    publish onu_service 'service=configured phase=5 omcc=1 ext=0 sync=2 rx=0 tx=0 tcont=1 gem=1 iw=1 lock=0 live=1'
    publish onu_binding "binding=v1 epoch=2 revision=4 generation=$generation state=5 onu_id=42 omcc_gem=427 alloc_id=1451 tcont=32769 gem=1724 queue_us=32770 queue_ds=35 omci=basic encrypted=1 $(cat service)"
done
'''
# The driver's three records in one reading, from this guest's interfaces.
LEASE = r'''#!/bin/sh
[ "$*" = status ] || exec /usr/bin/uf-lease.real "$@"
[ ! -e /tmp/busy ] || exit 1
cd /tmp/pon0
binding=$(cat onu_binding)
echo "$binding"
cat onu_guard
/usr/bin/test-handoffs "$binding"
'''
HANDOFFS = r'''#!/bin/sh
case "$1" in *unavailable) echo handoffs=unavailable; exit ;; esac
generation=${1#* generation=}
out="handoffs=v1 generation=${generation%% *}"
case "$1" in *untagged=1*) ids=0 ;; *) ids= ;; esac
list=${1##* vlans=}
[ "$list" = - ] || ids="$ids $(echo $list | tr , ' ')"
for vid in $ids; do
    link=pon0; [ $vid = 0 ] || link=pon0.$vid
    if cd /sys/class/net/$link 2>/dev/null; then
        up=$(($(cat flags) & 1)) carrier=0
        [ $up = 0 ] || carrier=$(cat carrier)
        out="$out $vid:$(cat ifindex):$up:$carrier:$(ip -4 addr show dev $link | grep -c 'inet '):0"
    else
        out="$out $vid:0:0:0:0:0"
    fi
done
echo "$out"
'''
PREPARE = '''#!/bin/sh /etc/rc.common
START=93
start() {
    mkdir /tmp/pon0
    cd /tmp/pon0
    echo '%s' > onu_status
    echo 02:00:00:00:00:01 > address
    echo binding=unavailable > onu_binding
    echo 'guard=idle last=none phase=0 trips=0' > onu_guard
    echo service=detached > onu_service
    echo '%s' > uf_fiber
    echo 'untagged=0 vlans=600' > service
    echo '- 02:00:00:00:00:01' > identity
    touch refuse stubborn
    mknod onu_identity p
    ip link add link pon0 name pon0.600 type vlan id 600 loose_binding on
    /usr/bin/test-driver >/dev/null 2>&1 &
    /usr/bin/test-olt >/dev/null 2>&1 &
}
''' % (IDLE, OFF)
DRIVER = board.DRIVER.replace('    echo $mac > $dir/address\n', '    echo $mac > $dir/address\n    echo "$serial $mac" > $dir/identity\n')
assert DRIVER != board.DRIVER
# While the network is being configured the driver refuses a request.
stubborn = '    [ ! -e $dir/stubborn ] || { rm $dir/stubborn; echo "$serial $mac" > $dir/onu_identity; continue; }\n'
DRIVER = DRIVER.replace('    case $kind in', stubborn + '    case $kind in')
assert stubborn in DRIVER
STATE = '/tmp/uf-ipoe/state'
ONLINE = ("ip -4 addr show dev ppp-wan | grep -q 'inet 100.64.7.20 peer 100.64.0.1/32' && "
          f"grep -q ' phase=active$' {STATE} && [ \"$(cat /proc/sys/net/ipv4/ip_forward)\" = 0 ] && "
          "grep -Fxq '6,203.0.113.53,203.0.113.54' /tmp/uf-router/options")
WAITING = f"grep -q '^ipoe=pending request=' {STATE}"


def new_flash(path):
    board.new_flash(path, fiber_bank.ROOT/fiber_bank.FILENAME, BANK)


class Guest(board.Guest):
    bank = f'{(board.SLOTS-BANK)//1024}k@{BANK//1024}k(uf-bank1)'
    window = f',{(END-DATA)//1024}k@{DATA//1024}k(uf-data)'
    ready = '[ -s /tmp/uf-start ] && [ -s /tmp/uf-saved ]'
    state = STATE

    def ubus(self, name, method, /, signed=True, **values):
        """One call as the standard pages make it: status and answer, or the refusal."""
        session = self.cookie.partition('=')[2] if signed else '0' * 32
        call = {'jsonrpc': '2.0', 'id': 1, 'method': 'call', 'params': [session, name, method, values]}
        status, body = self.send('/ubus', json.dumps(call), 'application/json')
        assert status == 200, (status, body)
        reply = json.loads(body)
        if 'error' in reply:
            return reply['error']['message'], None
        code, *answer = reply['result']
        return code, answer[0] if answer else None

    def press(self, name, action, /, **fields):
        """As on the WAN image, but the owner's identity is there to be read. The login never is."""
        self.page(name)
        status, body = self.request(f'/admin/network/{name}/apply', {'token': self.token, 'action': action, **fields})
        found = re.search(r'role="status" class="alert-message (success|error)">([^<]*)<', body)
        assert status == 200 and found, (status, body)
        if found[1] == 'error' and action == 'save':
            # A refused form brings back the username that was just typed, in its own field. Never the password.
            body = re.sub(r'(<input [^>]*name="user"[^>]* value=")[^"]*', r'\1', body)
        assert not any(value in html.unescape(body) for value in (USER, SECRET)), 'The login reached the page'
        return found[1] == 'success', html.unescape(found[2])

    def leave(self, after, name, action, /, **fields):
        """Send a form like a browser that goes away while the router works on it. Then wait for the order's end."""
        self.page(name)
        body = urlencode({'token': self.token, 'action': action, **fields})
        context = ssl.create_default_context()
        context.check_hostname, context.verify_mode = False, ssl.CERT_NONE
        link = context.wrap_socket(socket.create_connection(('127.0.0.1', self.port), 30))
        link.sendall((f'POST /cgi-bin/luci/admin/network/{name}/apply HTTP/1.1\r\nHost: 192.168.58.1\r\nCookie: {self.cookie}\r\n'
                      f'Content-Type: application/x-www-form-urlencoded\r\nContent-Length: {len(body)}\r\n\r\n{body}').encode())
        time.sleep(after)
        link.close()

    def orders(self):
        return self.run('cat /tmp/pon0/orders')[1].splitlines()

    def change(self, config, section, /, **values):
        """Save and apply with the pages' own requests: an empty POST, then the confirmation."""
        assert self.ubus('uci', 'set', config=config, section=section, values=values)[0] == 0
        self.page('wan')
        order = f'/cgi-bin/luci/admin/uci/apply_rollback?sid={self.cookie.partition("=")[2]}&token={self.token}&1798126384650'
        status, body = self.send(order, '', None)
        assert status == 200, (status, body)
        for _ in range(20):
            if self.send('/cgi-bin/luci/admin/uci/confirm?token=' + json.loads(body)['token'], '', None)[0] == 200:
                return
            time.sleep(1)
        raise AssertionError('The change was not confirmed')

    def access(self, action, **fields):
        self.page('wan')
        status, body = self.request('/admin/system/admin/apply', {'token': self.token, 'action': action, **fields})
        found = re.search(r'role="status" class="alert-message (success|error)">([^<]*)<', body)
        assert status == 200 and found and 'Password and reset</title>' in body, (status, body)
        return found[1] == 'success', html.unescape(found[2])

    def sign_in_with(self, password):
        self.cookie = ''
        self.request('/admin/network/wan', {'luci_username': 'admin', 'luci_password': password})
        self.cookie = (self.headers['Set-Cookie'] or '').split(';')[0]
        return self.request('/admin/network/wan')[0] == 200


def contents():
    files = dict(fiber_bank.verified_files())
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
    pon = b'/sys/class/net/pon0', b'/tmp/pon0'
    lua = fiber_bank.LUCI
    edit('usr/libexec/uf-saved', pon)
    edit('usr/libexec/uf-online', pon)
    edit(lua + 'controller/ufgpon.uc', pon)
    # The driver's file is a pipe here, and reading it would wait.
    edit(lua + 'controller/ufnet.uc', (b'/sys/class/net/pon0/onu_identity', b'/tmp/pon0/identity'))
    # A plain file cannot answer an order, and nobody updates the handoffs.
    edit(lua + 'uflaser.uc', (b'/sys/kernel/debug/uf_fiber', b'/tmp/pon0/uf_fiber'),
         # system returns zero on success, while fs.writefile returns the number of bytes.
         (b'fs.writefile(node, line);', b"system(['/usr/bin/test-laser', trim(line)]) == 0 ? length(line) : null;"))
    edit('usr/libexec/uf-laser', (b'/sys/kernel/debug/uf_fiber', b'/tmp/pon0/uf_fiber'), pon)
    edit(lua + 'controller/ufconn.uc', pon, (b"pon + 'statistics/", b"'/sys/class/net/pon0/statistics/"),
         (b"pon + 'onu_identity'", b"pon + 'identity'"))
    edit(lua + 'controller/ufipoe.uc', pon,
         (b"let fields = split(read('onu_handoffs'), ' ');",
          b"system(['/bin/sh', '-c', '/usr/bin/test-handoffs \"$(cat /tmp/pon0/onu_binding)\" > /tmp/pon0/onu_handoffs']);\n"
          b"    let fields = split(read('onu_handoffs'), ' ');"))
    # The simulated radio has no eFuse to compare with.
    edit('usr/bin/uf-ap', (b'check_radio() {\n', b'check_radio() {\n    [ -d /sys/class/ieee80211/phy0 ]; return\n'))
    script = stat.S_IFREG | 0o755
    files['init.image'] = files['init']
    # The passive interface needs the real driver.
    files['etc/rc.local'] = files['etc/rc.local'][0], b'#!/bin/sh\nexit 0\n', None
    files['usr/bin/uf-lease.real'] = files['usr/bin/uf-lease']
    for path, text in {'init': FIRST, 'usr/bin/test-driver': DRIVER, 'usr/bin/test-laser': LASER, 'usr/bin/test-olt': OLT,
                       'usr/bin/test-handoffs': HANDOFFS, 'usr/bin/uf-lease': LEASE,
                       'etc/init.d/test-pon': PREPARE}.items():
        files[path] = script, text.encode(), None
    files['etc/rc.d/S93test-pon'] = stat.S_IFLNK | 0o777, b'../init.d/test-pon', None
    files['usr/bin/pppoe-peer'] = script, (board.VM/'pppoe-peer').read_bytes(), None
    return files


def saved(guest, vlan):
    tag = dict(priority='5', label='Fibra ç') if vlan else {}
    return dict(access='pppoe', vid=str(vlan or ''), user=USER, secret=SECRET, slid=KEY, **tag)


def dropped(guest, vlan, say):
    """Orders whose browser leaves, or that come twice. Each ends as the owner wanted, and none ends half done."""
    good = saved(guest, vlan)
    idle = '! pgrep -f /www/cgi-bin/luci'
    password = lambda text: 'password=' + text.encode().hex().ljust(20, '0')
    def settled(limit=90):
        guest.until(idle, 60)
        guest.until(ONLINE, limit)
    for i, after in enumerate((.1, .3, .6, 1, 1.5, 2.5, 4)):
        before = guest.orders()[-1].split()[-1]
        guest.leave(after, 'wan', 'save', **{**good, 'slid': f'k{i}'})
        settled()
        done = guest.orders()[-1].split()[-1]
        # One that left at once may not have begun, and then nothing changed.
        assert done == password(f'k{i}') or (after < 1 and done == before), (after, done)
        guest.ok('sleep 3')
        assert guest.run(ONLINE)[0] == 0 and 'laser-on' in guest.orders()[-1], after
        good['slid'] = f'k{i}'
    say('a save whose browser left, at seven moments, ended with the internet on')

    # Pressed twice, with a change between them. The second one waits, and its data wins.
    answers, count = [], len(guest.orders())
    guest.page('wan')
    def send(slid):
        start = time.monotonic()
        body = guest.request('/admin/network/wan/apply', {'token': guest.token, 'action': 'save', **good, 'slid': slid})[1]
        answers.append((slid, re.search(r'class="alert-message (success|error)">([^<]*)<', body)[2], round(time.monotonic()-start, 1)))
    threads = []
    for gap, slid in (0, 'one'), (.5, 'two'), (.3, 'two'):
        time.sleep(gap)
        threads.append(threading.Thread(target=send, args=(slid,)))
        threads[-1].start()
    for thread in threads:
        thread.join()
    settled()
    # On a loaded computer the last one can wait for the whole 10 seconds. Then it has to say that nothing was saved.
    late = [answer for answer in answers if 'still working on another change' in answer[1] and answer[2] >= 10]
    kept = [answer for answer in answers if answer[1] in ('Data saved. Connecting with it now.', 'Data saved.')]
    assert len(late) <= 1 and len(kept) + len(late) == 3 and 'two' in [answer[0] for answer in kept], answers
    assert [line.split()[0] for line in guest.orders()[count:]] == ['laser-off', 'laser-on']*((len(guest.orders()) - count)//2)
    assert guest.orders()[-1].split()[-1] == password('two')
    say(f'three presses in a row were done one after the other, in {[answer[2] for answer in answers]} seconds')

    # The program that works is killed between "off" and "on".
    count = len(guest.orders())
    sender = threading.Thread(target=lambda: guest.leave(3, 'wan', 'save', **good))
    guest.ok('touch /tmp/pon0/pause-off')
    sender.start()
    try:
        guest.until('[ -e /tmp/pon0/paused-off ] && kill -9 $(pgrep -f /www/cgi-bin/luci)', 30)
        assert guest.orders()[count:] == ['laser-off']
        guest.ok('[ ! -e /tmp/pon0/lit ]')
    finally:
        guest.ok('rm -f /tmp/pon0/pause-off /tmp/pon0/paused-off')
        sender.join()
    guest.until(ONLINE, 120)
    assert guest.orders()[-1].startswith('laser-on')
    say('killed in the middle, the service turned the laser on again')

    assert guest.press('wan', 'save', **{**good, 'slid': KEY})[0]
    settled()


def scenes(folder, vlan):
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    chip = flash.read_bytes()
    say = lambda text: print(f'[{vlan or "untagged"}] {text}', flush=True)
    service = f'untagged=0 vlans={vlan}' if vlan else 'untagged=1 vlans=-'
    rank = ' priority=5' if vlan else ''
    # What the kernel of the PC says about the priority of a VLAN device.
    marked = "grep -q 'EGRESS priority mappings: 0:4 1:4 2:4 ' /proc/net/vlan/pon0.100"

    guest = Guest(initrd, flash)
    try:
        assert guest.ok('uf-settings status').startswith('settings=v1 state=empty generation=0 ')
        assert guest.run('[ -e /tmp/uf-ipoe ] || [ -e /tmp/uf-pppoe/login ]')[0] == 1
        # The first order meets a chip that does not answer, the next one works.
        guest.until('[ -e /tmp/pon0/lit ] && grep -q " state=r" /tmp/pon0/uf_fiber', 40)
        assert guest.orders() == ['laser-on vlan=0'] * 2
        guest.sign_in()
        page = guest.page('wan')
        assert 'Laser</strong><span>On</span>' in page and 'Nothing saved' in page and 'Not set up yet' in page
        assert '02:00:00:00:00:01' in page and '/admin/network/ipoe' not in page
        assert guest.request('/admin/network/ipoe')[0] in (403, 404)
        assert guest.press('wan', 'laser-off') == (False, 'Invalid option.') and 'value="laser-o' not in page
        say('first power-on: the laser turned on by itself, at the second try, without saved data')
        # Whatever ended the line, the router closes it and tries again.
        for state in 'ended', 'stuck':
            # The provider answers first, so that nothing else writes the state.
            guest.until('grep -q state=running /tmp/pon0/uf_fiber', 20)
            # The service waits until the page has been read.
            guest.ok("kill -STOP $(pgrep -f /usr/libexec/uf-laser)")
            guest.ok(f"rm /tmp/pon0/orders; sed 's/state=[a-z]*/state={state}/' /tmp/pon0/uf_fiber > /tmp/pon0/new; "
                     "mv /tmp/pon0/new /tmp/pon0/uf_fiber")
            assert 'again automatically' in guest.page('wan')
            guest.ok("kill -CONT $(pgrep -f /usr/libexec/uf-laser)")
            guest.until('[ "$(wc -l < /tmp/pon0/orders)" = 2 ]', 40)
            assert guest.orders() == ['laser-off', 'laser-on vlan=0']
        guest.ok('sleep 12')
        assert len(guest.orders()) == 2
        say('a line that ended came back by itself, and one that works is left alone')
        guest.ok('rm -f /tmp/pon0/orders /tmp/pon0/generation /tmp/pon0/stubborn')

        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        good = saved(guest, vlan)
        for broken in ({'user': 'with space'}, {'secret': ''}, {'vid': '4084'}, {'vid': '0'}, {'access': 'x'},
                       {'slid': 'elevenchars'}, {'slid': 'a b'}, {'priority': '8'}, {'priority': 'x'},
                       {'label': 'a\tb'}, {'label': 'x'*81}):
            assert not guest.press('wan', 'save', **{**good, **broken})[0], broken
        assert guest.ok('uf-settings status').split()[-2:] == ['login=0', 'vlan=none']
        guest.ok(': > /tmp/pon0/service')		# The operator grants nothing until the pages have been read
        assert guest.press('wan', 'save', **good) == (True, 'Data saved. Connecting with it now.')
        guest.until(WAITING, 30)
        page = guest.page('wan')
        assert ('PPPoE, VLAN 600, with GPON password' if vlan else 'PPPoE, automatic VLAN, with GPON password') in page
        assert 'Waiting for the first GPON authorization' in page
        assert re.search('<input id="slid" name="slid" maxlength="20" [^>]* autocomplete="off" autocapitalize="none" spellcheck="false" '
                         f'placeholder="Only if the provider gave you one" value="{re.escape(KEY)}">', page)
        for name in ('wan', 'gpon'):
            shown = guest.page(name)
            assert all(f'<dd>{value}</dd>' in shown for value in (SERIAL, MAC, KEY)), shown
            assert USER not in shown and SECRET not in shown
        assert f'value="{SERIAL}"' in shown and f'value="{MAC}"' in shown
        assert guest.orders() == ['laser-off', ORDER.format(f'{vlan}{rank}')]
        no_leaks(guest)
        say('data saved, the laser on with it, the client waits')

        guest.ok(f"echo '{service}' > /tmp/pon0/service")
        provider(guest, vlan)
        # The start-up could not read the flash. The service reads it again.
        guest.until('grep -q " state=r" /tmp/pon0/uf_fiber', 10)
        guest.ok("cd /tmp/pon0; rm -f orders lit grant; echo unavailable > /tmp/uf-saved; sed 's/state=[a-z]*/state=off/' uf_fiber > new; mv new uf_fiber")
        guest.until('[ -s /tmp/pon0/orders ]', 40)
        assert guest.orders() == [ORDER.format(f'{vlan}{rank}')]
        guest.until(ONLINE, 90)
        page = guest.page('wan')
        assert 'Registered with the OLT' in page and 'PPPoE connected' in page
        # The clock's client waits for the internet, and stays.
        assert guest.ok("ps w | grep -c '[n]tpd -n -p a.st1.ntp.br '").strip() == '1'
        # The client holds its VLAN up. The panel's list must still name it.
        # This board has no record of received VLANs, so choose the manual list.
        assert guest.press('gpon', 'vlans', policy='manual')[0]
        guest.until('[ "$(cat /tmp/uf-luci/active)" = 600 ]', 20)
        assert '<strong>600' in guest.page('gpon')
        extra = {'policy': 'manual', 'vid0': '100', 'name0': 'TV <b>', 'priority0': '4'}
        for broken in ({'vid0': '4084'}, {'vid0': ''}, {'vid0': '1 2'}, {'priority0': '8'}, {'vid1': '100'}, {'policy': 'x'},
                       {'name0': 'a\nb'}, *([{'vid0': '600'}] if vlan else [])):
            assert not guest.press('gpon', 'vlans', **{**extra, **broken})[0], broken
        assert guest.press('gpon', 'vlans', **extra)[0]
        guest.until('[ "$(cat /tmp/uf-luci/active)" = "600 100" ] && ' + marked, 20)
        page = guest.page('gpon')
        assert '<strong>600' in page and ', 100 (TV <b>)</strong>' in page and 'name="name0" maxlength="20" ' in page
        assert 'TV <b>' not in guest.request('/admin/network/gpon')[1]
        assert ('600 (Fibra ç)' in page) == bool(vlan) and re.search(
            r'name="priority0">\s*(<option value="[0-3]">[^<]*</option>)+<option value="4" selected>', page), page
        # Wrong data must not cost the connection.
        assert not guest.press('wan', 'save', **{**good, 'vid': '0'})[0]
        assert guest.orders() == [ORDER.format(f'{vlan}{rank}')] and guest.run(ONLINE)[0] == 0
        # The other page names the reason of the last stop.
        guest.ok('cp /tmp/pon0/onu_guard /tmp/pon0/kept')
        for cause, text in (('burst', 'Laser burst alarm'), ('disabled', 'ONU blocked by the provider'),
                            ('deactivated', 'ONU deactivated by the provider')):
            guest.ok(f"echo 'guard=running last={cause} phase=5 trips=1' > /tmp/pon0/onu_guard")
            assert text + ' · O5 · Total 1' in guest.page('gpon')
        guest.ok('mv /tmp/pon0/kept /tmp/pon0/onu_guard')
        ask(guest, 'forward', 'peer: forward ok')
        ask(guest, 'intrude', 'peer: intrusion blocked')
        say('registered, PPPoE connected, NAT checked, intrusion blocked')

        # Thousands of packets each way, over the fast path. It must not
        # outlive a supervisor that hangs, and the service must go on after.
        fast = "nft list flowtables | grep -q 'flowtable fast'"
        ask(guest, 'load', 'peer: load ok')
        guest.ok(fast)
        owner = ("for p in $(ls /proc | grep '^[0-9]'); do tr '\\0' ' ' < /proc/$p/cmdline 2>/dev/null | "
                 "grep -q '^/bin/sh /usr/bin/uf-ipoe ' && ! tr '\\0' ' ' < /proc/$(awk '/^PPid/ {print $2}' /proc/$p/status)"
                 "/cmdline | grep -q '^/bin/sh /usr/bin/uf-ipoe ' && kill -%s $p; done; true")
        guest.ok(owner % 'STOP')
        guest.until('! ' + fast, 40)
        guest.ok(owner % 'CONT')
        guest.until(ONLINE + ' && nft list set ip uf_ipoe live | grep -q ppp-wan', 40)
        ask(guest, 'forward', 'peer: forward ok', 2)
        guest.until(fast, 10)
        say('fast path carried the load, closed by itself behind a hung supervisor and came back')

        # The driver can keep its records busy for a moment. Nobody notices.
        calls = guest.ok('pidof pppd')
        guest.ok('touch /tmp/busy; sleep 2; rm /tmp/busy; sleep 5')
        assert guest.ok('pidof pppd') == calls and guest.run(ONLINE)[0] == 0
        assert guest.run('ip -6 addr show dev ppp-wan | grep -q inet6')[0] == 1
        say('a busy driver does not end the connection, and the operator gets no IPv6')

        # The operator drops the ONU, then takes it back with a new grant.
        guest.ok("cd /tmp/pon0; mv onu_binding kept; echo binding=unavailable > onu_binding")
        guest.until(OFFLINE, 60)
        guest.ok("cd /tmp/pon0; sed 's/generation=1 /generation=2 /' kept > new; mv new onu_binding")
        guest.until(ONLINE, 90)
        ask(guest, 'forward', 'peer: forward ok', 3)
        say('connected again after a new registration, without anyone')

        # Even a client that dies in service comes back by itself.
        guest.ok("for p in $(ls /proc | grep '^[0-9]'); do tr '\\0' ' ' < /proc/$p/cmdline 2>/dev/null | "
                 "grep -q '^/bin/sh /usr/bin/uf-ipoe ' && kill $p; done; true")
        guest.until(OFFLINE, 60)
        guest.until(ONLINE, 120)
        say('the client returned after its own end')

        # One that cannot clean up leaves its work to the next.
        before = guest.ok('cat /tmp/uf-ipoe/pid').strip()
        guest.ok(owner % 'KILL')
        guest.until(f'[ -s /tmp/uf-ipoe/pid ] && [ "$(cat /tmp/uf-ipoe/pid)" != {before} ] && ' + ONLINE, 120)
        assert guest.ok('pidof pppd | wc -w').strip() == '1'
        ask(guest, 'forward', 'peer: forward ok', 4)
        say('a killed client left nothing in the way of the next one')

        assert guest.ok('tail -n 1 /tmp/peer') != 'peer: client closed the session\n'
        guest.ok(': > /tmp/pon0/service')
        assert guest.press('wan', 'save', **good)[0]
        # The goodbye left while the line was still up.
        assert guest.ok('tail -n 1 /tmp/peer') == 'peer: client closed the session\n'
        guest.until(OFFLINE, 60)
        guest.ok('rm -f /tmp/pon0/orders')
        guest.shutdown()
    finally:
        guest.close()

    now = flash.read_bytes()
    assert now[:board.SLOTS] == chip[:board.SLOTS] and now[END:] == chip[END:]
    guest = Guest(initrd, flash)
    try:
        guest.until(WAITING, 60)
        assert guest.ok('cat /tmp/pon0/address') == MAC + '\n' and guest.run('[ -e /tmp/pon0/stubborn ]')[0] == 1
        guest.ok(f"echo '{service}' > /tmp/pon0/service")
        provider(guest, vlan)
        guest.until(ONLINE, 90)
        assert set(guest.orders()) == {ORDER.format(f'{vlan}{rank}')}
        no_leaks(guest)
        guest.sign_in()
        guest.until('[ "$(cat /tmp/uf-luci/active)" = "600 100" ] && ' + marked, 20)
        page = guest.page('wan')
        assert ('value="Fibra ç"' in page) == ('<option value="5" selected>' in page) == bool(vlan)
        say('second power-on: laser on and connected with the saved data, without anyone')

        dropped(guest, vlan, say)

        # The wrong service must be explained, and never dialed. One button
        # saves, turns the laser off and on, and connects again.
        assert guest.press('wan', 'save', access='pppoe', vid='700', user='', secret='') == \
            (True, 'Data saved. Connecting with it now.')
        # Both empty: the saved login stays.
        assert guest.ok('uf-settings get user; uf-settings get secret') == f'{USER}\n{SECRET}\n'
        assert guest.orders()[-2:] == ['laser-off', ORDER.format(f'700{rank}')]
        guest.until(OFFLINE, 60)
        guest.until("grep -q state=5 /tmp/pon0/onu_binding", 30)
        # The page reads several records, and the last can come a moment later.
        for _ in range(10):
            page = guest.page('wan')
            if 'The provider did not deliver VLAN 700' in page:
                break
        else:
            raise AssertionError(page[page.find('<dl>'):page.find('</dl>')])
        assert guest.run(OFFLINE)[0] == 0
        say('a VLAN outside the grant is explained and never dialed')

        assert guest.press('wan', 'save', access='dhcp', vid=str(vlan or ''), user='', secret='', slid='')[0]
        assert guest.ok('uf-settings status').split()[-3:] == ['slid=0', 'login=0', f'vlan={vlan or "untagged"}']
        page = guest.page('wan')
        assert 'DHCP, ' in page and 'no GPON password' in page and KEY not in page
        assert guest.ok('tail -n 1 /tmp/pon0/orders') == f'laser-on vlan={vlan}{rank}\n'
        guest.until(f"grep -q ' phase=discover$' {STATE}", 40)
        assert 'Requesting IPv4 by DHCP' in guest.page('wan')
        assert guest.press('wan', 'erase') == (True, 'Provider details erased.')
        guest.until('[ ! -e /tmp/uf-ipoe ]', 60)
        store = flash.read_bytes()[board.SLOTS:END]
        assert not any(v.encode() in store for v in (USER, SECRET, KEY.encode().hex())) and SERIAL.encode() in store
        assert 'Nothing saved' in guest.page('wan') and guest.orders()[-2:] == ['laser-off', 'laser-on vlan=0']
        say('provider without login, then everything of the operator erased from both blocks')

        # Also when the browser leaves at once.
        assert guest.press('wan', 'save', **saved(guest, vlan))[0]
        guest.leave(1, 'wan', 'erase')
        guest.until("uf-settings status | grep -q 'login=0'", 40)
        guest.until("tail -n 1 /tmp/pon0/orders | grep -q '^laser-on vlan=0$'", 60)
        store = flash.read_bytes()[board.SLOTS:END]
        assert not any(v.encode() in store for v in (USER, SECRET, KEY.encode().hex())) and SERIAL.encode() in store
        say('erased from both blocks although the browser left')
    finally:
        guest.close()


def lan_scenes(folder):
    """Forwarded ports, paused devices, name servers, addresses and the backup, with packets of the operator."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[lan] {text}', flush=True)
    station = '020000000064'		# The peer's own at 192.168.58.100
    fast = "nft list flowtables | grep -q 'flowtable fast'"
    counts = {}
    timeless = lambda text: re.sub('(?m)^saved=.*\n', '', text)	# A restore is a save of its own time

    def visit(port, tcp, udp):
        """Someone outside uses a port: the one that the device saw, and the datagrams that came back."""
        counts[port] = counts.get(port, 0) + 1
        ask(guest, f'visit {port}', f'peer: visit {port} ', counts[port])
        line = guest.ok(f"grep 'peer: visit {port} ' /tmp/peer | tail -n 1").strip()
        assert line == f'peer: visit {port} tcp={tcp} udp={udp}', line

    def until_rules(text, there=True):
        guest.until(('' if there else '! ') + f"nft list table ip uf_ipoe | grep -q '{text}'", 15)

    def backup(action, **fields):
        guest.page('wan')
        return guest.request('/admin/system/backup/apply', {'token': guest.token, 'action': action, **fields})

    def start():
        guest.ok("echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)

    rule = dict(old='', name='Web', protocol='b', outside='8080', address='192.168.58.100', inside='80')
    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        start()
        guest.until(ONLINE, 120)
        calls = guest.ok('pidof pppd')
        guest.until(fast, 20)
        visit(8080, 0, 0)
        for wrong in ({'address': '192.168.58.1'}, {'address': '192.168.58.255'}, {'address': '192.168.58.0'}):
            assert not guest.press('forwards', 'forward', **{**rule, **wrong})[0], wrong
        assert guest.press('forwards', 'forward', **rule)[0]
        assert guest.press('forwards', 'forward', **{**rule, 'outside': '443', 'inside': '443', 'protocol': 't'})[0]
        until_rules('dport 8080')
        for _ in range(2):
            visit(8080, 80, 10)
        visit(8081, 0, 0)
        visit(443, 443, 0)
        guest.until(fast, 10)
        # A whole new connection of the station still works, with its MSS.
        ask(guest, 'forward', 'peer: forward ok')
        page = guest.page('forwards')
        assert '100.64.7.20' in page and 'CGNAT' in page
        say('a port opens on the page and leads to one device, by TCP with the right MSS and by UDP')

        # The probes also try the panel, the station and spoofed sources.
        guest.ok("echo intrude > /tmp/command")
        guest.until("grep -q 'peer: intrusion' /tmp/peer", 20)
        assert guest.press('forwards', 'remove', rule='t443')[0]
        until_rules('dport 443', False)
        visit(443, 0, 0)
        ask(guest, 'intrude', 'peer: intrusion blocked')
        say('the panel and everything without a rule stay closed')

        owner = ("for p in $(ls /proc | grep '^[0-9]'); do tr '\\0' ' ' < /proc/$p/cmdline 2>/dev/null | "
                 "grep -q '^/bin/sh /usr/bin/uf-ipoe ' && ! tr '\\0' ' ' < /proc/$(awk '/^PPid/ {print $2}' /proc/$p/status)"
                 "/cmdline | grep -q '^/bin/sh /usr/bin/uf-ipoe ' && kill -%s $p; done; true")
        guest.ok(owner % 'STOP')
        guest.until('! ' + fast, 40)
        visit(8080, 0, 0)
        guest.ok(owner % 'CONT')
        guest.until(ONLINE + ' && nft list set ip uf_ipoe live | grep -q ppp-wan', 40)
        # The peer ends a session that goes silent for long, so count again.
        guest.until(fast, 20)
        until_rules('dport 8080')
        visit(8080, 80, 10)
        say('without its owner the port closes with everything else, and it comes back')

        calls = guest.ok('pidof pppd')
        assert guest.press('devices', 'pause', mac=station)[0]
        until_rules('elements = { 02:00:00:00:00:64 }')
        visit(8080, 0, 0)
        ask(guest, 'forward', 'peer: forward none')
        assert guest.request('/admin/network/devices')[0] == 200
        assert guest.press('devices', 'resume', mac=station)[0]
        until_rules('elements = { 02:00:00:00:00:64 }', False)
        visit(8080, 80, 10)
        ask(guest, 'forward', 'peer: forward ok', 2)
        say('a paused device loses the internet at once, both ways, and gets it back')

        # The board has no operator's clock, so say that it came and move it.
        day = {f'day{i}': '1' for i in range(7)}
        assert guest.press('devices', 'device', mac=station, name='Sala ç', address='192.168.58.100', **{'from': '22:00', 'to': '06:00'}, **day)[0]
        guest.ok("rm -f /tmp/uf-clock; date -s '2026-12-20 23:00:00'; sleep 40", 60)
        visit(8080, 80, 10)
        guest.ok('touch /tmp/uf-clock')
        guest.until("nft list set ip uf_ipoe quiet | grep -q 02:00", 45)
        visit(8080, 0, 0)
        guest.ok("date -s '2026-12-21 06:00:00'")
        guest.until("! nft list set ip uf_ipoe quiet | grep -q 02:00", 45)
        visit(8080, 80, 10)
        assert guest.ok('date +%z') == '-0300\n'
        say('daily hours follow the clock of the router over midnight, and only once it is set')

        assert guest.ok('cat /tmp/uf-router/hosts') == '02:00:00:00:00:64,192.168.58.100\n'
        guest.ok("tr '\\0' '\\n' < /proc/$(pidof dnsmasq)/cmdline | grep -Fxq -- --dhcp-hostsfile=/tmp/uf-router/hosts")
        assert 'Sala ç' in guest.page('devices') and 'Sala ç' in guest.page('forwards')
        assert guest.press('devices', 'dns', servers='cloudflare')[0]
        guest.until("grep -Fxq '6,1.1.1.1,1.0.0.1' /tmp/uf-router/options", 15)
        assert guest.press('devices', 'dns', servers='provider')[0]
        guest.until(ONLINE, 15)
        assert guest.press('devices', 'dns', servers='own', dns1='9.9.9.9')[0]
        assert guest.ok('pidof pppd') == calls
        say('fixed address and name servers handed over, in the same session')

        assert guest.press('forwards', 'remove', rule='b8080')[0]
        until_rules('dport 8080', False)
        visit(8080, 0, 0)
        assert guest.press('forwards', 'forward', **rule)[0]
        until_rules('dport 8080')
        visit(8080, 80, 10)
        assert guest.ok('pidof pppd') == calls
        say('a removed rule also stops the conversation that was open')

        assert 'does not match' in backup('download', password='wrong')[1]
        status, text = backup('download', password='lab-only')
        assert status == 200 and guest.headers['Cache-Control'] == 'no-store' and 'attachment' in guest.headers['Content-Disposition']
        assert f'user={USER}\n' in text and f'secret={SECRET}\n' in text and 'dns=9.9.9.9\n' in text
        before = guest.ok('uf-settings get all')
        assert text.split('\n', 1)[1].split('sha256=')[0] == before
        assert not guest.press('forwards', 'forward', **{**rule, 'outside': '0'})[0]
        assert guest.press('forwards', 'remove', rule='b8080')[0] and guest.press('devices', 'forget', mac=station)[0]
        assert guest.press('gpon', 'vlans', policy='manual', vid0='100', name0='TV', priority0='4')[0]
        changed = guest.ok('uf-settings get all')
        # The seal is right here, but the flash's own parser refuses a value.
        bad = text.split('sha256=')[0].replace('dns=9.9.9.9', 'dns=127.0.0.1')
        assert 'Nothing was changed' in backup('restore', file=f'{bad}sha256={hashlib.sha256(bad.encode()).hexdigest()}\n', sure='yes')[1]
        assert guest.ok('uf-settings get all') == changed != before
        assert 'Settings restored' in backup('restore', file=text.replace('\n', '\r\n'), sure='yes')[1]
        assert timeless(guest.ok('uf-settings get all')) == timeless(before)
        no_leaks(guest)
        guest.shutdown()
        say('the backup holds everything, and goes back whole or not at all')
    finally:
        guest.close()

    counts.clear()
    guest = Guest(initrd, flash)
    try:
        start()
        guest.until("grep -Fxq '6,9.9.9.9' /tmp/uf-router/options", 120)
        until_rules('dport 8080')
        visit(8080, 80, 10)
        assert timeless(guest.ok('uf-settings get all')) == timeless(before)
        assert guest.ok('cat /tmp/uf-router/hosts') == '02:00:00:00:00:64,192.168.58.100\n'
        say('second power-on: ports, addresses and name servers are back by themselves')
    finally:
        guest.close()


def lock_scenes(folder):
    """What keeps strangers out at home: guesses at the panel's password get slower, and the Wi-Fi speaks WPA3."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[lock] {text}', flush=True)
    guest = Radios(initrd, flash)

    def attempt(password, cookie=''):
        kept, guest.cookie = guest.cookie, cookie
        try:
            status, body = guest.request('/admin/network/wan', {'luci_username': 'admin', 'luci_password': password})
            return status, 'Too many wrong passwords' in body
        finally:
            guest.cookie = kept

    def join(station, key, *more):
        guest.ok(f"printf 'network={{\\nssid=\"Casa\"\\npsk=\"{key}\"\\n{''.join(line + chr(92) + 'n' for line in more)}}}\\n' > /tmp/{station}.conf; "
                 f"ip link set {station} up; wpa_supplicant -D nl80211 -i {station} -c /tmp/{station}.conf > /tmp/{station}.log 2>&1 & echo $! > /tmp/{station}.pid")

    joined = lambda station: f"iw dev {station} station dump | grep -q 'authorized:.*yes'"
    leave = lambda *stations: [guest.ok(f'kill $(cat /tmp/{station}.pid); sleep 1; ip link set {station} down') for station in stations]
    named = '[ "$(ubus -t 3 call hostapd.phy0-ap0 get_status | jsonfilter -e @.ssid)" = Casa ]'
    speaks = lambda *names: ' && '.join([named] + [f"grep -q '^wpa_key_mgmt=.*{name}' /var/run/hostapd-phy0.conf" for name in names])
    try:
        guest.sign_in()
        owner = guest.cookie
        assert [attempt('wrong') for _ in range(5)] == [(403, False)]*5
        assert attempt('wrong') == attempt('lab-only') == (403, True)
        # The other way in never looks at a password without a session.
        order = json.dumps({'jsonrpc': '2.0', 'id': 1, 'method': 'call', 'params': [
            '0'*32, 'session', 'login', {'username': 'admin', 'password': 'lab-only'}]})
        kept, guest.cookie = guest.cookie, ''
        status, body = guest.send('/ubus', order, 'application/json')
        guest.cookie = kept
        assert 'ubus_rpc_session' not in body and '-32002' in body, (status, body)
        # The owner goes on, and can also sign in again.
        assert guest.request('/admin/network/wan')[0] == 200
        guest.ok("ubus call session destroy '{\"ubus_rpc_session\":\"%s\"}'" % owner.split('=')[1])
        assert guest.request('/admin/network/wan')[0] == 403
        assert attempt('lab-only', owner)[0] == 302
        guest.cookie = guest.headers['Set-Cookie'].split(';')[0]
        time.sleep(6)
        assert attempt('lab-only')[0] == 302
        assert 'Wrong passwords since the router started: 5.' in guest.request('/admin/system/admin')[1]
        say('guesses have to wait, and the owner does not')

        wifi(guest, 'Wi-Fi: on')
        sae = 'key_mgmt=SAE', 'ieee80211w=2'
        assert guest.press('wifi', 'home', name='Casa', password='home pass 1', kind='both')[0]
        guest.until(speaks('WPA-PSK', 'SAE'), 60)
        join('wlan1', 'home pass 1', 'key_mgmt=WPA-PSK', 'ieee80211w=0')
        join('wlan2', 'home pass 1', *sae)
        guest.until(joined('wlan1') + ' && ' + joined('wlan2'), 60)
        assert guest.run("iw dev wlan2 station dump | grep -q 'MFP:.*yes'")[0] == 0 and guest.run("iw dev wlan1 station dump | grep -q 'MFP:.*yes'")[0] == 1
        say('an old and a new device join the same network, the new one with WPA3')
        leave('wlan1', 'wlan2')

        assert guest.press('wifi', 'home', name='Casa', password='', kind='wpa3')[0]
        guest.until(speaks('SAE') + " && ! grep -q '^wpa_key_mgmt=.*PSK' /var/run/hostapd-phy0.conf", 60)
        join('wlan1', 'home pass 1', 'key_mgmt=WPA-PSK', 'ieee80211w=1')
        join('wlan2', 'home pass 1', *sae)
        join('wlan3', 'other pass 1', *sae)
        guest.until(joined('wlan2'), 60)
        time.sleep(10)
        for station in 'wlan1', 'wlan3':
            assert guest.run(joined(station))[0] == 1, station
        assert 'home pass 1' not in guest.ok('logread; ps w')
        say('with WPA3 only, neither WPA2 nor a wrong password gets in')
        no_leaks(guest)
    finally:
        guest.close()


def guard_scenes(folder):
    """The protections for the home with a second device on the cable, which misbehaves in every way that they know."""
    def more():
        files = contents()
        files['usr/bin/station'] = stat.S_IFREG | 0o755, (board.VM/'station').read_bytes(), None
        return files

    initrd, flash = board.archive(folder, more), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[guard] {text}', flush=True)
    good, new, own, away = '020000000064', '020000000065', '192.168.58.110', '203.0.113.7'
    count = lambda name, family='ip': int(re.search('packets ([0-9]+)', guest.ok(f'nft list counter {family} uf_guard {name}'))[1])
    choose = lambda letters: guest.press('security', 'guard', **{f'guard-{letter}': '1' for letter in letters})
    station = lambda *words: guest.ok(f"station client0 {' '.join(map(str, words))}", 40).strip()
    online = lambda: station('echo', own, away, router) == 'ok'
    cut = lambda: any(not online() or guest.run("sleep 1") is None for _ in range(10))	# A conversation in the fast path takes a few seconds
    working = lambda: 'are not working now' not in guest.page('security')

    def start(servers='203.0.113.53,203.0.113.54'):
        guest.ok("ip link set client0 address 02:00:00:00:00:65; echo 8 > /proc/sys/net/ipv4/conf/client0/arp_ignore; "
                 "echo 1 > /proc/sys/net/ipv6/conf/client0/disable_ipv6; echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)
        guest.until(ONLINE.replace('203.0.113.53,203.0.113.54', servers), 120)
        return guest.ok('cat /sys/class/net/br-lan/address').strip()

    def echoes(there):
        """The steady exchange of the good device, which runs in the fast path."""
        for _ in range(15):
            guest.ok('echo tally > /tmp/command; sleep 1')
            if (int(re.findall('echoes=([0-9]+)', guest.ok('cat /tmp/peer'))[-1]) > 0) == there:
                return
        raise AssertionError(('silent', 'still talking')[not there])

    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        router = start()
        assert guest.ok('nft list tables | grep uf_guard') == 'table ip uf_guard\ntable ip6 uf_guard\ntable bridge uf_guard\n' and working()
        ask(guest, 'forward', 'peer: forward ok')
        assert online() and count('posing', 'bridge') == count('ports') == count('flood') == 0
        station('pose', '192.168.58.1', '192.168.58.100')
        assert count('posing', 'bridge') == 5
        station('pose', own, '192.168.58.100')
        assert count('posing', 'bridge') == 5
        for port in 445, 23, 25:
            before = count('ports')
            station('try', own, away, router, port)
            assert count('ports') > before, port
        before = count('refused')
        ask(guest, 'intrude', 'peer: intrusion blocked')
        assert count('refused') > before
        say('without any choice nobody poses as the router, and the ways out of viruses are closed')

        station('storm', own, away, router, 5000)
        entries = int(guest.ok('cat /proc/sys/net/netfilter/nf_conntrack_count'))
        assert count('flood') > 2000 and entries < 2500, (count('flood'), entries)
        ask(guest, 'forward', 'peer: forward ok', 2)
        say(f'5000 connections at once left {entries}, and the other device did not notice')

        # A virus that spreads, and someone who looks through the home.
        station('spread', own, '203.0.114.1', router, 22, 90)
        station('look', own, '192.168.58.2', 40)
        assert 'Caught now' not in guest.page('security')
        station('spread', own, '203.0.114.100', router, 22, 100)
        station('look', own, '192.168.58.42', 60)
        body = guest.page('security')
        assert 'at port 22. It may have a virus.' in body and 'Looked for all devices at home.' in body and count('spread') > 0, body
        before = count('spread')
        station('try', own, away, router, 22)
        assert count('spread') > before and online()
        ask(guest, 'forward', 'peer: forward ok', 3)
        assert guest.press('security', 'release', who='shut/02:00:00:00:00:65/22')[0]
        before = count('spread')
        station('try', own, away, router, 22)
        assert count('spread') == before and 'at port 22. It may' not in guest.page('security')
        say('a device that calls address after address loses that port, the owner sees it by name and lets it go')

        # A network of criminals. The provider here has no list to fetch, so one is there already.
        assert guest.run('for word in head tail wc wget awk; do command -v $word || exit 1; done')[0] == 0
        guest.ok("mkdir -p /etc/uf-drop; { echo '# (c) 1797953204'; echo 203.0.113.0/29; echo '# end'; } > /etc/uf-drop/4; "
                 "{ echo '# (c) 1797953204'; echo 2a00:1234::/32; echo '# end'; } > /etc/uf-drop/6; date +%s > /etc/uf-drop/at")
        assert choose('bfgilps')[0] and cut() and count('bad') > 0
        guest.until('pidof uf-drop', 10)
        assert '2 networks, list of 2026-12-22.' in guest.page('security') and working()
        assert choose('fgilps')[0] and online() and guest.run('pidof uf-drop')[0]
        say('a dangerous network is out of reach while the owner wants it')

        calls = guest.ok('pidof pppd')
        assert choose('aflp') == (True, 'Protections saved. Your devices stay allowed. The next new one has to wait for you.')
        guest.until('nft list set ip uf_guard known | grep -q 02:00:00:00:00:65', 10)
        assert online() and good in guest.ok('uf-settings get known') and new in guest.ok('uf-settings get known')
        ask(guest, 'forward', 'peer: forward ok', 4)
        assert guest.press('devices', 'forget', mac=new)[0]
        assert cut() and count('strangers') > 0 and 'Waits for you' in guest.page('devices')
        assert station('arp', own, '192.168.58.1') == router
        ask(guest, 'forward', 'peer: forward ok', 5)
        assert guest.press('devices', 'allow', mac=new)[0] and online()
        assert 'Waits for you' not in guest.page('devices')
        say('a new device stays at home until it is allowed, and nobody who was here lost anything')

        guest.ok('echo stream > /tmp/command; sleep 3')
        guest.until("grep -q OFFLOAD /proc/net/nf_conntrack || nft list flowtables | grep -q 'flowtable fast'", 20)
        echoes(True)
        assert guest.press('devices', 'forget', mac=good)[0]
        echoes(False)
        assert guest.press('devices', 'allow', mac=good)[0]
        echoes(True)
        guest.ok('echo quiet > /tmp/command')
        say('without its permission also the conversation in the fast path ends')

        assert choose('adflp')[0] is False
        assert guest.press('devices', 'dns', servers='safe')[0]
        assert choose('abdflp')[0]
        assert cut() and choose('adflp')[0]
        before = count('names')
        station('try', own, '8.8.8.8', router, 53)
        middle = count('names')
        station('try', own, '8.8.8.8', router, 853)
        assert before < middle < count('names') and online()
        done = guest.press('devices', 'forget', mac=new)
        assert done[0] and cut(), (done, guest.run('uf-settings get known; uf-settings get guard; cat /tmp/uf-router/guard; nft list set ip uf_guard known; grep 58.110 /proc/net/nf_conntrack')[1])
        assert guest.ok('pidof pppd') == calls and working()
        no_leaks(guest)
        guest.shutdown()
        say('with chosen name servers the others are out of reach, all in the same session')
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        router = start('1.1.1.2,1.0.0.2')
        guest.sign_in()
        assert working() and not online()
        ask(guest, 'forward', 'peer: forward ok')
        before = count('names')
        station('try', own, '8.8.8.8', router, 53)
        assert guest.ok('uf-settings get guard') == 'adflp\n' and new not in guest.ok('uf-settings get known')
        guest.ok('nft delete table bridge uf_guard')
        assert not working()
        assert choose('fgilps')[0] and working() and online()
        assert guest.run('uf-settings get guard; uf-settings get known')[1] == ''
        say('second power-on: everything is as it was left, and the usual choices leave nothing behind')
    finally:
        guest.close()


def open_scenes(folder):
    """What comes in from outside: floods, scanners, the ports of the owner, and what a protocol or UPnP opened."""
    def more():
        files = contents()
        files['usr/bin/station'] = stat.S_IFREG | 0o755, (board.VM/'station').read_bytes(), None
        return files

    initrd, flash = board.archive(folder, more), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[open] {text}', flush=True)
    own, server, friend, public = '192.168.58.110', '203.0.113.8', '203.0.113.20', '100.64.7.20'
    count = lambda name: int(re.search('packets ([0-9]+)', guest.ok(f'nft list counter ip uf_guard {name}'))[1])
    choose = lambda letters: guest.press('security', 'guard', **{f'guard-{letter}': '1' for letter in letters})
    station = lambda *words: guest.ok(f"station client0 {' '.join(map(str, words))}", 40).strip()
    call = lambda port, source=friend, order='call': station(order, 'isp0.600', own, source, public, wan, port)
    through = lambda kind, *more: station(kind, 'isp0.600', own, server, router, *more)

    def soon(ask, wanted):
        """The rules follow a change within a few seconds."""
        for _ in range(10):
            if (got := ask()) == wanted:
                return
            guest.ok('sleep 1')
        raise AssertionError((got, wanted))

    def start():
        guest.ok("ip link set client0 address 02:00:00:00:00:65; echo 8 > /proc/sys/net/ipv4/conf/client0/arp_ignore; "
                 "echo 1 > /proc/sys/net/ipv6/conf/client0/disable_ipv6; echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)
        guest.until(ONLINE, 120)
        return guest.ok('cat /sys/class/net/br-lan/address').strip(), guest.ok('cat /sys/class/net/pon0.600/address').strip()

    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        router, wan = start()
        assert guest.ok('cat /proc/sys/net/ipv4/tcp_syncookies /proc/sys/net/netfilter/nf_conntrack_tcp_timeout_syn_recv') == '1\n30\n'
        assert guest.run('pidof uf-upnp')[0] and call(5000) == 'closed' and station('upnp', own, '192.168.58.1', router, 5000) == 'silent'
        assert guest.press('forwards', 'forward', old='', name='Game', protocol='t', outside='5000', address=own, inside='')[0]
        soon(lambda: call(5000), 'open')
        assert call(5001) == 'closed' and count('refused') > 0
        call(5000, order='crowd')
        came = 2000-count('knocks')
        entries = int(guest.ok('cat /proc/sys/net/netfilter/nf_conntrack_count'))
        assert 250 <= came <= 900 and entries < 1500, (came, entries)
        soon(lambda: call(5000), 'open')
        ask(guest, 'forward', 'peer: forward ok')
        say(f'{came} of 2000 SYNs with invented addresses reached the open port, and the way in works on')
        assert call(5000, source='203.0.113.66', order='scan') == 'closed' and count('scans') > 0
        assert call(5000, source='203.0.113.66') == 'closed' and call(5000) == 'open'
        say('a scanner is shut out, and a friend is not')

        assert through('pptp', 4010) == 'open'
        assert through('ftp', 4011) == through('tftp', 4012) == 'closed'
        assert choose('fgilpstx')[0]
        got = through('ftp', 4013), through('tftp', 4014), through('ftp', 445), through('ftp', 22)
        assert got == ('open', 'open', 'closed', 'closed'), got
        assert choose('flps')[0] and through('ftp', 4015) == through('tftp', 4016) == 'closed' and through('pptp', 4017) != 'open'
        assert choose('fgilps')[0] and through('pptp', 4018) == 'open'
        say('PPTP works for two devices at one server, FTP and TFTP only after the choice, and never below port 1024')

        assert choose('fgilpsu')[0]
        guest.until('pidof uf-upnp', 10)
        assert guest.ok("sed -n 's/^Uid:.//p' /proc/$(pidof uf-upnp)/status").split()[0] == '65534'
        wish = lambda port: station('upnp', own, '192.168.58.1', router, port)
        assert wish(6000) == 'open' and wish(80) == 'error 606' and wish(5000) == 'error 718'
        soon(lambda: call(6000), 'open')
        assert call(6001) == 'closed' and call(5000) == 'open'
        assert 'Opened by devices' in guest.page('forwards') and '6000 · TCP' in guest.page('forwards')
        guest.ok('kill -9 $(pidof uf-upnp)')
        soon(lambda: guest.run('pidof uf-upnp && ! grep -q 6000 /tmp/uf-router/upnp')[0], 0)
        soon(lambda: call(6000), 'closed')
        assert wish(6000) == 'open'
        soon(lambda: call(6000), 'open')
        assert choose('fgilps')[0] and guest.run('pidof uf-upnp || ls /tmp/uf-router/upnp')[0]
        soon(lambda: call(6000), 'closed')
        assert call(5000) == 'open' and 'Opened by devices' not in guest.page('forwards')
        say('a device opens a port for itself, and it closes with the program and with the choice')
        assert choose('fgpsux')[0]
        no_leaks(guest)
        guest.shutdown()
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        router, wan = start()
        assert guest.ok('uf-settings get guard') == 'fgpsux\n'
        guest.until('pidof uf-upnp', 10)
        soon(lambda: call(5000), 'open')
        assert call(6000) == 'closed' and through('ftp', 4019) == 'open' and station('upnp', own, '192.168.58.1', router, 6000) == 'open'
        soon(lambda: call(6000), 'open')
        say('second power-on: the choices are back, and the ports of devices are not until they ask again')
    finally:
        guest.close()


def six_state(phase):
    return f"grep -qx 'six=v1 phase={phase}' /tmp/uf-six/state"


class Six(Guest):
    """A board whose provider and station also speak IPv6, see peer_six.h."""
    def begin(self, kind, plain=0):
        self.counts, self.good = {}, saved(self, 600)
        # Both ends share the kernel of the board, which must not answer for them.
        self.ok("for i in isp0 client0; do echo 1 > /proc/sys/net/ipv6/conf/$i/disable_ipv6; done; echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(self, 600)
        self.ok(f'echo 1 > /proc/sys/net/ipv6/conf/isp0.600/disable_ipv6; echo six {kind} > /tmp/command; echo plain {plain} > /tmp/command')

    def probe(self, order):
        """What one order of the station gives back."""
        self.counts[order] = self.counts.get(order, 0) + 1
        ask(self, order, f'peer: {order} ', self.counts[order])
        return self.heard(order).removeprefix(f'peer: {order} ')

    def heard(self, what):
        return self.ok(f"grep 'peer: {what} ' /tmp/peer | tail -n 1").strip()

    def advert(self, text):
        """The router announces itself again when a device asks."""
        for _ in range(6):
            before = int(self.ok("wc -l < /tmp/peer"))
            self.ok('echo solicit > /tmp/command; sleep 4')
            fresh = self.ok(f"sed -n '{before+1},$p' /tmp/peer | grep 'peer: advert ' | tail -n 1")
            if re.fullmatch('peer: advert ' + text, fresh.strip()):
                return
        raise AssertionError(self.heard('advert'))

    def save(self, **fields):
        result = self.press('wan', 'save', **{**self.good, **fields})
        assert result == (True, 'Data saved. Connecting with it now.'), result

    def closed(self):
        assert self.probe('forward6') == NOTHING
        self.ok('! ip -6 addr show dev br-lan | grep -q global && ! ip -6 route | grep -q ^default')
        assert self.ok('cat /proc/sys/net/ipv6/conf/br-lan/force_forwarding') == '0\n'


NOTHING = 'tcp=0/0 mss=0 udp=0/0 error=0 foreign=0'
WORKS = 'tcp=3/3 mss=1432 udp=10/10 error=0 foreign=0'
ANY = WORKS.replace('1432', '14(32|40)')		# Without PPPoE
PLAIN = "ip -4 addr show dev pon0.600 | grep -q 'inet 100.64.7.20/'"


def six_scenes(folder):
    """IPv6 for the LAN: off, on, attacked, paused, and with every part of it broken."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[six] {text}', flush=True)
    guest = Six(initrd, flash)
    try:
        guest.sign_in()
        guest.begin(1)
        guest.save()
        guest.until(ONLINE, 120)
        assert '<dt>IPv6</dt><dd>Off</dd>' in guest.page('wan')
        guest.ok("! pidof odhcp6c odhcpd && ! grep -q ppp-wan /proc/net/if_inet6 && nft list table ip6 uf_six | grep -q 'policy drop'")
        guest.closed()
        say('off by default: no program, no address, and the firewall is there')

        assert guest.press('wan', 'save', **{**guest.good, 'six': 'x'}) == (False, 'Invalid option.')
        guest.save(six='on')
        guest.until(ONLINE, 120)
        guest.until(six_state('active'), 60)
        assert '<dt>IPv6</dt><dd>On</dd>' in guest.page('wan')
        guest.advert('life=900 flags=00 (mtu=1492 )?20010db800070100/64[+]1800[+]3600( mtu=1492)?')
        assert guest.probe('forward6') == WORKS
        assert guest.ok('cat /proc/sys/net/ipv6/conf/all/forwarding /proc/sys/net/ipv6/conf/default/forwarding /proc/sys/net/ipv4/ip_forward') == '0\n0\n0\n'
        guest.ok("nft list flowtables | grep -q 'table ip6 uf_six' && ip -6 route | grep -q '^unreachable 2001:db8:7:100::/56'")
        ask(guest, 'forward', 'peer: forward ok')
        say('on from the page: the station gets its prefix and uses the internet both ways')

        ask(guest, 'intrude6', 'peer: intrusion6')
        ask(guest, 'intrude', 'peer: intrusion ')
        guest.ok("grep -q 'peer: intrusion6 blocked' /tmp/peer && grep -q 'peer: intrusion blocked' /tmp/peer")
        assert guest.probe('stale6') == 'tcp=0/0 mss=0 udp=0/0 error=0 foreign=0'
        say('nobody outside gets in, and nothing leaves with a foreign address')

        calls = guest.ok('pidof pppd')
        assert guest.press('devices', 'pause', mac='020000000064')[0]
        guest.until("nft list set ip6 uf_six still | grep -q 02:00:00:00:00:64", 15)
        assert guest.probe('forward6') == NOTHING
        assert guest.press('devices', 'resume', mac='020000000064')[0]
        guest.until("! nft list set ip6 uf_six still | grep -q 02:00:00:00:00:64", 15)
        assert guest.probe('forward6') == WORKS
        say('a paused device loses IPv6 too, also on the connection that was open')

        # "active" stands there until the service has noticed. It opens from the address to the news, so wait for its end.
        turns = lambda: int(guest.run("logread | grep -c 'uf-six: IPv6 is on[.]'")[1])
        again = lambda before: guest.until(f"[ $(logread | grep -c 'uf-six: IPv6 is on[.]') -gt {before} ] && " + six_state('active'), 90)
        before = turns()
        guest.ok("ip -6 addr flush dev br-lan scope global")
        again(before)
        guest.ok('ip -6 addr show dev br-lan | grep -q 2001:db8:7:100::1/64')
        assert guest.probe('forward6') == WORKS
        for victim in 'odhcpd', 'odhcp6c':
            old, before = guest.ok(f'pidof {victim}').strip(), turns()
            guest.ok(f'kill -9 {old}')
            guest.until(f'new=$(pidof {victim}) && [ "$new" != {old} ] && ' + six_state('active'), 90)
            if victim == 'odhcp6c':
                again(before)		# Without its client the prefix goes, and comes back with the next one
            assert guest.probe('forward6') == WORKS
        before = turns()
        guest.ok("kill -9 $(pgrep -f '/usr/libexec/uf-six run')")
        again(before)
        guest.until("[ \"$(pgrep -f '/usr/libexec/uf-six run' | wc -l)\" = 1 ] && [ \"$(pidof odhcpd | wc -w)\" = 1 ] && " + six_state('active'), 90)
        assert guest.probe('forward6') == WORKS
        assert guest.ok('pidof pppd') == calls
        say('each part of it can die and comes back, and the connection never notices')

        no_leaks(guest)
    finally:
        guest.close()


def six_change_scenes(folder):
    """Another prefix, a provider without one and a provider without IPv6."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[six-change] {text}', flush=True)
    guest = Six(initrd, flash)
    try:
        guest.sign_in()
        guest.begin(1)
        guest.save(six='on')
        guest.until(ONLINE + ' && ' + six_state('active'), 150)
        guest.advert('life=900 .*20010db800070100/64.*')
        guest.ok('echo six 3 > /tmp/command')
        assert guest.request('/admin/status/connection/apply', {'token': guest.token, 'action': 'reconnect'})[0] == 200
        guest.until(ONLINE + " && ip -6 addr show dev br-lan | grep -q 2001:db8:9:140::1/64", 120)
        guest.advert('life=900 .*20010db800090140/64[+]1800[+]3600.*')
        assert '20010db800070100/64+0+' in guest.heard('advert')
        assert guest.probe('forward6') == WORKS
        say('another prefix after a reconnection, and the old one is taken back')

        for kind in 2, 0:
            guest.ok(f'echo six {kind} > /tmp/command')
            guest.request('/admin/status/connection/apply', {'token': guest.token, 'action': 'reconnect'})
            # The last session can still be there for a moment, in the same state.
            for _ in range(30):
                guest.until(ONLINE + ' && ' + six_state('none'), 150)
                if 'the provider does not deliver it' in guest.page('wan'):
                    break
                guest.ok('sleep 1')
            else:
                raise AssertionError(kind)
            guest.advert('life=0 .*')
            guest.closed()
            ask(guest, 'forward', 'peer: forward ok', 2 - kind // 2)
        say('a provider without a prefix, or without IPv6 at all, costs nothing')

        no_leaks(guest)
    finally:
        guest.close()


def six_plain_scenes(folder):
    """The same without PPPoE, over a power cut."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[six-plain] {text}', flush=True)
    guest = Six(initrd, flash)
    try:
        guest.sign_in()
        guest.begin(1, 1)
        guest.save(access='dhcp', user='', secret='', six='on')
        guest.until(PLAIN + ' && ' + six_state('active'), 150)
        guest.advert('life=900 .*20010db800070100/64.*')
        assert re.fullmatch(ANY, guest.probe('forward6'))
        ask(guest, 'intrude6', 'peer: intrusion6')
        guest.ok("! grep 'peer: intrusion6 answered' /tmp/peer")
        guest.shutdown()
        say('the same without PPPoE')
    finally:
        guest.close()

    guest = Six(initrd, flash)
    try:
        # This time the address stands alone and the gateway is outside.
        guest.begin(3, 2)
        guest.until(six_state('active'), 150)
        guest.ok(PLAIN[:-1] + f"32 ' && ip -4 route | grep -q '^default via 100.64.0.1 dev pon0.600 .*onlink' && grep -q ' phase=active$' {STATE}")
        guest.advert('life=900 .*20010db800090140/64[+]1800[+]3600.*')
        assert '20010db800070100/64+0+' in guest.heard('advert')
        assert re.fullmatch(ANY, guest.probe('forward6'))
        guest.sign_in()
        guest.save(access='dhcp', user='', secret='', six='')
        guest.until(PLAIN, 120)
        guest.until("! pidof odhcpd && ! grep -q pon0 /proc/net/if_inet6", 30)
        assert ' life=0 ' in guest.heard('advert')
        assert guest.probe('forward6') == NOTHING
        no_leaks(guest)
        say('after a power cut the old prefix is taken back, and off is off again')
    finally:
        guest.close()


class Radios(Guest):
    kernel = ' mac80211_hwsim.radios=4'		# The router's and three stations


def guest_scenes(folder):
    """The guest network with real stations, WPA2 and the image's own hostapd, dnsmasq and rules."""
    def more():
        files = contents()
        files['usr/bin/station'] = stat.S_IFREG | 0o755, (board.VM/'station').read_bytes(), None
        return files

    initrd, flash = board.archive(folder, more), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[guest] {text}', flush=True)
    fast = "nft list flowtables | grep -q 'flowtable fast'"
    home, phone, tablet = 'wlan1', 'wlan2', 'wlan3'
    up = '[ -e /sys/class/net/br-guest/brif/phy0-ap1 ]'
    word = 'guest pass 1'
    page = lambda action, **fields: guest.press('wifi', action, **fields)
    opened = "nft list set ip uf_ipoe guests | grep -q br-guest"

    def join(station, name, key):
        guest.ok(f"echo 8 > /proc/sys/net/ipv4/conf/{station}/arp_ignore; echo 1 > /proc/sys/net/ipv6/conf/{station}/disable_ipv6; "
                 f"printf 'network={{\\nssid=\"{name}\"\\npsk=\"{key}\"\\n}}\\n' > /tmp/{station}.conf; ip link set {station} up; "
                 f"wpa_supplicant -D nl80211 -i {station} -c /tmp/{station}.conf > /tmp/{station}.log 2>&1 &")
        joined(station)

    def joined(station, there=True):
        guest.until(('' if there else '! ') + f"iw dev {station} station dump | grep -q 'authorized:.*yes'", 60)

    def station(who, *words):
        return guest.ok(f"station {who} {' '.join(map(str, words))}", 40).strip()

    def online(who):
        """Like a real device, it asks for its gateway before it sends something."""
        own, router = ('192.168.58.110', '192.168.58.1') if who == home else ('192.168.59.101', '192.168.59.1')
        mac = station(who, 'arp', own, router)
        assert mac != 'none', who
        return station(who, 'echo', own, '203.0.113.7', mac) == 'ok'

    def start():
        guest.ok("echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)

    def apart():
        """Nothing but the internet for a guest, and no guest for anyone at home or outside."""
        router = guest.ok('cat /sys/class/net/br-guest/address').strip()
        lan = guest.ok('cat /sys/class/net/br-lan/address').strip()
        others = {who: guest.ok(f'cat /sys/class/net/{who}/address').strip() for who in (home, tablet)}
        assert station(phone, 'arp', '192.168.59.101', '192.168.59.1') == router
        for target in '192.168.59.1', '192.168.58.1', '100.64.7.20', '192.168.58.100', '192.168.58.110':
            for port in 443, 80, 22, 53:
                assert station(phone, 'try', '192.168.59.101', target, router, port) == 'none', (target, port)
        for target in '192.168.58.1', '192.168.58.100', '192.168.58.110', '192.168.59.102':
            assert station(phone, 'arp', '192.168.59.101', target) == 'none', target
        # Straight to the other station's MAC address, and to everyone.
        guest.ok(f'(station {tablet} hear 9000 > /tmp/heard) & (station {home} hear 9000 > /tmp/heard.home) & sleep 1')
        assert station(phone, 'try', '192.168.59.101', '192.168.59.102', others[tablet]) == 'none'
        assert station(phone, 'arp', '192.168.59.101', '192.168.59.102') == 'none'
        guest.until('[ -s /tmp/heard ] && [ -s /tmp/heard.home ]', 20)
        assert guest.ok('cat /tmp/heard').strip() == 'own=0 all=0'
        assert station(home, 'try', '192.168.58.110', '192.168.59.101', lan) == 'none'

    guest = Radios(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on')
        guest.sign_in()
        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        start()
        guest.until(ONLINE, 120)
        guest.until(fast, 20)
        calls = guest.ok('pidof pppd')
        assert page('home', name='Casa', password='home pass 1')[0]
        guest.until('[ "$(ubus -t 3 call hostapd.phy0-ap0 get_status | jsonfilter -e @.ssid)" = Casa ]', 60)
        join(home, 'Casa', 'home pass 1')
        assert station(home, 'dhcp').startswith('offer=192.168.58.') and guest.run('[ -e /sys/class/net/br-guest ]')[0] == 1
        assert online(home)
        # A phone slept until the router forgot its MAC address, and goes on with an old connection.
        guest.ok('ip neigh flush dev br-lan')
        router = guest.ok('cat /sys/class/net/br-lan/address').strip()
        assert [station(home, 'echo', '192.168.58.110', '203.0.113.7', router) for i in range(3)] == ['ok']*3
        say('home network renamed on the page, a station joins it and reaches the internet, also after a sleep')

        assert page('guest', name='Visitors', password=word, hours='')[0]
        guest.until(up, 60)
        guest.until(opened, 30)
        joined(home)
        for who in phone, tablet:
            join(who, 'Visitors', word)
        lease = station(phone, 'dhcp')
        assert re.fullmatch(r'offer=192\.168\.59\.1\d\d router=192\.168\.59\.1 dns=2', lease), lease
        assert station(home, 'dhcp').startswith('offer=192.168.58.')
        apart()
        assert online(phone)
        assert online(home)
        ask(guest, 'forward', 'peer: forward ok')
        ask(guest, 'intrude', 'peer: intrusion blocked')
        assert guest.ok('pidof pppd') == calls and guest.run(fast)[0] == 0
        assert guest.ok("cat /proc/sys/net/ipv6/conf/br-guest/disable_ipv6; ip -6 addr show dev br-guest | wc -l") == '1\n0\n'
        assert int(guest.ok('cat /sys/class/net/phy0-ap1/address')[:2], 16) & 3 == 2
        assert 'label success">On<' in guest.page('wifi')
        say(f'guests join with their own password, get {lease}, reach the internet and nothing else')

        # Without the rules of uf-wifi a guest gets nothing, until they are back.
        guest.ok("kill -STOP $(pgrep -f '/usr/libexec/uf-wifi run'); nft delete table ip uf_guest")
        guest.until(f'! {opened}', 45)		# It looks twice a minute
        assert not online(phone)
        assert online(home)
        guest.ok("kill -CONT $(pgrep -f '/usr/libexec/uf-wifi run')")
        guest.until(opened, 40)
        assert online(phone)
        say('without its firewall the guest network has no internet, and the home network does not notice')

        owner = ("for p in $(ls /proc | grep '^[0-9]'); do tr '\\0' ' ' < /proc/$p/cmdline 2>/dev/null | "
                 "grep -q '^/bin/sh /usr/bin/uf-ipoe ' && ! tr '\\0' ' ' < /proc/$(awk '/^PPid/ {print $2}' /proc/$p/status)"
                 "/cmdline | grep -q '^/bin/sh /usr/bin/uf-ipoe ' && kill -%s $p; done; true")
        guest.ok(owner % 'STOP')
        guest.until('! ' + fast, 40)
        assert not online(phone)
        guest.ok(owner % 'CONT')
        guest.until(ONLINE + ' && nft list set ip uf_ipoe live | grep -q ppp-wan && ' + opened, 60)
        assert online(phone)
        say('when the permission expires guests lose the internet too, and get it back with it')

        mac = guest.ok(f'cat /sys/class/net/{phone}/address').strip()
        assert guest.press('devices', 'pause', mac=mac.replace(':', ''))[0]
        guest.until(f"nft list set ip uf_ipoe quiet | grep -q {mac}", 15)
        assert not online(phone)
        assert guest.press('devices', 'resume', mac=mac.replace(':', ''))[0]
        guest.until(f"! nft list set ip uf_ipoe quiet | grep -q {mac}", 15)
        assert online(phone)
        no_leaks(guest)
        assert word not in guest.ok('logread; ps w')
        say('a guest can be paused like a device at home')
        guest.shutdown()
    finally:
        guest.close()

    guest = Radios(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on, with your settings')
        start()
        guest.until(ONLINE + ' && ' + up + ' && ' + opened, 150)
        for who in phone, tablet:
            join(who, 'Visitors', word)
        join(home, 'Casa', 'home pass 1')
        assert station(phone, 'dhcp').startswith('offer=192.168.59.')
        apart()
        assert online(phone)
        say('second power-on: the guest network is back by itself, still apart')
        guest.sign_in()
        # The radio looks around, and the page says what it found.
        guest.page('wifi')
        status, body = guest.request('/admin/network/wifi/apply', {'token': guest.token, 'action': 'scan'})
        assert status == 200 and re.search('<strong>(Stay on channel|Channel) (1|6|11)', body), body
        assert page('channel', channel='6')[0]
        guest.until(f"iw dev {phone} link | grep -q 'freq: 2437' && iw dev {home} link | grep -q 'freq: 2437'", 90)
        joined(phone)
        say('channel looked for and changed, and the stations followed')

        # The browser leaves during a search and during a save.
        called = lambda name: guest.until(f'[ "$(ubus -t 3 call hostapd.phy0-ap0 get_status | jsonfilter -e @.ssid)" = "{name}" ]', 90)
        guest.leave(1, 'wifi', 'scan')
        joined(home)
        guest.leave(1, 'wifi', 'home', name='Casa 2', password='')
        called('Casa 2')
        assert guest.run("uf-settings get wireless | ucode -e 'print(b64dec(trim(require(\"fs\").stdin.read(\"all\"))))' | grep -q \"'Casa 2'\"")[0] == 0
        assert page('home', name='Oops', password='')[0]
        called('Oops')
        # The name of before is in the flash again, and the other one on the air. No save may mix them.
        def undo():
            seen = re.search('name="seen" value="([0-9]+)"', guest.request('/admin/system/backup')[1])[1]
            status, body = guest.request('/admin/system/backup/apply', {'token': guest.token, 'action': 'undo', 'sure': 'yes', 'seen': seen})
            assert status == 200 and 'from before the last save are back' in html.unescape(body), body
        undo()
        for name in 'Oops', 'Other':
            good, text = page('home', name=name, password='')
            assert not good and 'needs a restart first' in text, text
        called('Oops')
        undo()
        assert page('home', name='Casa', password='')[0]
        called('Casa')
        joined(home)
        joined(phone)
        say('a search and a save went on without their browser, and an undone name has to wait for the restart')

        bss = '[ -e /sys/class/net/phy0-ap0 ]'
        at = lambda text: guest.ok(f"date -s '2026-12-{text}'")
        at('21 21:50:00')
        guest.ok('touch /tmp/uf-clock')
        assert page('hours', **{'from': '22:00', 'to': '06:00'}, **{f'day{i}': '1' for i in range(7)})[0]
        guest.until('grep -q ^out /tmp/uf-wifi/hours', 30)
        at('21 22:00:00')
        guest.until('! ' + bss, 45)
        guest.until('[ ! -e /sys/class/net/br-guest ]', 30)
        joined(home, False)
        assert 'Off by hours' in guest.page('wifi') and guest.run(ONLINE)[0] == 0
        # Other settings may change meanwhile, over the cable. The radio stays off.
        assert page('home', name='Casa 2', password='')[0]
        guest.ok('sleep 25', 40)
        assert guest.run(bss)[0] == 1 and 'Off by hours' in guest.page('wifi')
        assert page('home', name='Casa', password='')[0]
        assert page('wake')[0]
        guest.until(bss + ' && ' + up, 60)
        joined(home)
        joined(phone)
        guest.until(opened, 45)
        assert online(phone)
        assert 'stays on this time' in guest.page('wifi')
        at('22 06:00:00')
        guest.until('grep -q ^out /tmp/uf-wifi/hours', 30)
        at('22 22:00:00')
        guest.until('! ' + bss, 45)
        at('23 06:00:00')
        guest.until(bss + ' && ' + up, 60)
        joined(home)
        joined(phone)
        say('off at its hours and back after them or with the button, and other changes do not start it')

        assert page('guest-off')[0]
        guest.until('[ ! -e /sys/class/net/br-guest ]', 60)
        joined(phone, False)
        joined(home)
        assert guest.run('pgrep -f options-guest')[0] == 1 and guest.run(ONLINE)[0] == 0
        assert station(home, 'dhcp').startswith('offer=192.168.58.')
        say('turned off on the page, its name, bridge and address server are gone')
        guest.page('wan')
        status, body = guest.request('/admin/system/reboot/apply', {'token': guest.token, 'action': 'plan', 'on': '1', 'at': '04:00',
                                                                   **{f'day{i}': '1' for i in range(7)}})
        assert status == 200 and guest.ok('uf-settings get restart') == '7f0400\n', body
        guest.shutdown()
    finally:
        guest.close()

    guest = Radios(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on, with your settings')
        def started(hour, minute):
            """Set the clock as if this start had been at that time."""
            age = int(float(guest.ok('cut -d " " -f 1 /proc/uptime')))
            guest.ok(f"date -s \"@$(($(date -d '2026-12-23 {hour:02}:{minute:02}:20' +%s) + {age}))\"")
        # Somebody restarted it at the scheduled minute and wants the Wi-Fi.
        started(4, 0)
        guest.ok('test ! -e /tmp/uf-restart.boot')
        guest.ok('touch /tmp/uf-clock')
        guest.until('grep -q ^skip /tmp/uf-wifi/hours', 45)
        guest.ok('sleep 25', 40)
        assert guest.run(bss)[0] == 0
        # Same time, with a request from the previous boot. The system
        # scenario below checks the actual handoff through flash.
        guest.ok("echo 7f0400 $(date -d '2026-12-23 04:00:00' +%s) > /tmp/uf-restart.boot && rm /tmp/uf-wifi/hours")
        guest.until('grep -q ^off /tmp/uf-wifi/hours && ! ' + bss, 60)
        guest.sign_in()
        assert 'Off by hours' in guest.page('wifi')
        at('23 06:00:00')
        guest.until(bss, 60)
        say('after the planned restart the hours without Wi-Fi go on, and after a restart by somebody it stays on')
    finally:
        guest.close()


def pages(menu):
    """Address and drawing of every page in the menu."""
    for path, entry in menu.items():
        action = entry.get('action', {})
        if action.get('type') in ('view', 'template') and '*' not in path:
            yield path, action


def wifi(guest, answer):
    guest.until("! grep -q starting /tmp/uf-start", 90)
    assert guest.ok('cat /tmp/uf-start') == answer + '\n', guest.run('cat /tmp/uf-start.log')


def panel_scenes(folder):
    """The standard pages, their permissions, and what survives a power cut."""
    files, menu = contents(), json.loads((OPENWRT/'panel/menu.json').read_text())
    initrd, flash = board.archive(folder, lambda: files), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[panel] {text}', flush=True)
    ssid = '[ "$(ubus -t 3 call hostapd.phy0-ap0 get_status | jsonfilter -e @.ssid)" = "%s" ]'
    stored = lambda field: f'[ -n "$(uf-settings get {field} 2>/dev/null)" ]'
    refused = 'Access denied'
    look = '''ucode -e 'print(b64dec(trim(require("fs").popen("uf-settings get luci").read("all"))))' '''

    guest = Guest(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on')
        guest.ok(ssid % 'UFiber-AP')
        for name, method, values in (('uci', 'get', {'config': 'wireless'}), ('file', 'read', {'path': '/etc/config/rpcd'}),
                                     ('session', 'login', {'username': 'admin', 'password': 'lab-only'}), ('uf-panel', 'summary', {}),
                                     ('system', 'board', {}), ('system', 'reboot', {})):
            assert guest.ubus(name, method, signed=False, **values)[0] == refused, name
        for path, action in pages(menu):
            assert guest.request('/' + path)[0] == 403, path
        assert guest.send('/cgi-bin/cgi-exec', 'sessionid=' + '0' * 32 + '&command=/bin/dmesg%20-r')[0] == 403
        assert guest.request('/admin/network/wan?luci_username=admin&luci_password=lab-only')[0] == 403
        guest.sign_in()
        say('Wi-Fi up with the original name, and nothing answers without signing in')

        for path, action in pages(menu):
            status, body = guest.request('/' + path)
            assert status == 200, (path, status)
            if action['type'] == 'view':
                script = f'www/luci-static/resources/view/{action["path"]}.js'
                assert f"'{action['path']}'" in body or f'"{action["path"]}"' in body, path
                assert script in files, script
        guest.until("[ $(head -c 21 /www/cgi-bin/luci | tail -c 3) = ucb ]", 60)	# the pages above ran from the sources or from this
        assert guest.request('/admin/network/wan')[0] == 200
        code, summary = guest.ubus('uf-panel', 'summary')
        assert code == 0 and summary['headline'] in guest.request('/admin/network/wan')[1], (code, summary)
        assert '<html lang="en"' in guest.request('/admin/status/overview')[1]
        for name, method, values in (
                ('system', 'board', {}), ('system', 'info', {}), ('luci', 'getUnixtime', {}), ('luci', 'getTimezones', {}),
                ('luci', 'getProcessList', {}), ('luci', 'getRealtimeStats', {'mode': 'load'}), ('luci-rpc', 'getDHCPLeases', {}),
                ('luci-rpc', 'getNetworkDevices', {}), ('luci-rpc', 'getWirelessDevices', {}), ('luci-rpc', 'getHostHints', {}),
                ('network.interface', 'dump', {}), ('rc', 'list', {}), ('log', 'read', {'lines': 5, 'stream': False}),
                ('iwinfo', 'info', {'device': 'phy0-ap0'}), ('uci', 'get', {'config': 'wireless'})):
            assert guest.ubus(name, method, **values)[0] == 0, (name, method, guest.ubus(name, method, **values))
        say('every page of the menu opens, with its data and in English')

        guest.until("[ -e /tmp/pon0/lit ] && ! ps w | grep -v uf-extra | grep -q '[/]usr/bin/ucode'", 40)
        before = guest.orders()
        for name, method, values in (
                ('uci', 'set', {'config': 'network', 'section': 'lan', 'values': {'ipaddr': '10.0.0.1'}}),
                ('uci', 'set', {'config': 'rpcd', 'section': '@login[0]', 'values': {'password': 'x'}}),
                ('uci', 'get', {'config': 'rpcd'}), ('rc', 'init', {'name': 'uf-luci', 'action': 'stop'}),
                ('file', 'read', {'path': '/etc/uf-field/passphrase'}), ('file', 'read', {'path': '/etc/config/rpcd'}),
                ('file', 'write', {'path': '/etc/rc.local', 'data': 'x'}),
                ('file', 'exec', {'command': '/usr/bin/uf-settings', 'params': ['get', 'secret']}),
                ('file', 'exec', {'command': '/bin/sh', 'params': ['-c', 'true']}),
                ('file', 'exec', {'command': '/sbin/reboot'}), ('system', 'reboot', {})):
            code = guest.ubus(name, method, **values)[0]
            assert code in (refused, 6), (name, method, values, code)	# 6: permission denied
        assert guest.orders() == before
        say('the LAN address, the services, the passwords and the saved data stay out of reach')

        config = guest.ubus('uci', 'get', config='wireless')[1]['values']
        assert set(config) == {'radio0', 'ufiber'}, config
        guest.change('wireless', 'ufiber', ssid='Casa Nova', key='another_test_key')
        guest.until(ssid % 'Casa Nova', 60)
        guest.until(stored('wireless'), 30)
        section = next(name for name, entry in guest.ubus('uci', 'get', config='system')[1]['values'].items()
                       if entry['.type'] == 'system')
        guest.change('system', section, hostname='Sala', zonename='America/Manaus', timezone='<-04>4')
        guest.until('[ "$(cat /proc/sys/kernel/hostname)" = Sala ]', 30)
        guest.until(stored('system'), 30)
        guest.change('luci', 'main', mediaurlbase='/luci-static/bootstrap-dark')
        guest.until(stored('luci'), 30)
        good = dict(current='lab-only', next='new-lab-only', again='new-lab-only')
        for broken in ({'current': 'wrong'}, {'next': 'short', 'again': 'short'}, {'again': 'other-lab-only'}):
            assert not guest.access('password', **{**good, **broken})[0], broken
        assert guest.access('password', **good)[0]
        assert not guest.sign_in_with('lab-only') and guest.sign_in_with('new-lab-only')
        guest.change('luci', 'main', lang='pt_br')
        guest.until(f'{look} | grep -q "lang .pt_br"', 30)
        assert '<html lang="pt-BR"' in guest.request('/admin/network/wan')[1]
        log = guest.ok('logread')
        assert not any(value in log for value in ('another_test_key', 'new-lab-only', '$6$'))
        guest.shutdown()
        say('Wi-Fi, name, clock, look, language and password changed on the pages')
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on, with your settings')
        guest.until(ssid % 'Casa Nova', 30)
        assert guest.ok('cat /proc/sys/kernel/hostname; date +%z') == 'Sala\n-0400\n'
        assert not guest.sign_in_with('lab-only') and guest.sign_in_with('new-lab-only')
        body = guest.request('/admin/network/wan')[1]
        assert 'bootstrap-dark' in body and '<html lang="pt-BR"' in body and 'Dados da operadora' in body, body
        assert guest.ubus('uf-panel', 'summary', lang='pt-br')[1]['steps'][0]['name'] == 'Dados da operadora'
        mine, guest.cookie = guest.cookie, ''
        status, body = guest.request('/admin/network/wan')
        assert status == 403 and '<html lang="pt-BR"' in body and 'Usuário' in body, body
        guest.cookie = mine
        words = re.search(r'src="(/luci-static/resources/uf-pt-br[.]js[?]v=[0-9a-f]+)"', body)[1]
        assert guest.send(words)[1].startswith('window.TR={')
        # Settings that an older image saved do not know the language. The choice comes back all the same.
        guest.ok("cp /etc/config/luci /tmp/image && sed -i /pt_br.*Portug/d /etc/config/luci && ! grep -q Portug /etc/config/luci && /usr/libexec/uf-keep store")
        guest.ok(f'! {look} | grep -q Portug')
        guest.ok('cp /tmp/image /etc/config/luci && /usr/libexec/uf-keep boot && grep -q Portug /etc/config/luci && cmp /etc/config/luci /tmp/uf-keep/luci')
        guest.change('luci', 'main', lang='en')
        assert '<html lang="en"' in guest.request('/admin/network/wan')[1]
        say('all of it is back after a power cut, in the chosen language')

        assert guest.access('erase-all') == (False, 'Tick the confirmation to erase everything.')
        guest.ok(stored('panel'))
        assert guest.access('erase-all', sure='yes')[0]
        store = flash.read_bytes()[board.SLOTS:board.SLOTS + 0x20000]
        assert b'$6$' not in store and b'wireless=' not in store
        guest.shutdown()
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        wifi(guest, 'Wi-Fi: on')
        guest.ok(ssid % 'UFiber-AP')
        guest.sign_in()
        assert '<html lang="en"' in guest.request('/admin/network/wan')[1]
        assert guest.ok('cat /proc/sys/kernel/hostname') == 'UF-WIFI\n'
        say('everything erased: the original name and password are back')
    finally:
        guest.close()


def history_scenes(folder):
    """The Connection page with the real client, pppd and shell of the image."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[history] {text}', flush=True)
    guest = Guest(initrd, flash)

    def events():
        text = guest.ok("ucode -e 'for (let e in require(\"luci.ufevents\").read().list) print(e.code, \" \", join(\" \", e.args), \" x\", e.n, \"\\n\")'")
        return [line.replace(' x1', '') for line in text.splitlines()]

    def expect(*words):
        """These are the newest events, in this order."""
        limit = time.monotonic() + 90
        while (found := events())[-len(words):] != list(words):
            assert time.monotonic() < limit, (words, found, guest.ok('logread | tail -n 20'))
            time.sleep(1)

    def connection(action=None, page='apply'):
        status, body = guest.request('/admin/status/connection' + (f'/{page}' if action else ''),
                                     {'token': guest.token, 'action': action} if action else None)
        assert status == 200, (status, body)
        return html.unescape(body)

    try:
        guest.until('[ -e /tmp/pon0/lit ] && grep -q " state=r" /tmp/pon0/uf_fiber', 40)
        expect('boot ', 'laser refused', 'laser on', 'line up')
        guest.sign_in()
        guest.ok("echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)
        guest.page('wan')
        text = connection('test')
        assert 'Registration · works' in text and 'No provider details are saved.' in text, text
        # A saved VLAN that the provider does not deliver, and the button for the right one.
        assert guest.press('wan', 'save', access='pppoe', vid='100', user=USER, secret=SECRET, slid=KEY)[0]
        guest.until("grep -q state=running /tmp/pon0/uf_fiber && [ ! -e /tmp/pon0/grant ]", 40)
        guest.until("logread | grep -q 'Ineligible or ambiguous\\|Requires a live O5'", 60)
        page = guest.page('wan')
        assert 'did not deliver VLAN 100. It delivered VLAN 600.' in page and '>Use VLAN 600</button>' in page, page
        assert 'VLAN · fails here' in connection('test')
        assert guest.press('wan', 'use-vlan', vid='600')[0]
        guest.until(ONLINE, 90)
        assert guest.ok('uf-settings get vlan; uf-settings get user').split() == ['600', USER]
        found = events()
        assert found[-3:] == ['owner save', 'line up', 'up pppoe 600'] and any(line.startswith('net service') for line in found), found
        say('wrong VLAN told and changed with one button, the login stayed')

        page = guest.page('wan')
        assert 'Internet address: <strong>100.64.7.20</strong>' in page and 'shares this address between customers' in page
        code, sums = guest.ubus('uf-panel', 'traffic')
        assert code == 0 and sums['rx'] > 0 and sums['tx'] > 0 and sums['time'] > 0, sums
        assert guest.ubus('uf-panel', 'traffic', signed=False)[0] != 0
        # Each way in which the server ends a session or refuses one, as pppd tells it.
        for order in ('hangup', 'terminate'):
            ask(guest, order, None)
            guest.until("[ ! -e /sys/class/net/ppp-wan ]", 20)
            guest.until(ONLINE, 60)
            down, up = events()[-2:]
            assert re.fullmatch(r'down ppp \d+', down) and up == 'up pppoe 600', (order, down, up)
            say(f'{order}: {down}')
        ask(guest, 'mute 1', None)
        guest.until("[ ! -e /sys/class/net/ppp-wan ]", 60)
        guest.until("grep -q 'net call 8' /tmp/uf-events/new", 90)
        found = events()
        assert re.fullmatch(r'down ppp \d+', found[-2]) and found[-1] == 'net call 8', found
        assert 'No answer from the PPPoE server' in connection()
        say(f'server that falls silent: {found[-2]}, then {found[-1]}')
        ask(guest, 'mute 0', None)
        ask(guest, 'deny', None)
        guest.until("grep -q ' phase=auth$' " + STATE, 60)
        expect('net call 19')
        assert 'Wrong PPPoE username or password' in connection()
        assert 'Address · fails here' in connection('test')
        ask(guest, 'allow', None)
        assert 'Connecting again.' in connection('reconnect')
        guest.until(ONLINE, 60)
        expect('owner reconnect', 'up pppoe 600')
        before = guest.orders()
        drops = guest.ok("ucode -e 'print(require(\"luci.ufevents\").read().drops)'")
        assert 'Connecting again.' in connection('reconnect')
        guest.until('[ "$(tail -n 1 /tmp/peer)" = "peer: client closed the session" ] || grep -q "closed the session" /tmp/peer', 20)
        guest.until(ONLINE, 60)
        expect('owner reconnect', 'down stop', 'up pppoe 600')
        assert guest.orders() == before and guest.ok("ucode -e 'print(require(\"luci.ufevents\").read().drops)'") == drops
        say('wrong login told, reconnect works, gives the laser no order and counts as no interruption')

        # The driver stops the laser. The client sees it in the same second.
        guest.ok("cd /tmp/pon0; sed -i 's/registration=5/registration=3/' uf_fiber; mv onu_binding kept; echo binding=unavailable > onu_binding; "
                 "sed 's/last=none phase=5 trips=0/last=burst phase=5 trips=1/' onu_guard > new; mv new onu_guard")
        guest.until(OFFLINE, 60)
        found = events()
        assert found[-2:] in (['stop burst 5', 'down light'], ['down light', 'stop burst 5']), found
        guest.ok("cd /tmp/pon0; sed -i 's/registration=3/registration=5/' uf_fiber; sed 's/generation=[0-9]* /generation=99 /' kept > new; mv new onu_binding")
        guest.until(ONLINE, 90)
        expect('line up', 'up pppoe 600')
        text = connection()
        assert 'Laser turned off by its own alarm' in text and 'Connected to the internet for ' in text, text
        say('laser stop, its cause and the way back are in the history')

        # No name server and no web here: the test ends at the names, in time.
        begin = time.monotonic()
        text = connection('test')
        assert 'Address · works' in text and 'Names (DNS) · fails here' in text, text
        assert time.monotonic() - begin < 22 and guest.run('pidof nslookup nc')[0] != 0
        guest.ok(ONLINE)
        say(f'test in steps took {time.monotonic() - begin:.0f} s and left the session alone')

        text = connection('x', 'diagnostics')
        assert guest.headers['Cache-Control'] == 'no-store' and 'attachment' in guest.headers['Content-Disposition']
        assert guest.headers['Content-Type'].startswith('text/plain')
        for value in (USER, SECRET, SERIAL, MAC, KEY, '100.64.7.20', '203.0.113.53', 'a_test_passphrase', guest.token,
                      guest.cookie.partition('=')[2]):
            assert value.lower() not in text.lower(), text
        assert not re.search(r'([0-9a-f]{2}:){5}', text, re.I), text
        for word in ('up pppoe 600', 'onu_guard: guard=', '== Kernel log ==', 'IPv4 lease, default route and DNS installed on ppp-wan',
                     'pon0 ', 'MemAvailable'):
            assert word in text, (word, text)
        print(text) if '-v' in sys.argv else None
        no_leaks(guest)
        say(f'diagnostics of {len(text)} bytes hold nothing private')

        # A full /tmp costs lines of the history, not the connection.
        guest.ok('dd if=/dev/zero of=/tmp/filler bs=64k 2>/dev/null; true', 60)
        assert guest.run('echo x > /tmp/more')[0] != 0
        guest.ok("printf '\\n%s up' 5 >> /tmp/uf-events/new 2>/dev/null; true")
        guest.ok('sleep 15')
        guest.ok(ONLINE)
        guest.ok('rm /tmp/filler /tmp/more')
        assert events()[-1] == 'up pppoe 600'
        guest.ok(ONLINE)
        say('a full memory disk does not end the connection')
    finally:
        guest.close()


def system_scenes(folder):
    """The last save undone, and the restarts: by the button, and at the planned time."""
    initrd, flash = board.archive(folder, contents), folder/'flash'
    new_flash(flash)
    say = lambda text: print(f'[system] {text}', flush=True)
    get = lambda name: guest.run(f'uf-settings get {name} 2>/dev/null')[1].strip()
    notice = 'A restart is needed for a change that you saved.'

    def system(page, action, **fields):
        guest.page('wan')
        status, body = guest.request(f'/admin/system/{page}/apply', {'token': guest.token, 'action': action, **fields})
        assert status == 200, (status, body)
        return html.unescape(body)

    def undo(**fields):
        seen = re.search('name="seen" value="([0-9]+)"', guest.request('/admin/system/backup')[1])
        return system('backup', 'undo', **{'sure': 'yes', 'seen': seen and seen[1] or '0', **fields})

    guest = Guest(initrd, flash)
    try:
        guest.sign_in()
        body = guest.request('/admin/status/overview')[1]
        assert '<h3 class="ic i-form">First steps</h3>' in body and body.count('<li class="idle">') == 4, body
        # Someone is on the network and no page is open.
        guest.ok('rm -rf /tmp/uf-devices; /etc/init.d/rpcd restart')
        guest.until('ping -c 1 -W 1 192.168.58.2 >/dev/null; grep -q . /tmp/uf-devices/seen', 60)
        guest.until('ubus list uf-panel', 30)
        guest.sign_in()
        say('first steps on the overview, and devices are noticed without an open page')

        assert 'There is no earlier save to go back to.' in guest.request('/admin/system/backup')[1]
        assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        # The undo of a login is no erase. A second one brings it back.
        entered = guest.ok('uf-settings get all')
        assert 'Internet password</strong> is removed' in guest.request('/admin/system/backup')[1]
        undo()
        assert get('secret') == '' and 'Internet password</strong> comes back' in guest.request('/admin/system/backup')[1]
        undo()
        assert guest.ok('uf-settings get all') == entered
        guest.ok('rm /tmp/uf-restart.needed')		# The notice of these two
        assert guest.press('devices', 'dns', servers='own', dns1='9.9.9.9')[0]
        guest.until("grep -q '^dns 9.9.9.9' /tmp/uf-router/lan", 15)
        before = guest.ok('uf-settings get all')
        assert 'Name servers</strong> is removed' in guest.request('/admin/system/backup')[1]
        assert 'meantime' in undo(seen='1') and 'Tick' in undo(sure='') and guest.ok('uf-settings get all') == before
        body = undo()
        assert 'The settings from before the last save are back.<' in body and notice not in body, body
        assert get('dns') == '' and get('vlan') == '600' and guest.run('grep -q "^dns 9[.]9[.]9[.]9" /tmp/uf-router/lan')[0] == 1
        # A second time, and the settings of before are there again.
        undo()
        assert guest.ok('uf-settings get all') == before
        assert guest.press('wan', 'save', **{**saved(guest, 600), 'vid': '700'})[0]
        body = undo()
        assert 'after a restart.<' in body and notice in body and get('vlan') == '600' and get('dns') == '9.9.9.9', body
        assert notice in guest.page('devices') and not any(value in body for value in (USER, SECRET))
        # Data of the owner that is erased does not come back.
        assert guest.press('wan', 'erase')[0]
        assert 'There is no earlier save to go back to.' in guest.request('/admin/system/backup')[1] and 'meantime' in undo()
        store = flash.read_bytes()[board.SLOTS:board.SLOTS + 0x20000]
        assert SECRET.encode() not in store and USER.encode() not in store
        assert guest.press('devices', 'dns', servers='provider')[0]
        say('undone and back, at once for the lists and with a notice for the rest, and nothing that was erased')

        guest.ok("echo 'untagged=0 vlans=600' > /tmp/pon0/service")
        provider(guest, 600)
        assert guest.press('wan', 'save', **saved(guest, 600))[0]
        guest.until(ONLINE, 90)
        assert 'Plan saved.' in system('reboot', 'plan', on='1', at='04:00', **{f'day{i}': '1' for i in range(7)})
        assert get('restart') == '7f0400'
        guest.until("pgrep -f 'uf-restart plan 7f0400'", 10)
        kept = guest.ok('uf-settings get all')
        assert guest.ok('tail -n 1 /tmp/peer') != 'peer: client closed the session\n'
        # The flash is in use. The restart waits for it.
        guest.page('wan')
        locked = time.monotonic()
        guest.ok('(flock 7; sleep 25) 7< /dev/mtd1 &')
        # The answer comes before the network goes.
        body = guest.request('/admin/system/reboot/apply', {'token': guest.token, 'action': 'restart'})[1]
        assert 'data-restart="120"' in body and 'about two minutes' in body
        assert time.monotonic() - locked < 20, 'The page took too long to tell something'
        guest.type('tail -n 0 -f /tmp/peer')
        guest.vm.wait(90)
        took = time.monotonic() - locked
        assert took > 24, took
        assert b'\npeer: client closed the session' in guest.log[-20000:], guest.log[-3000:]
        say(f'the page answered, the flash was awaited, the provider heard the goodbye, and the board restarted after {took:.0f} s')
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        assert guest.ok('uf-settings get all') == kept
        guest.until("pgrep -f 'uf-restart plan 7f0400'", 60)
        guest.ok('test ! -e /tmp/uf-restart.boot')
        guest.sign_in()
        assert notice not in guest.page('wan')
        # A pretend age of the board, and the clock of the operator just before the time.
        guest.ok("echo '7000.00 1.00' > /tmp/age; mount -o bind /tmp/age /proc/uptime; date -s '2026-12-21 04:00:00'; touch /tmp/uf-clock")
        guest.ok('sleep 45', 60)
        guest.ok("date -s '2026-12-21 03:59:30'; echo '7300.00 1.00' > /tmp/age")
        begin = time.monotonic()
        guest.vm.wait(120)
        took = time.monotonic() - begin
        assert 25 < took < 80, took
        say('it restarted at the planned time, and not before two hours of running')
    finally:
        guest.close()

    guest = Guest(initrd, flash)
    try:
        assert guest.ok('uf-settings get all') == kept
        guest.sign_in()
        guest.ok("date -s '2026-12-21 04:03:00'; touch /tmp/uf-clock")
        guest.until("grep -q ' restart planned [.]' /tmp/uf-events/new", 45)
        guest.ok('test -s /tmp/uf-restart.boot && test ! -e /overlay/uf-restart.pending')
        assert 'The router restarted at the planned time' in guest.request('/admin/status/connection')[1]
        guest.ok('sleep 40', 60)
        assert 'does not restart by itself' in system('reboot', 'plan') and get('restart') == ''
        guest.until("! pgrep -f 'uf-restart plan'", 10)
        no_leaks(guest)
        say('once is enough, the history says that it was planned, and the plan can be turned off')
    finally:
        guest.close()


if __name__ == '__main__':
    if sys.argv[1:2] in (['panel'], ['lan'], ['history'], ['system'], ['guest'], ['lock'], ['guard'], ['open'], ['six'], ['six-change'], ['six-plain']):
        with TemporaryDirectory() as folder:
            {'panel': panel_scenes, 'lan': lan_scenes, 'history': history_scenes, 'system': system_scenes,
             'guest': guest_scenes, 'lock': lock_scenes, 'guard': guard_scenes, 'open': open_scenes, 'six': six_scenes, 'six-change': six_change_scenes, 'six-plain': six_plain_scenes}[sys.argv[1]](Path(folder))
        sys.exit()
    for vlan in [int(v) for v in sys.argv[1:]] or (600, 0):
        with TemporaryDirectory() as folder:
            scenes(Path(folder), vlan)
    if not sys.argv[1:]:
        for more in panel_scenes, lan_scenes, history_scenes, system_scenes, guest_scenes, lock_scenes, guard_scenes, open_scenes, six_scenes, six_change_scenes, six_plain_scenes:
            with TemporaryDirectory() as folder:
                more(Path(folder))
    print('Fiber image for bank 1 verified on the virtual board.')
