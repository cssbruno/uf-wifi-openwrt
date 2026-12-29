# SPDX-License-Identifier: GPL-2.0-only
"""The package manager's view of this image.

OpenWrt's own list would name every package of its root filesystem, although
the image has only a part of their files. This one has the packages that are
really here, with the files that are really here, and "uf-wifi" for the rest.
That package asks for exactly these versions and for no kernel package, so an
added program can neither replace a part of the router nor bring a kernel
module, which this kernel would not load.
"""
import hashlib
import os
import stat

from verify import check

DATABASE = 'lib/apk/db/installed'
OFFICIAL = {'usr/bin/apk', 'bin/uclient-fetch', 'usr/bin/wget', 'usr/lib/libuclient.so', 'usr/lib/libz.so.1',
            'usr/lib/libz.so.1.3.1', 'etc/apk/arch', 'etc/apk/keys/openwrt-25.12.pem'}
FEEDS = 'https://downloads.openwrt.org/releases/25.12.6/'
# Without the feed of kernel modules.
OWN = {
    'etc/apk/world': b'uf-wifi\n',
    'etc/apk/repositories.d/distfeeds.list': ''.join(f'{FEEDS}{name}/packages.adb\n' for name in (
        'targets/malta/be/packages', *(f'packages/mips_24kc/{feed}' for feed in (
            'base', 'luci', 'packages', 'routing', 'telephony', 'video')))).encode(),
    'lib/apk/db/triggers': b'',
    # What a link goes back to when a program that replaced it is removed. The others are BusyBox's.
    'lib/apk/packages/uf-wifi.alternatives': b'200:/usr/bin/wget:/bin/uclient-fetch\n',
}
PLACES = 'lib/apk/', 'etc/apk/'
# The names and versions, without the paths. They change with the pinned programs only.
PACKAGES = '911a7364c4bafa4df7fe0f2e3f2c3322f22fae0218bbbe8bf9b920773abbf6d2'


def entry(head, paths):
    lines, last = list(head), None
    for folder, name in sorted(map(os.path.split, paths)):
        if folder != last:
            lines.append('F:' + folder)
        last = folder
        lines.append('R:' + name)
    return '\n'.join(lines) + '\n\n'


def database(paths, listed):
    """Our list, from OpenWrt's list and the paths of this image."""
    have, owned, entries, exact = {path for path in paths if not path.startswith(PLACES)}, set(), [], []
    for package in listed.strip().split('\n\n'):
        fields, folder, here = {}, '', set()
        for line in package.split('\n'):
            kind, value = line[0], line[2:]
            if kind == 'F':
                folder = value
            elif kind == 'R':
                here.add(os.path.join(folder, value))
            elif kind in 'CPVASITLkp':
                fields[kind] = value
        here &= have
        if not here or fields['P'].startswith('kmod-'):
            continue
        check(not here & owned, 'Two packages own a file: ' + fields['P'])
        owned |= here
        exact.append(f'{fields["P"]}={fields["V"]}')
        # What it needs is here, or the image works without it.
        entries.append(entry([f'{kind}:{fields[kind]}' for kind in 'CPVASITLkp' if fields.get(kind)], here))
    ours = ['C:Q1' + 'A'*27 + '=', 'P:uf-wifi', 'V:1', 'A:noarch', 'S:0', 'I:0', 'T:The router itself', 'L:GPL-2.0-only',
            'D:' + ' '.join(exact) + ' !kernel']
    return entry(ours, have - owned) + ''.join(entries)


def apply(files, listed):
    """Add everything to rootfs.py's list, once it is complete."""
    for path, body in OWN.items():
        files[path] = 'file', body, 0o644
    files[DATABASE] = 'file', database(files, listed).encode(), 0o644


def check_files(files):
    """Check it, and give back the rest."""
    for path, body in OWN.items():
        check(files[path][:2] == (stat.S_IFREG | 0o644, body), 'Package file ' + path)
    check({path for path in files if path.startswith(PLACES) and not stat.S_ISDIR(files[path][0])} ==
          {*OWN, DATABASE, *(path for path in OFFICIAL if path.startswith(PLACES))}, 'Another file of the package manager')
    names, paths, folder = [], [], None
    for line in files[DATABASE][1].decode().split('\n'):
        if line.startswith('F:'):
            folder = line[2:]
        elif line.startswith('R:'):
            paths.append(os.path.join(folder, line[2:]))
        else:
            names.append(line)
    here = {path for path, (mode, _, _) in files.items() if not stat.S_ISDIR(mode) and not stat.S_ISCHR(mode) and not path.startswith(PLACES)}
    check(len(paths) == len(here) and set(paths) == here, 'The package list differs from the files')
    digest = hashlib.sha256('\n'.join(names).encode()).hexdigest()
    check(digest == PACKAGES, 'Packages differ from the pinned ones: ' + digest)
    excluded = {*OWN, DATABASE, *OFFICIAL}
    return {path: entry for path, entry in files.items() if path not in excluded}
