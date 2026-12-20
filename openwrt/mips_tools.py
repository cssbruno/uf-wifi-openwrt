"""Local MIPS test support. No kernel boot, network devices or firmware transfer."""
from pathlib import Path
import stat

import image
from verify import get_initramfs, read_cpio


def extract_tools(root):
    """Extract only the verified user-mode tools and their libraries for QEMU."""
    _, kernel = image.verified_image()
    files = read_cpio(get_initramfs(kernel))
    (root / 'lib').mkdir()
    (root / 'modules').mkdir()
    for name, (mode, body, _) in files.items():
        path = Path(name)
        if name in ('bin/busybox', 'usr/bin/jsonfilter', 'sbin/uci', 'usr/sbin/wpad',
                    'usr/bin/ucode', 'sbin/ubusd', 'bin/ubus', 'usr/bin/uf-reset-test'):
            dest = root / path.name
        elif name in ('usr/lib/ucode/fs.so', 'usr/lib/ucode/uloop.so', 'usr/lib/ucode/ubus.so'):
            dest = root / 'modules' / path.name
        elif str(path.parent) in ('lib', 'usr/lib') and '.so' in path.name:
            dest = root / 'lib' / path.name
        else:
            continue
        if stat.S_ISLNK(mode):
            target = body.rstrip(b'\0').decode()
            if Path(target).name != target or target in ('.', '..'):
                raise ValueError('Unexpected library path')
            dest.symlink_to(target)
        else:
            dest.write_bytes(body)
            dest.chmod(0o700)
    (root / 'wpa_supplicant').symlink_to('wpad')
