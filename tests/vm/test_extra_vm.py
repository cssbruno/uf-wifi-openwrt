# SPDX-License-Identifier: GPL-2.0-only
"""The options of uf-extra on the virtual board, with devices that have a network of their own.

"tunnels": VPN both ways, names, counting, limits, the smart queue and the jobs that ask a service.
"sockets": the smart home and the other internet connection, then guests with codes and the television.
Every key is made in the guest, and every name and address is invented.
"""
import base64
import json
from pathlib import Path
import html
import re
import stat
import sys
from tempfile import TemporaryDirectory
import time

import test_fiber_bank_vm as fiber
from test_fiber_bank_vm import MAC, ONLINE, SERIAL, Guest, ask, board, provider, saved

OUT = '198.51.100.7'			# A server that only the tunnel or the other connection reaches
DHCP = '''#!/bin/sh
case $1 in
deconfig) ip -4 addr flush dev $interface ;;
bound|renew)
    ip -4 addr flush dev $interface
    ip addr add $ip/$mask dev $interface
    [ -z "$router" ] || ip route replace default via ${router%% *}
    echo "$ip ${router:-none} ${dns:-none}" > /tmp/lease.$interface ;;
esac
'''
DDNS = '''#!/bin/sh
echo "$QUERY_STRING${HTTP_AUTHORIZATION:+ $HTTP_AUTHORIZATION}" >> /tmp/asked
printf 'Status: 200 OK\\r\\nContent-Type: text/plain\\r\\n\\r\\nOK\\n'
'''
# The answer for one name only comes when the test wants it.
LOOKUP = '''#!/bin/sh
[ "$1" = vpn.example ] || exec nslookup -type=a "$1"
[ -e /tmp/known ] && printf 'Name:\\tvpn.example\\nAddress: 192.168.58.50\\n'
'''
SINK = '''#!/bin/sh
cat > /dev/null
printf 'Status: 200 OK\\r\\nContent-Type: text/plain\\r\\n\\r\\nok\\n'
'''


def contents():
    files = fiber.contents()
    script = stat.S_IFREG | 0o755
    def edit(path, *changes):
        mode, body, extra = files[path]
        for before, after in changes:
            assert before in body, (path, before)
            body = body.replace(before, after)
        files[path] = mode, body, extra
    edit('init', (b'ip link add lan3 type dummy', b'pair lan3 home3'), (b'ip link add lan4 type dummy', b'pair lan4 home4'))
    # The services are far away. The server of the first scene answers for them, on the cable of the home.
    server = b'http://192.168.58.50'
    edit('usr/libexec/uf-extra', (b'nslookup -type=a ${name}', b'test-lookup ${name}'), (b'https://small.oisd.nl/dnsmasq2', server + b'/list'), (b'https://www.duckdns.org/update', server + b'/cgi/update'),
         (b'https://dynupdate.no-ip.com/nic/update', server + b'/cgi/update'),
         (b'http://speed.cloudflare.com/__up', server + b'/cgi/sink'), (b'http://speed.cloudflare.com/__down', server + b'/blob'),
         # Its line is the home's own cable.
         (b"net + 'pon0/statistics/' + count_of[way]", b"net + 'br-lan/statistics/' + count_of[way]"))
    for name in 'apart', 'station':
        files['usr/bin/' + name] = script, (board.VM/name).read_bytes(), None
    for name, text in {'test-dhcp': DHCP, 'test-ddns': DDNS, 'test-sink': SINK, 'test-lookup': LOOKUP}.items():
        files['usr/bin/' + name] = script, text.encode(), None
    return files


class Home(Guest):
    def apart(self, name, link):
        """A device with one cable. It has no address yet."""
        self.ok(f'setsid apart keep /tmp/{name}.pid > /dev/null 2>&1 < /dev/null &')
        self.until(f'[ -s /tmp/{name}.pid ]', 10)
        self.ok(f'ip link set {link} down; ip link set {link} netns $(cat /tmp/{name}.pid)')
        self.at(name, 'sh -c "echo 1 > /proc/sys/net/ipv6/conf/all/disable_ipv6"')
        self.at(name, 'ip link set lo up')
        self.at(name, f'ip link set {link} up')

    def at(self, name, command, timeout=30):
        return self.ok(f'apart $(cat /tmp/{name}.pid) {command}', timeout)

    def can(self, name, command, timeout=30):
        return self.run(f'apart $(cat /tmp/{name}.pid) {command} > /dev/null 2>&1', timeout)[0] == 0

    def lease(self, name, link, more=''):
        self.ok(f'rm -f /tmp/lease.{link}')
        self.at(name, f'udhcpc -f -q -n -i {link} -s /usr/bin/test-dhcp -t 8 -T 2 {more} > /dev/null 2>&1', 60)
        return self.ok(f'cat /tmp/lease.{link}').split()

    def serve(self, name):
        """The server that stands for the internet behind the tunnel or the other connection."""
        self.ok('mkdir -p /tmp/www/cgi; dd if=/dev/zero of=/tmp/www/blob bs=1 count=0 seek=100000000 2>/dev/null; echo hello > /tmp/www/hello; '
                'cp /usr/bin/test-ddns /tmp/www/cgi/update; cp /usr/bin/test-sink /tmp/www/cgi/sink; '
                "awk 'BEGIN { print \"# list\"; for (i=0; i<12000; i++) print \"local=/ad\" i \".example.net/\"; print \"local=/fine.example.net/\"; print \"server=/bank.example/6.6.6.6\" }' > /tmp/www/list")
        self.at(name, f'ip addr add {OUT}/32 dev lo')
        self.at(name, f'uhttpd -S -h /tmp/www -x /cgi -p 0.0.0.0:80')

    def fetch(self, name, limit=5):
        return self.can(name, f'wget -q -T {limit} -O /dev/null http://{OUT}/hello', limit + 25)

    def set(self, page, action, **fields):
        """A form of the new pages, which live under several menus."""
        status, body = self.request(page)
        assert status == 200, (page, status)
        self.token = re.search(r'name="token" value="([^"]+)"', body)[1]
        status, body = self.request(page + '/apply', {'token': self.token, 'action': action, **fields})
        found = re.search(r'role="status" class="alert-message (success|error)">([^<]*)<', body)
        assert status == 200 and found, (page, status, body[-3000:])
        assert found[1] == 'success', html.unescape(found[2])
        return html.unescape(body)


VPN, NAMES, NETWORKS, USAGE, SPEED = ('/admin/network/vpn', '/admin/network/names', '/admin/network/networks', '/admin/status/usage', '/admin/network/speed')
LIGHTS = '/admin/system/lights'
DNS = ONLINE.replace('203.0.113.53,203.0.113.54', '192.168.58.1')


def begin(guest):
    guest.sign_in()
    assert guest.press('gpon', 'identity', sn=SERIAL, mac=MAC)[0]
    assert guest.press('wan', 'save', **saved(guest, 600))[0]


def connect(guest, ready=ONLINE):
    guest.ok("echo 'untagged=0 vlans=600' > /tmp/pon0/service")
    provider(guest, 600)
    guest.until(ready, 120)
    guest.ok('touch /tmp/uf-clock')


def tunnels(folder):
    initrd, flash = board.archive(folder, contents), folder/'flash'
    fiber.new_flash(flash)
    say = lambda text: print(f'[tunnels] {text}', flush=True)
    guest = Home(initrd, flash)
    try:
        begin(guest)
        connect(guest)
        calls = guest.ok('pidof pppd')
        guest.apart('phone', 'home3')
        guest.apart('server', 'home4')
        at, router, names = guest.lease('phone', 'home3', "-x hostname:'My Printer'")[:3]
        assert router == '192.168.58.1' and names == '203.0.113.53', (router, names)
        phone = guest.at('phone', 'cat /proc/net/arp; apart $(cat /tmp/phone.pid) ip link show home3')
        phone = re.search('link/ether ([0-9a-f:]+)', phone)[1].replace(':', '')
        # Nothing of the options is there before someone wants one.
        assert guest.ok("nft list tables | grep -E 'uf_(tunnel|spare|portal|queue)' | wc -l; ls /sys/class/net | grep -cE '^(wg|uf-down|br-smart)' || :") == '0\n0\n'

        # Someone's phone from outside. The way in is the same one from here.
        body = guest.set(VPN, 'add', name='Phone', all='0')
        text = re.search('data-code="([^"]*)"', body)[1]
        secret, public = re.search('PrivateKey = (.*)', text)[1], re.search('PublicKey = (.*)', text)[1]
        assert 'Endpoint = 100.64.7.20:51820' in text and 'Address = 192.168.57.2/32' in text, text
        guest.until("nft list set ip uf_ipoe doors | grep -q 51820", 15)
        guest.at('phone', 'uf-link add wg1 wireguard')
        guest.ok(f"printf 'key {secret}\\nmark 5\\npeer {public}\\nendpoint 100.64.7.20 51820\\nkeepalive 5\\nallow 192.168.57.0 24\\nallow 192.168.58.1 32\\nallow 192.168.58.50 32\\n' | apart $(cat /tmp/phone.pid) uf-link set wg1")
        guest.at('phone', 'ip addr add 192.168.57.2/24 dev wg1')
        guest.at('phone', 'ip link set wg1 up')
        guest.until('apart $(cat /tmp/phone.pid) ping -c 1 -W 2 192.168.57.1 > /dev/null', 30)
        # The router answers from its address on this cable, which is also the one inside the tunnel.
        guest.at('phone', 'ip route add 192.168.58.0/24 dev home3 table 5')
        guest.at('phone', 'ip rule add pref 5 fwmark 5 lookup 5')
        guest.at('phone', 'ip route add 192.168.58.1 dev wg1')
        assert guest.can('phone', 'wget -q -T 5 --no-check-certificate -O /dev/null https://192.168.58.1/')
        guest.at('phone', 'ip route del 192.168.58.1 dev wg1')
        assert 'Connected' in html.unescape(guest.request(VPN)[1])
        assert guest.ok('pidof pppd') == calls
        assert guest.run(f"logread | grep -F '{secret}'; uf-settings get all | grep -F '{secret}'")[0] == 1
        say('a phone gets its settings from the page, joins by WireGuard and reaches the panel')

        # The VPN of a service, for this one device.
        guest.serve('server')
        guest.at('server', 'ip addr add 192.168.58.50/24 dev home4')
        guest.at('server', 'uf-link add wg0 wireguard')
        far = guest.ok('uf-link key').split()
        near = guest.ok('uf-link key').split()
        guest.ok(f"printf 'key {far[0]}\\nport 51821\\npeer {near[1]}\\nallow 10.2.0.2 32\\n' | apart $(cat /tmp/server.pid) uf-link set wg0")
        guest.at('server', 'ip addr add 10.2.0.1/24 dev wg0')
        guest.at('server', 'ip link set wg0 up')
        guest.at('server', 'dnsmasq -C /dev/null -i wg0 -z -a 10.2.0.1 --no-resolv --no-hosts --pid-file=/tmp/far.pid --address=/where.example/10.9.9.9')
        assert not guest.fetch('phone')
        config = f'[Interface]\nPrivateKey = {near[0]}\nAddress = 10.2.0.2/32\nDNS = 10.2.0.1\n[Peer]\nPublicKey = {far[1]}\nAllowedIPs = 0.0.0.0/0\nEndpoint = 192.168.58.50:51821\n'
        guest.ok("nft 'table ip seen { chain out { type filter hook postrouting priority 0; oifname \"ppp-wan\" ip saddr %s counter; }; }'" % at)
        leaked = lambda: int(re.search('packets ([0-9]+)', guest.ok('nft list table ip seen'))[1])
        path = guest.ok('cat /tmp/uf-router/guard')
        guest.set(VPN, 'tunnel', on='1', file=config, device0=phone)
        # By this line uf-six empties its fast path. Open connections over IPv6 end there.
        guest.until(f"[ \"$(cat /tmp/uf-router/guard)\" != '{path.strip()}' ]", 15)
        guest.until(f'apart $(cat /tmp/phone.pid) wget -q -T 3 -O /dev/null http://{OUT}/hello', 40)
        assert '10.9.9.9' in guest.at('phone', 'nslookup -type=a where.example 192.168.58.1')
        ask(guest, 'forward', 'peer: forward ok')
        # A file without a name server still sends the questions through the tunnel.
        guest.set(VPN, 'tunnel', on='1', file=config.replace('DNS = 10.2.0.1\n', ''), device0=phone)
        assert 'udp dport 53 dnat to 1.1.1.1' in guest.ok('nft list table ip uf_tunnel')
        guest.set(VPN, 'tunnel', on='1', file=config, device0=phone)
        guest.until(f'apart $(cat /tmp/phone.pid) wget -q -T 3 -O /dev/null http://{OUT}/hello', 40)
        # A VPN server with a name that nobody knows at first.
        guest.set(VPN, 'tunnel', on='1', file=config.replace('192.168.58.50:51821', 'vpn.example:51821'), device0=phone)
        assert not guest.fetch('phone', 3)
        guest.ok('touch /tmp/known')
        guest.until(f'apart $(cat /tmp/phone.pid) wget -q -T 3 -O /dev/null http://{OUT}/hello', 40)
        guest.set(VPN, 'tunnel', on='1', file=config, device0=phone)
        guest.until(f'apart $(cat /tmp/phone.pid) wget -q -T 3 -O /dev/null http://{OUT}/hello', 40)
        before = leaked()
        guest.ok('ip link set wg-out down')
        assert not guest.fetch('phone', 3) and not guest.can('phone', 'ping -c 2 -W 1 203.0.113.7')
        assert leaked() == before, 'Around the tunnel'
        ask(guest, 'forward', 'peer: forward ok', 2)
        seen = lambda: [int(n) for n in guest.ok('uf-link show wg-home').split()[1:]]
        ago, came, _ = seen()
        guest.ok('/etc/init.d/uf-extra reload; sleep 1')
        after = seen()
        assert ago >= 0 and after[0] >= 0 and after[1] >= came, ('The phone outside has to begin again', ago, came, after)
        guest.until(f'apart $(cat /tmp/phone.pid) wget -q -T 3 -O /dev/null http://{OUT}/hello', 40)
        assert leaked() == before and guest.ok('pidof pppd') == calls
        say('a chosen device uses the internet and the names of the VPN, and without the VPN it has none')

        # Pausing the server takes the internet away, not the way from outside.
        guest.at('server', 'ip route add 192.168.57.0/24 via 192.168.58.1')
        guest.at('phone', 'ip route add 192.168.58.50 dev wg1')
        visit = lambda: guest.can('phone', 'wget -q -T 5 -O /dev/null http://192.168.58.50/hello')
        mac = re.search('link/ether ([0-9a-f:]+)', guest.at('server', 'ip link show home4'))[1]
        assert visit()
        assert guest.press('devices', 'pause', mac=mac.replace(':', ''))[0]
        guest.until(f'nft list set ip uf_ipoe quiet | grep -q {mac}', 15)
        assert visit()
        assert not guest.can('server', 'ping -c 2 -W 1 -I home4 203.0.113.7')
        assert guest.press('devices', 'resume', mac=mac.replace(':', ''))[0]
        guest.at('phone', 'ip route del 192.168.58.50 dev wg1')
        say('a paused computer still answers the phone outside')

        # Counting, and a limit on what this device loads.
        guest.set(USAGE, 'measure', meter='1', quality='1')
        def load(size):
            begun = time.monotonic()
            guest.ok(f'apart $(cat /tmp/phone.pid) wget -q -O - http://{OUT}/blob 2>/dev/null | head -c {size} | wc -c', 60)
            return time.monotonic() - begun
        free = load(1500000)
        count = lambda way: dict((mac, int(n)) for mac, n in re.findall('([0-9a-f:]{17}) counter packets [0-9]+ bytes ([0-9]+)', guest.ok(f'nft list set netdev uf_meter {way}')))
        name = ':'.join(phone[i:i+2] for i in range(0, 12, 2))
        assert all('timeout 1d' in guest.ok(f'nft list set netdev uf_meter {way}') for way in ('up', 'down'))
        assert count('down').get(name, 0) > 1500000 and 0 < count('up').get(name, 0) < 1500000, (count('down'), count('up'))
        assert guest.press('devices', 'device', mac=phone, name='Fast ç', address='', type='', limits='1', down='2', up='')[0]
        guest.until('nft list table netdev uf_meter | grep -q "limit rate over"', 15)
        slow = load(1500000)
        assert slow > 4 > free, (free, slow)
        assert guest.press('devices', 'device', mac=phone, name='Fast ç', address='', type='', limits='1', down='', up='')[0]
        assert load(1500000) < 4
        guest.until(f"grep -q '\"{phone}\": *\\[ *[1-9][0-9]*' /tmp/uf-extra/usage", 90)
        body = html.unescape(guest.request(USAGE)[1])
        assert 'Fast ç' in body, body[-4000:]
        say(f'the device is counted, and at 2 Mbit/s 1.5 MB take {slow:.1f} s instead of {free:.1f} s')

        # The names of the home, and the ones that nobody gets.
        guest.set(NAMES, 'names', names='1', ads='1', block='ads.example.com', allow='fine.example.net')
        guest.until(DNS, 20)
        # The phone has its own name now, so it answers to that one.
        guest.until("grep -q ' fast' /tmp/uf-extra/hosts", 30)
        look = lambda what: guest.run(f'apart $(cat /tmp/server.pid) nslookup -type=a {what} 192.168.58.1')[1]
        assert '192.168.58.1' in look('router.lan').split('Name:')[1] and at in look('fast.lan').split('Name:')[1]
        assert 'NXDOMAIN' in look('ads.example.com') and 'NXDOMAIN' in look('deep.ads.example.com')
        assert 'NXDOMAIN' in look('use-application-dns.net')
        # The router may already be at it by itself.
        guest.until('/usr/libexec/uf-extra list; [ -s /tmp/uf-extra/list ]', 60)
        assert guest.ok("grep -c '^local=/ad' /tmp/uf-extra/list; grep -vc '^local=/' /tmp/uf-extra/list || :; grep -c fine /tmp/uf-extra/list || :") == '12000\n0\n0\n'
        # A download that breaks off leaves the last list alone, however long it got.
        guest.ok('mkdir /tmp/cut; printf \'#!/bin/sh\\n/bin/uclient-fetch "$@"\\nexit 1\\n\' > /tmp/cut/uclient-fetch; chmod 755 /tmp/cut/uclient-fetch')
        guest.until("PATH=/tmp/cut:$PATH /usr/libexec/uf-extra list; grep -q '\"good\": *false' /tmp/uf-extra/list.state", 60)
        assert guest.ok("grep -c '^local=/ad' /tmp/uf-extra/list; ls /tmp/uf-extra | grep -c 'list[.][nrw]' || :") == '12000\n0\n'
        guest.until('pidof dnsmasq > /dev/null; ps w | grep -q "[/]tmp/uf-extra/dns.conf"', 10)
        for _ in range(10):
            if 'NXDOMAIN' in look('ad77.example.net'):
                break
            time.sleep(1)
        assert 'NXDOMAIN' in look('ad77.example.net') and 'NXDOMAIN' not in look('fine.example.net')
        assert '12000 names' in guest.request(NAMES)[1] and guest.ok('pidof pppd') == calls
        guest.at('server', 'mv /tmp/www/list /tmp/www/other')
        guest.ok('rm -f /tmp/uf-extra/list.state; /usr/libexec/uf-extra list; wc -l < /tmp/uf-extra/list | grep -q 12000', 60)
        say('names of the home, own exceptions and a list of 12000 names, which a missing answer does not replace')

        # Without an answer from the flash a reload changes nothing, and nothing stops.
        going = guest.ok('ps w | grep -E "[/]tmp/uf-extra/dns.conf|[u]f-extra watch" | sort')
        guest.ok("printf '#!/bin/sh\\nexit 1\\n' > /tmp/deaf; chmod 755 /tmp/deaf; mount -o bind /tmp/deaf /usr/bin/uf-settings")
        guest.ok('/etc/init.d/uf-extra reload; sleep 2', 60)
        assert guest.ok('ps w | grep -E "[/]tmp/uf-extra/dns.conf|[u]f-extra watch" | sort') == going and len(going.splitlines()) >= 2, going
        assert guest.ok("grep -cE '^(names|door|mix) ' /tmp/uf-router/lan") == '3\n'
        guest.ok('umount /usr/bin/uf-settings; /etc/init.d/uf-extra reload', 60)
        say('a flash that does not answer stops none of the services')

        # A name on the internet, with the service's own kind of answer.
        guest.set(VPN, 'ddns', servers='duckdns', host='myhome', word='made-up-token')
        guest.until("grep -q shared /tmp/uf-extra/ddns", 80)
        guest.ok('/usr/libexec/uf-extra ddns', 60)
        assert guest.ok('cat /tmp/asked') == 'domains=myhome&token=made-up-token&ip=100.64.7.20\n'
        assert '"good"' in guest.ok('cat /tmp/uf-extra/ddns')
        # The name and the password arrive as the owner typed them.
        guest.set(VPN, 'ddns', servers='noip', host='home.example.com', user='me@example.com', word='p%ss:w/rd')
        guest.ok('rm /tmp/asked; /usr/libexec/uf-extra ddns', 60)
        given = base64.b64encode(b'me@example.com:p%ss:w/rd').decode()
        assert f'hostname=home.example.com&myip=100.64.7.20 Basic {given}\n' in guest.ok('cat /tmp/asked')
        guest.ok('/usr/libexec/uf-extra speed', 90)
        state = json.loads(guest.ok('cat /tmp/uf-extra/speed'))
        assert state['state'] == 'done' and float(state['down']) > 1 and float(state['up']) > 1, state
        # It ends by itself and leaves room for everything else.
        guest.until('! pidof uclient-fetch > /dev/null', 15)
        assert guest.run("logread | grep -i 'out of memory'")[0] == 1
        say(f"the service hears of the address, and the speed test says {state['down']} and {state['up']} Mbit/s")

        # The queue takes what comes in and gives it back. Nothing gets lost on the way.
        # The load comes as fast as this computer can. A lower speed would rightly drop some of it.
        guest.set(SPEED, 'queue', on='1', down='900', up='900')
        guest.ok('[ -e /sys/class/net/uf-down ] && nft list table netdev uf_queue | grep -q uf-down')
        ask(guest, 'forward', 'peer: forward ok', 3)
        ask(guest, 'load', 'peer: load ok')
        there, here = (int(n) for n in guest.ok('cat /sys/class/net/uf-down/statistics/tx_packets /sys/class/net/pon0/statistics/rx_packets').split())
        assert 1000 < there <= here, (there, here)
        guest.ok('sleep 20')
        assert guest.ok('pidof pppd') == calls and guest.run(DNS)[0] == 0
        guest.set(SPEED, 'queue', down='900', up='900')
        guest.ok('[ ! -e /sys/class/net/uf-down ]')
        ask(guest, 'forward', 'peer: forward ok', 4)
        assert guest.ok('cat /tmp/uf-extra/wrong').strip() == '[ ]'
        say('the smart queue carries the load and leaves the connection alone, on and off')
        guest.shutdown()
    finally:
        guest.close()

    guest = Home(initrd, flash)
    try:
        connect(guest, DNS)
        guest.ok("[ -e /sys/class/net/wg-home ] && [ -e /sys/class/net/wg-out ] && nft list table ip uf_tunnel | grep -q '%s'" % name)
        guest.until("nft list set ip uf_ipoe doors | grep -q 51820", 15)
        assert guest.ok('ls -l /etc/uf/usage | cut -c1-10') == '-rw-------\n' and phone in json.loads(guest.ok('cat /etc/uf/usage'))['devices'].popitem()[1]
        guest.sign_in()
        guest.set(USAGE, 'forget')
        guest.until('grep -q days /tmp/uf-extra/usage', 80)
        # Whoever sent something since then may be there again.
        text = guest.ok('cat /tmp/uf-extra/usage')
        assert phone not in text and sum(sum(pair) for pair in json.loads(text)['days'].values()) < 1000000, text
        say('second power-on: both tunnels and the names are back, and the counters were kept')

        # The driver of the lights is not here. A file takes its place.
        lamps, look = '/sys/kernel/debug/uf_lights', dict(zip(('lamp0', 'lamp1', 'lamp2', 'lamp3', 'lamp4', 'lamp5'), '1i0gv2'))
        guest.ok(f'mount -t tmpfs lamps /sys/kernel/debug && echo untouched > {lamps}')
        guest.set(LIGHTS, 'look', look='', name='Evening', **look)
        guest.set(LIGHTS, 'show', lamp='3')
        guest.until(f'grep -qx 000200 {lamps}', 12)
        guest.set(LIGHTS, 'lights', mode='p1', night='')
        guest.until(f'grep -qx 110[01][01]2 {lamps}', 40)
        guest.set(LIGHTS, 'lights', mode='off', night='')
        guest.until(f'grep -qx 000000 {lamps}', 12)
        say('a light blinks alone for a moment, and then all of them follow the profile')
    finally:
        guest.close()


def sockets(folder):
    initrd, flash = board.archive(folder, contents), folder/'flash'
    fiber.new_flash(flash)
    say = lambda text: print(f'[sockets] {text}', flush=True)
    guest = Home(initrd, flash)
    try:
        begin(guest)
        guest.set(NETWORKS, 'sockets', lan1='home', lan2='home', lan3='smart', lan4='spare', smart='1', tv='')
        guest.shutdown()
    finally:
        guest.close()

    guest = Home(initrd, flash)
    away = "ip rule | grep -q 40000 && nft list table ip uf_spare | grep -q masquerade"
    try:
        guest.apart('other', 'home4')
        guest.serve('other')
        guest.at('other', 'ip addr add 10.9.0.1/24 dev home4')
        guest.at('other', 'dnsmasq -C /dev/null -p 0 -i home4 -z --pid-file=/tmp/other.pid --dhcp-leasefile=/tmp/other.leases --dhcp-range=10.9.0.50,10.9.0.60,1h')
        guest.apart('lamp', 'home3')
        guest.apart('pc', 'client0')
        lamp = guest.lease('lamp', 'home3')
        assert lamp[0].startswith('192.168.56.') and lamp[1:] == ['192.168.56.1', '192.168.56.1'], lamp
        pc = guest.lease('pc', 'client0')[0]
        guest.until(f'apart $(cat /tmp/pc.pid) ping -c 1 -W 1 {lamp[0]} > /dev/null', 20)
        for target in pc, '192.168.58.1':
            assert not guest.can('lamp', f'ping -c 2 -W 1 {target}'), target
        assert guest.can('lamp', 'ping -c 1 -W 1 192.168.56.1')
        # The port of shared folders is closed towards the internet only.
        guest.at('lamp', 'uhttpd -S -h /tmp/www -p 0.0.0.0:445')
        assert guest.can('pc', f'wget -q -T 5 -O /dev/null http://{lamp[0]}:445/hello')
        for port in 443, 80, 22:
            assert not guest.can('lamp', f'wget -q -T 2 --no-check-certificate -O /dev/null http{"s" if port == 443 else ""}://192.168.56.1:{port}/'), port
        assert '192.168.58.1' in guest.at('lamp', 'nslookup -type=a router.lan 192.168.56.1').split('Name:')[1]
        # An address on the fiber before the rules of a session are there, or after they went.
        guest.ok('ip link add name pon0x type veth; ip link set veth0 name gap0; ip link set pon0x up; ip addr add 10.77.0.1/24 dev pon0x; uhttpd -S -h /tmp/www -p 0.0.0.0:8099')
        guest.apart('stranger', 'gap0')
        guest.at('stranger', 'ip addr add 10.77.0.2/24 dev gap0')
        enters = lambda: guest.can('stranger', 'wget -q -T 3 -O /dev/null http://10.77.0.1:8099/hello')
        assert not guest.ok('nft list tables').count('uf_ipoe') and not enters()
        guest.ok('nft delete table ip uf_extra')
        assert enters(), 'The check above proved nothing'
        guest.ok('/etc/init.d/uf-extra reload; ip link del pon0x; kill $(pgrep -f 0.0.0.0:8099)', 60)
        say('without any internet the home reaches a lamp, and the lamp reaches nobody')

        guest.until(away, 60)
        assert guest.fetch('lamp') and guest.fetch('pc')
        assert guest.lease('pc', 'client0')[1:] == ['192.168.58.1', '192.168.58.1']
        for target in f'{pc}', '192.168.58.1':
            assert not guest.can('lamp', f'ping -c 2 -W 1 {target}'), target
        assert not guest.can('other', 'ping -c 2 -W 1 10.9.0.50') or guest.ok('cat /tmp/uf-extra/spare').split()[1] != '10.9.0.50'
        router = guest.ok('cat /tmp/uf-extra/spare').split()[1]
        for port in 443, 22, 53:
            assert not guest.can('other', f'wget -q -T 2 --no-check-certificate -O /dev/null http{"s" if port == 443 else ""}://{router}:{port}/'), port
        assert 'LAN4' in guest.ok('cat /tmp/uf-events/new 2>/dev/null; echo LAN4')
        assert guest.ok('cat /proc/sys/net/ipv6/conf/lan4/disable_ipv6') == '1\n'
        # The router finds names too, and guests who come later are not forgotten.
        assert '192.168.58.1' in guest.ok('nslookup -type=a router.lan').split('Name:')[1]
        guest.ok('rm -f /tmp/uf-router/options-guest; ip link add br-guest type bridge; ip link set br-guest up')
        guest.until('grep -q 1 /proc/sys/net/ipv4/conf/br-guest/forwarding && grep -q 3,192.168.59.1 /tmp/uf-router/options-guest', 20)
        guest.ok('ip link del br-guest')
        # A paused device stays paused, and only that one.
        mac = re.search('link/ether ([0-9a-f:]+)', guest.at('pc', 'ip link show client0'))[1]
        guest.ok(f"echo 'quiet {mac}' >> /tmp/uf-router/lan")
        guest.until(f'nft list table ip uf_spare | grep -q {mac}', 15)
        assert not guest.fetch('pc', 3) and guest.fetch('lamp')
        guest.ok("sed -i '$d' /tmp/uf-router/lan")
        guest.until(f'! nft list table ip uf_spare | grep -q {mac}', 15)
        assert guest.fetch('pc')
        lamp_mac = re.search('link/ether ([0-9a-f:]+)', guest.at('lamp', 'ip link show home3'))[1]
        guest.ok(f"echo 'quiet {lamp_mac}' >> /tmp/uf-router/lan")
        guest.until(f'nft list table ip uf_spare | grep -q {lamp_mac}', 15)
        assert not guest.fetch('lamp', 3) and guest.fetch('pc')
        assert guest.can('pc', f'wget -q -T 5 -O /dev/null http://{lamp[0]}:445/hello')
        guest.ok("sed -i '$d' /tmp/uf-router/lan")
        guest.until(f'! nft list table ip uf_spare | grep -q {lamp_mac}', 15)
        assert guest.fetch('lamp')
        # Another modem at the same cable, with another network. The old address lasts for an hour.
        guest.at('other', "sh -c 'kill $(cat /tmp/other.pid); ip link set home4 down; ip addr del 10.9.0.1/24 dev home4; sleep 4; "
                 "ip addr add 10.8.0.1/24 dev home4; ip link set home4 up; "
                 "dnsmasq -C /dev/null -p 0 -i home4 -z --pid-file=/tmp/other.pid --dhcp-leasefile=/tmp/other.leases --dhcp-range=10.8.0.50,10.8.0.60,1h'")
        guest.until('grep -q "^lan4 10.8.0.5[0-9]* 10.8.0.1 " /tmp/uf-extra/spare', 40)
        guest.until(away, 40)
        assert guest.fetch('lamp')
        say('the other connection takes over for everyone, and nobody comes in through it')

        # The fiber comes back, and every rule of the other connection goes first.
        guest.at('pc', 'ip link set client0 netns 1')
        connect(guest, DNS)
        guest.until('! ip rule | grep -q 40000 && ! nft list table ip uf_spare > /dev/null 2>&1', 15)
        ask(guest, 'forward', 'peer: forward ok')
        ask(guest, 'intrude', 'peer: intrusion blocked')
        assert not guest.fetch('lamp', 3)
        assert guest.can('lamp', 'ping -c 1 -W 1 192.168.56.1') and not guest.can('lamp', 'ping -c 2 -W 1 192.168.58.1')
        say('the fiber is back, and the other connection is only a spare again')

        guest.ok('cd /tmp/pon0; mv onu_binding kept; echo binding=unavailable > onu_binding')
        guest.until(away, 120)
        assert guest.fetch('lamp')
        guest.ok("cd /tmp/pon0; sed 's/generation=1 /generation=2 /' kept > new; mv new onu_binding")
        guest.until(DNS, 90)
        guest.until('! ip rule | grep -q 40000', 15)
        ask(guest, 'forward', 'peer: forward ok', 2)
        say('the same again after the provider let go of the line')

        guest.sign_in()
        guest.set(NETWORKS, 'sockets', lan1='home', lan2='home', lan3='guest', lan4='tv', smart='', tv='700')
        # This board has no record of received VLANs, so choose the manual list.
        assert guest.press('gpon', 'vlans', policy='manual')[0]
        guest.set(NETWORKS, 'portal', portal='1')
        body = guest.set(NETWORKS, 'code', hours='24')
        code = re.search('The new code is ([a-z0-9]{8})[.]', body)[1]
        guest.shutdown()
    finally:
        guest.close()

    guest = Home(initrd, flash)
    try:
        connect(guest)
        guest.apart('visitor', 'home3')
        at = guest.lease('visitor', 'home3')
        assert at[0].startswith('192.168.59.') and at[1] == '192.168.59.1', at
        guest.ok("nft 'table ip seen { chain out { type filter hook postrouting priority 0; oifname \"ppp-wan\" ip saddr %s ip protocol icmp counter; }; }'" % at[0])
        def passes():
            read = lambda: int(re.search('packets ([0-9]+)', guest.ok('nft list table ip seen'))[1])
            before = read()
            guest.can('visitor', 'ping -c 2 -W 1 203.0.113.7')
            return read() > before
        assert not passes()
        # Whatever server a guest asks, only one gets the question.
        guest.ok("nft 'table ip told { chain out { type filter hook postrouting priority 0; ip saddr %s udp dport 53 ip daddr 1.1.1.1 counter; ip saddr %s udp dport 53 ip daddr != 1.1.1.1 counter; }; }'" % (at[0], at[0]))
        guest.can('visitor', 'nslookup -type=a where.example 203.0.113.7')
        right, wrong = (int(n) for n in re.findall('packets ([0-9]+)', guest.ok('nft list table ip told')))
        assert right and not wrong, (right, wrong)
        guest.can('visitor', 'wget -q -T 5 -O /tmp/door.html http://203.0.113.7/')
        assert 'name="code"' in guest.ok('cat /tmp/door.html')
        def type_in(text):
            guest.can('visitor', f"wget -q -T 5 -O /tmp/door.html --post-data=code={text} http://192.168.59.1/cgi/door")
            return guest.ok('cat /tmp/door.html')
        assert 'does not work' in type_in('aaaa2222') and not passes()
        answer = type_in(code)
        assert 'Connected.' in answer, answer
        assert passes()
        # A device that only has internet through the VPN has none here.
        mac = re.search('link/ether ([0-9a-f:]+)', guest.at('visitor', 'ip link show home3'))[1]
        keys = guest.ok('uf-link key; uf-link key').split()
        config = f'[Interface]\nPrivateKey = {keys[0]}\nAddress = 10.2.0.2/32\n[Peer]\nPublicKey = {keys[3]}\nAllowedIPs = 0.0.0.0/0\nEndpoint = 203.0.113.7:51821\n'
        guest.sign_in()
        guest.set(VPN, 'tunnel', on='1', file=config, device0=mac.replace(':', ''))
        assert not passes()
        guest.set(VPN, 'tunnel')
        assert passes()
        for port in 443, 22, 53:
            assert not guest.can('visitor', f'wget -q -T 2 --no-check-certificate -O /dev/null http{"s" if port == 443 else ""}://192.168.59.1:{port}/'), port
        assert not guest.can('visitor', 'ping -c 1 -W 1 192.168.58.1')
        guest.set(NETWORKS, 'code-off', code=code)
        assert not passes()
        for i in range(31):
            answer = type_in('bbbb2222')
        assert 'Too many wrong codes' in answer
        say('a guest at the socket gets a page for the code, and the internet only with it')

        # The television: whole frames between its socket and the provider's VLAN.
        guest.until('[ -e /sys/class/net/br-tv/brif/pon0.700 ] && [ -e /sys/class/net/br-tv/brif/lan4 ]', 40)
        guest.ok('ip link add link isp0 name isp0.700 type vlan id 700')
        guest.apart('studio', 'isp0.700')
        guest.apart('tv', 'home4')
        guest.at('studio', 'ip addr add 172.16.7.1/24 dev isp0.700')
        guest.at('tv', 'ip addr add 172.16.7.2/24 dev home4')
        guest.until('apart $(cat /tmp/tv.pid) ping -c 1 -W 2 172.16.7.1 > /dev/null', 20)
        assert 'VLAN 700 is open' in guest.request(NETWORKS)[1]
        # The driver closes the VLAN with the line. It has to open again.
        guest.ok('ip link set pon0.700 down')
        assert 'does not carry VLAN 700' in guest.request(NETWORKS)[1]
        guest.until('apart $(cat /tmp/tv.pid) ping -c 1 -W 2 172.16.7.1 > /dev/null', 40)
        # Its picture is no use of the internet.
        def total():
            usage = json.loads(guest.ok('cat /tmp/uf-extra/usage'))
            return sum(map(sum, [usage['loose'], *usage['days'].values()]))
        stamp = "grep -o '\"at\": *[0-9]*' /tmp/uf-extra/rates"
        def later():
            now = guest.ok(stamp).strip()
            guest.until(f"[ \"$({stamp})\" != '{now}' ]", 90)
            return total()
        before = later()
        guest.at('studio', 'ping -q -A -s 1400 -c 1000 172.16.7.2')
        assert later()-before < 200000, (before, total())
        guest.at('tv', 'ip addr add 192.168.58.77/24 dev home4')
        assert not guest.can('tv', 'ping -c 2 -W 1 192.168.58.1')
        # Nor the router itself, if a frame carries the address of the bridge between them.
        guest.ok("nft 'table ip came { chain in { type filter hook input priority 5; iifname \"br-tv\" counter; }; chain first { type filter hook input priority -50; iifname \"br-tv\" counter; }; }'")
        ears = ' '.join(f'/proc/sys/net/ipv4/conf/{name}/arp_ignore' for name in ('all', 'br-tv'))
        guest.ok(f'for ear in {ears}; do echo 0 > $ear; done')
        guest.can('tv', 'ping -c 2 -W 1 192.168.58.1')
        last, first = (int(n) for n in re.findall('packets ([0-9]+)', guest.ok('nft list chain ip came in; nft list chain ip came first')))
        assert first and not last, (first, last)
        ask(guest, 'forward', 'peer: forward ok')
        say('the television and its VLAN see each other, and nothing of the home')
        guest.ok('[ -e /etc/uf/codes ]')
        assert guest.access('erase-all', sure='yes')[0]
        guest.shutdown()
    finally:
        guest.close()

    guest = Home(initrd, flash)
    try:
        assert guest.run("ls -A /etc/uf | grep .; uf-settings get extras; uf-settings get keys; grep -E 'br-(smart|tv)' /etc/config/network")[1] == ''
        guest.ok("[ ! -e /sys/class/net/br-tv ] && [ \"$(ls /sys/class/net/br-lan/brif | grep -c lan)\" = 4 ]")
        say('back to the original settings, nothing of it is left')
    finally:
        guest.close()


if __name__ == '__main__':
    scenes = {'tunnels': tunnels, 'sockets': sockets}
    for name in sys.argv[1:] or scenes:
        with TemporaryDirectory() as folder:
            scenes[name](Path(folder))
    print('The other options verified on the virtual board.')
