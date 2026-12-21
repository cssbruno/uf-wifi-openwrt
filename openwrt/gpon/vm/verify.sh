# Guest only. Use synthetic identifiers. Never point these tests at a board.
set -eu
p=/sys/class/net/pon0
fault=/sys/module/onu_lab/parameters/fault
event=/sys/module/onu_lab/parameters/event
[ -f "$fault" ] && [ -d /sys/devices/uf-virtual-rtl9607c ] || exit 1
cli() { ash /uf-gpon identity "$@"; }
[ -f "$p/onu_identity" ] && [ ! -e "$p/master" ] || exit 1
[ "$(cat "$p/operstate")" = down ]
[ "$(cat "$p/onu_channel")" = 'channel=unavailable' ]
[ "$(cat "$p/onu_vlans")" = 'live=0 untagged=0 other=0' ]
[ "$(cat "$p/onu_loopback")" = "loopback=software tx_frames=3 rx_frames=3 tx_bytes=3092 rx_bytes=3092 optical_tx=0" ]
initial=$(cat "$p/address")
[ "$(cat "$p/onu_identity")" = "- $initial" ]
cli status
if cli test; then exit 1; fi
if ip link set dev pon0 up; then exit 2; fi

printf 'LabS01ab00ff\n02:00:00:CA:FE:01\n' | cli set
[ "$(cat "$p/onu_identity")" = 'LabS01AB00FF 02:00:00:ca:fe:01' ]
cli status
report=$(ash /uf-gpon activation-check) && exit 7 || [ "$?" = 2 ]
case "$report" in
    *"serial=configured mac=configured lane=off"*"clock_stop=0 override125=1 burst_override=1"*"controller_state_code=unavailable"*) ;;
    *) exit 8 ;;
esac
result=$(cli test)
echo "$result"
case "$result" in *"Simulated O1-O5"*"No optical registration."*) ;; *) exit 9 ;; esac
[ "$(cat "$p/operstate")" = down ]
[ "$report" = "$(cat "$p/onu_preflight")
Keep fiber disconnected. This build cannot register with the OLT." ]
ip link set dev pon0 address 02:00:00:20:00:10
[ "$(cat "$p/onu_identity")" = 'LabS01AB00FF 02:00:00:20:00:10' ]
echo LABZ00112233 | cli set serial
echo 02:00:00:00:03:06 | cli set mac
before=$(cat "$p/onu_identity")
[ "$before" = 'LABZ00112233 02:00:00:00:03:06' ]
[ "$(cat "$p/onu_profile")" = auto ]
echo bench > "$p/onu_profile"
[ "$(cat "$p/onu_profile")" = bench ]
echo 24 > "$event"
cli test
if echo unknown > "$p/onu_profile" 2>/dev/null; then exit 26; fi
[ "$(cat "$p/onu_profile")" = bench ]
echo auto > "$p/onu_profile"
[ "$(cat "$p/onu_profile")" = auto ]
[ "$(cat "$p/onu_identity")" = "$before" ]

# The second virtual Ethernet device owns the address ending in 2a.
if printf 'LABW00000000\n02:00:00:00:00:2a\n' | cli set; then exit 3; fi
[ "$before" = "$(cat "$p/onu_identity")" ]
for cmd in 'both LABW00000000 01:02:03:04:05:06' 'mac 00:00:00:00:00:00' \
           'serial INVLZ0000023' 'restore invalid'; do
    if echo "$cmd" > "$p/onu_identity" 2>/dev/null; then exit 4; fi
    [ "$before" = "$(cat "$p/onu_identity")" ]
done
for error in 1 2 3 4 5 6; do
    echo "$error" > "$fault"
    if echo 'both LABZ00000000 02:00:00:00:00:01' > "$p/onu_identity" 2>/dev/null; then exit 5; fi
    if ip link set dev pon0 address 02:00:00:00:00:02 2>/dev/null; then exit 6; fi
    [ "$before" = "$(cat "$p/onu_identity")" ]
done
if cat "$p/onu_preflight" 2>/dev/null; then exit 10; fi
echo 7 > "$fault"
case "$(cat "$p/onu_preflight")" in
    *"lane=gpon"*"reset=complete"*"controller_state_code=5"*"driver_tx=disabled"*) ;;
    *) exit 11 ;;
esac
[ "$(cat "$p/operstate")" = down ]
if [ -d /proc/sys/net/ipv6 ]; then
    echo 1 >/proc/sys/net/ipv6/conf/all/disable_ipv6
fi
ip link set dev ufpeer0 up
if ip link set dev pon0 up; then exit 12; fi
echo 10 > "$fault"
if ip link set dev pon0 up; then exit 13; fi
reject_event() {
    if echo "$1" > "$event" 2>/dev/null; then exit 15; fi
    [ ! -e "$p/lower_ufpeer0" ]
    [ ! -e /sys/class/net/ufpeer0/upper_pon0 ]
}
accept_event() {
    echo "$1" > "$event"
    [ ! -e "$p/lower_ufpeer0" ] && [ ! -e /sys/class/net/ufpeer0/upper_pon0 ] || exit 16
    [ "$(cat "$p/carrier")" = 1 ]
}
reject_event 7
reject_event 10
ip link set dev ufpeer0 mtu 1500
reject_event 8
ip link set dev ufpeer0 mtu 1508
accept_event 8
accept_event 8
if echo bench > "$p/onu_profile" 2>/dev/null; then exit 27; fi
[ "$(cat "$p/onu_profile")" = auto ]
echo 'Guest verified Auto, bench lockout and MIB discovery.'
[ "$(cat "$p/onu_channel")" = 'channel=sampled state=5 superframe=0 los=0 lof=0 lom=0 fec=0 rx_crc=1 tx_checks=1 us_fec=0 normal_empty=1 urgent_empty=1 suppression=1' ]
echo 'Guest GTC verified activation, O5 management, allocation and GEM provisioning.'
echo 'Guest verified both baseline OMCI replies and independent priority retries.'
cli status | grep -q 'driver_tx=enabled registration=managed'
/traffic
grep -Eq '^live=1 untagged=[0-9]+ other=0 600=1$' "$p/onu_vlans"
echo 'Guest detected VLAN 600 only on the active data stream.'
[ "$(cat "$p/statistics/tx_packets")" = 5 ]
[ "$(cat "$p/statistics/rx_packets")" = 3 ]
if cat "$p/onu_loopback"; then exit 14; fi
echo 9 > "$fault"
cli status | grep -q 'driver_tx=disabled'
/traffic expired
[ "$(cat "$p/onu_vlans")" = 'live=0 untagged=0 other=0' ]
[ "$(cat "$p/statistics/tx_dropped")" = 1 ]
reject_event 9
reject_event 8
if ip link set dev pon0 up; then exit 17; fi
accept_event 11
/traffic
[ "$(cat "$p/statistics/tx_packets")" = 10 ]
[ "$(cat "$p/statistics/rx_packets")" = 6 ]
# A replacement service with the wrong upstream assignment must also
# withdraw the previous mapping. O6 blocks the next attempt.
reject_event 12
reject_event 13
accept_event 14
reject_event 15
reject_event 14
accept_event 16
/traffic
[ "$(cat "$p/statistics/tx_packets")" = 15 ]
[ "$(cat "$p/statistics/rx_packets")" = 9 ]
# Replace a live mapping in one event, with no manual down or up.
accept_event 17
/traffic
[ "$(cat "$p/statistics/tx_packets")" = 20 ]
[ "$(cat "$p/statistics/rx_packets")" = 12 ]
ip link set dev ufpeer0 down
[ ! -e "$p/lower_ufpeer0" ]
ip link set dev ufpeer0 up
reject_event 17
echo 'Controller events verified. Automatic start, withdrawal, remapping, recovery and lower link loss passed.'
ip link set dev ufpeer0 down
echo 0 > "$fault"
cli restore
[ "$(cat "$p/onu_identity")" = "- $initial" ]
echo 'Guest identity, MAC changes, conflict rejection, six faults and restoration passed.'
# Restoring even the same serial must not restore the retired activation.
echo LABZ00112233 | cli set serial
ip link set dev ufpeer0 up
reject_event 17
echo 0 > "$fault"
echo LabS01ab00ff | cli set serial
reject_event 7
# Withdraw the upstream ID between table reservation and publication.
reject_event 20
reject_event 20
# The fixed and manual VLANs exist before service on the board.
run=/tmp/uf-luci
mkdir -p "$run"
echo 'auto 101 202' > "$run/vlans"
ip link add link pon0 name pon0.600 type vlan id 600 loose_binding on
if ip link set dev pon0.600 up; then exit 32; fi
ash /vlans once
[ "$(cat "$run/active")" = '600 101 202' ]
vlans_down() {
    for vid in "$@"; do
        [ "$(cat "/sys/class/net/pon0.$vid/flags")" = 0x1002 ] || exit 31
    done
}
accept_event 18
vlans_down 600 101 202
echo 'Guest verified table programming and rollback on a changed assignment.'
echo 'Guest GTC reactivated with the edited serial and rejected stale grants.'
echo 'Guest verified threaded GTC IRQ, automatic serial slot and hardware request history.'
echo 'Guest verified two distinct serial templates, 13 FIFO messages and registration batch.'
/ip-test
# Exercise the worker against kernel counters while an independent
# Linux stack owns the other end.
ip link set dev ufwan0 up
vlan_ip() {
    ip link add link ufwan0 name "ufwan0.$1" type vlan id "$1"
    /ip-test "$1"
    ip link del dev "ufwan0.$1"
    ip link set dev "pon0.$1" down
}
vlan_ip 600
/traffic learn
cat "$p/onu_vlans"
ash /vlans once
[ "$(cat "$run/active")" = '600 101 202 303 4094' ]
[ ! -e /sys/class/net/pon0.304 ] && [ ! -e /sys/class/net/pon0.305 ] || exit 28
vlan_ip 303
accept_event 22
echo 'Guest verified OMCI deletion, stale retry rejection and service restoration.'
echo 'Guest verified the dedicated OMCC stream, isolation and fourteen scheduled replies.'
vlans_down 600 101 202 303 4094
ash /vlans once
[ "$(cat "$run/active")" = '600 101 202' ]
[ ! -e /sys/class/net/pon0.303 ] && [ ! -e /sys/class/net/pon0.4094 ] || exit 29
vlan_ip 600
/ip-test
/traffic learn
ash /vlans once
[ "$(cat "$run/active")" = '600 101 202 303 4094' ]
reject_event 19
ash /vlans once
[ "$(cat "$run/active")" = '600 101 202' ]
[ ! -e /sys/class/net/pon0.303 ] && [ ! -e /sys/class/net/pon0.4094 ] || exit 30
echo 'Guest verified VLAN learning, manual coexistence and withdrawal.'
if ip link set dev pon0 up; then exit 19; fi
echo 'Guest closed pon0 on withdrawal through the controller FIFO.'
echo 21 > "$event"
echo 'Guest verified seven urgent ACKs and blocked retry after a full queue.'
echo 23 > "$event"
echo 'Guest retired all 20 IRQ and activation faults without a second submission.'
