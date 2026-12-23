"""Check the separate passive RAM candidate without replacing the recorded build."""
import argparse
from contextlib import contextmanager
from pathlib import Path
import posixpath
import stat
from tempfile import TemporaryDirectory
import image
from luci.package import LOCAL
from verify import check, get_initramfs, read_cpio

ROOT = image.HERE.parent/'work/uf-wifi-build/next'
LEASE_SHA256 = '31cbd1f6f7680d6d9e02ef79104173c69a2403213f1f5b3d0a9f570babcdd53e'
PX5G_SHA256 = 'dae32f4634dea2627f3bcb3619a3767c036e263f327f437d9f54a9f2b972e34d'
IPOE_LUCI = {
    'usr/share/luci/menu.d/uf-ipoe.json': 'ipoe-menu',
    'usr/share/ucode/luci/controller/ufipoe.uc': 'ufipoe.uc',
    'usr/share/ucode/luci/template/ipoe.ut': 'ipoe.ut',
}


def recovery_script():
    # Use the controller's own status checks, shutdown, lock and rollback.
    # The archived uf-ap stays byte identical and gets no new entry points.
    controller = (image.WIFI/'uf-ap').read_text()
    common, start = controller.split('read_uplink() {')
    if 'stop_radio() {' not in common or 'finish() {' not in common or 'start_radio() {' not in start:
        raise ValueError('Unexpected uf-ap structure')
    return common + (image.WIFI/'recover.sh').read_text()


def vlan_worker():
    # The candidate may be waiting for a new grant on an auto-learned
    # VLAN. Keep just that managed device until the supervisor exits.
    worker = (image.HERE/'luci/vlans').read_text()
    marker = '*) if ! owned "$v" ||'
    if worker.count(marker) != 1:
        raise ValueError('Unexpected VLAN retirement path')
    return worker.replace(marker, '*) if [ -f "/tmp/uf-ipoe/hold.$entry" ] || ! owned "$v" ||')


@contextmanager
def candidate_sources():
    """Give the common byte-for-byte checker this profile's exact LuCI sources."""
    worker = 'usr/libexec/uf-vlans'
    check(LOCAL.get(worker) == 'vlans', 'Unexpected base VLAN worker')
    with TemporaryDirectory() as folder:
        source = Path(folder).resolve()/'vlans'
        source.write_text(vlan_worker())
        LOCAL[worker] = source
        try:
            yield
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


def verified_files(folder=ROOT):
    blob = (folder/image.IMAGE.name).read_bytes()
    tree = (folder/image.TREE.name).read_bytes()
    expected = f'{image.sha(blob)}  {image.IMAGE.name}\n{image.sha(tree)}  {image.TREE.name}\n'
    check((folder/'SHA256SUMS').read_bytes() == expected.encode(), 'Candidate SHA256 mismatch')
    with candidate_sources():
        kernel = image.check_image(blob, tree)
    check(b'onu_handoffs\0' in kernel and b'handoffs=v1 generation=%u\0' in kernel,
          'Missing authorized IPoE handoffs')
    files = read_cpio(get_initramfs(kernel))
    for name, digest in (('usr/sbin/px5g', PX5G_SHA256),
                         ('usr/bin/uf-lease', LEASE_SHA256),
                         ('usr/bin/uf-ipoe', image.sha((image.HERE/'gpon/uf-ipoe').read_bytes())),
                         ('usr/libexec/uf-vlans', image.sha(vlan_worker().encode())),
                         ('usr/bin/uf-recover', image.sha(recovery_script().encode()))):
        mode, raw, _ = files[name]
        check(mode == stat.S_IFREG | 0o755 and image.sha(raw) == digest, 'Unexpected candidate '+name)
    check_ipoe_runtime(files)
    for name, source in IPOE_LUCI.items():
        mode, body, _ = files[name]
        check(mode == stat.S_IFREG | 0o644 and body == (image.HERE/'luci'/source).read_bytes(),
              'Unexpected IPoE LuCI file '+name)
    policy = files['etc/sysctl.d/10-default.conf'][1].splitlines()
    for key in (b'net.ipv4.ip_forward', b'net.ipv6.conf.default.forwarding', b'net.ipv6.conf.all.forwarding'):
        check([line for line in policy if line.startswith(key+b'=')] == [key+b'=0'], 'Forwarding enabled')
    return files


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', nargs='?', type=Path, default=ROOT, help='candidate output directory')
    parser.add_argument('--build', type=Path, nargs=2, metavar=('LINUX', 'DTB'))
    args = parser.parse_args()
    if args.build:
        if args.folder.resolve() == image.HERE.resolve():
            parser.error('Choose a separate candidate output directory')
        with candidate_sources():
            image.build(*args.build, args.folder)
    verified_files(args.folder)
    print('Verified IPoE, forwarding policy, certificate generator and Wi-Fi recovery in', args.folder)
