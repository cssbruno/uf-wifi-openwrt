# SPDX-License-Identifier: GPL-2.0-only
"""Folders and tools that the tests share. Importing it lets a test load the project's modules."""
from contextlib import redirect_stderr, redirect_stdout
from functools import cache
from io import StringIO
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

TESTS = Path(__file__).resolve().parent
ROOT = TESTS.parent
OPENWRT = ROOT/'openwrt'
GPON = OPENWRT/'gpon'
EXAMPLES = OPENWRT/'examples'
DATA = TESTS/'data'

# Build outputs stay local. When present, the tests still verify their contents.
BUILT = ROOT/'work/uf-wifi-build'
requires_dtb = unittest.skipUnless((BUILT/'board.dtb').is_file(), 'Build an image first')
requires_image = unittest.skipUnless((BUILT/'board.dtb').is_file() and
                                     (BUILT/'fiber-bank/UF-WIFI-FIBER-BANK1.uImage').is_file(), 'Build the image first')

# For the C tests, which include the driver's headers and their own.
INCLUDES = ('-I', str(GPON), '-I', str(OPENWRT/'wan'), '-I', str(TESTS/'driver'), '-I', str(TESTS))
for folder in (*(TESTS/name for name in ('driver', 'factory', 'image', 'tools', 'vm')), ROOT/'scripts', GPON, OPENWRT):
    if str(folder) not in sys.path:
        sys.path.insert(0, str(folder))


# The image whose records are in openwrt/examples.
RECORDED = 'ad9a5e23'


def offline_cli(*args, module=None, **metadata):
    """Exercise the real command line. The records belong to an older image, so name its checksum here."""
    import offline
    if module is None:
        module, args = offline, ('--json', *args)
    argv = [module.__file__, *map(str, args)]
    metadata = {'crc32': RECORDED, 'bytes': 0, 'physical_trial': False, **metadata}
    with patch.object(offline, 'report', return_value=metadata), patch.object(sys, 'argv', argv), \
            redirect_stdout(StringIO()) as out, redirect_stderr(StringIO()) as err:
        try:
            status = module.main()
        except SystemExit as exc:
            status = exc.code
    return subprocess.CompletedProcess(argv, status, out.getvalue().encode(), err.getvalue().encode())


@cache
def address_sanitizer():
    """A compiler whose AddressSanitizer links and starts here, or None."""
    with tempfile.TemporaryDirectory() as folder:
        for compiler in ('cc', 'clang'):
            try:
                subprocess.run([compiler, '-fsanitize=address,undefined', '-x', 'c', '-', '-o', folder+'/probe'],
                               input=b'int main(void) { return 0; }', capture_output=True, check=True)
                subprocess.run([folder+'/probe'], capture_output=True, check=True)
                return compiler
            except (OSError, subprocess.CalledProcessError):
                pass
    return None


def run_c(source, *flags, given=()):
    """Run a C test with traps on undefined behavior and, where possible, again with AddressSanitizer."""
    builds = [('cc', '-O2', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error')]
    if address_sanitizer():
        builds.append((address_sanitizer(), '-O1', '-w', '-fsanitize=address,undefined', '-fno-sanitize-recover=all'))
    with tempfile.TemporaryDirectory() as folder:
        for build in builds:
            subprocess.run([*build, *INCLUDES, *flags, str(TESTS/source), '-o', folder+'/test'], check=True)
            subprocess.run([folder+'/test', *map(str, given)], check=True, timeout=600, env=dict(os.environ, ASAN_OPTIONS='detect_leaks=0'))


def kernel_options(which):
    """The options that build.sh changes for every image ('router'), or for those that use flash ('flash')."""
    text = (OPENWRT/'build.sh').read_text()
    start = {'router': '\nscripts/config ', 'flash': '\nif [[ $flash ]]; then\n    scripts/config '}[which]
    if text.count(start) != 1:
        raise ValueError('Unexpected options in build.sh')
    return re.match(r'(?:.*\\\n)*.*', text[text.index(start)+len(start):])[0]


PINNED_GMAC = 'target/linux/realtek/files-6.18/drivers/net/ethernet/realtek/rtl960x_gmac.c'


def pinned_gmac():
    """The Ethernet driver in the pinned OpenWrt source, or None if nobody unpacked it here."""
    rev = re.search(r'^rev=([0-9a-f]{40})$', (OPENWRT/'build.sh').read_text(), re.M)[1]
    source = ROOT/'work/uf-wifi-build'/('openwrt-'+rev)/PINNED_GMAC
    return source if source.is_file() else None


def router_paths():
    """The patches of the driver files for the router images, in the order of openwrt/build.sh."""
    return re.search(r'for name in (onu-receive [^;]+); do', (OPENWRT/'build.sh').read_text())[1].split()


def router_controller(folder, source=GPON):
    """Use the same controller patches for the router build, host tests and guest."""
    names = re.search(r'for name in (frame-sync [^;]+); do', (OPENWRT/'build.sh').read_text())[1].split()
    for name in names:
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '-p1', '-i', source/(name+'.patch')],
                       cwd=folder, check=True)


def router_last(folder):
    """Apply the last patches of the GPON driver for the router images to the files that are here."""
    names = re.search(r'for name in (priority [^;]+); do', (OPENWRT/'build.sh').read_text())[1].split()
    for name in names:
        for part in re.split(r'^(?=--- a/)', (GPON/(name+'.patch')).read_text(), flags=re.M)[1:]:
            file = part.split(None, 2)[1].removeprefix('a/')
            if (Path(folder)/file).exists():
                subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '--no-backup-if-mismatch', file],
                               cwd=folder, input=part, text=True, check=True)


def router_driver(folder, before=None, owner=True):
    """Put the driver files of the router images here, as they are before that patch, or complete."""
    def patch(file, text):
        subprocess.run(['patch', '--batch', '--fuzz=0', '--silent', '--no-backup-if-mismatch', file],
                       cwd=folder, input=text, text=True, check=True)
    shutil.copy(GPON/'rtl9607c_dma.h', folder)
    shutil.copy(GPON/'rtl9607c_onu.c', folder)
    layers = {'rtl9607c_onu.c': ['onu-management', 'onu-ipoe']}
    if pinned_gmac():
        shutil.copy(pinned_gmac(), folder)
        layers['rtl960x_gmac.c'] = ['gmac', 'gmac-rx', *(['gmac-owner'] if owner else [])]
    for file, names in layers.items():
        for name in names:
            patch(file, (GPON/(name+'.patch')).read_text())
    names = router_paths()
    for name in names[:names.index(before) if before else None]:
        for part in re.split(r'^(?=--- a/)', (GPON/(name+'.patch')).read_text(), flags=re.M)[1:]:
            file = part.split(None, 2)[1].removeprefix('a/')
            if (folder/file).exists():
                patch(file, part)


# Everything that this part of build.sh does to other files of the kernel tree is left out.
STAGE = r'''set -euo pipefail
laser='' flash='' tlsbuild="$ROOT"
if [[ $profile == --fiber-bank ]]; then laser=1; fi
if [[ $profile != --router ]]; then flash=1; fi
tests="$here/../tests/driver" dsa=drivers/net/dsa/rtl960x
ours() {
    local name
    for name; do
        case ${name#"$tree/"} in "$dsa"|"$dsa"/*|drivers/net/ethernet/realtek*|"$ROOT"/paths*) return 0 ;; esac
    done
    return 1
}
cp() { if ours "$@"; then command cp "$@"; fi; }
sed() { if ours "${@: -1}"; then command sed "$@"; fi; }
patch() { if ours "$@"; then command patch --silent "$@"; else cat > /dev/null; fi; }
grep() { if ours "${@: -1}"; then command grep "$@"; elif [[ $1 == -Fc ]]; then echo 1; fi; }
cmp() { if [[ $1 != -s ]] || ours "$@"; then command cmp "$@"; fi; }
install() { :; }
cd "$tree"
mkdir -p "$dsa" "$ROOT" drivers/spi drivers/net/ethernet
command cp -r "$SRC/target/linux/realtek/files-6.18/$dsa" "${dsa%/*}/"
command cp -r "$SRC/target/linux/realtek/files-6.18/drivers/net/ethernet/realtek" drivers/net/ethernet/
command patch -d "$dsa" --batch --fuzz=0 --silent -p1 < "$here/gpon/dsa.patch"
touch drivers/spi/spi-realtek-rtl.c.original drivers/net/ethernet/realtek/Makefile
'''


def staged_router(folder, script=None, *, profile='--fiber-bank'):
    """Run the lines of openwrt/build.sh that put the drivers of an image in the kernel tree.

    Return the folder of the GPON driver and that of the Ethernet driver, each with its own headers."""
    text = script or (OPENWRT/'build.sh').read_text()
    begin, end = ('\n# Reapply the TX overlay', '\ncp "$here/kernel.config" .config')
    copies = text[text.index(begin):text.index(end)]
    tree = Path(folder)/'tree'
    tree.mkdir()
    subprocess.run(['bash', '-c', STAGE + copies], check=True, stdout=subprocess.DEVNULL,
                   env={'PATH': '/usr/bin:/bin', 'LC_ALL': 'C', 'here': str(OPENWRT), 'tree': str(tree), 'profile': profile,
                        'ROOT': str(Path(folder)/'build'), 'SRC': str(pinned_gmac()).removesuffix('/'+PINNED_GMAC)})
    return tree/'drivers/net/dsa/rtl960x', tree/'drivers/net/ethernet/realtek'
