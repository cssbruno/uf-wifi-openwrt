# SPDX-License-Identifier: GPL-2.0-only
# A pretend board for test_sharing.py. Loaded before uf-ipoe or uf-wan, whose
# paths then point below $W. Time passes only in "sleep". Every other command
# is counted per tool, so that a test can break exactly one call.
export W=@W@ SH='@SH@' LINK=pon0.@V@
read -r fault_tool fault_call fault_kind < "$W/fault"

broken() { echo "$*" >> "$W/broken"; }

# Runs before each command. An open door without its rules is the one thing
# that must never be seen, not even between two steps.
check_rules() {
    for i in br-lan pon0 "$LINK" lan4 lan4.600 ppp-wan; do
        [ ! -e "$W/proc/sys/net/ipv4/conf/$i/forwarding" ] ||
            read -r value < "$W/proc/sys/net/ipv4/conf/$i/forwarding" || value=
        [ "${value:-}" != 1 ] || [ -e "$W/nft/uf_ipoe" ] || broken "$i forwards without rules before $*"
        value=
    done
    [ ! -e "$W/sys/class/net/ppp-wan" ] || [ -e "$W/nft/uf_ppp" ] || broken "ppp-wan without its guard before $*"
}

hit() {
    check_rules "$@"
    calls=0
    [ ! -e "$W/calls/$1" ] || read -r calls < "$W/calls/$1"
    calls=$((calls + 1))
    echo "$calls" > "$W/calls/$1"
    # One line per call, also for a program of several lines.
    set -- "$1" $*
    shift
    echo "$calls $*" >> "$W/trace"
    case "$fault_tool:$fault_call" in "$1:$calls"|"$1:all") ;; *) return 0 ;; esac
    echo "$*" > "$W/hit"
    case "$fault_kind" in
        fail) return 1 ;;
        lost) ( grant 0 ) ;;
        renewed) ( grant 10 ) ;;
        term) kill -TERM $$ ;;
        killed) kill -KILL $$; exit 137 ;;
    esac
}

# A real process that has not ended, even if nobody has waited for it yet.
alive() ( [ -n "$1" ] && read -r _ _ state _ 2>/dev/null < "/proc/$1/stat" && [ "$state" != Z ] )

awk() ( hit awk "$@" || exit 1; exec awk "$@" )
grep() ( hit grep "$@" || exit 1; exec grep "$@" )
sed() ( hit sed "$@" || exit 1; exec sed "$@" )
tr() ( hit tr "$@" || exit 1; exec tr "$@" )
mv() ( hit mv "$@" || exit 1; exec mv "$@" )
ln() ( hit ln "$@" || exit 1; exec ln "$@" )
rm() ( hit rm "$@" || exit 1; exec rm "$@" )
chmod() ( hit chmod "$@" || exit 1; exec chmod "$@" )
mkfifo() ( hit mkfifo "$@" || exit 1; exec mkfifo "$@" )
mkdir() ( hit mkdir "$@" || exit 1; exec mkdir "$@" )
rmdir() ( hit rmdir "$@" || exit 1; exec rmdir "$@" )
mktemp() ( hit mktemp "$@" || exit 1; exec mktemp "$@" )
readlink() ( hit readlink "$@" || exit 1; exec readlink "$@" )
seq() ( hit seq "$@" || exit 1; exec seq "$@" )
# The tests replace the dash in the names of these two programs.
# The radio's threads are tested in test_radio.py. This PC may have the same.
pgrep() ( hit pgrep "$@" )
uf_settings() ( hit uf-settings "$@" )
date() ( hit date "$@" && [ "$*" = +%u%H%M ] && show "$W/date" )

show() {
    [ -r "$1" ] && [ ! -d "$1" ] || return 1
    while IFS= read -r line || [ -n "$line" ]; do printf '%s\n' "$line"; done < "$1"
}
cat() (
    hit cat "$@" || exit 1
    case "$1" in
        */comm)
            # A new process needs a moment before it has its name.
            pid=${1%/comm}
            while [ ! -e "$1" ] && alive "${pid##*/}"; do command sleep .01; done ;;
    esac
    show "$1"
)

ls() (
    hit ls "$@" || exit 1
    [ "$1" = -ln ] || exec ls "$@"
    # The test does not run as root, and the host may add a mode suffix.
    set -- $(command ls -ln "$2") || exit 1
    echo "${1%[.+]} $2 0 0"
)

# Signals to dnsmasq are recorded. All others are real, and a client gets
# real time to end, since the pretend time does not wait for it.
kill() {
    if [ "$1" = -HUP ]; then
        ( hit kill "$@" && [ -e "$W/proc/$2" ] && echo reload >> "$W/reloads" )
        return
    fi
    # A program that was just started already has its own signal handlers.
    [ "$1" != "${client:-}" ] || while [ ! -e "$W/client" ] && alive "$1"; do command sleep .01; done
    command kill "$@" || return
    [ "$1" = -0 ] || [ -e "$W/nudge" ] || (
        for pid in "$@"; do :; done
        read -r client 2>/dev/null < "$W/client" && [ "$pid" = "$client" ] || exit 0
        while [ -e "$W/client" ] && alive "$pid"; do command sleep .01; done
        # After SIGKILL the kernel removes what the client had.
        [ ! -e "$W/client" ] || client_ends "$pid"
    )
}

# Real time, for what runs in the background. It ends with an aborted test.
moment() {
    [ -e "$W/fault" ] && [ "$(($(real_time) - started))" -lt 900 ] || exit 0
    command sleep "$1"
}
real_time() ( read -r clock _ < /proc/uptime; echo "${clock%%.*}" )
started=$(real_time)

now() { read -r clock _ < "$W/proc/uptime"; echo "${clock%%.*}"; }

# The watcher stays asleep until a test lets it follow the clock.
doze() {
    until=$(($(now) + $1))
    echo "$until" > "$W/until.new" && command mv "$W/until.new" "$W/until"
    while [ ! -e "$W/free" ] || [ "$(now)" -lt "$until" ]; do
        # The real program ends together with the shell that waits for it.
        [ -z "${watcher:-}" ] || alive "$watcher" || { command rm -rf "$W/proc/$watcher"; exit 1; }
        moment .02
    done
}

sleep() (
    # Only the watcher of the fast path sleeps this long.
    if [ "$1" = 5 ]; then doze 5; exit 0; fi
    hit sleep "$@" || exit 1
    # In one step, because the watcher reads the clock and the permission at any
    # moment. It would take an empty file for the end of the permission.
    echo "$(($(now) + $1)).00 0" > "$W/proc/uptime.next" && command mv "$W/proc/uptime.next" "$W/proc/uptime"
    read -r tick < "$W/tick"
    tick=$((tick + 1))
    echo "$tick" > "$W/tick"
    [ ! -e "$W/at.$tick" ] || . "$W/at.$tick"
    [ "$tick" -lt 200 ] || { broken 'did not stop'; kill -KILL $$; }
)

nft_line() {
    # MODE LINE. The first pass checks, the second one applies.
    set -- "$1" "$2" $2
    case "$2" in
        'create table ip '*)
            if [ "$1" = check ]; then [ ! -e "$W/nft/$6" ] && created=$6; return; fi
            : > "$W/nft/$6"; return ;;
        'add chain ip '*|'add rule ip '*|'add set ip '*|'add flowtable ip '*|\
        'flush chain ip uf_ipoe quick'|'destroy flowtable ip uf_ipoe fast') table=$6 ;;
        # The owner's lists, in the fiber image.
        'delete flowtable ip uf_ipoe fast') table=$6; [ "$1" != check ] || [ -e "$W/fast" ] || return 1 ;;
        'flush chain ip uf_ipoe aim'|'flush set ip uf_ipoe '*|'add element ip uf_ipoe '*) table=$6 ;;
        *) broken "unknown nft line: $2"; return 1 ;;
    esac
    if [ "$1" = check ]; then [ "$table" = "$created" ] || [ -e "$W/nft/$table" ]; return; fi
    case "$2" in
        # With a permission in force it may hold connections at once.
        'add flowtable '*) if [ -s "$W/live" ]; then echo used; else echo on; fi > "$W/fast" ;;
        'destroy flowtable '*|'delete flowtable '*) command rm -f "$W/fast" ;;
        'flush chain ip uf_ipoe aim') without_lines ' uf_ipoe aim ' ;;
        'flush set '*) without_lines "add element ip uf_ipoe $7 " ;;
        'flush chain '*) ;;
        *) echo "$2" >> "$W/nft/$table" ;;
    esac
}

# Forget what a list held before.
without_lines() {
    command grep -v -e "$1" -e '^add rule ip uf_ipoe aim ' "$W/nft/uf_ipoe" > "$W/nft.kept" || :
    [ "$1" = ' uf_ipoe aim ' ] || command grep '^add rule ip uf_ipoe aim ' "$W/nft/uf_ipoe" >> "$W/nft.kept" || :
    command mv "$W/nft.kept" "$W/nft/uf_ipoe"
}

nft() (
    hit nft "$@" || exit 1
    case "$*" in
        '-f -')
            text= created=
            while IFS= read -r line; do text="$text$line
"; done
            for mode in check apply; do
                while IFS= read -r line; do
                    [ -z "$line" ] || nft_line "$mode" "$line" || exit 1
                done <<TEXT
$text
TEXT
            done ;;
        'flush set ip uf_ipoe live') [ -e "$W/nft/uf_ipoe" ] && : > "$W/live" ;;
        'list table ip '*) [ -e "$W/nft/$4" ] ;;
        'list tables') command ls "$W/nft" ;;
        'delete table ip '*)
            [ -e "$W/nft/$4" ] && command rm "$W/nft/$4" || exit 1
            [ "$4" != uf_ipoe ] || command rm -f "$W/live" "$W/fast" ;;
        *) broken "unknown nft $*"; exit 1 ;;
    esac
)

routes() {
    # /proc/net/route follows the routes.
    { echo 'Iface Destination Gateway Flags RefCnt Use Metric Mask'
      while read -r kind _; do
          [ "$kind" != default ] || echo 'x 00000000 0 3 0 0 600 00000000'
      done < "$W/routes"; } > "$W/proc/net/route"
}

without() {
    # FILE LINE: remove one line, or fail if it is not there. A route may
    # be named without its gateway.
    found=1 kept=
    while IFS= read -r line; do
        case "$found:$line" in
            "1:$2"|"1:${2%% dev *} via "*" dev ${2#* dev }") found=0 ;;
            *) kept="$kept$line
" ;;
        esac
    done < "$1"
    printf %s "$kept" > "$1"
    return "$found"
}

add_link() {
    # NAME INDEX PARENT FLAGS
    command mkdir -p "$W/sys/class/net/$1" "$W/proc/sys/net/ipv4/conf/$1" "$W/proc/sys/net/ipv6/conf/$1"
    echo "$2" > "$W/sys/class/net/$1/ifindex"
    echo "$3" > "$W/sys/class/net/$1/iflink"
    echo "$4" > "$W/sys/class/net/$1/flags"
    echo 1 > "$W/sys/class/net/$1/carrier"
    echo 1492 > "$W/sys/class/net/$1/mtu"
    echo 1 > "$W/proc/sys/net/ipv4/conf/$1/accept_redirects"
    for file in ipv4/conf/$1/forwarding ipv4/conf/$1/arp_ignore ipv6/conf/$1/disable_ipv6; do
        echo 0 > "$W/proc/sys/net/$file"
    done
    : > "$W/addr/$1"
}

drop_link() {
    [ -e "$W/sys/class/net/$1" ] || return 0
    command rm -rf "$W/sys/class/net/$1" "$W/proc/sys/net/ipv4/conf/$1" "$W/proc/sys/net/ipv6/conf/$1" "$W/addr/$1"
    case "$1" in
        pon0.*) without "$W/proc/net/vlan/config" "$1 | ${1#pon0.} | pon0" || : ;;
    esac
    without "$W/routes" "default dev $1 metric 600" || :
    routes
}

ip() (
    hit ip "$@" || exit 1
    [ "$1" != -4 ] || shift
    case "$*" in
        'addr show dev '*) show "$W/addr/$4" ;;
        'addr add '*) [ -e "$W/addr/$5" ] && echo "    inet $3 scope global $5" >> "$W/addr/$5" ;;
        'addr del '*) without "$W/addr/$5" "    inet $3 scope global $5" ;;
        'addr flush dev '*) : > "$W/addr/$4" ;;
        'route show') show "$W/routes" ;;
        'route add '*|'route del '*)
            action=$2
            shift 2
            if [ "$action" = add ]; then
                case "$*" in *"dev ppp-wan "*) [ -e "$W/sys/class/net/ppp-wan" ] || exit 1 ;; esac
                echo "$*" >> "$W/routes"
            else
                # As in the kernel, which does not compare this flag.
                without "$W/routes" "$*" || without "$W/routes" "$* onlink" || exit 1
            fi
            routes ;;
        'route get '*)
            read -r _ peer _ < "$W/addr/ppp-wan" && command grep -q '^default dev ppp-wan' "$W/routes" &&
            echo "$3 dev ppp-wan src $peer uid 0" ;;
        'link set dev '*)
            [ -e "$W/sys/class/net/$4" ] || exit 1
            if [ "$5" = up ]; then echo 0x1003; else echo 0x1002; fi > "$W/sys/class/net/$4/flags" ;;
        'link add link '*)
            [ ! -e "$W/sys/class/net/$6" ] && read -r parent < "$W/sys/class/net/$4/ifindex" &&
            add_link "$6" 77 "$parent" 0x1002 && echo "$6 | ${10} | $4" >> "$W/proc/net/vlan/config" ;;
        'link del dev '*) [ -e "$W/sys/class/net/$4" ] && drop_link "$4" ;;
        *) broken "unknown ip $*"; exit 1 ;;
    esac
)

permitted() { read -r index end < "$W/live" && [ "$index" = "$1" ] && [ "$end" -gt "$(now)" ]; }

# The program itself is tested in test_lease.c.
uf_lease() (
    # This one runs beside the supervisor, so its calls have no fixed order.
    if [ "$1" = live ]; then
        # The process that waits for it, as the real /proc would show it.
        read -r _ _ _ watcher _ < /proc/self/stat
        command mkdir "$W/proc/$watcher"
        printf 'sh %s\0' "$0" > "$W/proc/$watcher/cmdline"
        doze 5
        while permitted "$2"; do doze 1; done
        command rm -rf "$W/proc/$watcher"
        exit
    fi
    hit uf-lease "$@" || exit 1
    case "$1" in
        status)
            # The driver is busy until this moment.
            [ ! -e "$W/busy" ] || { read -r busy < "$W/busy"; [ "$(now)" -ge "$busy" ] || exit 1; } ;;
        only)
            case "$3" in 192.168.59.*) link=br-guest ;; *) link=br-lan ;; esac
            read -r index < "$W/sys/class/net/$link/ifindex" && [ "$index" = "$2" ] &&
            { read -r _ address _ && ! read -r _; } < "$W/addr/$link" && [ "$address" = "$3" ]
            exit ;;
        allow)
            [ "$3" -ge 1 ] && [ "$3" -le 10 ] || broken "permission for $3 s"
            [ -e "$W/nft/uf_ipoe" ] || exit 1
            echo "$2 $(($(now) + $3))" > "$W/live.next" && command mv "$W/live.next" "$W/live"
            command cat "$W/live" >> "$W/permits"
            # From now on it may hold connections, so something must watch it.
            [ ! -e "$W/fast" ] || echo used > "$W/fast"
            exit ;;
        *)
            read -r index < "$W/sys/class/net/$1/ifindex" && [ "$index" = "$2" ] &&
            { read -r _ address kind peer _ && ! read -r _; } < "$W/addr/$1" && [ "$address" = "$3" ] || exit 1
            if [ "$1" = ppp-wan ]; then
                [ "$kind $peer" = "peer $4/32" ] || exit 1
                route="default dev $1 metric 600"
            else
                route="default via $4 dev $1 metric 600 onlink"
            fi
            { read -r found && ! read -r _; } < "$W/routes" && [ "$found" = "$route" ]
            exit ;;
    esac
    show "$W/binding"
    echo 'guard=running last=none phase=0 trips=0'
    read -r _ _ _ generation _ < "$W/binding"
    [ -n "$generation" ] || { echo handoffs=unavailable; exit; }
    link=$W/sys/class/net/$LINK index=0 up=0 count=0
    if [ -e "$link" ]; then
        read -r index < "$link/ifindex"
        read -r flags < "$link/flags"
        up=$((flags & 1))
        while read -r _; do count=$((count + 1)); done < "$W/addr/$LINK"
    fi
    echo "handoffs=v1 $generation ${LINK#*.}:$index:$up:$up:$count:0"
    # A second binding can turn up between the first check and its retry.
    if [ -e "$W/next-binding" ]; then command mv "$W/next-binding" "$W/binding"; fi
)

# A client waits in the background until it is stopped. This is the process
# that the supervisor started and watches.
client() {
    trap - EXIT
    read -r pid _ < /proc/self/stat
    trap 'client_ends "$pid"; exit 5' TERM INT HUP
    command mkdir "$W/proc/$pid"
    printf '%s\0' "$@" > "$W/proc/$pid/cmdline"
    echo "$1" > "$W/proc/$pid/comm"
    echo "$pid" > "$W/client.new"
    command mv "$W/client.new" "$W/client"
    while :; do
        moment .02
        [ ! -e "$W/hangup" ] || { read -r code < "$W/hangup"; command rm "$W/hangup"; client_ends "$pid"; exit "$code"; }
    done
}

client_ends() {
    trap '' TERM INT HUP
    # A second signal for the supervisor while it waits for this process.
    [ ! -e "$W/nudge" ] || { command kill -TERM $$; command sleep .15; }
    [ -e "$W/linger" ] || drop_link ppp-wan
    command rm -rf "$W/proc/$1" "$W/client"
}

udhcpc() {
    echo "$UF_IPOE_RUN" > "$W/session"
    echo "$*" >> "$W/clients"
    client udhcpc "$@"
}

pppd() {
    [ ! -e "$W/client" ] || broken 'two PPP clients'
    [ -e "$W/nft/uf_ppp" ] || broken 'dialed without the guard'
    echo "$*" >> "$W/clients"
    client pppd "$@"
}

# What the timeline of a test can do. The supervisor is in "sleep" meanwhile.
has_client() {
    [ -n "${client:-}" ] || return 1
    while [ ! -e "$W/client" ]; do
        alive "$client" || return 1
        command sleep .01
    done
}

dhcp() (
    # EVENT ADDRESS ROUTER SECONDS DNS...
    has_client && [ -e "$W/session" ] || exit 0
    read -r session < "$W/session"
    event=$1 host=$2 router=$3 lease=$4
    shift 4
    env UF_IPOE_RUN="$session" interface="$LINK" ip="$host" subnet="${DHCP_MASK:-255.255.255.0}" router="$router" \
        lease="$lease" dns="$*" $SH "$W/usr/bin/uf-ipoe" "$event" || :
)

ppp() (
    # LOCAL PEER [DNS1 [DNS2]]
    has_client || exit 0
    set +f
    for folder in "$W/tmp/uf-wan/session" "$W"/tmp/uf-ipoe/session.*; do
        [ ! -d "$folder" ] || session=$folder
    done
    [ -n "${session:-}" ] || exit 0
    add_link ppp-wan "$(($(now) + 100))" 0 0x10d1
    echo "    inet $1 peer $2/32 scope global ppp-wan" > "$W/addr/ppp-wan"
    [ -z "${3:-}" ] || export DNS1="$3"
    [ -z "${4:-}" ] || export DNS2="$4"
    $SH "$W/@CALLBACK@" ppp-wan pppoe 0 "$1" "$2" "$session" || :
)

hangup() {
    has_client || return 0
    echo "$1" > "$W/hangup"
    while [ -e "$W/client" ]; do command sleep .01; done
}

grant() {
    if [ "$1" = 0 ]; then echo binding=unavailable; else
        echo "binding=v1 epoch=2 revision=4 generation=$1 state=5 onu_id=42 omcc_gem=427 alloc_id=1451 tcont=32769 gem=1724 queue_us=32770 queue_ds=35 omci=basic encrypted=${2:-0} untagged=0 vlans=${LINK#*.}${3:+ olt_config=$3}"
    fi > "$W/binding"
}
stop() { command kill -TERM $$; }
[ -e "$W/binding" ] || grant 9
