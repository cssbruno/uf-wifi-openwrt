# SPDX-License-Identifier: GPL-2.0-only
"""A thousand connections through the packaged router on a diskless Malta guest.

The kernel version, the word-wise comparison of its connection keys, the byte
order, nft and uf-router are those of the images. The stations, the servers and
the grant are simulated. It does not test the drivers or any speed.
"""
from pathlib import Path
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

from test_pppoe_vm import CLOCK
from test_router_vm import BASE, boot

STEPS = ('1024 connections, each with a public port of its own',
         'no frame of 1024 connections beside the fast path',
         'a full connection table spared 512 TCP connections, and 512 datagram flows returned',
         'an expired permission stopped 1024 connections',
         'a withdrawn route stopped 1024 connections',
         '1024 new connections of a lone address through a gateway outside its network')
INIT = r'''#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
step=boot
table=/proc/sys/net/netfilter
failed() {
    set +e
    echo "FLOWS_VM_FAILED after: $step"
    cat /tmp/errors
    cat $table/nf_conntrack_count
    nft list ruleset
    reboot -f
}
trap failed EXIT
set -efu
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
mkdir -p /tmp/uf-router /var/run
echo 0 > /proc/sys/net/ipv4/ip_forward
ip link set lo up
brctl addbr br-lan
# BusyBox cannot name the peer. The kernel calls it veth0.
pair() {
    ip link add name "$1" type veth
    ip link set veth0 name "$2"
    ip link set "$1" up
    ip link set "$2" up
}
pair lan1 client0
pair pon0 olt0
brctl addif br-lan lan1
ip link set br-lan up
ip addr add 192.168.58.1/24 dev br-lan
for name in pon0 olt0; do
    ip link add link $name name $name.600 type vlan id 600
    ip link set $name.600 up
done
printf '3\n6\n58,15\n' >/tmp/uf-router/options
@DAEMON@ --log-facility=- >/dev/null 2>&1 &
for attempt in 1 2 3 4 5; do
    [ ! -s /tmp/uf-router/dnsmasq.pid ] || break
    sleep 1
done
mknod /tmp/ask p
mknod /tmp/answer p
flow-peer client0 olt0.600 br-lan pon0.600 </tmp/ask >/tmp/answer 2>/tmp/errors &
exec 3>/tmp/ask 4</tmp/answer
ask() {
    step="$*"
    echo "$*" >&3
    read -r answer <&4 || answer='The peer ended'
    [ "$answer" = ok ] || { echo "$step: $answer"; return 1; }
}
net=/sys/class/net
. /usr/libexec/uf-router
# The packaged tools work on real guest devices, rules and connections.
# Only the grant and the lease are made up.
same_link() { [ "$(cat "$net/$dev/ifindex")" = "$idx" ]; }
check_service() { same_link; }
pause=0
lease_current() {
    sleep "$pause"
    uf-lease "$dev" "$idx" "$address" "$gateway" "$dns1" "$dns2"
}
lease() {
    read -r now _ </proc/uptime
    expires=$((${now%%.*} + $1))
}
hold() {
    # For the length of one step. One transaction, never an empty set.
    printf 'flush set ip uf_ipoe live\nadd element ip uf_ipoe live { "%s" timeout 600s }\n' "$wan" | nft -f -
}
dns1=203.0.113.53 dns2=203.0.113.54
dev=pon0.600
idx=$(cat "$net/$dev/ifindex")
wan=$dev wan_idx=$idx held=1
address=198.51.100.20/24 gateway=198.51.100.1
ip addr add "$address" dev "$dev"
ip route add default via "$gateway" dev "$dev" metric 600 onlink
nft -f - <<EOF
table ip probe {
    counter slow { }
    chain forward {
        type filter hook forward priority -200;
        tcp dport 7000 counter name slow
        tcp sport 7000 counter name slow
        udp dport 7000 counter name slow
        udp sport 7000 counter name slow
    }
}
EOF
slow() { nft list counter ip probe slow | awk '$1=="packets" {print $2}'; }
lease 900
router_open
hold
all='0 1024'
ask open $all
[ "$(cat $table/nf_conntrack_count)" = 1024 ]
echo "Verified: @STEP0@"
# Three frames open a TCP connection, and a datagram flow enters the fast
# path with its third. Everything after that must stay beside the rules.
ask talk $all
before=$(slow)
[ "$before" = 3072 ]
ask talk $all
ask talk $all
ask talk $all
step="frames beside the fast path: $before, then $(slow)"
[ "$(slow)" = "$before" ]
echo "Verified: @STEP1@"
max=$(cat $table/nf_conntrack_max)
echo 1024 > $table/nf_conntrack_max
# A full table makes room by dropping datagram flows, even some in the fast
# path. It must spare every TCP connection, and the others must return.
ask storm 1024 448
ask tcp $all
echo "$max" > $table/nf_conntrack_max
ask again $all
ask talk $all
echo "Verified: @STEP2@"
# The owner stops refreshing. Its own process must close the fast path.
lease 11
router_due=0
router_refresh
ask talk $all
step='end of the fast path without an owner'
left=30
while nft list flowtables | grep -q 'flowtable fast'; do
    [ "$left" -gt 0 ]
    left=$((left - 1))
    sleep 1
done
ask blocked $all
echo "Verified: @STEP3@"
step='second start'
router_close
# Slower than the wait of the process that watches the owner.
pause=6
lease 900
router_open
hold
ask talk $all
ask talk $all
before=$(slow)
ask talk $all
[ "$(slow)" = "$before" ]
step=withdrawal
router_close
ask blocked $all
[ "$(nft list tables)" = 'table ip probe' ]
echo "Verified: @STEP4@"
step='lone address'
ip route del default via "$gateway" dev "$dev" metric 600
ip addr del "$address" dev "$dev"
address=198.51.100.20/32 gateway=100.64.0.1
ip addr add "$address" dev "$dev"
ip route add default via "$gateway" dev "$dev" metric 600 onlink
pause=0
lease 900
router_open
hold
# The old connections ended with the old address.
ask fresh $all
ask talk $all
before=$(slow)
ask talk $all
[ "$(slow)" = "$before" ]
router_close
echo "Verified: @STEP5@"
trap - EXIT
echo FLOWS_VM_OK
reboot -f
'''


def main():
    script = INIT
    for i, step in enumerate(STEPS):
        script = script.replace(f'@STEP{i}@', step)
    lines = boot(900, script, packaged=('bin/mknod',), options=CLOCK,
                 extra={'usr/bin/flow-peer': (BASE/'router-vm/flow-peer').read_bytes()}).splitlines()
    for marker in (*(b'Verified: '+step.encode() for step in STEPS), b'FLOWS_VM_OK'):
        if lines.count(marker) != 1:
            raise RuntimeError('Incomplete connection check: '+marker.decode())


if __name__ == '__main__':
    main()
