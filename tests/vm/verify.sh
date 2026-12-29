# Guest only. Use synthetic identifiers. Never point these tests at a board.
set -eu
p=/sys/class/net/pon0
fault=/sys/module/onu_lab/parameters/fault
event=/sys/module/onu_lab/parameters/event
[ -f "$fault" ] && [ -d /sys/devices/uf-virtual-rtl9607c ] || exit 1
cli() { ash /uf-gpon identity "$@"; }
binding() { ash /uf-gpon binding; }
guard() { ash /uf-gpon guard; }
lan_exchange() {
    # Check the shared receiver and binding on both sides of the LAN run.
    lan_binding=$(cat "$p/onu_binding")
    lan_ingress=$(cat "$p/onu_ingress")
    /ip-test lan
    [ "$lan_binding" = "$(cat "$p/onu_binding")" ] || exit 69
    [ "$lan_ingress" = "$(cat "$p/onu_ingress")" ] || exit 70
}
recovery_sample() {
    # Bound the counter reads by two matching service captures.
    first=$(cat "$p/onu_binding")
    for attr in guard gtc dma data ingress; do
        value=$(cat "$p/onu_$attr")
        echo "Recovery $1 $2 $attr $value"
    done
    [ "$first" = "$(cat "$p/onu_binding")" ] || exit 58
    echo "Recovery $1 $2 onu $first"
    if [ "$2" = before ]; then lan_exchange; fi
}
show_dma() {
    counts=$(ash /uf-gpon dma)
    echo "Guest $counts"
    counts=$(ash /uf-gpon gtc)
    echo "Guest $counts"
}
check_guard() {
    snapshot=$(guard)
    case "$snapshot" in
        "guard=$1 last=$2 phase=$3 trips="[1-9]*) echo "Guest $snapshot" ;;
        *) echo "Unexpected guard state $snapshot"; exit 50 ;;
    esac
}
[ "$(guard)" = 'guard=idle last=none phase=0 trips=0' ]
echo
show_dma
show_data() {
    counts=$(ash /uf-gpon data)
    [ "$counts" = "$(cat "$p/onu_data")" ] || exit 59
    echo "Guest $counts"
    counts=$(ash /uf-gpon ingress)
    [ "$counts" = "$(cat "$p/onu_ingress")" ] || exit 60
    echo "Guest $counts"
}
show_data
show_binding() {
    record=$(binding)
    case "$record" in
        "binding=v1 "*) echo "Guest binding $record" ;;
        *) exit 49 ;;
    esac
}
[ "$(binding)" = 'binding=unavailable' ]
[ -f "$p/onu_identity" ] && [ ! -e "$p/master" ] || exit 1
[ "$(cat "$p/operstate")" = down ]
[ "$(cat "$p/onu_channel")" = 'channel=unavailable' ]
[ "$(ash /uf-gpon optics)" = 'europa_v1 state=unavailable calibration=unverified' ]
[ "$(ash /uf-gpon gmac)" = 'gmac=v1 shared=down' ]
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
[ "$(ash /uf-gpon gmac)" = 'gmac=v1 shared=matched' ]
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
[ "$(binding)" = 'binding=unavailable' ]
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
echo 'Guest verified bounded reservation retries, expiry and automatic recovery.'
/traffic
[ "$(cat "$p/statistics/tx_packets")" = 15 ]
[ "$(cat "$p/statistics/rx_packets")" = 9 ]
# Replace a live mapping in one event, with no manual down or up.
accept_event 17
cat /sys/module/onu_lab/parameters/queue_progress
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
# 96 earlier refusals, four supply trips, five phase deadlines, 28 interlock
# faults, one wrong MAC state, seven stale bindings and 192 GMAC faults.
case "$(guard)" in
    # The 14 additional profile faults must each trip the guard once, and so
    # does an assignment that finds the message queue full.
    "guard=running last=dma phase=0 trips=348") ;;
    *) echo "Guest automatic activation failed $(guard) $(cat "$p/onu_service")"; exit 64 ;;
esac
echo 'Guest rejected 64 shared GMAC read faults, a missing reader and seven DMA layout faults.'
echo 'Guest rejected three invalid timing limits and four supply faults before calibration.'
echo 'Guest rejected 192 GMAC read faults across three startup checks before O2.'
echo 'Guest stopped at five lane and reset deadlines without retry or implicit release.'
echo 'Guest rejected seven stale DMA states before reset without reclaiming them.'
echo 'Guest rejected four I2C bindings, seven busy segments, four short stages and 24 invalid SMBus completions.'
# Withdraw the upstream ID between table reservation and publication.
reject_event 20
reject_event 20
# The fixed and manual VLANs exist before service on the board.
run=/tmp/uf-luci
mkdir -p "$run"
echo 'auto 101 202' > "$run/vlans"
ip link add link pon0 name pon0.600 type vlan id 600 loose_binding on
if ip link set dev pon0.600 up; then exit 32; fi
# A real Linux bridge accepts a regular Ethernet port but neither PON
# endpoint. Also check interface creation before any grant exists.
ip link add name testbr type bridge
ip link add name testport type dummy
ip link set dev testport master testbr
if ip link set dev pon0 master testbr; then exit 52; fi
if ip link set dev pon0.600 master testbr; then exit 53; fi
for vid in 4084 4094; do
    if ip link add link pon0 name reserved type vlan id "$vid"; then exit 54; fi
done
if ip link add link pon0 name provider type vlan protocol 802.1ad id 44; then exit 55; fi
if ip link add link pon0.600 name nested type vlan id 303; then exit 56; fi
[ ! -e /sys/class/net/pon0.600/master ]
[ ! -e /sys/class/net/pon0/master ]
ip link del dev testport
ip link del dev testbr
cat /sys/module/onu_lab/parameters/lan_guard
echo 'Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.'
# Use the guest's copper path for both the management route and HTTPS.
ip addr add 192.168.58.1/24 dev ufpeer0
if [ -x /usr/bin/uf-ipoe ]; then
    [ "$(cat "$p/onu_handoffs")" = handoffs=unavailable ]
    /ip-test ipoe-idle
fi
umask 077
/qemu /mips/px5g selfsigned -der -days 1 -newkey ec -pkeyopt ec_paramgen_curve:P-256 \
    -keyout /tmp/lan.key -out /tmp/lan.crt -subj /O=OpenWrt/CN=UF-WIFI \
    -addext extendedKeyUsage=serverAuth -addext subjectAltName=DNS:uf-wifi-ram 2>/tmp/px5g.log
/qemu /mips/uhttpd -f -h /www -S -R -n 1 -N 8 -t 25 -T 15 \
    -s 192.168.58.1:443 -K /tmp/lan.key -C /tmp/lan.crt &
web_pid=$!
route_absent() {
    [ "$(/uf-route withdrawn 198.51.100.2 198.18.0.53)" = 'ufroute=v1 state=withdrawn ifindex=0 checked=4' ]
}
route_mismatch() {
    rc=0
    result=$(/uf-route "$@" 2>&1) || rc=$?
    [ "$rc" = 1 ] && [ "$result" = 'ufroute=v1 state=mismatch' ] || exit 64
}
route_fallback() {
    route_absent
    for dst in 198.51.100.2 198.18.0.53; do
        ip route add "$dst/32" dev ufpeer0
        route_mismatch withdrawn 198.51.100.2 198.18.0.53
        ip route del "$dst/32" dev ufpeer0
        route_absent
    done
    echo "fallback=v1 phase=$1 peer=refused dns=refused restored=2"
    if [ "$1" != initial ]; then lan_exchange; fi
}
# A pass drops its list when the driver answers EBUSY to a read, because
# another process held RTNL. The service repeats the pass every 5 seconds.
vlans_once() {
    pass=0
    ash /vlans once
    while [ ! -f "$run/active" ]; do
        pass=$((pass+1))
        [ "$pass" -lt 5 ] || exit 73
        echo "Guest repeated VLAN pass $pass"
        sleep 1
        ash /vlans once
    done
}
route_fallback initial
vlans_once
[ "$(cat "$run/active")" = '600 101 202' ]
vlans_down() {
    for vid in "$@"; do
        [ "$(cat "/sys/class/net/pon0.$vid/flags")" = 0x1002 ] || exit 31
    done
}
if [ -x /usr/bin/uf-ipoe ]; then
    /ip-test handoff untagged &
    first_owner=$!
    while [ ! -f /tmp/ipoe-pending ]; do
        kill -0 "$first_owner" || exit 72
        sleep 1
    done
    [ "$(binding)" = binding=unavailable ] || exit 72
fi
accept_event 18
show_binding
case "$(cat "$p/onu_service")" in
    "service=configured phase=5 omcc=1 ext=1 sync=2 rx=0 tx=0 tcont=1 gem=1 iw=0 lock=0 live=1") ;;
    *) cat "$p/onu_service"; exit 45 ;;
esac
vlans_down 600 101 202
if ip link set dev pon0.101 up; then exit 46; fi
vlans_down 101
echo 'Guest verified table programming and rollback on a changed assignment.'
echo 'Guest verified 4096 switch VLAN rows, five port checks, 20 bus faults and LAN resync.'
echo 'Guest GTC reactivated with the edited serial and rejected stale grants.'
echo 'Guest verified threaded GTC IRQ, automatic serial slot and hardware request history.'
echo 'Guest verified RTL8290 SMBus reads, pre-start drift and eight bus failures.'
echo 'Guest verified supply feedback, guarded lane initialization and seven startup faults.'
cat /sys/module/onu_lab/parameters/lane_guard
echo 'Guest verified startup deadline, idle supply and inhibit loss and pre-IRQ retirement.'
echo 'Guest verified two distinct serial templates, 13 FIFO messages and registration batch.'
if [ -x /usr/bin/uf-ipoe ]; then
    wait "$first_owner"
    ip link set dev ufwan0 up
    ip link add link ufwan0 name ufwan0.303 type vlan id 303
    /ip-test handoff 303
    ip link del dev ufwan0.303
    vlans_down 600 101 202
fi
/ip-test
# Exercise the stand-alone utility on a real guest FIB. The native
# address remains configured after the first IP test. No traffic is sent.
expected="ufroute=v1 state=active ifindex=$(cat "$p/ifindex") checked=4"
ip route add 198.18.0.53/32 via 192.0.2.2 dev pon0
[ "$(/uf-route active pon0 192.0.2.1 192.0.2.2 192.0.2.2 198.18.0.53)" = "$expected" ]
route_mismatch active pon0 192.0.2.3 192.0.2.2 192.0.2.2 198.18.0.53
route_mismatch active pon0 192.0.2.1 192.0.2.2 192.0.2.3 198.18.0.53
route_mismatch active pon0.600 192.0.2.1 192.0.2.2 192.0.2.2 198.18.0.53
route_mismatch active pon0 192.0.2.1 192.0.2.2 - 198.18.0.53
ip route del 198.18.0.53/32 via 192.0.2.2 dev pon0
ip route add 198.18.0.53/32 dev ufpeer0
route_mismatch active pon0 192.0.2.1 192.0.2.2 192.0.2.2 198.18.0.53
ip route del 198.18.0.53/32 dev ufpeer0
[ "$(/uf-route active pon0 192.0.2.1 192.0.2.2 - 192.0.2.3)" = "$expected" ]
echo 'routecli=v1 direct=1 gateway=1 refused=5'
# Exercise the worker against kernel counters while an independent
# Linux stack owns the other end.
lease_round=0
vlan_ip() {
    # Moving the untagged peer back to this namespace leaves it down.
    ip link set dev ufwan0 up
    ip link add link ufwan0 name "ufwan0.$1" type vlan id "$1"
    case "$1" in
        600)
            lease_round=$((lease_round + 1))
            ash /uf-gpon wan
            if [ -x /usr/bin/uf-ipoe ] && [ "${2:-}" = watchdog ]; then
                /ip-test 600 "$lease_round" watchdog &
                watch_peer=$!
                while [ ! -f /tmp/ipoe-withdrawn ]; do
                    kill -0 "$watch_peer" || exit 71
                    sleep 1
                done
                return 0
            fi
            /ip-test 600 "$lease_round" "${2:-normal}"
            ;;
        *) /ip-test "$1" ;;
    esac
    ip link del dev "ufwan0.$1"
    if [ -z "${2:-}" ]; then ip link set dev "pon0.$1" down; fi
}
vlan_ip 600
/traffic learn
cat "$p/onu_vlans"
vlans_once
[ "$(cat "$run/active")" = '600 101 202 303 4083' ]
[ ! -e /sys/class/net/pon0.304 ] && [ ! -e /sys/class/net/pon0.305 ] || exit 28
vlan_ip 303 keep
ip link set dev pon0.600 up
[ "$(cat /sys/class/net/pon0.303/carrier)" = 1 ]
[ "$(cat /sys/class/net/pon0.600/carrier)" = 1 ]
# Two independent addresses, so deleting one does not remove the other.
# Hold them across an OMCI change that authorizes the same VID.
ip addr add 198.51.100.201/32 dev pon0.600
ip addr add 198.51.100.202/32 dev pon0.600
# Keep the native address from /ip-test and the one on the learned
# 303. Also exercise VID zero, a closed upper and the highest usable VID.
ip addr add 192.0.2.201/32 dev pon0
ip addr add 203.0.113.201/32 dev pon0.303
ip link add link pon0 name pon0.0 type vlan id 0 loose_binding on
ip addr add 192.0.2.200/32 dev pon0.0
ip addr add 192.0.2.202/32 dev pon0.202
ip addr add 192.0.2.203/32 dev pon0.4083
wan_index=$(cat /sys/class/net/pon0.600/ifindex)
wan_check() {
    sample=$(cat "$p/onu_wan")
    expected="wan=v2 vid=600 ifindex=$wan_index generation=$1 allowed=1 up=$2 carrier=$2 ipv4=$3 stale=$4"
    [ "$sample" = "$expected" ] || { echo "$sample"; exit 60; }
    echo "Cutover $sample"
}
wan_check 9 1 2 0
reject_event 22
cat /sys/module/onu_lab/parameters/queue_trace
[ "$(binding)" = 'binding=unavailable' ]
if ip link set dev pon0 up; then exit 65; fi
ip addr del 192.0.2.201/32 dev pon0
if ip link set dev pon0 up; then exit 66; fi
ip addr del 192.0.2.1/24 dev pon0
ip link set dev pon0 up
[ "$(cat "$p/carrier")" = 1 ]
show_binding
for vid in 0 202 303 4083; do
    if ip link set dev "pon0.$vid" up; then exit 67; fi
done
# A peer with the same VID must not clear the ONU's stale marker.
ip link add link ufwan0 name test303 type vlan id 303
ip addr add 192.0.2.204/32 dev test303
ip addr del 192.0.2.204/32 dev test303
ip link del dev test303
ip addr del 203.0.113.201/32 dev pon0.303
if ip link set dev pon0.303 up; then exit 68; fi
ip addr del 203.0.113.1/24 dev pon0.303
ip link set dev pon0.303 up
ip link set dev pon0.303 down
ip addr del 192.0.2.200/32 dev pon0.0
ip link set dev pon0.0 up
ip link del dev pon0.0
ip addr del 192.0.2.203/32 dev pon0.4083
ip link set dev pon0.4083 up
ip link set dev pon0.4083 down
# Replacing a still-blocked device must not poison the new interface.
ip link del dev pon0.202
ip link add link pon0 name pon0.202 type vlan id 202 loose_binding on
ip addr add 192.0.2.205/32 dev pon0.202
ip link set dev pon0.202 up
ip addr del 192.0.2.205/32 dev pon0.202
ip link set dev pon0.202 down
echo 'Guest verified native IPv4 and independent residual blocks on VIDs 0, 202, 303 and 4083.'
wan_check 10 0 2 1
if ip link set dev pon0.600 up; then exit 61; fi
ip addr del 198.51.100.201/32 dev pon0.600
wan_check 10 0 1 1
if ip link set dev pon0.600 up; then exit 62; fi
ip addr del 198.51.100.202/32 dev pon0.600
wan_check 10 0 0 0
# A static address added after cleanup is a new configuration, even when
# added before opening the interface. Ordinary down/up must still work.
ip addr add 198.51.100.203/32 dev pon0.600
ip link set dev pon0.600 up
ip link set dev pon0.600 down
ip link set dev pon0.600 up
wan_check 10 1 1 0
ip addr del 198.51.100.203/32 dev pon0.600
ip link set dev pon0.600 down
wan_check 10 0 0 0
echo 'Guest verified OMCI deletion, stale retry rejection and service restoration.'
echo 'Guest verified extended OMCI over DMA, 1980-byte RX, retries and MIC rejection.'
echo 'Guest verified the dedicated OMCC stream, isolation and fourteen scheduled replies.'
vlans_down 600 101 202 303 4083
echo 'Guest closed two active VLANs during OMCI reprovisioning.'
vlans_once
[ "$(cat "$run/active")" = '600 101 202' ]
[ ! -e /sys/class/net/pon0.303 ] && [ ! -e /sys/class/net/pon0.4083 ] || exit 29
vlan_ip 600
/ip-test
/traffic learn
vlans_once
[ "$(cat "$run/active")" = '600 101 202 303 4083' ]
old_index=$(cat /sys/class/net/pon0.303/ifindex)
ip link del dev pon0.303
ip link add link pon0 name pon0.303 type vlan id 303 loose_binding on
replacement=$(cat /sys/class/net/pon0.303/ifindex)
[ "$replacement" != "$old_index" ]
ip link set dev pon0.600 up
reject_event 19
vlans_down 600
vlans_once
[ "$(cat "$run/active")" = '600 101 202' ]
[ "$(cat /sys/class/net/pon0.303/ifindex)" = "$replacement" ] && [ ! -e /sys/class/net/pon0.4083 ] || exit 30
ip link del dev pon0.303
echo 'Guest preserved the manually replaced VLAN during withdrawal.'
echo 'Guest verified VLAN learning, manual coexistence and withdrawal.'
if ip link set dev pon0 up; then exit 19; fi
echo 'Guest closed pon0 on withdrawal through the controller FIFO.'
echo 21 > "$event"
echo 'Guest verified mixed Ethernet and OMCI DMA mapping, ordered reclaim and cancellation.'
echo 'Guest verified OMCI capacity under LAN load and LAN continuity across OMCI detachment.'
echo 'Guest verified OMCC queue wrap, backpressure and pending RX/TX retirement.'
echo 'Guest verified seven urgent ACKs and blocked retry after a full queue.'
echo 23 > "$event"
echo 'Guest rejected 24 post-reset faults before O2 and two supervision timeouts in O2.'
echo 'Guest rejected 25 OMCC faults before and after ACK, mid-word expiry, nine gate faults and seven live faults.'
echo 'Guest rejected four transient RX layout faults around an OMCI Set without posting a reply.'
echo 'Guest rejected 159 altered TX returns each for data and OMCC and verified intact controls.'
check_guard idle supply 2
show_dma
echo 'Guest verified CPU-PON isolation, DMA fencing, frame wrap, stall and reverse counter.'
echo 'Guest verified RX publication, six layout faults and LOS and LOF shutdown.'
cat /sys/module/onu_lab/parameters/receiver_status
echo 'Guest rejected 192 shared and 11 dedicated RX preparation faults, preserving simultaneous LAN IRQs.'
echo 'Guest verified OMCI DMA RX budget, stalled revision, address and end marker faults.'
echo 'Guest counted seven stale OMCI writes after dequeue.'
echo 'Guest verified NAPI RX saturation, masked wait, rescheduling and fault shutdown.'
echo 'Guest verified simultaneous GMAC and LAN IRQs, two unmask races and five source faults.'
echo 'Guest retired failed, late and missing OMCC TX completions.'
echo 'Guest retired all 24 IRQ and activation faults including five TX inhibit failures.'
echo 'Guest verified eight TO1 boundaries and five GPON interrupt route faults.'
accept_event 28
cat /sys/module/onu_lab/parameters/queue_progress
echo 'Guest entered O5 after three withheld GPON interrupts and rejected duplicate delivery.'
check_guard running supply 2
show_dma
show_binding
recovery_sample signal before
vlan_ip 600 los
recovery_sample signal during
route_fallback signal
vlans_down 600
check_guard idle signal 5
[ "$(binding)" = 'binding=unavailable' ]
case "$(cat "$p/onu_service")" in
    "service=fault phase=1 omcc=0 ext=0 sync=0 rx=0 tx=0 tcont=0 gem=0 iw=0 lock=0 live=0") ;;
    *) cat "$p/onu_service"; exit 47 ;;
esac
[ "$(cat "$p/onu_vlans")" = 'live=0 untagged=0 other=0' ]
if ip link set dev pon0.600 up; then exit 48; fi
accept_event 30
cat /sys/module/onu_lab/parameters/queue_progress
vlans_down 600
check_guard running signal 5
show_binding
recovery_sample signal after
cat /sys/module/onu_lab/parameters/rx_failover
lan_exchange
[ "$(cat "$p/onu_service")" = 'service=configured phase=5 omcc=1 ext=1 sync=2 rx=0 tx=0 tcont=1 gem=1 iw=0 lock=0 live=1' ]
vlan_ip 600 keep
echo 'Guest verified O5 recovery after LOS, fresh OMCI provisioning and stale DMA rejection.'
cat /sys/module/onu_lab/parameters/signal_history
echo 'Guest verified selective LOS acknowledgement, optical cutoff and O2 through O5.'
show_data
accept_event 31
cat /sys/module/onu_lab/parameters/queue_progress
show_data
vlans_down 600
show_binding
echo 'Guest verified conflicting encryption, RX publication drift and TX refresh drift.'
echo 'Guest verified 60 GEM observation faults, missing reader and live state change.'
cat /sys/module/onu_lab/parameters/gem_status
echo 'Guest accepted all four live idle combinations and rejected 121 queue readback faults.'
echo 'Guest rejected four unauthorized routes, three incorrect leases and 39 gated faults.'
echo 'Guest verified VLAN rollback before publication, after publication and on renewal.'
echo 'Guest fenced late data DMA across SID reuse, OMCI reservation and TX faults.'
echo 'Guest drained shared RX across SID reuse, one gap, a copper frame and two damaged descriptors.'
recovery_sample supply before
vlan_ip 600 supply
recovery_sample supply during
route_fallback supply
vlans_down 600
check_guard idle supply 5
[ "$(binding)" = 'binding=unavailable' ]
[ "$(cat "$p/onu_vlans")" = 'live=0 untagged=0 other=0' ]
if ip link set dev pon0.600 up; then exit 51; fi
accept_event 33
vlans_down 600
check_guard running supply 5
show_binding
recovery_sample supply after
cat /sys/module/onu_lab/parameters/rx_failover
lan_exchange
echo 'Guest verified O5 supply feedback loss with pending DMA and VLAN recovery.'
recovery_sample isolation before
vlan_ip 600 isolation
recovery_sample isolation during
route_fallback isolation
vlans_down 600
check_guard idle isolation 5
[ "$(binding)" = 'binding=unavailable' ]
if ip link set dev pon0.600 up; then exit 57; fi
accept_event 35
vlans_down 600
check_guard running isolation 5
show_binding
recovery_sample isolation after
cat /sys/module/onu_lab/parameters/rx_failover
lan_exchange
echo 'Guest retired the unauthorized switch path and restored VLAN 600 after a new O5 grant.'
echo 'Guest verified deferred isolation audit under RTNL and shutdown on the first completed pass.'
recovery_sample watchdog before
vlan_ip 600 watchdog
recovery_sample watchdog during
route_fallback watchdog
vlans_down 600
check_guard idle watchdog 5
[ "$(binding)" = 'binding=unavailable' ]
if ip link set dev pon0.600 up; then exit 63; fi
accept_event 37
if [ -z "${watch_peer:-}" ]; then vlans_down 600; fi
check_guard running watchdog 5
show_binding
recovery_sample watchdog after
cat /sys/module/onu_lab/parameters/rx_failover
if [ -n "${watch_peer:-}" ]; then
    : >/tmp/ipoe-resumed
    wait "$watch_peer"
    ip link del dev ufwan0.600
    vlans_down 600
fi
lan_exchange
vlan_ip 600 keep
echo 'Guest blocked data and OMCC before O5 watchdog cleanup and restored VLAN 600.'
echo 'Guest verified optical cutoff before NAPI removal during all four outages.'
show_data
show_dma
echo 25 > "$event"
vlans_down 600
check_guard running data 5
[ "$(binding)" = 'binding=unavailable' ]
echo 'Guest verified data GEM drift stops the service and retires the binding.'
cat /sys/module/onu_lab/parameters/omci_matrix
echo 'Guest verified 42 new OMCI transactions and 42 retries through DMA after service retirement.'
echo 'Guest OMCI framing accepted 48 and 52 bytes, rejected three frames before admission.'
cat /sys/module/onu_lab/parameters/omci_desc
echo 'Guest verified 84 RX and 84 TX descriptors for the OMCI inventory.'
kill "$web_pid"
wait "$web_pid" || [ "$?" = 143 ]
ip addr del 192.168.58.1/24 dev ufpeer0
ip link set dev ufpeer0 down
echo 26 > "$event"
check_guard blocked shutdown 0
[ "$(cat "$p/onu_service")" = 'service=detached' ]
echo 'Guest checking the rest state of the OMCC TX stream.'
cat /sys/module/onu_lab/parameters/tx_stream
echo 'Guest checking frames in ring 2 while management is down.'
cat /sys/module/onu_lab/parameters/rx_kept
echo 'Guest checking management SID isolation.'
cat /sys/module/onu_lab/parameters/sid_gate
echo 'Guest checking inactive RX2 memory.'
cat /sys/module/onu_lab/parameters/rx_clean
echo 'Guest checking GMAC IRQ ownership across reopen.'
cat /sys/module/onu_lab/parameters/irq_owner
echo 'Guest verified GMAC RX preparation and service status through shutdown.'
cat /sys/module/onu_lab/parameters/rx_ops
echo 'Guest verified GMAC TX stop and wake, failed doorbell, late reclaim and conduit shutdown.'
cat /sys/module/onu_lab/parameters/queue_owner
echo 'Guest verified exclusive scheduler ownership across three service recoveries.'
cat /sys/module/onu_lab/parameters/gem_windows
ip link set dev ufpeer0 up
echo 27 > "$event"
check_guard blocked shutdown 0
show_dma
show_data
[ "$(cat "$p/onu_service")" = 'service=detached' ]
map=$(cat /sys/module/onu_lab/parameters/calibration_map)
echo 38 > "$event"
# Read the records before the last event, which opens the GMAC again. The
# log still ends with them.
records=$(for name in board status_bus rx_owner supply_gpio queue_map \
    rx_gate rx_irq rx_fence rx_ring; do cat "/sys/module/onu_lab/parameters/$name"; done)
ip link set dev ufpeer0 down
last=$(cat /sys/module/onu_lab/parameters/irq_stop)
ip link set dev ufpeer0 up
echo 39 > "$event"
ip link set dev ufpeer0 down
echo 'Guest verified the owner of the whole line.'
echo 'Guest checking the calibration banks after shutdown.'
echo "$map"
echo 'Guest verified IRQ preflight shutdown and blocked restart after unconfirmed power off.'
echo "$records"
echo "$last"
