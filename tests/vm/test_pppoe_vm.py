"""Run the packaged PPPoE client and router supervisor on a diskless Malta guest.
The access concentrator, the LAN station and the GPON grant are simulated.

The guest's clock counts instructions, not host time. A busy host makes the
test slower but cannot make a wait expire, and idle seconds cost nothing.
Pass scene names to run only those. JOBS limits the guests at a time.
"""
from concurrent.futures import ThreadPoolExecutor
import os
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, OPENWRT

import router
from test_router_vm import BASE, boot

HERE = OPENWRT
APPLETS = 'bin/ls bin/ln bin/mknod bin/mktemp bin/rm bin/rmdir usr/bin/mkfifo usr/bin/readlink usr/bin/tr'.split()
LIMIT = 300		# Seconds of the guest
CLOCK = '-icount', 'shift=4,sleep=off', '-rtc', 'clock=vm', '-seed', '1'
INIT = r'''#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
failed() {
    set +e
    echo "PPPOE_VM_FAILED after: $step"
    cat /tmp/refusal /tmp/owner /tmp/peer /tmp/uf-ipoe/state 2>/dev/null
    ip addr; ip route; nft list ruleset
    reboot -f
}
step() { step=$1; echo "step: $1"; [ ! -d /tmp/grant ] || echo "$1" > /tmp/step; }
step boot
trap failed EXIT
set -efu
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
# Report the state of a stuck guest instead of waiting for the host.
(
    sleep @LIMIT@
    trap failed EXIT
    step="$(cat /tmp/step), timeout"
    exit 1
) &
mkdir -p /tmp/uf-router /tmp/resolv.conf.d /tmp/run /tmp/grant
echo boot > /tmp/step
: > /tmp/resolv.conf.d/resolv.conf.auto
ln -s /tmp/resolv.conf.d/resolv.conf.auto /tmp/resolv.conf
echo 0 > /proc/sys/net/ipv4/ip_forward
ip link set lo up
brctl addbr br-lan
# BusyBox cannot name the peer. The kernel calls it veth0.
pair() {
    ip link add name "$1" type veth
    ip link set veth0 name "$2"
}
pair lan1 client0
brctl addif br-lan lan1
ip link set lan1 up
ip link set client0 up
ip link set br-lan up
ip addr add 192.168.58.1/24 dev br-lan
pair pon0 olt0
ip link set pon0 up
ip link set olt0 up
vid=@VID@ link=pon0 olt=olt0 service='untagged=1 vlans=-'
if [ "$vid" != 0 ]; then
    link=pon0.$vid olt=olt0.$vid service="untagged=0 vlans=$vid"
    ip link add link pon0 name "$link" type vlan id "$vid"
    ip link add link olt0 name "$olt" type vlan id "$vid"
    ip link set "$olt" up
fi
printf '3\n6\n58,15\n' >/tmp/uf-router/options
@DAEMON@ --log-facility=- >/tmp/dnsmasq.log 2>&1 &

# Publish one complete grant at a time, as the driver attribute does.
echo 'guard=running last=none phase=0 trips=0' > /tmp/grant/guard
echo "$vid:$link" > /tmp/grant/link
grant() {
    if [ "$1" = 0 ]; then echo binding=unavailable; else
        echo "binding=v1 epoch=2 revision=4 generation=$1 state=5 onu_id=42 omcc_gem=427 alloc_id=1451 tcont=32769 gem=1724 queue_us=32770 queue_ds=35 omci=basic encrypted=0 $service"
    fi > /tmp/grant/next
    mv /tmp/grant/next /tmp/grant/binding
}
seen() {
    # Count matches of a line. Wait for one more than before.
    left=$3
    while [ "$(grep -c "$2" "$1" || :)" -lt "$4" ]; do
        [ "$left" -gt 0 ] || return 1
        left=$((left - 1))
        sleep 1
    done
}
ask() { echo "$1" > /tmp/command; }
clean() {
    [ ! -e /tmp/uf-ipoe ] && [ ! -e /sys/class/net/ppp-wan ] && offline &&
    [ "$(cat /tmp/uf-router/options)" = "$(printf '3\n6\n58,15\n')" ] &&
    [ -z "$(ip -4 addr show dev "$link")" ] &&
    { [ "$vid" = 0 ] || [ $(($(cat "/sys/class/net/$link/flags") & 1)) = 0 ]; }
}
offline() {
    [ -z "$(nft list tables | grep -v 'uf_ppp$')" ] && ! ip route | grep -q ^default &&
    [ "$(readlink /tmp/resolv.conf)" = /tmp/resolv.conf.d/resolv.conf.auto ] &&
    [ "$(cat /proc/sys/net/ipv4/conf/br-lan/forwarding)" = 0 ] &&
    grep -Fxq 58,15 /tmp/uf-router/options
}
online() {
    [ "$(cat /proc/sys/net/ipv4/ip_forward)" = 0 ] &&
    ip -4 addr show dev ppp-wan | grep -q "inet $ip4 peer 100.64.0.1/32" &&
    [ -z "$(ip -4 addr show dev "$link")" ] &&
    [ "$(cat /tmp/resolv.conf)" = "$(printf 'nameserver %s\nnameserver %s' "$dns1" "$dns2")" ] &&
    [ "$(cat /sys/class/net/ppp-wan/mtu)" = "$mtu" ] &&
    grep -Fxq "6,$dns1,$dns2" /tmp/uf-router/options
}
ip4=100.64.7.20 dns1=203.0.113.53 dns2=203.0.113.54 mtu=1492
export UF_IPOE_ACCESS=pppoe
login=/tmp/uf-pppoe/login
grant 9
mkdir -m 700 /tmp/uf-pppoe
mknod /tmp/command p
pppoe-peer "$olt" client0 br-lan /tmp/command "olt0:$vid" >/tmp/peer 2>&1 &
seen /tmp/peer 'peer: ready' 10 1

@SCENE@
trap - EXIT
echo PPPOE_VM_OK
reboot -f
'''

CONNECT = r'''step 'first connection'
(umask 077; printf '%s\n' customer@test 'a"b\c#1'"'"'$x' > $login)
grant 0
uf-ipoe await auto >/tmp/owner 2>&1 &
owner=$!
seen /tmp/owner 'Waiting for the first GPON grant' 20 1
offline
grant 9
seen /tmp/owner 'DNS installed on ppp-wan' 45 1
online
'''
# Full packets both ways. The PPP device counts what the fast path leaves to it.
FAST = r'''step 'fast path'
ask load
seen /tmp/peer 'peer: load ok' 40 1
for way in tx rx; do
    [ "$(cat /sys/class/net/ppp-wan/statistics/${way}_packets)" -lt 100 ]
done
[ "$(cat "/sys/class/net/$link/statistics/tx_packets")" -ge 4000 ]
ask tiny
seen /tmp/peer 'peer: tiny packet ok' 5 1
ask probe
seen /tmp/peer 'peer: probe 8' 5 1
'''
# The peer reads every frame on the fiber link, not only the service.
SEALED = r'''if grep -E 'outside the tunnel|foreign source|oversize packet' /tmp/peer; then false; fi
'''
STOP = r'''step 'shutdown'
kill "$owner"
wait "$owner"
clean
[ -z "$(nft list tables)" ]
grep -q 'peer: client closed the session' /tmp/peer
''' + SEALED
# Answers for "uf-lease status" from the grant above. The supervisor asks every
# second, so use few programs.
STATUS = b'''#!/bin/sh
[ "$*" = status ] || exec uf-lease.real "$@"
read -r binding < /tmp/grant/binding
echo "$binding"
read -r guard < /tmp/grant/guard
echo "$guard"
case "$binding" in *unavailable) echo handoffs=unavailable; exit ;; esac
read -r service < /tmp/grant/link
link=${service#*:}
cd "/sys/class/net/$link"
generation=${binding#* generation=}
read -r index < ifindex
read -r flags < flags
up=$((flags & 1))
carrier=0
[ "$up" = 0 ] || read -r carrier < carrier
count=$(ip -4 addr show dev "$link" | grep -c 'inet ')
echo "handoffs=v1 generation=${generation%% *} ${service%%:*}:$index:$up:$carrier:$count:0"
'''
SCENES = {
    'refusals': r'''step 'refused login files'
for case in missing public short spaces extra; do
    rm -f $login
    case $case in
        missing) ;;
        short) echo customer@test > $login ;;
        spaces) printf 'customer test\nx\n' > $login ;;
        extra) printf 'customer@test\nx\ny\n' > $login ;;
        public) printf 'customer@test\nx\n' > $login ;;
    esac
    [ $case = missing ] || chmod 600 $login
    [ $case != public ] || chmod 644 $login
    if uf-ipoe run 600 2>/tmp/refusal; then false; fi
    grep -q 'private PPPoE login file' /tmp/refusal
    clean
done
if grep ' login ' /tmp/peer; then false; fi

step 'wrong password'
rm -f $login
(umask 077; printf 'customer@test\nwrong\n' > $login)
if uf-ipoe run 600 2>/tmp/refusal; then false; fi
grep -Fq 'PPPoE session ended (auth).' /tmp/refusal
grep -q 'peer: PAP login refused' /tmp/peer
clean
ask chap
sleep 2
if uf-ipoe run 600 2>/tmp/refusal; then false; fi
grep -Fq 'PPPoE session ended (auth).' /tmp/refusal
grep -q 'peer: CHAP login refused' /tmp/peer
clean
[ -z "$(nft list tables)" ]
''' + SEALED,
    'connection': CONNECT + r'''grep -q " vid=$vid .* mode=watch phase=active$" /tmp/uf-ipoe/state
# No part of the login may reach a command line or the state file.
for pid in $(ls /proc | grep '^[0-9]'); do
    if grep -Fq customer@test "/proc/$pid/cmdline" "/proc/$pid/environ" 2>/dev/null; then false; fi
done
if grep -Fq customer /tmp/uf-ipoe/state /tmp/owner; then false; fi
step 'NAT and segment size'
ask forward
seen /tmp/peer 'peer: forward ok' 15 1
step 'isolation from the provider'
ask intrude
seen /tmp/peer 'peer: intrusion blocked' 15 1
''' + STOP,
    'closed link': CONNECT + FAST + r'''step 'link closed behind a hung supervisor'
# The rules and the fast path are still there. Only the link is closed.
kill -STOP "$owner"
ip link set "$link" down
nft list flowtables | grep -q 'flowtable fast'
ask probe
seen /tmp/peer 'peer: probe 0' 5 1
# The old connection must not come back with the link.
ip link set "$link" up
sleep 1
nft list flowtables | grep -q 'flowtable fast'
ask probe
seen /tmp/peer 'peer: probe 0' 5 2
kill -CONT "$owner"
seen /tmp/owner 'session ended (retry). Redialing' 60 1
offline
seen /tmp/owner 'DNS installed on ppp-wan' 45 2
online
ask probe
seen /tmp/peer 'peer: probe [1-9]' 5 2
''' + STOP,
    'redial': CONNECT + FAST + r'''step 'redial on the same grant'
ask hangup
seen /tmp/owner 'session ended (retry). Redialing' 60 1
offline
grep -q ' phase=retry$' /tmp/uf-ipoe/state
# The LAN keeps its gateway and name servers until the next call.
[ "$(cat /tmp/uf-router/options)" = "$(printf '3,192.168.58.1\n6,%s,%s\n58,15\n' "$dns1" "$dns2")" ]
seen /tmp/owner 'DNS installed on ppp-wan' 45 2
online
ask forward
seen /tmp/peer 'peer: forward ok' 15 1
''' + STOP,
    'grant': CONNECT + r'''step 'new grant'
grant 0
seen /tmp/owner 'Waiting for a newer GPON grant' 30 1
offline
[ ! -e /sys/class/net/ppp-wan ]
[ -z "$(nft list tables)" ]
# This server asks for CHAP instead of PAP.
ask chap
sleep 2
grant 10
seen /tmp/owner 'DNS installed on ppp-wan' 45 2
online
grep -q 'peer: CHAP login accepted' /tmp/peer
ask forward
seen /tmp/peer 'peer: forward ok' 15 1
''' + STOP,
    'killed': CONNECT + r'''step 'fast path without an owner'
fast() { nft list table ip uf_ipoe | grep -q 'flow add @fast'; }
fast
# The owner renews the permission, also past the 10 s that one renewal lasts.
sleep 12
fast
nft list set ip uf_ipoe live | grep -q '"ppp-wan" expires'
kill -9 "$owner"
# The permission lasts 10 s at most, and the watcher looks every second.
left=12
while fast; do
    [ "$left" -gt 0 ]
    left=$((left - 1))
    sleep 1
done
! nft list set ip uf_ipoe live | grep -q ppp-wan
ip -4 addr show dev ppp-wan | grep -q 'inet 100.64.7.20 '
step 'the next owner clears the rest'
uf-ipoe watch auto >/tmp/owner 2>&1 &
owner=$!
seen /tmp/owner 'Clearing an interrupted session' 20 1
seen /tmp/owner 'DNS installed on ppp-wan' 60 1
online
fast
step 'prompt end'
read -r before _ < /proc/uptime
kill "$owner"
wait "$owner" || :
read -r after _ < /proc/uptime
elapsed=$((${after%%.*} - ${before%%.*}))
echo "The owner stopped in $elapsed s"
# An orderly stop should complete within one forwarding permission.
[ "$elapsed" -le 10 ]
clean
[ -z "$(nft list tables)" ]
''',
    'revoked': CONNECT + r'''step 'login revoked during service'
ask deny
sleep 2
ask hangup
seen /tmp/owner 'session ended (retry). Redialing' 60 1
seen /tmp/owner 'session ended (auth). Redialing' 60 1
offline
grep -q ' phase=auth$' /tmp/uf-ipoe/state
''' + STOP,
}


def payload():
    files = router.verified_files()
    packaged = [*APPLETS, *router.PPP, 'usr/libexec/uf-ppp', 'etc/ppp/options']
    script = files['usr/bin/uf-ipoe'][1]
    # The guest root is an initramfs, not the tmpfs that procd mounts.
    # Only the GPON status reader and this check are replaced.
    assert script.count(b'/proc/mounts') == 1
    return packaged, {
        'usr/bin/uf-ipoe': script.replace(b"grep -q ' / tmpfs ' /proc/mounts", b'true'),
        # pppd waits for this script after it lowers the interface. The
        # supervisor must not mistake that interval for a local conflict.
        'etc/ppp/ip-down': b'#!/bin/sh\nsleep 4\n',
        'usr/bin/pppoe-peer': (BASE/'router-vm/pppoe-peer').read_bytes(),
        # The real one reads the driver's records, which this guest lacks.
        'usr/bin/uf-lease.real': files['usr/bin/uf-lease'][1],
        'usr/bin/uf-lease': STATUS,
    }


def play(scenes, untagged, jobs, before=''):
    """Run each scene in its own guest. One uses the untagged service, the others a VLAN."""
    names = sys.argv[1:] or list(scenes)
    packaged, extra = payload()

    def run(name):
        script = INIT.replace('@SCENE@', before + scenes[name]).replace('@LIMIT@', str(LIMIT))
        script = script.replace('@VID@', '0' if name == untagged else '600')
        return boot(900, script, packaged, dict(extra), options=CLOCK).splitlines()

    with ThreadPoolExecutor(int(os.environ.get('JOBS', jobs))) as pool:
        results = dict(zip(names, pool.map(run, names)))
    for name, lines in results.items():
        if lines.count(b'PPPOE_VM_OK') != 1 or any(b'PPPOE_VM_FAILED' in line for line in lines):
            raise RuntimeError('Incomplete PPPoE check in the MIPS guest: '+name)
    print('PPPoE verified in the MIPS guest:', ', '.join(names))


if __name__ == '__main__':
    play(SCENES, 'redial', len(SCENES))
