#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Sign images with a key of the owner, for the option "Only my images" of the panel.

    python3 openwrt/sign.py --new           make the key, once
    python3 openwrt/sign.py IMAGE           write IMAGE with its signature next to it

The key stays in private/, which git ignores. usign comes with the build.
"""
import argparse
from pathlib import Path
import os
import re
import subprocess as sp
import sys
import tempfile

HERE = Path(__file__).resolve().parent
KEY = HERE.parent/'private/signing.key'
USIGN = HERE.parent/'work/openwrt/tree/staging_dir/host/bin/usign'
MARK = b'UF-SIGNED\n'


def check(condition, message):
    if not condition:
        raise SystemExit(message)


def usign(*words):
    tool = Path(os.environ.get('UF_USIGN', USIGN))
    check(tool.exists(), f'{tool} is missing. Build the image once, or name the program in UF_USIGN.')
    sp.run([tool, *map(str, words)], check=True)


def new(key):
    public = key.with_suffix('.pub')
    check(not key.exists() and not public.exists(), f'{key} already exists.')
    key.parent.mkdir(mode=0o700, exist_ok=True)
    before = os.umask(0o077)
    try:
        usign('-G', '-s', key, '-p', public, '-c', 'UF-WIFI')
    finally:
        os.umask(before)
    return public.read_text()


def signed(body, key):
    """The image with its signature at the end, as ufupdate.uc reads it."""
    check(MARK not in body[-200:], 'This file is signed already.')
    with tempfile.TemporaryDirectory() as place:
        image, sign = Path(place)/'image', Path(place)/'sign'
        image.write_bytes(body)
        usign('-S', '-m', image, '-s', key, '-x', sign)
        line = sign.read_text().splitlines()[1]
    check(re.fullmatch('[A-Za-z0-9+/=]{100}', line), 'usign gave another kind of signature.')
    return body + MARK + line.encode() + b'\n'


def main():
    ask = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ask.add_argument('image', nargs='?', type=Path)
    ask.add_argument('--new', action='store_true', help='Make the key')
    ask.add_argument('--key', type=Path, default=KEY)
    args = ask.parse_args()
    check(args.new != bool(args.image), 'Name one image, or use --new.')
    if args.new:
        print(f'The private key is {args.key}. Keep a copy of it.\nPaste this on the page System / Update, under "Only my images":\n\n{new(args.key)}')
        return
    check(args.key.exists(), f'{args.key} is missing. Make it with --new.')
    out = args.image.with_name(args.image.stem + '-signed' + args.image.suffix)
    out.write_bytes(signed(args.image.read_bytes(), args.key))
    print(out)


if __name__ == '__main__':
    sys.exit(main())
