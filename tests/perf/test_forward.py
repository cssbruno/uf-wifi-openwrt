#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Instructions that the router's kernel spends on one forwarded frame.

    python3 -B tests/perf/test_forward.py [FOLDER]

Builds a small kernel for QEMU's Malta board and forwards one TCP connection
between two simulated ports (port.c, guest.c), over each kind of uplink:
"ipoe" is pon0, "vlan" is pon0.600 and "pppoe" is PPPoE over pon0.600. "fast"
is an established connection in the flowtable, "slow" is the same one under the
forward rules, "new" is its first frame. "up" goes from the LAN to the fiber.
After timing, each guest also checks 200 simultaneous TCP mappings to the
same server, using the same source port on every LAN client.

Taken from the repository, so that a change there is measured here:
- the kernel patches that build.sh names and that touch the common kernel
- the compiler flags of the router images, and the options in IMAGE
- the firewall rules, as uf-router writes them
- the merging of received frames, as router.py sets it

Not measured: the GPON, switch and Ethernet drivers, the second core, and the
waits for memory and registers. QEMU counts instructions only, so a pass says
nothing about the rate of the board. The kernel is the original one plus our
patches, without those of OpenWrt.

FOLDER, or UF_PERF_BUILD, keeps the kernel between runs. It takes 1.1 GB and
defaults to work/uf-wifi-build/perf. JOBS limits the compiler.
"""
from concurrent.futures import ThreadPoolExecutor
import fcntl
import os
from pathlib import Path
import re
import subprocess as sp
import sys
import tarfile
from tempfile import TemporaryDirectory
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, OPENWRT, ROOT, kernel_options
import router

HERE = Path(__file__).resolve().parent
WORK = ROOT/'work'
KERNEL = 'linux-6.18.68'
SOURCE = WORK/f'uf-wifi-build/{KERNEL}.tar.xz'
STACK = WORK/'openwrt/out'
FOLDER = Path(os.environ.get('UF_PERF_BUILD') or WORK/'uf-wifi-build/perf')
QEMU = os.environ.get('UF_QEMU_SYSTEM_MIPS') or str(WORK/'emulation/usr/bin/qemu-system-mips')
LINKS = {'ipoe': 'pon0', 'vlan': 'pon0.600', 'pppoe': 'ppp-wan'}

# Instructions per frame when the test was last updated. The same sources,
# compiler and QEMU give the same numbers on every run. After a change that is
# worth its price, or that saves instructions, copy the new numbers from the
# output.
MEASURED = {
    'ipoe.fast.up': 1675, 'ipoe.fast.down': 1575, 'ipoe.new.up': 11784, 'ipoe.slow.up': 8659, 'ipoe.slow.down': 8535,
    'vlan.fast.up': 1895, 'vlan.fast.down': 1738, 'vlan.new.up': 12512, 'vlan.slow.up': 9303, 'vlan.slow.down': 8824,
    'pppoe.fast.up': 1916, 'pppoe.fast.down': 1829, 'pppoe.new.up': 13232, 'pppoe.slow.up': 10098, 'pppoe.slow.down': 9898,
}
# About 11 of them on the fast path make the counters of a VLAN exact: a frame
# that the driver refuses counts as dropped, not as sent.
# The fast path does not depend on the random numbers of the guest. The other
# two do, by up to 0.8% between seeds, once a change moves the start-up.
MARGIN = {'fast': 0.005, 'new': 0.02, 'slow': 0.02}

# Options that change the cost of a frame. The benchmark takes their values from
# the router image. The board's own options cannot apply to a Malta board.
IMAGE = '''
EXPERT MULTIUSER BUG SLUB_DEBUG CC_OPTIMIZE_FOR_PERFORMANCE CC_OPTIMIZE_FOR_SIZE DEBUG_SECTION_MISMATCH JUMP_LABEL HZ_100
SLAB_FREELIST_RANDOM SLAB_FREELIST_HARDENED SLAB_BUCKETS SLAB_MERGE_DEFAULT HARDENED_USERCOPY FORTIFY_SOURCE
STACKPROTECTOR INIT_STACK_NONE INIT_ON_ALLOC_DEFAULT_ON INIT_ON_FREE_DEFAULT_ON PREEMPT_NONE BPF_SYSCALL CGROUPS AUDIT SECURITY
NETFILTER_XTABLES BRIDGE_NETFILTER BRIDGE_VLAN_FILTERING BRIDGE_IGMP_SNOOPING NET_SWITCHDEV XFRM_USER
IP_MULTICAST IP_ADVANCED_ROUTER IP_MULTIPLE_TABLES IP_ROUTE_MULTIPATH IPV6 NET_SCHED NET_SCH_FQ_CODEL NET_CLS_ACT DEBUG_NET
'''.split()


def flags():
    """The compiler flags that build.sh adds for the router images."""
    return ' '.join(re.findall(r'^KCFLAGS\+="([^"]*)"$', (OPENWRT/'build.sh').read_text(), re.M)).split()


def patches():
    """The patches that build.sh applies to the kernel's common code."""
    code = re.sub(r'^\s*#.*', '', (OPENWRT/'build.sh').read_text(), flags=re.M)
    found = {}
    listed, = re.findall(r'for name in ([\w -]+); do\n *patch -d "\$ROOT/fast"', code)
    for name in [name+'.patch' for name in listed.split()]:
        files = re.findall(r'^\+\+\+ b/(\S+)', (GPON/name).read_text(), re.M)
        if all(re.match(r'(arch/mips/(include|kernel|lib|mm)|include|kernel|lib|mm|net)/', file) for file in files):
            found[GPON/name] = files
    return found


def options():
    """bench.config, and the IMAGE options as build.sh sets them for the router."""
    text = (OPENWRT/'kernel.config').read_text()
    values = {**dict.fromkeys(re.findall(r'^# CONFIG_(\w+) is not set$', text, re.M), 'n'),
              **dict(re.findall(r'^CONFIG_(\w+)=(.*)$', text, re.M))}
    for switch, name in re.findall(r' -([ed]) (\w+)', ' '+kernel_options('router')):
        values[name] = 'y' if switch == 'e' else 'n'
    config = dict(re.findall(r'^CONFIG_(\w+)=(.*)$', (HERE/'bench.config').read_text(), re.M))
    return {**config, **{name: values[name] for name in IMAGE}}


# Runs the router's own script with a pretend board, up to the point where the
# rules are loaded. nft finds the interfaces by name instead of by number.
RULES = r'''
. "$1"
net=$2 router_conf=$2/conf router_opts=$2 dev=$3 wan=$4 wan_idx=$4 held=1 dns1=192.0.2.1 dns2=
nft() { cat; }
same_link() { :; }
router_daemon() { :; }
router_lan_ok() { :; }
router_watch() { :; }
router_radio() { :; }
check_service() { return 1; }
router_options off && printf '%s\n' "$router_text" > "$2/options"
! router_open
'''


def rules(link, fast=True):
    wan = LINKS[link]
    with TemporaryDirectory() as name:
        net = Path(name)
        for path, text in {'br-lan/ifindex': 'br-lan', 'br-lan/brif/lan1': '', f'{wan}/mtu': '1492' if link == 'pppoe' else '1500',
                           'conf/br-lan/forwarding': '0', f'conf/{wan}/forwarding': '0'}.items():
            (net/path).parent.mkdir(parents=True, exist_ok=True)
            (net/path).write_text(text+'\n')
        text = sp.run(['sh', '-euc', RULES, 'rules', GPON/'uf-router', net, LINKS['ipoe' if link == 'ipoe' else 'vlan'], wan],
                      check=True, capture_output=True, text=True).stdout
    if 'flow add' not in text or f'"{wan}"' not in text:
        raise AssertionError('Unexpected rules from uf-router:\n'+text)
    if not fast:
        text = ''.join(line for line in text.splitlines(True) if 'flow add' not in line)
    # The guest has no owner that would renew the permission.
    return f'flush ruleset\n{text}add element ip uf_ipoe live {{ "{wan}" timeout 1h }}\n'


def judge(measured, limits=None):
    """The table, and what is wrong with it."""
    limits = MEASURED if limits is None else limits
    lines, wrong = [f'{"":14}{"stored":>8}{"now":>8}'], []
    for name in {**limits, **measured}:
        old, new, margin = limits.get(name), measured.get(name), MARGIN.get(name.split('.')[1])
        note = f'{100*(new/old-1):+7.1f}%' if old and new else ''
        lines.append(f'{name:14}{old or "-":>8}{new or "-":>8}{note}')
        if not old or not new:
            wrong.append(f'{name}: no {"measurement" if old else "stored number"}')
        elif new > old*(1+margin):
            wrong.append(f'{name}: {new} instructions per frame, {old} stored and {margin:.1%} allowed')
        elif new < old*(1-margin):
            lines[-1] += '  store the new number, to keep the gain'
    for link in LINKS:
        for way in ('up', 'down'):
            fast, slow = measured.get(f'{link}.fast.{way}'), measured.get(f'{link}.slow.{way}')
            if fast and slow and fast*3 > slow*2:
                wrong.append(f'{link}.{way}: the fast path does not carry the connection')
    return '\n'.join(lines), wrong


def patched(folder):
    """Bring the tree to the original sources plus our patches. An unchanged
    file keeps its date, so that make has little to do."""
    tree, original = folder/KERNEL, folder/'original'
    if not tree.is_dir():
        with TemporaryDirectory(dir=folder) as stage:
            # Without the largest parts that no Malta kernel reads.
            sp.run(['tar', '-xf', SOURCE, '-C', stage, *(f'--exclude={KERNEL}/{path}' for path in (
                'Documentation/*/*', 'arch/[!Km]*.[chS]', 'arch/[!Km]*.dts*', 'drivers/gpu/drm/amd/include', 'sound/*.c', 'tools/perf', 'tools/testing'))], check=True)
            (Path(stage)/KERNEL).rename(tree)
    applied = patches()
    ours = {'drivers/net/uf_bench_port.c': HERE/'port.c', 'drivers/net/uf_bench.h': HERE/'uf_bench.h'}
    with TemporaryDirectory(dir=folder) as name:
        stage = Path(name)
        files = {file for touched in applied.values() for file in touched} | {'drivers/net/Makefile'}
        for file in files:
            if not (original/file).exists():
                (original/file).parent.mkdir(parents=True, exist_ok=True)
                (original/file).write_bytes((tree/file).read_bytes())
        # Also the files of a patch that is no longer there.
        for path in original.rglob('*'):
            if path.is_file():
                (stage/path.relative_to(original)).parent.mkdir(parents=True, exist_ok=True)
                (stage/path.relative_to(original)).write_bytes(path.read_bytes())
        for patch in applied:
            sp.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-d', stage, '-i', patch], check=True)
        with (stage/'drivers/net/Makefile').open('a') as makefile:
            makefile.write('obj-y += uf_bench_port.o\n')
        for path in stage.rglob('*'):
            if path.is_file():
                ours[str(path.relative_to(stage))] = path
        for file, path in ours.items():
            if not (tree/file).exists() or (tree/file).read_bytes() != path.read_bytes():
                (tree/file).write_bytes(path.read_bytes())
    print('Kernel patches:', ', '.join(path.name for path in applied) or 'none', '| Flags:', *flags(), flush=True)
    return tree


def build(folder):
    tree, out, toolchain = patched(folder), folder/'kernel', (STACK/'toolchain').resolve()
    env = {'PATH': f'{toolchain}/bin:/usr/bin:/bin', 'STAGING_DIR': str(toolchain), 'LC_ALL': 'C', 'ARCH': 'mips',
           'CROSS_COMPILE': 'mips-openwrt-linux-musl-', 'KCFLAGS': ' '.join(flags()), 'KBUILD_BUILD_USER': 'openwrt',
           'KBUILD_BUILD_HOST': 'uf-wifi', 'KBUILD_BUILD_VERSION': '1', 'KBUILD_BUILD_TIMESTAMP': '2026-12-18 18:50:15 +0000'}
    out.mkdir(exist_ok=True)
    wanted = options()
    (folder/'all.config').write_text(''.join(f'CONFIG_{name}={value}\n' for name, value in wanted.items()))
    make = ['nice', '-n', '12', 'make', '-s', '-C', tree, f'O={out}', f'-j{os.environ.get("JOBS", 6)}']
    sp.run([*make, 'allnoconfig'], check=True, env={**env, 'KCONFIG_ALLCONFIG': str(folder/'all.config')})
    got = dict(re.findall(r'^CONFIG_(\w+)=(.*)$', (out/'.config').read_text(), re.M))
    wrong = [f'{name}={got.get(name, "n")}' for name, value in wanted.items() if got.get(name, 'n') != value]
    if wrong:
        raise AssertionError('The benchmark kernel refused options of the image: '+' '.join(wrong))
    sp.run([*make, 'vmlinux'], check=True, env=env)
    sp.run([f'{toolchain}/bin/mips-openwrt-linux-musl-gcc', '-std=gnu11', '-Os', '-Wall', '-Wextra', '-Werror', '-static', '-s',
            '-o', folder/'init', HERE/'guest.c'], check=True, env=env)
    archive(folder)


def archive(folder):
    """The guest's files: init, the rules, and nft with its libraries."""
    root = folder/'root'
    entries = ['dir /dev 0755 0 0', 'dir /proc 0755 0 0', 'nod /dev/console 0600 0 0 c 5 1', f'file /init {folder}/init 0755 0 0',
               'dir /lib 0755 0 0', 'dir /usr 0755 0 0', 'dir /usr/lib 0755 0 0', 'dir /usr/sbin 0755 0 0']
    root.mkdir(exist_ok=True)
    with tarfile.open(STACK/'userspace.tar.gz') as tar:
        for member in tar:
            path = member.name.removeprefix('./')
            if path != 'usr/sbin/nft' and not re.fullmatch(r'(usr/)?lib/(ld-musl|libc\.|libgcc_s|lib(nftables|nftnl|mnl|jansson)\.)[^/]*', path):
                continue
            if member.issym():
                entries.append(f'slink /{path} {member.linkname} 0777 0 0')
            else:
                (root/Path(path).name).write_bytes(tar.extractfile(member).read())
                entries.append(f'file /{path} {root/Path(path).name} 0755 0 0')
    generator = folder/'kernel/usr/gen_init_cpio'
    for link in LINKS:
        ours = []
        for kind in ('fast', 'slow'):
            (root/f'{link}.{kind}').write_text(rules(link, kind == 'fast'))
            ours.append(f'file /rules.{kind} {root}/{link}.{kind} 0644 0 0')
        (root/'list').write_text('\n'.join([*entries, *ours])+'\n')
        (folder/f'{link}.cpio').write_bytes(sp.check_output([generator, '-t', '0', root/'list']))


def run(folder, link):
    """One guest. Time passes with the instructions, 8 ns for each, and the
    random numbers have a fixed seed, so every run gives the same result."""
    gro = int(router.DEVICES['network_device']['lan1']['gro'])
    result = sp.run(['nice', '-n', '10', QEMU, '-M', 'malta', '-cpu', '24Kf', '-m', '128M', '-nographic', '-nodefaults',
                     '-serial', 'stdio', '-nic', 'none', '-no-reboot', '-seed', '1', '-rtc', 'base=2026-12-18,clock=vm',
                     '-icount', 'shift=3,sleep=off', '-kernel', folder/'kernel/vmlinux', '-initrd', folder/f'{link}.cpio',
                     '-append', f'console=ttyS0 rdinit=/init loglevel=4 panic=-1 link={link} gro={gro}'],
                    stdin=sp.DEVNULL, capture_output=True, text=True, errors='replace', timeout=170)
    lines = result.stdout.replace('\r', '').splitlines()
    if result.returncode or 'DONE' not in lines or re.search(r'^FAIL|panic - |Oops|BUG:|WARNING:', '\n'.join(lines), re.M):
        raise AssertionError(f'The {link} guest failed:\n{result.stdout}{result.stderr}')
    if 'NAT 200 clients, 199 remapped' not in lines:
        raise AssertionError(f'The {link} guest did not verify all 200 NAT mappings')
    print(f'{link}: verified 200 clients, 199 remapped ports', flush=True)
    return {f'{link}.{name}': int(ns)//8 for name, ns in (line.split()[1:] for line in lines if line.startswith('M '))}


def measure(folder):
    # Original sources and build outputs must belong to this kernel release.
    folder = folder / f"bench-{KERNEL}"
    folder.mkdir(parents=True, exist_ok=True)
    folder = folder.resolve()
    with (folder/'lock').open('w') as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        build(folder)
        with ThreadPoolExecutor(len(LINKS)) as pool:
            results = list(pool.map(lambda link: run(folder, link), LINKS))
    return {name: value for part in results for name, value in part.items()}


class Forward(unittest.TestCase):
    def test_instructions(self):
        for path in (SOURCE, STACK/'toolchain', STACK/'userspace.tar.gz', Path(QEMU)):
            self.assertTrue(path.exists(), f'No {path}. Run openwrt/build.sh --router first, and set UF_QEMU_SYSTEM_MIPS.')
        table, wrong = judge(measure(FOLDER))
        print(table, flush=True)
        if wrong:
            self.fail('\n'.join(wrong))


if __name__ == '__main__':
    if len(sys.argv) > 1 and not sys.argv[1].startswith('-'):
        FOLDER = Path(sys.argv.pop(1))
    unittest.main()
