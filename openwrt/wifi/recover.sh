# Appended to the common uf-ap functions by candidate.py. One explicit
# recovery attempt for an existing volatile session. Never enables a
# disabled profile, requests new credentials or runs automatically.
mode=check
default_only=0
[ "$#" = 0 ] || fail 'Usage: uf-recover'
[ ! -e /proc/mtd ] && grep -q ' / tmpfs ' /proc/mounts ||
    fail 'Expected the UF-WIFI RAM image.'
# Defer signals until cleanup knows we own the lock and the temporary file.
interrupted=0
trap 'interrupted=1' HUP INT TERM
mkdir "$lock" 2>/dev/null || fail 'Another uf-ap session is running.'
rollback=0
tmp=$(mktemp /etc/config/.uf-ap.XXXXXX) || { rmdir "$lock"; exit 1; }
same_profile() {
    [ -f "$profile" ] && [ ! -L "$profile" ] && cmp -s "$profile" "$tmp" &&
        changes=$(uci changes wireless) && [ -z "$changes" ]
}
finish_recovery() {
    result=$?
    trap '' HUP INT TERM
    if [ "$rollback" = 1 ] && ! same_profile; then
        rollback=0
        wifi down radio0 >/dev/null || :
        echo 'Profile changed during recovery.' >&2
        result=1
    fi
    # The shared cleanup routine takes its status from the last command.
    set +e
    (exit "$result")
    finish
}
trap finish_recovery EXIT
trap 'exit 1' HUP INT TERM
[ "$interrupted" = 0 ] || exit 1
[ -f "$profile" ] && [ ! -L "$profile" ] && [ -f "$template" ] ||
    fail 'Wireless profile unavailable.'
changes=$(uci changes wireless)
[ -z "$changes" ] || fail 'Pending wireless changes. Inspect UCI first.'
if cmp -s "$profile" "$template"; then
    show_status
    exit 0
fi
read_identity
cp "$profile" "$tmp"
channel=$(uci -q get wireless.radio0.channel)
valid_channel || fail 'Unexpected channel.'
frequency=$((2407 + 5 * channel))
wait_seconds=15
if uci -q get wireless.uplink >/dev/null; then
    mode=repeat
    ssid=$(uci -q get wireless.uplink.ssid)
    wait_seconds=40
fi

# Compare the complete generated profile, including section order. Keep
# secret fields out of arguments and diagnostics. Only redact two strictly
# validated key lines and never source the configuration as shell code.
{
    echo '# Managed by uf-ap'
    sed -e '/^    option ssid /d' -e "s/option disabled '1'/option disabled '0'/" \
        -e "s/option channel '1'/option channel '$channel'/" "$template"
    if [ -n "$ap_mac" ]; then printf "    option macaddr '%s'\n" "$ap_mac"; fi
    printf "    option ssid '%s'\n    option key\n" "$ap_ssid"
    if [ "$mode" = repeat ]; then
        case "$ssid" in
            ''|"$ap_ssid"|' '*|*' '|*[!a-zA-Z0-9._\ -]*) fail 'Invalid uplink.' ;;
        esac
        [ "${#ssid}" -le 32 ] || fail 'Invalid uplink.'
        cat <<EOF

config wifi-iface 'uplink'
    option device 'radio0'
    option mode 'sta'
    option network 'lan'
    option wds '1'
    option ssid '$ssid'
    option encryption 'psk2+ccmp'
    option key
EOF
    fi
} | awk -v needed="$mode" '
    NR==FNR { expected[NR]=$0; total=NR; next }
    /^    option key / {
        if ($0 !~ /^    option key \047[^\047]+\047$/) exit 1
        key = substr($0, 17, length($0)-17)
        if (length(key)>63) exit 1
        if (++n==1) {
            if (length(key)<12 || key ~ /[^a-zA-Z0-9_-]/) exit 1
            first = key
        } else if (length(key)<8 || key ~ /[^a-zA-Z0-9.!@#%+=_ -]/ || key==first) exit 1
        $0="    option key"
    }
    { if (FNR>total || $0!=expected[FNR]) exit 1 }
    END { if (FNR!=total || n!=(needed=="repeat" ? 2 : 1)) exit 1 }
' - "$tmp" || fail 'Profile changed. No recovery attempted.'
same_profile || fail 'Profile changed. No recovery attempted.'
# A WDS cable conflict requires shutdown even if the AP still reports healthy.
rollback=1
if [ "$mode" = repeat ]; then no_cables || fail 'LAN link conflicts with WDS.'; fi
unchanged() {
    same_profile || fail 'Profile changed during recovery.'
    if [ "$mode" = repeat ]; then no_cables || fail 'LAN link conflicts with WDS.'; fi
}
check_radio
if report=$(show_status 2>/dev/null); then
    unchanged
    printf '%s\n' "$report"
    rollback=0
    exit 0
fi
wifi down radio0 >/dev/null
remaining=8
while [ -e /sys/class/net/phy0-ap0 ] || [ -e /sys/class/net/phy0-sta0 ]; do
    [ "$remaining" -gt 0 ] || fail 'Radio teardown timed out.'
    sleep 1
    remaining=$((remaining - 1))
done
unchanged
iw reg get | grep -q '^country BR:' || fail 'BR regulatory domain unavailable.'
wifi up radio0 >/dev/null
while [ "$wait_seconds" -gt 0 ]; do
    sleep 1
    unchanged
    if report=$(show_status 2>/dev/null); then
        unchanged
        printf '%s\n' "$report"
        rollback=0
        exit 0
    fi
    wait_seconds=$((wait_seconds - 1))
done
fail 'Wi-Fi recovery timed out.'
