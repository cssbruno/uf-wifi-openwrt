# SPDX-License-Identifier: GPL-2.0-only
"""Scripts and checks that the images share: Wi-Fi, VLANs and the internet client."""
from contextlib import contextmanager
from pathlib import Path
import posixpath
import stat
from tempfile import TemporaryDirectory
import image
from luci.package import LOCAL
from verify import check

LEASE_SHA256 = '88a5dde78a0a4d4a9212e2c1c5ff9b1e8aa0f37aa2ace4fb520e02da7adeae23'
PX5G_SHA256 = 'dae32f4634dea2627f3bcb3619a3767c036e263f327f437d9f54a9f2b972e34d'
IPOE_LUCI = {
    'usr/share/luci/menu.d/uf-ipoe.json': 'ipoe-menu',
    'usr/share/ucode/luci/controller/ufipoe.uc': 'ufipoe.uc',
    'usr/share/ucode/luci/template/ipoe.ut': 'ipoe.ut',
}


def radio_script():
    # The image's ash can slice
    # the hex dump directly, without a pipeline for each calibration field.
    controller = (image.WIFI/'uf-ap').read_text()
    for old, new in (
        ('mac=$(echo "$dump" | cut -c9-20)', 'mac=${dump:8:12}'),
        ('for range in 171-172 177-178 189-190 481-482 489-490 495-496',
         'for offset in 170 176 188 480 488 494'),
        ('for range in 173-176 185-188', 'for offset in 172 184'),
    ):
        if controller.count(old) != 1:
            raise ValueError('Unexpected radio calibration fields')
        controller = controller.replace(old, new)
    cut = '$(echo "$dump" | cut -c"$range")'
    if controller.count(cut) != 2:
        raise ValueError('Unexpected radio calibration checks')
    return controller.replace(cut, '${dump:offset:2}', 1).replace(cut, '${dump:offset:4}')


def recovery_script():
    # Use the controller's own status checks, shutdown, lock and rollback.
    controller = radio_script()
    common, start = controller.split('read_uplink() {')
    if 'stop_radio() {' not in common or 'finish() {' not in common or 'start_radio() {' not in start:
        raise ValueError('Unexpected uf-ap structure')
    return common + (image.WIFI/'recover.sh').read_text()


def vlan_worker():
    # The client may be waiting for a new grant on an auto-learned
    # VLAN. Keep just that managed device until the supervisor exits.
    worker = (image.HERE/'luci/vlans').read_text()
    marker = '*) if ! owned "$v" ||'
    if worker.count(marker) != 1:
        raise ValueError('Unexpected VLAN retirement path')
    worker = worker.replace(marker, '*) if [ -f "/tmp/uf-ipoe/hold.$entry" ] || ! owned "$v" ||')
    # The driver refuses a status read while another process holds RTNL.
    # One such collision must not withdraw the whole VLAN list.
    sample = '        read -r live untagged other tags < "$net/pon0/onu_vlans" || return 1\n'
    if worker.count(sample) != 1:
        raise ValueError('Unexpected VLAN sampling path')
    worker = worker.replace(sample, '''\
        tries=0
        until read -r live untagged other tags < "$net/pon0/onu_vlans"; do
            tries=$((tries+1))
            [ "$tries" -lt 4 ] || return 1
            sleep 1
        done
''')
    # This runs every 5 s for as long as the router is on. Do not start a
    # program for a one-line file, nor replace a file with the same line.
    for before, after in (
        ('table=/proc/net/vlan/config\n', '''table=/proc/net/vlan/config
tagged=

is() {
    found=
    { IFS= read -r found || :; } 2>/dev/null < "$1" && [ "$found" = "$2" ]
}

# The internet client brings up the VLAN that it uses, and says which one.
in_use() {
    is "$net/pon0.$1/flags" 0x1003 && ! is "$net/pon0.$1/ifindex" '' || return 1
    index=$found
    { IFS= read -r found || :; } 2>/dev/null < /tmp/uf-ipoe/state || return 1
    case "$found" in 'ipoe=v1 '*" vid=$1 index=$index "*) ;; *) return 1;; esac
}
'''),
        ('''    [ "$(cat "$net/pon0.$1/iflink")" = "$(cat "$net/pon0/ifindex")" ] &&
    [ "$(cat "$net/pon0.$1/flags")" = '0x1002' ] &&
    grep -Eq''', '''    { is "$net/pon0.$1/flags" 0x1002 || in_use "$1"; } && ! is "$net/pon0/ifindex" '' &&
    is "$net/pon0.$1/iflink" "$found" && ! is "$net/pon0.$1/ifindex" '' || return 1
    index=$found
    [ -n "$index" ] || return 1
    # Linux gives a new index to a link with another VLAN ID.
    case " $tagged " in *" $1:$index "*) return 0;; esac
    grep -Eq'''),
        # Commit the cache only after validating every requested link.
        ('    for v in $want; do owned "$v" || return 1; done',
         '''    checked=
    for v in $want; do
        owned "$v" || return 1
        checked="$checked $v:$index"
    done
    tagged=$checked'''),
        ('''            current=$(cat "$net/pon0.$v/ifindex") || return 1
            [ "$current" = "$idx" ] || continue
''', '''            is "$net/pon0.$v/ifindex" "$idx" || { [ -n "$found" ] || return 1; continue; }
'''),
        ('''    printf '%s\\n' "$managed" > "$run/managed.new" && mv "$run/managed.new" "$run/managed" ||''',
         '''    is "$run/managed" "$managed" ||
        { printf '%s\\n' "$managed" > "$run/managed.new" && mv "$run/managed.new" "$run/managed"; } ||'''),
        ('''    printf '%s\\n' "$want" > "$run/active.new" && mv "$run/active.new" "$run/active"''',
         '''    is "$run/active" "$want" ||
        { printf '%s\\n' "$want" > "$run/active.new" && mv "$run/active.new" "$run/active"; }'''),
        ('''    reconcile || rm -f "$run/active"
    [ "${1:-}" = once ] && break''', '''    result=0
    reconcile || { result=1; [ ! -e "$run/active" ] || rm -f "$run/active"; }
    [ "${1:-}" = once ] && exit "$result"'''),
    ):
        if worker.count(before) != 1:
            raise ValueError('Unexpected VLAN worker: '+before)
        worker = worker.replace(before, after)
    return worker


@contextmanager
def local_sources():
    """Give the common byte-for-byte checker the exact LuCI sources of the images."""
    worker = 'usr/libexec/uf-vlans'
    check(LOCAL.get(worker) == 'vlans', 'Unexpected base VLAN worker')
    with TemporaryDirectory() as folder:
        source = Path(folder).resolve()/'vlans'
        body = vlan_worker().encode()
        source.write_bytes(body)
        LOCAL[worker] = source
        try:
            yield body
        finally:
            LOCAL[worker] = 'vlans'


def check_ipoe_runtime(files):
    # The guest supplies its own command links and temporary filesystem.
    # Check the corresponding startup dependencies in the actual archive.
    for path in ('bin/sh bin/cat bin/grep bin/ln bin/mkdir bin/mktemp bin/mv bin/rm bin/rmdir '
                 'bin/sleep sbin/ip sbin/udhcpc usr/bin/awk usr/bin/readlink').split():
        mode, target, _ = files[path]
        link = posixpath.join(posixpath.dirname(path).encode(), target.rstrip(b'\0'))
        check(stat.S_ISLNK(mode) and posixpath.normpath(link) == b'bin/busybox', 'IPoE command '+path)
    mode, target, _ = files['etc/resolv.conf']
    check(stat.S_ISLNK(mode) and target.rstrip(b'\0') == b'/tmp/resolv.conf', 'IPoE resolver link')
    boot = [line.strip() for line in files['etc/init.d/boot'][1].splitlines()]
    for command in (b'mkdir -p /tmp/resolv.conf.d', b'touch /tmp/resolv.conf.d/resolv.conf.auto',
                    b'ln -sf /tmp/resolv.conf.d/resolv.conf.auto /tmp/resolv.conf'):
        check(command in boot, 'IPoE resolver setup')
