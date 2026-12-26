"""Local MIPS test support. No kernel boot, network devices or firmware transfer."""
from pathlib import Path
import stat

import image
from router import verified_files


def extract_tools(root, *, web=False, router=False):
    """Extract the user-mode tools of the router image and their libraries for QEMU.

    Without router the internet client is the plain one, before the changes of router.py."""
    files = verified_files()
    if not router:
        mode, _, device = files['usr/bin/uf-ipoe']
        files['usr/bin/uf-ipoe'] = mode, (image.HERE/'gpon/uf-ipoe').read_bytes(), device
    (root / 'lib').mkdir()
    (root / 'modules').mkdir()
    for name, (mode, body, _) in files.items():
        path = Path(name)
        if router and name in ('usr/libexec/uf-router', 'usr/libexec/uf-ppp'):
            dest = root / path.name
        elif name in ('usr/bin/uf-ap', 'usr/bin/uf-recover', 'usr/bin/uf-ipoe',
                      'usr/libexec/uf-vlans', 'usr/bin/uf-lease'):
            if not stat.S_ISREG(mode) or not mode & 0o111:
                raise ValueError('Expected an executable utility')
            dest = root / path.name
        elif web and name in ('usr/sbin/px5g', 'usr/sbin/uhttpd', 'www/index.html'):
            if not stat.S_ISREG(mode):
                raise ValueError('Expected a regular web fixture')
            dest = root / path.name
        elif name in ('bin/busybox', 'usr/bin/jsonfilter', 'sbin/uci', 'usr/sbin/wpad',
                    'usr/bin/ucode', 'sbin/ubusd', 'bin/ubus', 'usr/bin/uf-reset-test'):
            dest = root / path.name
        elif name in ('usr/lib/ucode/fs.so', 'usr/lib/ucode/uloop.so', 'usr/lib/ucode/ubus.so'):
            dest = root / 'modules' / path.name
        elif str(path.parent) in ('lib', 'usr/lib') and '.so' in path.name:
            dest = root / 'lib' / path.name
        else:
            continue
        if dest.exists() or dest.is_symlink():
            raise ValueError(f'Duplicate tool destination: {dest.name}')
        if stat.S_ISLNK(mode):
            target = body.rstrip(b'\0').decode()
            if Path(target).name != target or target in ('.', '..'):
                raise ValueError('Unexpected library path')
            dest.symlink_to(target)
        else:
            dest.write_bytes(body)
            dest.chmod(0o644 if name == 'www/index.html' else 0o700)
    (root / 'wpa_supplicant').symlink_to('wpad')
