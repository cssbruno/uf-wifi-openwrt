"""Build and check the separate RAM-only MAC wake test. Never produce a bank image."""
import argparse
from contextlib import contextmanager
from pathlib import Path

import image
from verify import check

ROOT = image.HERE.parent/'work/uf-wifi-build/wake'
FILENAME = 'UF-WIFI-WAKE-RAM.uImage'
NAME = b'UF-WIFI MAC WAKE RAM ONLY'
TOKEN = b'wake-fiber-disconnected\n'


@contextmanager
def wake_profile():
    """Run the recorded image's full checks under this profile's own identity."""
    saved = image.NAME, image.IMAGE
    image.NAME, image.IMAGE = NAME, image.HERE/FILENAME
    try:
        yield
    finally:
        image.NAME, image.IMAGE = saved


def verified_image(folder=ROOT):
    blob, tree = (folder/FILENAME).read_bytes(), (folder/image.TREE.name).read_bytes()
    expected = f'{image.sha(blob)}  {FILENAME}\n{image.sha(tree)}  {image.TREE.name}\n'
    check((folder/'SHA256SUMS').read_bytes() == expected.encode(), 'Wake image SHA256 mismatch')
    with wake_profile():
        kernel = image.check_image(blob, tree)
    check(b'uf_wake\0' in kernel and TOKEN in kernel and
          b'UF-WIFI MAC wake test available, one attempt per boot' in kernel, 'Missing wake test')
    return blob


def boot(folder=ROOT):
    """Transfer the image from an idle U-Boot prompt. Never starts the test."""
    from gpon import monitor
    blob = verified_image(folder)
    monitor.FILE = folder/FILENAME
    monitor.load(blob)


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('folder', nargs='?', type=Path, default=ROOT)
    action = parser.add_mutually_exclusive_group()
    action.add_argument('--build', type=Path, nargs=2, metavar=('LINUX', 'DTB'))
    action.add_argument('--boot-ram', action='store_true', help='Load over YMODEM from an idle U-Boot prompt')
    args = parser.parse_args()
    if args.boot_ram:
        boot(args.folder)
    else:
        if args.build:
            if args.folder.resolve() == image.HERE.resolve():
                parser.error('Choose a separate output directory')
            with wake_profile():
                image.build(*args.build, args.folder)
        verified_image(args.folder)
        print('Verified the RAM-only wake image in', args.folder)
