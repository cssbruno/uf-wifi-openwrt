"""Give the packaged PPPoE client a difficult provider on a diskless Malta guest.

Two servers, lost and refused answers, a server that goes silent, forged
hangups, other packet sizes, a new address on redial and a supervisor that is
stopped or killed at a bad moment. The peer watches the whole fiber link.

One guest runs at a time. Set JOBS for more, or pass the names of the scenes.
"""
from test_pppoe_vm import SEALED, STOP, play

TOOLS = r'''
order() {
    # Give one order and wait until the peer has carried it out.
    done=$(grep -c "^peer: did $1\$" /tmp/peer || :)
    ask "$1"
    seen /tmp/peer "^peer: did $1\$" 20 $((done + 1))
}
none() { if grep -E "$1" "$2"; then false; fi; }
times() { [ "$(grep -Ec "$1" /tmp/peer || :)" = "$2" ]; }
start() {
    # Wait for the grant, as the images do. The result is checked by "up".
    (umask 077; printf '%s\n' customer@test 'a"b\c#1'"'"'$x' > $login)
    grant 0
    uf-ipoe await auto >/tmp/owner 2>&1 &
    owner=$!
    seen /tmp/owner 'Waiting for the first GPON grant' 20 1
    grant 9
}
up() { seen /tmp/owner 'DNS installed on ppp-wan' "$2" "$1"; online; }
# A row of equal failures has one line in the log. Count what the peer saw.
retried() {
    seen /tmp/peer "$1" "$3" "$2"
    seen /tmp/uf-ipoe/state ' phase=retry$' 60 1
    offline
}
ended() { seen /tmp/owner "session ended ($1). Redialing" "$3" "$2"; offline; }
measure() {
    # Count the frames of the next seconds, while the station keeps sending.
    order tally
    sleep "$1"
    order tally
    eval "$(sed -n 's/^peer: tally //p' /tmp/peer | sed -n '$p')"
    [ "$sent" -gt 9 ] && [ "$outside:$foreign:$oversize" = 0:0:0 ]
}
again() {
    # The supervisor looks once a second. It dials again if it meets the
    # interface while it is down, and else keeps the call. Never does it end.
    up "$1" 40
    redials=$(grep -c Redialing /tmp/owner || :)
    times 'peer: call' $((redials + 1))
}
flows() { measure 3; [ "$echoes" -gt 9 ]; }
closed() { measure 3; [ "$inside:$late:$echoes" = 0:0:0 ]; }
stopped() {
    # Nothing of the client may survive.
    for pid in $(ls /proc | grep '^[0-9]'); do
        if [ "$(cat "/proc/$pid/comm" 2>/dev/null)" = pppd ]; then false; fi
    done
    [ ! -e /sys/class/net/ppp-wan ] && [ -z "$(nft list tables)" ] && offline
}
'''
SCENES = {
    # The cookie holds zero bytes. The server that is not chosen sends its own
    # session number, which the client must not take.
    'servers': r'''step 'two servers, lost PADO and PADS'
for setting in 'cookie 1' 'rival 1' 'lose-offer 1' 'lose-session 1'; do order "$setting"; done
start
up 1 60
times 'peer: call' 2
times 'peer: server 0 chosen with its cookie' 2
none 'wrong cookie|server 1 chosen' /tmp/peer
none Redialing /tmp/owner
step 'the other server answers first'
order 'rival 2'
order hangup
ended retry 1 30
up 2 40
times 'peer: server 1 chosen with its cookie' 1
none 'wrong cookie' /tmp/peer
order forward
times 'peer: forward ok' 1
step 'frames of strangers'
order stream
flows
index=$(cat /sys/class/net/ppp-wan/ifindex)
order strays
times 'peer: strays ignored' 1
[ "$(cat /sys/class/net/ppp-wan/ifindex)" = "$index" ]
''' + STOP,
    'unanswered': r'''step 'no server'
order 'mute 1'
start
ended retry 1 60
times 'peer: call' 2
step 'refused service'
order 'refuse 2'
order 'mute 0'
retried 'peer: server 0 chosen' 2 40
step 'server without LCP'
order 'stuck 1'
retried 'peer: server 0 chosen' 3 40
step 'recovery'
order 'stuck 0'
up 1 40
order forward
times 'peer: forward ok' 1
''' + STOP,
    # The callback of pppd cannot write its file.
    'lost': r'''step 'lost event'
order 'mute 1'
start
seen /tmp/peer 'peer: call 1' 20 1
set +f
session=$(echo /tmp/uf-ipoe/session.*)
set -f
mkdir "$session/new"
order 'mute 0'
seen /tmp/peer 'peer: .* login accepted' 60 1
read -r before _ < /proc/uptime
ended retry 1 30
read -r after _ < /proc/uptime
[ $((${after%%.*} - ${before%%.*})) -lt 8 ]
rmdir "$session/new"
step 'killed callback'
printf '#!/bin/sh\nkill -9 $$\n' > /tmp/callback
chmod 755 /tmp/callback
mount -o bind /tmp/callback /usr/bin/uf-ipoe
retried 'peer: .* login accepted' 2 60
busybox umount /usr/bin/uf-ipoe
up 1 40
order stream
flows
''' + STOP,
    'silence': r'''step 'server gone silent'
start
up 1 40
order stream
flows
order 'mute 1'
read -r before _ < /proc/uptime
ended retry 1 60
read -r after _ < /proc/uptime
# Three unanswered echo requests, ten seconds apart.
waited=$((${after%%.*} - ${before%%.*}))
[ "$waited" -ge 25 ]
[ "$waited" -le 50 ]
closed
order 'mute 0'
up 2 40
flows
''' + STOP,
    'refused': r'''step 'login file limits'
session=/tmp/inputs
mkdir $session
. /usr/libexec/uf-ppp
umask 077
long=$(printf '%063d' 7)
takes() { printf "$1" > $login; ppp_options; [ "$(cat $session/ppp)" = "$2" ]; }
refuses() { printf "$1" > $login; if ppp_options; then echo "accepted $1"; false; fi; }
takes 'a@b\nc' "$(printf 'user "a@b"\npassword "c"')"
takes 'a"\\b\n#\047$`x\n' "$(printf 'user "a\\"\\\\b"\npassword "#\047$`x"')"
takes "$long\n$long\n" "$(printf 'user "%s"\npassword "%s"' "$long" "$long")"
for text in '' 'a\n' '\nb\n' 'a\n\n' 'a\nb\nc\n' 'a b\nc\n' 'a\tb\nc\n' 'a\r\nb\r\n' 'a\303\251\nb\n' \
    "8$long\nb\n" "a\n8$long\n"; do refuses "$text"; done
printf 'a\nb\n' > /tmp/elsewhere
rm $login
ln -s /tmp/elsewhere $login
if ppp_options; then false; fi
rm $login
umask 022
step 'offers'
for good in '100.64.7.20 100.64.0.1 203.0.113.53 203.0.113.54' '10.0.0.2 10.0.0.1 10.0.0.1 -' \
    '192.168.57.255 192.168.59.0 1.1.1.1 1.1.1.1' '223.255.255.255 126.0.0.1 9.9.9.9 -'; do
    set -- $good
    [ "$4" != - ] || set -- "$1" "$2" "$3" ''
    if [ "$4" = "$3" ]; then second=; else second=$4; fi
    [ "$(DNS1=$3 DNS2=$4 ppp_offer "$1" "$2")" = "4294967295 $1 $2 $3 $second" ]
done
# A name server that cannot work is left out, and never all of them.
for poor in '- -' '10.0.0.2 -' '192.168.58.1 dns' '0.0.0.0 255.255.255.255'; do
    set -- $poor
    [ "$(DNS1=$1 DNS2=$2 ppp_offer 10.0.0.2 10.0.0.1)" = '4294967295 10.0.0.2 10.0.0.1 1.1.1.1 9.9.9.9' ]
done
for poor in '8.8.8.8 10.0.0.2' '0.0.0.0 8.8.8.8' '8.8.8.8 -'; do
    set -- $poor
    [ "$(DNS1=$1 DNS2=$2 ppp_offer 10.0.0.2 10.0.0.1)" = '4294967295 10.0.0.2 10.0.0.1 8.8.8.8 ' ]
done
for bad in '10.0.0.1 10.0.0.1 1.1.1.1' \
    '192.168.58.9 10.0.0.1 1.1.1.1' '10.0.0.2 192.168.58.1 1.1.1.1' '0.1.2.3 10.0.0.1 1.1.1.1' '127.0.0.2 10.0.0.1 1.1.1.1' '224.0.0.1 10.0.0.1 1.1.1.1' \
    '169.254.1.1 10.0.0.1 1.1.1.1' '10.0.0.256 10.0.0.1 1.1.1.1' '10.0.0.02 10.0.0.1 1.1.1.1' \
    '10.0.2 10.0.0.1 1.1.1.1' '10.0.0.2.3 10.0.0.1 1.1.1.1'; do
    set -- $bad
    if DNS1=${3-} DNS2=${4-} ppp_offer "$1" "$2"; then echo "accepted $bad"; false; fi
done
step 'refused login, then accepted'
order deny
start
ended auth 1 40
grep -q ' phase=auth$' /tmp/uf-ipoe/state
none customer /tmp/owner
none customer /tmp/uf-ipoe/state
order allow
up 1 100
# One attempt per minute. The server must not lock the account.
times 'peer: PAP login refused' 1
times 'peer: call' 2
times 'peer: call 2 after 6[0-5] s' 1
step 'server ends PPP but not PPPoE'
order terminate
ended retry 1 30
times 'peer: client accepted the termination' 1
up 2 40
''' + STOP,
    'size': r'''step 'server that accepts 1500 bytes'
order 'mru 1500'
start
up 1 40
times 'peer: client MRU 1492' 1
order stream
flows
order large
times 'peer: large ok' 1
order forward
times 'peer: forward ok' 1
step 'server that accepts 1400 bytes'
order 'mru 1400'
order hangup
ended retry 1 30
mtu=1400
up 2 40
flows
order large
times 'peer: large ok' 2
order forward
times 'peer: forward ok' 2
''' + STOP,
    'address': r'''step 'attack during the first seconds'
order stream
order 'early 1'
closed
start
up 1 40
sleep 4
order verdict
times 'peer: early intrusion blocked' 1
order 'early 0'
flows
step 'new address after a redial'
order 'offer 1'
order hangup
ended retry 1 30
closed
ip4=100.64.9.33 dns1=203.0.113.61 dns2=203.0.113.62
up 2 40
flows
step 'address that belongs to the LAN'
order 'offer 2'
order hangup
ended retry 2 30
if wait "$owner"; then false; fi
grep -q 'Invalid address, gateway or DNS offer' /tmp/owner
clean
stopped
closed
''' + SEALED,
    # The interface goes down and up between two looks of the supervisor. The
    # route is gone, but neither the session nor the grant is.
    'renegotiation': r'''step 'same address again'
rm /etc/ppp/ip-down
start
up 1 40
order stream
flows
order renegotiate
again 2
flows
step 'another address'
# The fast path can keep the old address for up to a second. That stays in the
# tunnel, but the station pauses here so that the count of such packets is zero.
order quiet
order 'offer 1'
order renegotiate
ip4=100.64.9.33 dns1=203.0.113.61 dns2=203.0.113.62
again 3
order stream
flows
step 'slow renegotiation'
printf '#!/bin/sh\nsleep 6\n' > /etc/ppp/ip-down
chmod 755 /etc/ppp/ip-down
order renegotiate
ended retry $((redials + 1)) 40
up 4 40
flows
''' + STOP,
    'owner': r'''step 'grant withdrawn while dialing'
order 'mute 1'
start
seen /tmp/peer 'peer: call 1' 20 1
grant 0
seen /tmp/owner 'Waiting for a newer GPON grant' 20 1
stopped
step 'stop while dialing'
grant 10
seen /tmp/peer 'peer: call 2' 20 1
kill "$owner"
wait "$owner"
clean
stopped
step 'owner killed in service'
order 'mute 0'
uf-ipoe watch auto >/tmp/owner 2>&1 &
owner=$!
up 1 40
order stream
flows
kill -9 "$owner"
wait "$owner" || :
# The permission lasts 10 seconds and the fast path about one more.
sleep 16
[ -e /sys/class/net/ppp-wan ]
closed
step 'new owner'
uf-ipoe watch auto >/tmp/owner 2>&1 &
owner=$!
up 1 60
grep -q 'Clearing an interrupted session' /tmp/owner
flows
''' + STOP,
}


if __name__ == '__main__':
    play(SCENES, 'address', 1, TOOLS)
