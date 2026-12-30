"""Build, check and install the image that takes the fiber to the user's place.

It is the router image with the laser, Wi-Fi at power-on, LuCI's standard menus and the
owner's settings, programs and files kept in flash. The laser turns on by itself at power-on,
with the saved data. The driver still lets no light out before the
provider's authorization. The image holds the Wi-Fi passphrase, so never publish it.
Without an option this only checks the image on the PC.
"""
import argparse
import os
from pathlib import Path
import stat

import bank
import laser
import image
import packages
import panel
import shared
import router
import translation
import wan
from luci import package as luci
from verify import TREE_SHA256, check, read_tree

HERE = image.HERE
ROOT = router.ROOT.parent/'fiber-bank'
FILENAME = 'UF-WIFI-FIBER-BANK1.uImage'
NAME = bank.FIBER
TREE = '80e87e7f335d69df0c4d5f77638ff1d7ba4c7fd4d9082bbc697bf0ac43d825cf'
CONFIG = '9a614c860559e7cca6ae91c269a6d0daab7f3618eeac2fa301dbc58df153d803'
# The owner's programs and files, up to the blank block before the unit's records.
DATA = 0x1a30000, 0x560000
# The programs that only this image has, as openwrt/build.sh makes them.
TOOLS = {'usr/bin/uf-settings': '9ba2e39631d6cb51640444fa53e24bbc0959532b2e2e5b0f0b78ecc0501f4fd3',
         'usr/bin/uf-image': 'a54225074297928145a5a638d01f6922ae7e5a6ecd4d11ad2cc94f85ab1b41f1',
         'usr/libexec/uf-upnp': '647437cff783a0ca20143d3fbe066bfc066a324855d83ce34e274ae7c5511157',
         'usr/libexec/uf-priority': 'a4527b2150c144d10cf216de2eb29a78af7f1927f93a88b5d88333c9a358fda8',
         'usr/bin/uf-link': 'a6053dba077f5be12860e21a87705b65aaaf180e0bab442065c1a5a8830bdfca', 'usr/libexec/uf-dot': '99a484b78056e7efa642f4b94382096dd27ca6d98cac764ca1f5f2035a9763a0'}
LUCI = 'usr/share/ucode/luci/'
# The panel has one menu. The bench page's controller stays as a library.
REMOVED = ('usr/share/luci/menu.d/uf-gpon.json', 'usr/share/luci/menu.d/uf-ipoe.json', LUCI+'template/ipoe.ut')
LINKS = {'usr/libexec/uf-apk/wget': '/bin/uclient-fetch',
         'etc/rc.d/S19uf-mac': '../init.d/uf-mac', 'etc/rc.d/S94uf-saved': '../init.d/uf-saved', 'etc/rc.d/S95uf-extra': '../init.d/uf-extra', 'etc/rc.d/S97uf-start': '../init.d/uf-start',
         'etc/rc.d/S97uf-ipoe': '../init.d/uf-ipoe', 'etc/rc.d/S98uf-laser': '../init.d/uf-laser',
         'etc/rc.d/S98uf-clock': '../init.d/uf-clock', 'etc/rc.d/S98uf-restart': '../init.d/uf-restart',
         'etc/rc.d/S98uf-wifi': '../init.d/uf-wifi',
         'etc/rc.d/S99uf-root': '../init.d/uf-root', 'etc/rc.d/K10uf-root': '../init.d/uf-root', 'etc/rc.d/K10uf-extra': '../init.d/uf-extra'}
BANNER = '\nUF-WIFI | Router on the fiber | Laser on at power-on | Settings and programs kept in flash\n' \
         'uf-check / uf-id status / uf-ap status / uf-gpon diagnose / uf-settings status\n\n'

# A sender cannot choose the way of a packet, the router tells nobody to take
# another one, and programs learn no addresses inside the kernel. A connection
# that nobody completes is forgotten soon.
CAREFUL = '''net.ipv4.conf.all.accept_source_route=0
net.ipv4.conf.default.accept_source_route=0
net.ipv4.conf.all.send_redirects=0
net.ipv4.conf.default.send_redirects=0
net.ipv4.tcp_rfc1337=1
net.netfilter.nf_conntrack_tcp_timeout_syn_sent=30
net.netfilter.nf_conntrack_tcp_timeout_syn_recv=30
kernel.kptr_restrict=2
'''

# The driver writes the priority of the internet VLAN itself. The second line
# of the list has the others. One look at a device is enough, unless it changes.
PRIORITIES = r'''
ready=
prioritize() {
    marks= next=
    [ ! -e "$run/vlans" ] || { read -r mode && read -r marks || :; } < "$run/vlans"
    for v in $want; do
        ! is "$net/pon0.$v/ifindex" '' && [ -n "$found" ] || continue
        entry=$v:$found rest=" $marks " priority=0
        case "$rest" in *" $v:"*) rest=${rest#*" $v:"} priority=${rest%% *} ;; esac
        # A new device starts with 0.
        case " $ready " in
            *" $entry:$priority "*) ;;
            *) case "$priority:$ready" in 0:*" $entry:"*|[1-7]:*) /usr/libexec/uf-priority "pon0.$v" "$priority" || continue ;; esac ;;
        esac
        next="$next $entry:$priority"
    done
    ready=$next
    return 0
}

reconcile() {
'''

# The VLAN of the television has a bridge of its own with one LAN port, see
# more/uf-extra. No other device of the worker may belong to a bridge.
TELEVISION = (
    ('valid() {\n', '''tv=
# In the bridge, up, and since then promiscuous.
bridged() {
    [ -n "$tv" ] && [ "$1" = "$tv" ] && [ "$(readlink "$net/pon0.$1/master" 2>/dev/null)" = ../br-tv ] &&
        { is "$net/pon0.$1/flags" 0x1103 || is "$net/pon0.$1/flags" 0x1003 || is "$net/pon0.$1/flags" 0x1102 || is "$net/pon0.$1/flags" 0x1002; }
}

valid() {
'''),
    ('''    [ ! -e "$net/pon0.$1/master" ] &&
    { is "$net/pon0.$1/flags" 0x1002 || in_use "$1"; } &&''', '''    { bridged "$1" || { [ ! -e "$net/pon0.$1/master" ] &&
        { is "$net/pon0.$1/flags" 0x1002 || in_use "$1"; }; }; } &&'''),
    ('    if [ "$mode" = auto ]; then\n', '''    was=$tv tv=
    [ ! -e /tmp/uf-extra/tv ] || read -r tv < /tmp/uf-extra/tv || :
    [ -z "$tv" ] || add "$tv" || return 1
    # After a change the old one leaves the bridge, and then it can go.
    [ -z "$was" ] || [ "$was" = "$tv" ] || [ ! -e "$net/pon0.$was/master" ] ||
        { ip link set "pon0.$was" nomaster && ip link set "pon0.$was" down; } || return 1
    if [ "$mode" = auto ]; then
'''),
)

# A save also keeps when it was, if a time server has set the clock. The time
# comes first: a text that was cut on its way still ends without a new line,
# and is refused. "undo" gets the number of the save that the page showed.
MOMENTS = (
    ('case "$#:${1:-}" in\n', "moment() { [ ! -e /tmp/uf-clock ] || date +%s; }\n\ncase \"$#:${1:-}\" in\n"),
    ('    1:set|1:erase)\n', '    1:set|1:undo|1:erase)\n'),
    ('        uf-settings "$1" > /dev/null\n',
     '        case "$1" in\n'
     '            set) { echo "saved=$(moment)"; cat; } ;;\n'
     '            undo) read -r seen; echo "$seen $(moment)" ;;\n'
     '        esac | uf-settings "$1" > /dev/null\n'),
    ('login | vlans | set | erase', 'login | vlans | set | undo | erase'),
)

# The internet client writes down what it sees change, for the history on the
# page. "why" is known where a session is taken back, and "online" says that
# there was one. The shell does all of it alone, see uf-note.
HISTORY = (
    ('. /usr/libexec/uf-router\n', ". /usr/libexec/uf-router\n. /usr/libexec/uf-note\n"
                                   "online= why=fault said= had= causes='last=none phase=0 trips=0'\n"),
    ('    echo 0 > "$router_conf/br-lan/forwarding" || return 1\n',
     '    echo 0 > "$router_conf/br-lan/forwarding" || return 1\n'
     '    [ ! -e "$router_conf/br-guest" ] || echo 0 > "$router_conf/br-guest/forwarding" ||\n'
     '        [ ! -e "$router_conf/br-guest" ] || return 1\n'
     '    router_sides 0 || return 1\n'),
    ('    guard=${guard%%"$newline"*}\n', '    guard=${guard%%"$newline"*}\n'
     '    [ "${guard#* }" = "$causes" ] || { causes=${guard#* }; note stop $causes; }\n'),
    ('    route_error=0\n', '    route_error=0\n    [ -z "$online" ] || { online= said=1; note down $why; }\n'),
    ("        clear|retry)\n            withdraw || fail 'VLAN changed.'\n",
     '        clear|retry)\n            [ "$1" = clear ] || [ -n "$online" ] || note net silent\n'
     "            why=lease\n            withdraw || fail 'VLAN changed.'\n            why=fault\n"),
    ("    withdraw || fail 'VLAN changed.'\n    check_service 1 0",
     "    why=renew\n    withdraw || fail 'VLAN changed.'\n    why=fault\n    check_service 1 0"),
    ('    progress active\n', '    progress active\n    online=1 said=\n    note up "$access" "$vid"\n'
     '    if [ -n "$had" ] && [ "$had" != "$address" ]; then\n'
     '        if [ "${had%/*}" = "${address%/*}" ]; then note net prefix; else note net address; fi\n'
     '    fi\n    had=$address\n'),
    ("    echo 'uf-ipoe: Clearing an interrupted session.'\n",
     "    echo 'uf-ipoe: Clearing an interrupted session.'\n    note clear\n"),
    ("choice=$(select_service \"$binding\") || fail 'Ineligible or ambiguous initial GPON service.'",
     "choice=$(select_service \"$binding\") || { said=1; note net service; fail 'Ineligible or ambiguous initial GPON service.'; }"),
    ('    choice=$(select_service "$binding") || fail "Requires',
     '    choice=$(select_service "$binding") ||\n'
     '        { [ "$binding" = binding=unavailable ] || { said=1; note net service; }; fail "Requires'),
    ('unambiguous authorized handoff ($request)."\n', 'unambiguous authorized handoff ($request)."; }\n'),
    # Keep automatic selection strict even when uf-online replaces the client.
    # Reject a different handoff before creating or raising any interface.
    ('vid=${choice#* }\n', '''vid=${choice#* }
if [ "$request" = auto ] && [ "${UF_IPOE_PIN-auto}" != auto ] && [ "$UF_IPOE_PIN" != "$vid" ]; then
    said=1
    note net service
    fail 'GPON handoff changed.'
fi
'''),
    # Report the first confirmed VID once, before either PPPoE or DHCP runs.
    ('    progress discover\n    wan=$dev wan_idx=$idx\n', '''    if [ "$request" = auto ] && [ "${UF_IPOE_PIN-}" = auto ]; then
        echo "$vid" >&8 || fail 'Could not remember the automatic GPON handoff.'
        UF_IPOE_PIN=$vid
        exec 7<&- 8>&-
    fi
    progress discover
    wan=$dev wan_idx=$idx
'''),
    ('start_session() {\n', 'start_session() {\n    said=\n    note line up\n'),
    ("    retire || fail 'Could not retire the previous IPoE session.'\n",
     "    why=line\n    retire || fail 'Could not retire the previous IPoE session.'\n    why=fault\n"),
    ("        ppp_ended || fail 'Could not retire the PPPoE session.'\n",
     '        was=$online online=\n'
     "        ppp_ended || { online=$was; fail 'Could not retire the PPPoE session.'; }\n"
     '        if [ -n "$was" ]; then note down ppp "$code"; else note net call "$code"; fi\n'),
    ("    trap '' INT TERM HUP\n    retire || result=1\n",
     "    trap '' INT TERM HUP\n    [ \"$stop\" = 0 ] || why=stop\n    retire || result=1\n"
     '    [ "$result:$stop:$said" != 1:0: ] || note net fault\n'),
)


# A connection that a protocol in uf-guard agreed on is expected, and needs no
# opening. Everything else needs one:
# a forwarded port only leads where the list of this moment says, in both
# directions and also for a connection that is already open. "still" has the
# addresses that paused devices used, against what still arrives for them.
# "guests" has the bridge of the guest network while it may reach the internet.
# It meets the same permission and the same rules as the LAN, except that no
# port leads there.
OPENING = 'ct original protocol . ct original proto-dst . ct reply ip saddr . ct reply proto-src != @open drop'
LISTS = f'''add set ip uf_ipoe open {{ type inet_proto . inet_service . ipv4_addr . inet_service; flags interval; }}
add set ip uf_ipoe quiet {{ type ether_addr; }}
add set ip uf_ipoe still {{ type ipv4_addr; size 256; flags dynamic,timeout; timeout 2m; }}
add set ip uf_ipoe guests {{ type iface_index; }}
add chain ip uf_ipoe aim
add chain ip uf_ipoe down
add rule ip uf_ipoe route iif $router_lan oifname != {{ "br-smart", "wg-home" }} ether saddr @quiet ip saddr 192.168.58.2-192.168.58.254 update @still {{ ip saddr }} drop
add rule ip uf_ipoe route iif $router_lan oifname != {{ "br-smart", "wg-home" }} ether saddr @quiet drop
add rule ip uf_ipoe route iif @guests ether saddr @quiet ip saddr 192.168.59.2-192.168.59.254 update @still {{ ip saddr }} drop
add rule ip uf_ipoe route iif @guests ether saddr @quiet drop
add rule ip uf_ipoe route iifname "br-smart" oif @live ether saddr @quiet ip saddr 192.168.56.2-192.168.56.254 update @still {{ ip saddr }} drop
add rule ip uf_ipoe route iifname "br-smart" oif @live ether saddr @quiet drop
add rule ip uf_ipoe route iif @live ip daddr @still drop
add rule ip uf_ipoe route iifname "wg-out" ip daddr @still drop
$router_clamp
'''
# The other networks of the home, see more/uf-extra: things that must not reach
# the computers (br-smart), the owner's phones from outside (wg-home) and the
# tunnel for chosen devices (wg-out). Each has one name, and without the network
# the rule matches nothing. The tunnel's own rules keep those devices out of the
# usual way.
SIDES = '''add rule ip uf_ipoe route iifname "br-smart" oif @live ip saddr 192.168.56.2-192.168.56.254 ip daddr != 192.168.56.0/21 goto up
add rule ip uf_ipoe route iifname "wg-home" oif @live ip saddr 192.168.57.2-192.168.57.254 ip daddr != 192.168.56.0/21 ct state new,established,related accept
add rule ip uf_ipoe route iif @live oifname { "br-smart", "wg-home" } ip saddr != 192.168.56.0/21 ip daddr 192.168.56.0/23 ct status snat ct state established,related accept
add rule ip uf_ipoe route iif $router_lan oifname { "br-smart", "wg-home", "wg-out" } ip saddr 192.168.58.2-192.168.58.254 accept
add rule ip uf_ipoe route iifname "wg-home" oif $router_lan ip saddr 192.168.57.2-192.168.57.254 accept
add rule ip uf_ipoe route iifname "wg-home" oifname "br-smart" ip saddr 192.168.57.2-192.168.57.254 accept
add rule ip uf_ipoe route iifname { "br-smart", "wg-home", "wg-out" } oifname { "br-lan", "wg-home" } ct state established,related accept
'''
FORWARDS = f'''add rule ip uf_ipoe route iif @live oif $router_lan ip saddr != 192.168.58.0/24 ip daddr 192.168.58.2-192.168.58.254 ct status dnat goto down
add rule ip uf_ipoe down ct status expected ct state established,related accept
add rule ip uf_ipoe down {OPENING}
add rule ip uf_ipoe down ct state new,established,related accept
add chain ip uf_ipoe target {{ type nat hook prerouting priority dstnat; policy accept; }}
add rule ip uf_ipoe target iif @live ip saddr != 192.168.58.0/24 ip daddr ${{address%/*}} goto aim
add rule ip uf_ipoe route iif @guests oif @live ip saddr 192.168.59.2-192.168.59.254 ip daddr != 192.168.58.0/23 goto up
add rule ip uf_ipoe route iif @live oif @guests ip saddr != 192.168.58.0/23 ip daddr 192.168.59.2-192.168.59.254 ct status snat ct state established,related accept
{SIDES}add chain ip uf_ipoe translate '''


def lists(script, more):
    """The router's functions with the owner's lists."""
    return edited(script,
                  ('6,$dns1${dns2:+,$dns2}"', '6,${router_dns:-$dns1${dns2:+,$dns2}}"'),
                  ('$router_clamp\n', LISTS),
                  # The door of the owner's own VPN. WireGuard answers nobody without a key.
                  ('add rule ip uf_ipoe ingress iifname "pon0*" drop\n',
                   'add set ip uf_ipoe doors { type inet_service; }\n'
                   'add rule ip uf_ipoe ingress iif $wan_idx iifname "$wan" udp dport @doors accept\n'
                   'add rule ip uf_ipoe ingress iifname "pon0*" drop\n'),
                  # A LAN port can belong to the guests or to the smart home.
                  ('        router_ports="$router_ports, $router_port"\n    done\n',
                   '        router_ports="$router_ports, $router_port"\n    done\n'
                   '    for router_port in $(ls "$net/br-guest/brif" "$net/br-smart/brif" 2>/dev/null); do\n'
                   '        case "$router_port" in lan[1-4]) router_ports="$router_ports, $router_port" ;; esac\n    done\n'),
                  ('add rule ip uf_ipoe up ct state established jump quick\n',
                   # Without a code, port 53 is the only way of a guest. There its limit counts.
                   'add rule ip uf_ipoe up iif @guests udp dport 53 ct state established accept\n'
                   'add rule ip uf_ipoe up ct direction reply ct status expected ct state established,related accept\n'
                   f'add rule ip uf_ipoe up ct direction reply ct status dnat {OPENING}\n'
                   'add rule ip uf_ipoe up ct state established jump quick\n'),
                  ('add chain ip uf_ipoe translate ', FORWARDS),
                  ('    router_again=\n    # One interrupt',
                   '    router_guarded\n    router_again= router_applied=$router_rule////// router_lent= router_lead= router_still= router_told=none router_tries=0 router_guest=\n    router_read\n    # One interrupt'),
                  ('    router_options "$1" &&\n    printf', '    router_options "$1" &&\n    { router_inform || :; } &&\n    printf'),
                  ('router_conf=/proc/sys/net/ipv4/conf\n', 'router_conf=/proc/sys/net/ipv4/conf\nrouter_six=/proc/sys/net/ipv6/conf\n'),
                  ('ip saddr 192.168.58.2-192.168.58.254 masquerade\n',
                   'ip saddr 192.168.58.2-192.168.58.254 masquerade\n'
                   'add rule ip uf_ipoe translate oif $wan_idx ip saddr 192.168.59.2-192.168.59.254 masquerade\n'
                   'add rule ip uf_ipoe translate oif $wan_idx ip saddr 192.168.56.0/23 masquerade\n'),
                  # Whoever kept the other networks going without this session hands over first.
                  ('router_open() {\n', 'router_open() {\n    [ ! -e /tmp/uf-extra/held ] || /usr/libexec/uf-extra release || return 1\n'),
                  ('    if [ "$wan" != "$dev" ]; then\n        # pppd can remove',
                   '    router_shut || router_error=1\n    router_sides 0 || router_error=1\n    if [ "$wan" != "$dev" ]; then\n        # pppd can remove'),
                  ('    router_due=$((router_now + 3))\n}', '    router_due=$((router_now + 3))\n    router_lists || :\n}')) + more


def ringing(script):
    """The PPPoE guard with the door of the owner's own VPN."""
    return edited(script, ('add rule ip uf_ppp ingress iifname "$ppp_dev" drop\n',
                           'add set ip uf_ppp doors { type inet_service; }\n'
                           'add rule ip uf_ppp ingress iifname "$ppp_dev" udp dport @doors accept\n'
                           'add rule ip uf_ppp ingress iifname "$ppp_dev" drop\n'))


def check_tree(dtb):
    """The bench tree plus the laser and the three flash windows."""
    blob = image.BOARD.read_bytes()
    check(image.sha(blob) == TREE_SHA256, 'Bench tree')
    base, tree = read_tree(blob), read_tree(dtb)
    laser.take_laser(base, tree)
    wan.take_flash(base, tree, bank=bank.SIZE, **{'uf-data': DATA})
    check(tree == base, 'Board tree differs from the bench reference')
    digest = image.sha(dtb)
    check(digest == TREE, 'Unexpected tree of the fiber image for bank 1: ' + digest)


def check_config(data):
    lines = data.splitlines()
    wan.check_flash(lines)
    for option in ('NF_TABLES_IPV6', 'NF_TABLES_BRIDGE', 'NFT_LIMIT', 'SYN_COOKIES', 'NF_CONNTRACK_FTP', 'NF_NAT_FTP', 'NF_CONNTRACK_TFTP', 'NF_NAT_TFTP',
                   'NF_CONNTRACK_PPTP', 'NF_NAT_PPTP', 'NF_CT_PROTO_GRE', 'JFFS2_FS', 'JFFS2_SUMMARY', 'JFFS2_FS_XATTR', 'JFFS2_LZMA', 'JFFS2_RTIME', 'OVERLAY_FS',
                   'WIREGUARD', 'NETFILTER_INGRESS', 'NETFILTER_EGRESS', 'NF_TABLES_NETDEV', 'NFT_FWD_NETDEV', 'NF_DUP_NETDEV', 'NFT_BRIDGE_META', 'IFB', 'NET_SCH_CAKE'):
        check(f'CONFIG_{option}=y'.encode() in lines, option)
    check(not any(line.startswith((b'CONFIG_JFFS2_ZLIB=', b'CONFIG_JFFS2_FS_WRITEBUFFER=')) for line in lines), 'File system in flash')
    digest = image.sha(data)
    check(digest == CONFIG, 'Kernel configuration differs from the pinned one: ' + digest)


def edited(text, *changes):
    for before, after in changes:
        text = router.replace(text, before, after)
    return text.encode()


# The panel of this image speaks two languages, and the other images share these
# files. A text with a value inside is one text for the translation, and
# translation.marked() finds those without one. "say" is for an answer that a
# page may show later, see panel/ufwords.uc.
GPON_WORDS = (
    ("const fs = require('fs');\n", "const fs = require('fs');\nrequire('luci.ufwords');\n"),
    ("const busy = 'The GPON lane is not available for editing. Check the driver state.';",
     "const busy = () => 'The GPON lane is not available for editing. Check the driver state.';"),
    ('return [false, busy];', 'return [false, busy()];'),
    ("phase + ' · Total ' + x[4]", "phase + ' · ' + sprintf(_('Total %s'), x[4])"),
    ("'ONU-ID ' + x[4] + ' · Management GEM ' + x[5] + ' · Data GEM ' + x[8]",
     "sprintf(_('ONU-ID %s · Management GEM %s · Data GEM %s'), x[4], x[5], x[8])"),
    ("'Send ' + x[9] + ' · Receive ' + x[10]", "sprintf(_('Send %s · Receive %s'), x[9], x[10])"),
    ("'Entries into O5 ' + x[1] + ' · TO1 timeouts ' + x[2]", "sprintf(_('Entries into O5 %s · TO1 timeouts %s'), x[1], x[2])"),
    ("'GTC polling cycles ' + x[3] + ' · Interrupt faults ' + x[4]",
     "sprintf(_('GTC polling cycles %s · Interrupt faults %s'), x[3], x[4])"),
    ("'RX accepted ' + x[1] + ' · OMCI replies transmitted ' + x[2]", "sprintf(_('RX accepted %s · OMCI replies transmitted %s'), x[1], x[2])"),
    ("'Queue full ' + x[3] + ' · Stale frames dropped ' + x[4] +\n                ' · Resumed ' + x[5] + ' · Expired ' + x[6]",
     "sprintf(_('Queue full %s · Stale frames dropped %s · Resumed %s · Expired %s'), x[3], x[4], x[5], x[6])"),
    ("'Posted ' + x[1] + ' · Completed ' + x[2] + ' · Pending ' + x[4]",
     "sprintf(_('Posted %s · Completed %s · Pending %s'), x[1], x[2], x[4])"),
    ("'Discarded ' + x[3] + ' · Queue full ' + x[5] + ' · Faults ' + x[6]",
     "sprintf(_('Discarded %s · Queue full %s · Faults %s'), x[3], x[5], x[6])"),
    ("'Accepted ' + x[1] + ' · Rejected ' + x[4]", "sprintf(_('Accepted %s · Rejected %s'), x[1], x[4])"),
    ("'Previous session ' + x[2] + ' · Service inactive ' + x[3]", "sprintf(_('Previous session %s · Service inactive %s'), x[2], x[3])"),
    ("'IPv4 addresses on the interface · ' + x[6]", "sprintf(_('IPv4 addresses on the interface · %s'), x[6])"),
)
LASER_WORDS = (
    ("const node =", "const say = require('luci.ufwords').say;\nconst node ="),
    *((f"[{done}, '{text}']", f"[{done}, say('{text}')]") for done, text in (
        ('false', 'Confirm that the provider fiber is connected.'),
        ('false', 'Enter a VLAN from 1 to 4083, or leave the field empty.'),
        ('false', 'The GPON password has up to 10 characters or 20 hex digits.'),
        ('false', 'The priority is a number from 0 to 7.'), ('false', 'Invalid order.'),
        ('false', 'Fiber driver busy or unavailable. Refresh the page.'), ('true', 'The laser is already on.'),
        ('false', 'A resource is busy (error 16). GPON has not started. The router will retry automatically.'),
        ('false', 'Waiting for the first Ethernet frame. Connect a device to a LAN port. The router will retry automatically.'),
        ('false', 'Ethernet controller settings do not match the driver (error 151). Laser blocked before GPON registration.'),
        ('false', 'Stop not confirmed.'), ('true', 'Laser off, checked on the chip.'),
        ('true', 'Order accepted. Registration with the OLT can take a few seconds.'), ('false', 'The laser is still off.'))),
    ("'The driver refused the order (error ' + -now.error + '). Laser blocked.'",
     "say('The driver refused the order (error %d). Laser blocked.', -now.error)"),
)
ERRORS = {'csrftoken': 'Session expired or invalid form.', 'error404': 'Page not found.', 'error500': 'Could not open the page.'}


def spoken(text, *changes):
    return translation.marked(edited(text, *changes).decode()).encode()


def kernel_inputs():
    """Public build inputs that can change the kernel without changing the overlay."""
    paths = [HERE/name for name in ('sources.sha256', 'build.sh', 'wan/spi.patch', 'wifi/bssid.patch')]
    for pattern in ('*.patch', 'rtl*.c', 'rtl*.h', 'onu_*.c', 'onu_*.h', 'reset_*.c', 'reset_*.h'):
        paths.extend((HERE/'gpon').glob(pattern))
    return TREE, CONFIG, [(str(path.relative_to(HERE)), image.sha(path.read_bytes())) for path in sorted(paths)]


def overlay():
    """Files that differ from the router profile, without the private ones."""
    def text(name):
        return (HERE/name).read_bytes()
    base, lan = router.overlay(), wan.overlay()
    files = {
        'init': (0o755, text('fiber/init')),
        'usr/libexec/uf-root': (0o755, text('fiber/uf-root')),
        'etc/init.d/uf-root': (0o755, text('fiber/init-root')),
        **wan.guarded_tools(), 'etc/init.d/uf-saved': lan['etc/init.d/uf-saved'],
        'usr/libexec/uf-saved': (0o755, edited(
            lan['usr/libexec/uf-saved'][1].decode(),
            ("        vlans || complain 'VLAN list not restored.'\n",
             "        vlans || complain 'VLAN list not restored.'\n"
             "        /usr/libexec/uf-lan || complain 'Devices, ports and name servers not restored.'\n"),
            *MOMENTS)),
        'usr/libexec/uf-lan': (0o755, text('fiber/uf-lan')),
        'usr/libexec/uf-guard': (0o755, text('fiber/uf-guard')),
        'etc/sysctl.d/20-uf-guard.conf': (0o644, CAREFUL.encode()),
        'usr/libexec/uf-router': (0o644, lists(base['usr/libexec/uf-router'][1].decode(), text('fiber/uf-lists'))),
        'usr/libexec/uf-ppp': (0o644, ringing(base['usr/libexec/uf-ppp'][1].decode())),
        **panel.overlay(),
        'etc/banner': (0o644, BANNER.encode()),
        'etc/init.d/uf-luci': (0o755, edited(
            panel.leases(base['etc/init.d/uf-luci'][1]).decode(),
            (router.LEASE_SETUP, '# procd retries the preparation and the daemon together.'),
            ('command /usr/sbin/dnsmasq ', 'command /usr/libexec/uf-dhcp '),
            ('--dhcp-optsfile=/tmp/uf-router/options ',
             '--dhcp-optsfile=/tmp/uf-router/options --dhcp-hostsfile=/tmp/uf-router/hosts '))),
        'usr/libexec/uf-dhcp': (0o755, text('fiber/uf-dhcp')),
        'usr/libexec/uf-check-page': (0o755, text('fiber/uf-check-page')),
        'usr/libexec/uf-luci': (0o755, panel.server(text('luci/https'))),
        'etc/init.d/uf-mac': (0o755, text('fiber/init-mac')),
        'etc/init.d/uf-clock': (0o755, text('fiber/init-clock')),
        'etc/init.d/uf-restart': (0o755, text('fiber/init-restart')),
        'usr/libexec/uf-restart': (0o755, text('fiber/uf-restart')),
        'usr/libexec/uf-update': (0o755, text('fiber/uf-update')),
        'etc/init.d/uf-start': (0o755, text('fiber/init-start')),
        'etc/init.d/uf-wifi': (0o755, text('fiber/init-wifi')),
        'etc/init.d/uf-upnp': (0o755, text('fiber/init-upnp')),
        'etc/init.d/uf-drop': (0o755, text('fiber/init-drop')),
        'usr/libexec/uf-drop': (0o755, text('fiber/uf-drop')),
        'usr/libexec/uf-wifi': (0o755, text('fiber/uf-wifi')),
        **{path: (0o644, text('network') + text('fiber/network')) for path in ('etc/config/network', 'usr/share/uf-wifi/network')},
        'etc/init.d/uf-extra': (0o755, text('more/init-extra')),
        'usr/libexec/uf-extra': (0o755, text('more/uf-extra')),
        'usr/libexec/uf-spare': (0o755, text('more/uf-spare')),
        LUCI+'ufextra.uc': (0o644, text('more/ufextra.uc')),
        'etc/init.d/uf-ipoe': (0o755, text('fiber/init-ipoe')),
        'etc/init.d/uf-laser': (0o755, text('fiber/init-laser')),
        'usr/libexec/uf-laser': (0o755, text('fiber/uf-laser')),
        'usr/libexec/uf-start': (0o755, text('fiber/uf-start')),
        'usr/libexec/uf-online': (0o755, text('fiber/uf-online')),
        'usr/libexec/uf-six': (0o755, text('fiber/uf-six')),
        'usr/libexec/uf-events': (0o755, text('fiber/uf-events')),
        'usr/libexec/uf-clock': (0o755, text('fiber/uf-clock')),
        'usr/libexec/uf-note': (0o644, text('fiber/uf-note')),
        LUCI+'ufevents.uc': (0o644, text('fiber/ufevents.uc')),
        'usr/bin/uf-ipoe': (0o755, edited(wan.guarded(base['usr/bin/uf-ipoe'][1].decode()).decode(), *HISTORY)),
        # Here a service repeats the order, see uf-laser.
        LUCI+'uflaser.uc': (0o644, spoken(
            text('fiber/uflaser.uc').decode(), *LASER_WORDS,
            ('Attempts ended. Laser blocked', 'Stopped. The router tries again automatically'),
            ('Stop not confirmed. Laser blocked. Turn it off again or reboot the ONU',
             'Stop not confirmed. Laser blocked. The router checks again automatically'))),
        'usr/libexec/uf-vlans': (0o755, edited(
            shared.vlan_worker(),
            ('\nreconcile() {\n', PRIORITIES), ('    reconcile ||', '    { reconcile && prioritize; } ||'), *TELEVISION)),
        # Without a login only the VLAN may be there.
        LUCI+'ufsaved.uc': (0o644, edited(
            text('wan/ufsaved.uc').decode(), ("(x[6] == '1') != (x[7] != 'none')", "x[6] == '1' && x[7] == 'none'"),
            ("vlan: x[6] == '1' ? x[7] : null", "vlan: x[7] == 'none' ? null : x[7]"),
            ("    erase: () =>", "    undo: (seen) => run('/usr/libexec/uf-saved undo 2>/dev/null', seen + '\\n'),\n    erase: () =>"))),
        LUCI+'controller/ufipoe.uc': (0o644, spoken(
            text('luci/ufipoe.uc').decode(), ("const path = '/usr/bin/uf-ipoe';", "const path = '/usr/libexec/uf-online';"),
            # Only the grant matters here, not the whole GPON page.
            ("let gpon = require('luci.controller.ufgpon').status();\n    let grant = gpon.service.grant;",
             "let grant = require('luci.controller.ufgpon').grant();"),
            # The step by its code, for whoever has to know more than its text.
            ("    return { service, grant, busy, phase, idle, pppoe: has_pppoe() };",
             "    let step = phase ? match(line, / phase=([a-z]+)\\n$/)?.[1] ?? 'pending' : null;\n"
             "    return { service, grant, busy, phase, step, idle, pppoe: has_pppoe() };"))),
        LUCI+'controller/ufnet.uc': (0o644, text('fiber/ufnet.uc')),
        LUCI+'controller/ufgpon.uc': (0o644, spoken(
            lan[LUCI+'controller/ufgpon.uc'][1].decode(), *GPON_WORDS,
            ("        watchdog: 'Supervision time limit reached',\n",
             "        watchdog: 'Supervision time limit reached', burst: 'Laser burst alarm',\n"
             "        deactivated: 'ONU deactivated by the provider', disabled: 'ONU blocked by the provider',\n"),
            ('SLID saved. No data was sent to the OLT.', 'SLID saved. The ONU uses it when the laser turns on.'),
            # A change that waits for a restart shows a notice on every page.
            ("return [true, forget == 'slid' ? 'SLID erased.' :\n            'Erased. The value in use only changes when the router is turned off and on.'];",
             "return [true, forget == 'slid' ? 'SLID erased.' : later('Erased. The value in use only changes with a restart.')];"),
            ("'Data saved. Turn the router off and on to use it.'];", "later('Data saved. The router uses it after a restart.')];"),
            ('function apply(http) {\n', "const later = (text) => require('luci.controller.ufrestart').later(text);\n\nfunction apply(http) {\n"),
            # The C library writes a bounded repeat out in full on every use.
            ('vlans=([-0-9,]{1,84})$/);\n    if (!x ||', 'vlans=([-0-9,]+)$/);\n    if (!x || length(x[14]) > 84 ||'),
            # The list of VLANs stays in flash and has names, see ufnet.uc.
            ("let policy = split(trim(fs.readfile(settings) ?? 'auto'), ' ');",
             "let policy = split(split(trim(fs.readfile(settings) ?? 'auto'), '\n')[0], ' ');"),
            ("vlan_list(extra, 8) && index(extra, '600') < 0;", "vlan_list(extra, 8);"),
            ("return configure_vlans(http.formvalue('policy'), http.formvalue('extra'));",
             "return require('luci.controller.ufnet').save_extras();"),
            ("include('gpon', { feedback: apply(http) });", "require('luci.controller.ufnet').answer('gpon', apply(http));"),
            ('return {\n    status,\n', "return {\n    status, grant: () => service(read('onu_status')).grant,\n"))),
        **{f'{LUCI}template/{name}.ut': (0o644, edited(
            text(f'luci/{name}.ut').decode(), (says, f"{{{{ _('{says}') }}}}"), ('Back to LuCI', "{{ _('Back to LuCI') }}")))
           for name, says in ERRORS.items()},
    }
    # The root file system is in RAM or, with the owner's files, over it.
    here = b"grep -q ' / tmpfs ' /proc/mounts", b"grep -qE ' / (tmpfs|overlay) ' /proc/mounts"
    files = {path: (mode, body.replace(*here)) for path, (mode, body) in files.items()}
    # The diagnostics tell with this which image made them, and uf-root that
    # there is a new one. So it also stands for the parts made elsewhere.
    parts = (kernel_inputs(), shared.LEASE_SHA256, shared.PX5G_SHA256, *sorted(TOOLS.items()),
             packages.PACKAGES, panel.MANIFEST, (HERE/'stack/userspace.sha256').read_text())
    digest = image.sha(repr(parts).encode() + b''.join(path.encode() + body for path, (_, body) in sorted(files.items())))
    return {**files, 'etc/uf-image': (0o644, f'{NAME.decode()} {digest[:12]}\n'.encode())}


def private_files():
    files = wan.private_files()
    mode, body = files[wan.LOGIN]
    return {**files, wan.LOGIN: (mode, panel.login(body))}


def apply(files, root):
    """Turn the router profile's file list into this one, for rootfs.py."""
    for path in REMOVED:
        del files[path]
    panel.apply(files)
    tools = {path: (0o755, (root/Path(path).name).read_bytes()) for path in TOOLS}
    for path, (mode, body) in tools.items():
        digest = image.sha(body)
        check(digest == TOOLS[path], f'Unexpected MIPS build of {path}: {digest}')
    for path, (mode, content) in {**overlay(), **private_files(), **tools}.items():
        files[path] = 'file', content, mode
    for path, target in LINKS.items():
        files[path] = 'slink', target, 0o777


def check_files(files):
    files = panel.check_files(files)
    custom = overlay()
    check(not set(REMOVED) & files.keys(), 'Unexpected bench page')
    for path, (mode, body) in custom.items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'Fiber file '+path)
    for path, target in LINKS.items():
        check(stat.S_ISLNK(files[path][0]) and files[path][1].rstrip(b'\0') == target.encode(), 'Start-up link '+path)
    for path, digest in TOOLS.items():
        mode, body, _ = files[path]
        check(mode == stat.S_IFREG | 0o755 and image.sha(body) == digest, 'Program '+path)
    for path, (mode, body) in private_files().items():
        check(files[path][:2] == (stat.S_IFREG | mode, body), 'Installed password '+path)
    scripts = {path: body for path, (mode, body, _) in files.items() if stat.S_ISREG(mode)}
    check(not any(b'/proc/mtd' in body or b' / tmpfs ' in body for body in scripts.values() if body.startswith(b'#!')),
          'A script still expects no flash device')
    check({path for path, body in scripts.items() if b'uf_fiber' in body or b'laser-on' in body} ==
          {LUCI+'uflaser.uc', LUCI+'controller/ufnet.uc', 'usr/libexec/uf-laser'},
          'Another file reaches the laser')
    # The other checks leave out what comes with the package manager, and this leads there.
    del files['usr/libexec/uf-apk/wget']
    # The rest must pass the router profile's own checks. Give them their
    # originals only for the files compared above.
    ours = {*custom, *REMOVED}
    original = {path: (files[path][0] & 0o777 if path in files else 0o644, (HERE/'luci'/source).read_bytes())
                for path, source in {**luci.LOCAL, **shared.IPOE_LUCI}.items() if path in ours}
    original.update({path: entry for path, entry in router.overlay().items() if path in ours})
    for path in 'etc/config/network', 'usr/share/uf-wifi/network':
        original[path] = 0o644, (HERE/'network').read_bytes()
    original['usr/libexec/uf-vlans'] = 0o755, shared.vlan_worker().encode()
    # The other images may not hold it. Its digest is in panel.MANIFEST.
    check(files.pop('usr/sbin/odhcpd', None), 'Missing IPv6 announcements')
    PARENT['check_files']({**files, **{path: (stat.S_IFREG | mode, body, None) for path, (mode, body) in original.items()}})


def check_image(blob, dtb):
    kernel, files = PARENT['check_router'](blob, dtb)
    check(all(text in kernel for text in laser.SWITCH), 'Missing laser switch')
    check(not any(text in kernel for text in wan.RECEIVER[:2]), 'Unexpected receive test')
    return kernel, files


OWN = {'NAME': NAME, 'FILENAME': FILENAME, 'LABEL': 'Fiber image for bank 1', 'check_files': check_files,
       'check_config': check_config, 'verify_tree': check_tree, 'check_router': check_image}
PARENT = router.BASE_PROFILE


def identity():
    return router.profile(OWN)


def build(linux, dtb, output):
    with identity():
        router.build(linux, dtb, output)
    os.chmod(output/FILENAME, 0o600)


def verified_files(folder=ROOT):
    with identity():
        return router.verified_files(folder)


def verified_image(folder=ROOT):
    with identity():
        blob, _ = router.verified_contents(folder)
    check(len(bank.padded(blob)) <= bank.SIZE, 'Image exceeds the space in bank 1')
    return blob


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--config', type=Path, help=argparse.SUPPRESS)
    action.add_argument('--build', type=Path, nargs=3, metavar=('LINUX', 'DTB', 'OUTPUT'), help=argparse.SUPPRESS)
    action.add_argument('--install', action='store_true', help='Write bank 1 and boot it')
    action.add_argument('--remove', action='store_true', help='Return to bank 0, blank bank 1 and the settings')
    args = parser.parse_args()
    if args.config:
        check_config(args.config.read_bytes())
    elif args.build:
        build(*args.build)
    else:
        blob = None if args.remove else verified_image()
        if args.install or args.remove:
            bank.bench(blob, ROOT/FILENAME)


if __name__ == '__main__':
    main()
