"""Run the packaged MIPS firewall and LAN daemon on a diskless Malta guest."""
import gzip
import os
from pathlib import Path
import shlex
import stat
import subprocess as sp
from tempfile import TemporaryDirectory
from threading import Lock
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import common

import router

BASE = router.ROOT.parent
INIT = r'''#!/bin/sh
export PATH=/usr/sbin:/usr/bin:/sbin:/bin
trap 'echo ROUTER_VM_FAILED; reboot -f' EXIT
set -efu
mount -t proc proc /proc
mount -t sysfs sysfs /sys
mount -t devtmpfs devtmpfs /dev
mount -t tmpfs tmpfs /tmp
mkdir -p /tmp/uf-router /var/run
echo 0 > /proc/sys/net/ipv4/ip_forward
ip link set lo up
brctl addbr br-lan
ip link add lan1 type dummy
brctl addif br-lan lan1
ip link set lan1 up
ip link set br-lan up
ip addr add 192.168.58.1/24 dev br-lan
ip link add pon0 type dummy
ip link set pon0 up
ip link add link pon0 name pon0.600 type vlan id 600
ip link set pon0.600 up
printf '3\n6\n58,15\n' >/tmp/uf-router/options
# No syslog daemon in this minimal guest. Capture actual DHCP reloads.
@DAEMON@ --log-facility=- &
daemon=$!
for attempt in 1 2 3 4 5; do
    [ ! -s /tmp/uf-router/dnsmasq.pid ] || break
    sleep 1
done
kill -0 "$daemon"
[ "$(cat /tmp/uf-router/dnsmasq.pid)" = "$daemon" ]
nft --version
sysctl -e -p /etc/sysctl.d/11-nf-conntrack.conf
[ "$(cat /proc/sys/net/netfilter/nf_conntrack_acct)" = 0 ]
[ "$(cat /proc/sys/net/netfilter/nf_conntrack_checksum)" = 0 ]
[ "$(cat /proc/sys/net/netfilter/nf_conntrack_max)" = 16384 ]
[ "$(cat /proc/sys/net/netfilter/nf_conntrack_buckets)" = 16384 ]
ip link add eth0 type dummy
# No radio here. Another program lends its name to the Wi-Fi's transmit thread.
(exec -a 'mt76-tx phy0' /usr/sbin/dnsmasq -k -p 0 -C /dev/null) &
radio=$!
grep -c '^processor' /proc/cpuinfo
net=/sys/class/net
. /usr/libexec/uf-router
# Supply a synthetic grant and address plan. The packaged tools operate
# on real guest devices, routes, sysctls, netlink and processes.
same_link() { [ "$(cat "$net/$dev/ifindex")" = "$idx" ]; }
check_service() { [ "$1:$2" = 1:1 ] && same_link; }
lease_current() { uf-lease "$dev" "$idx" 198.51.100.20/24 198.51.100.1 "$dns1" "$dns2"; }
dns1=203.0.113.53 dns2=203.0.113.54
for dev in pon0.600 pon0; do
    idx=$(cat "$net/$dev/ifindex")
    wan=$dev wan_idx=$idx held=1
    ip addr add 198.51.100.20/24 dev "$dev"
    ip route add default via 198.51.100.1 dev "$dev" metric 600
    read -r now _ </proc/uptime
    expires=$((${now%%.*} + 120))
    lease_current
    router_open
    [ "$(cat /proc/sys/net/ipv4/ip_forward)" = 0 ]
    nft list chain ip uf_ipoe translate | grep -q masquerade
    nft list set ip uf_ipoe live | grep -Fq "\"$dev\""
    # A client's packet is matched once. What "up" does not accept meets the
    # policy, and only an established connection enters the fast path.
    nft list chain ip uf_ipoe route > /tmp/route
    grep -q 'policy drop;' /tmp/route
    [ "$(grep -c '^		iif ' /tmp/route)" = 2 ]
    [ "$(grep -c accept /tmp/route)" = 1 ]
    grep -Fxq "		iif \"br-lan\" oif @live ip saddr 192.168.58.2-192.168.58.254 ip daddr != 192.168.58.0/24 goto up" /tmp/route
    grep -q "iif @live oif \"br-lan\" .* ct status snat ct state established,related accept$" /tmp/route
    [ "$(nft list chain ip uf_ipoe up | sed -n 3,4p)" = "$(printf '\t\t%s\n' 'ct state established jump quick' 'ct state established,related,new accept')" ]
    # Every port is listed once. A Wi-Fi network added later belongs too.
    nft list flowtable ip uf_ipoe fast | grep -Fxq '		devices = { "lan1", "phy0-ap*", "pon0" }'
    # The permission is for this very interface, not for its name.
    ip link set dev "$dev" down
    ip link set dev "$dev" name renamed0
    [ "$(nft list set ip uf_ipoe live | grep -c "\"$dev\"")" = 0 ]
    nft list set ip uf_ipoe live | grep -Fq '"renamed0"'
    ip link set dev renamed0 name "$dev"
    ip link set dev "$dev" up
    ip route add default via 198.51.100.1 dev "$dev" metric 600
    grep -Fxq '6,203.0.113.53,203.0.113.54' /tmp/uf-router/options
    # LAN frames go to the second core, the Wi-Fi thread to CPU 1.
    grep -qx c "$net/eth0/queues/rx-0/rps_cpus"
    taskset -p "$radio" | grep -q ': 2$'
    router_due=0
    router_refresh
    router_close
    [ -z "$(nft list tables)" ]
    [ "$(cat "$router_conf/$dev/forwarding")" = 0 ]
    [ "$(cat "$router_conf/br-lan/forwarding")" = 0 ]
    # Between two sessions the LAN keeps its gateway and name servers.
    [ "$(cat /tmp/uf-router/options)" = "$(printf '3,192.168.58.1\n6,203.0.113.53,203.0.113.54\n58,15\n')" ]
    router_quit
    [ "$(cat /tmp/uf-router/options)" = "$(printf '3\n6\n58,15\n')" ]
    kill -0 "$daemon"
    ip route del default via 198.51.100.1 dev "$dev" metric 600
    ip addr del 198.51.100.20/24 dev "$dev"
    echo 0 > "$net/eth0/queues/rx-0/rps_cpus"
    taskset -p f "$radio"
    echo "MIPS router verified $dev"
done
kill "$radio"
kill "$daemon"
wait "$daemon"
trap - EXIT
echo ROUTER_VM_OK
reboot -f
'''


def archive(folder, template=INIT, packaged=(), extra=None):
    files = router.verified_files()
    init = files['etc/init.d/uf-luci'][1].decode().replace('\\\n', ' ')
    daemon, = (shlex.split(line)[2:] for line in init.splitlines() if 'command /usr/sbin/dnsmasq' in line)
    script = template.replace('@DAEMON@', shlex.join(daemon))
    paths = set(('bin/busybox bin/sh bin/cat bin/grep bin/chmod bin/mount bin/mkdir bin/mv bin/sleep bin/ls bin/sed '
                 'sbin/ip sbin/reboot usr/bin/awk usr/sbin/brctl usr/sbin/dnsmasq usr/sbin/nft '
                 'usr/bin/pgrep usr/bin/taskset usr/bin/uf-lease usr/libexec/uf-router etc/passwd etc/group '
                 'sbin/sysctl etc/sysctl.d/11-nf-conntrack.conf').split())
    paths.update(p for p in files if str(Path(p).parent) in ('lib', 'usr/lib') and '.so' in p)
    paths.update(packaged)
    for name, body in (extra or {}).items():
        files[name] = stat.S_IFREG | 0o755, body, None
        paths.add(name)
    files['init'] = stat.S_IFREG | 0o755, script.encode(), None
    paths.add('init')
    dirs = ('dev', 'sys', 'proc', 'tmp', 'lib', 'etc', 'bin', 'sbin', 'var',
            'etc/sysctl.d', 'usr', 'usr/bin', 'usr/lib', 'usr/libexec', 'usr/sbin', *sorted(
                {str(d) for p in packaged for d in reversed(Path(p).parents)} -
                {'.', 'etc', 'bin', 'sbin', 'usr', 'usr/bin', 'usr/lib', 'usr/libexec', 'usr/sbin'}))
    entries = [f'dir /{name} 0755 0 0' for name in dirs]
    entries.append('nod /dev/console 0600 0 0 c 5 1')
    for i, path in enumerate(sorted(paths)):
        mode, data, _ = files[path]
        if stat.S_ISLNK(mode):
            entries.append(f"slink /{path} {data.rstrip(bytes(1)).decode()} 0777 0 0")
        else:
            assert stat.S_ISREG(mode)
            source = folder/str(i)
            source.write_bytes(data)
            entries.append(f'file /{path} {source} {mode & 0o777:04o} 0 0')
    manifest = folder/'files'
    manifest.write_text('\n'.join(entries)+'\n')
    dest = folder/'guest.cpio.gz'
    dest.write_bytes(gzip.compress(sp.check_output([BASE/'gen_init_cpio', manifest]), mtime=0))
    return dest


ARCHIVE = Lock()


def boot(timeout, *args, machine=('-cpu', '24Kf'), options=(), **kwargs):
    with TemporaryDirectory() as tmp:
        # The image checks replace module globals while they run.
        with ARCHIVE:
            initrd = archive(Path(tmp), *args, **kwargs)
        try:
            output = sp.check_output([os.environ.get('UF_QEMU_SYSTEM_MIPS', 'qemu-system-mips'),
                '-M', 'malta', *machine, '-m', '128M', '-nographic', '-nodefaults',
                '-serial', 'stdio', '-nic', 'none', '-no-reboot',
                '-kernel', BASE/'router-vm/linux-6.18.68/vmlinux', '-initrd', initrd,
                '-append', 'console=ttyS0 rdinit=/init loglevel=4 panic=-1', *options], timeout=timeout,
                stdin=sp.DEVNULL)
        except (sp.CalledProcessError, sp.TimeoutExpired) as error:
            print((error.output or b'').decode(errors='replace'))
            raise
        print(output.decode(errors='replace'))
        return output


if __name__ == '__main__':
    # QEMU can hang when it runs these four CPUs in parallel.
    output = boot(90, machine=('-cpu', '34Kf', '-smp', '4', '-accel', 'tcg,thread=single'))
    if output.count(b'read /tmp/uf-router/options') != 7:
        raise RuntimeError('Missing DHCP reloads in the MIPS guest')
    for marker in (b'MIPS router verified pon0', b'MIPS router verified pon0.600', b'ROUTER_VM_OK'):
        if output.splitlines().count(marker) != 1 or b'ROUTER_VM_FAILED' in output:
            raise RuntimeError('Incomplete MIPS router check')
