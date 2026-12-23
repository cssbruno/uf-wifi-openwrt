"""Build and check the separate RAM-only images: the board tests and the reserved
build, which is the monitor with GPIO 30 reserved. Never produce a bank image."""
import argparse
from contextlib import contextmanager
from functools import partial
from pathlib import Path

import image
import verify
from verify import check

WORK = image.HERE.parent/'work/uf-wifi-build'
# Image name and strings that must be present in the kernel.
PROFILES = {
    'wake': (b'UF-WIFI MAC WAKE RAM ONLY', b'uf_wake\0', b'wake-fiber-disconnected\n',
             b'UF-WIFI MAC wake test available, one attempt per boot'),
    'pins': (b'UF-WIFI PIN READ RAM ONLY', b'uf_pins\0', b'read-pins-fiber-disconnected\n',
             b'UF-WIFI pin level test available, inputs only'),
    'chip': (b'UF-WIFI CHIP ID RAM ONLY', b'uf_chip\0', b'enable-chip-fiber-disconnected\n',
             b'UF-WIFI GPIO30 chip status test available, one attempt per boot'),
    'txdis': (b'UF-WIFI TXDIS TEST RAM ONLY', b'uf_txdis\0', b'pulse-gpio2-fiber-disconnected\n',
              b'UF-WIFI GPIO2 TX_DIS test available, one attempt per boot'),
    'reserved': (b'UF-WIFI GPON MONITOR V4 RAM',),
}
# The request that starts each board test. The reserved build has none.
TOKENS = {name: strings[2] for name, strings in PROFILES.items() if len(strings) > 1}
TREES = {'reserved': partial(verify.verify_tree, reserved=verify.RESERVED_30, digest=verify.TREE_30_SHA256)}


def filename(profile):
    return f'UF-WIFI-{profile.upper()}-RAM.uImage'


@contextmanager
def identity(profile):
    """Run the recorded image's full checks under this profile's own identity."""
    saved = image.NAME, image.IMAGE, image.verify_tree
    image.NAME, image.IMAGE = PROFILES[profile][0], image.HERE/filename(profile)
    image.verify_tree = TREES.get(profile, image.verify_tree)
    try:
        yield
    finally:
        image.NAME, image.IMAGE, image.verify_tree = saved


def verified_image(profile='wake', folder=None):
    folder, name = folder or WORK/profile, filename(profile)
    blob, tree = (folder/name).read_bytes(), (folder/image.TREE.name).read_bytes()
    expected = f'{image.sha(blob)}  {name}\n{image.sha(tree)}  {image.TREE.name}\n'
    check((folder/'SHA256SUMS').read_bytes() == expected.encode(), 'Test image SHA256 mismatch')
    with identity(profile):
        kernel = image.check_image(blob, tree)
    check(all(text in kernel for text in PROFILES[profile][1:]), f'Missing {profile} test')
    check(not any(token in kernel for name, token in TOKENS.items() if name != profile),
          'Another board test is present')
    return blob


def boot(profile='wake', folder=None):
    """Transfer the image from an idle U-Boot prompt. Never starts the test."""
    from gpon import monitor
    blob = verified_image(profile, folder)
    monitor.FILE = (folder or WORK/profile)/filename(profile)
    monitor.load(blob)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', nargs='?', type=Path)
    parser.add_argument('--profile', choices=PROFILES, default='wake')
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--build', type=Path, nargs=2, metavar=('LINUX', 'DTB'))
    action.add_argument('--boot-ram', action='store_true', help='Load over YMODEM from an idle U-Boot prompt')
    args = parser.parse_args()
    if args.boot_ram:
        boot(args.profile, args.folder)
    else:
        if args.build:
            if not args.folder or args.folder.resolve() == image.HERE.resolve():
                parser.error('Choose a separate output directory')
            with identity(args.profile):
                image.build(*args.build, args.folder)
        verified_image(args.profile, args.folder)
        print(f'Verified the RAM-only {args.profile} image in', args.folder or WORK/args.profile)
