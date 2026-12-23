"""Check the separate passive RAM candidate without replacing the recorded build."""
import argparse
from pathlib import Path
import stat
import image
from verify import check, get_initramfs, read_cpio

ROOT = image.HERE.parent/'work/uf-wifi-build/next'
PX5G_SHA256 = 'dae32f4634dea2627f3bcb3619a3767c036e263f327f437d9f54a9f2b972e34d'


def recovery_script():
    # Use the controller's own status checks, shutdown, lock and rollback.
    # The archived uf-ap stays byte identical and gets no new entry points.
    controller = (image.WIFI/'uf-ap').read_text()
    common, start = controller.split('read_uplink() {')
    if 'stop_radio() {' not in common or 'finish() {' not in common or 'start_radio() {' not in start:
        raise ValueError('Unexpected uf-ap structure')
    return common + (image.WIFI/'recover.sh').read_text()


def verified_files(folder=ROOT):
    blob = (folder/image.IMAGE.name).read_bytes()
    tree = (folder/image.TREE.name).read_bytes()
    expected = f'{image.sha(blob)}  {image.IMAGE.name}\n{image.sha(tree)}  {image.TREE.name}\n'
    check((folder/'SHA256SUMS').read_bytes() == expected.encode(), 'Candidate SHA256 mismatch')
    files = read_cpio(get_initramfs(image.check_image(blob, tree)))
    for name, digest in (('usr/sbin/px5g', PX5G_SHA256),
                         ('usr/bin/uf-ipoe', image.sha((image.HERE/'gpon/uf-ipoe').read_bytes())),
                         ('usr/bin/uf-recover', image.sha(recovery_script().encode()))):
        mode, raw, _ = files[name]
        check(mode == stat.S_IFREG | 0o755 and image.sha(raw) == digest, 'Unexpected candidate '+name)
    policy = files['etc/sysctl.d/10-default.conf'][1].splitlines()
    for key in (b'net.ipv4.ip_forward', b'net.ipv6.conf.default.forwarding', b'net.ipv6.conf.all.forwarding'):
        check([line for line in policy if line.startswith(key+b'=')] == [key+b'=0'], 'Forwarding enabled')
    return files


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', nargs='?', type=Path, default=ROOT, help='candidate output directory')
    args = parser.parse_args()
    verified_files(args.folder)
    print('Verified IPoE, forwarding policy, certificate generator and Wi-Fi recovery in', args.folder)
