# SPDX-License-Identifier: GPL-2.0-only
"""What each finished image holds: its size, kernel options, files, tuning and start-up scripts.

The profiles' own checkers compare known files with their sources. These tests
look at everything else that the build put there, with no pinned checksum. Each
image is tested once built. Two images hold passwords. No failure shows them
and they are never unpacked to disk.
"""
from concurrent.futures import ThreadPoolExecutor
import functools
import gzip
import hashlib
import json
import os
from pathlib import Path
import posixpath
import re
import shutil
import stat
import struct
import subprocess as sp
import sys
import tarfile
import tempfile
import unittest
from unittest import mock
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import OPENWRT, ROOT

import bank
import fiber
import fiber_bank
import image
import mips_interp
import router
import wan
from verify import get_initramfs, read_cpio, read_tree

MIB = 1 << 20
WORK = ROOT/'work'
QEMU = Path(os.environ.get('UF_QEMU_MIPS') or shutil.which('qemu-mips-static') or
            WORK/'emulation/usr/bin/qemu-mips-static')
PROFILES = {'router': router, 'wan': wan, 'fiber': fiber, 'fiber-bank': fiber_bank}
BANKS = 'wan', 'fiber-bank'
SECRETS = wan.KEY, wan.LOGIN
# Room for ordinary growth. Raise one on purpose, after looking at what grew.
BUDGET = {'recorded': 4*MIB, 'router': 5.5*MIB, 'wan': 5.5*MIB, 'fiber': 5.5*MIB, 'fiber-bank': 6*MIB}
UNPACKED = 12*MIB		# The files stay in RAM. The reader gives up at 16 MiB
KERNEL_ROOM = 2*MIB		# Free below the wrapper, after the unpacked kernel
# Ways to the memory, the pins, the buses or the kernel's code from a program.
FORBIDDEN = '''DEVMEM PROC_KCORE MODULES KEXEC KEXEC_FILE KPROBES FTRACE BPF_SYSCALL MAGIC_SYSRQ COREDUMP
GPIO_SYSFS GPIO_CDEV I2C_CHARDEV SPI_SPIDEV UIO MTD_BLOCK MTD_RAW_NAND CMDLINE_BOOL MIPS_CMDLINE_FROM_BOOTLOADER
REGMAP_ALLOW_WRITE_DEBUGFS'''.split()
# Checks for developers that cost time on every frame or allocation.
SLOW = '''KASAN UBSAN KCSAN DEBUG_KMEMLEAK DEBUG_PAGEALLOC PAGE_POISONING SLUB_DEBUG PROVE_LOCKING LOCK_STAT DEBUG_SPINLOCK
DEBUG_MUTEXES DEBUG_ATOMIC_SLEEP DEBUG_NET PROFILING PREEMPT INIT_ON_ALLOC_DEFAULT_ON INIT_ON_FREE_DEFAULT_ON
NF_CONNTRACK_EVENTS NF_CONNTRACK_TIMESTAMP BRIDGE_NETFILTER'''.split()
REQUIRED = '''HARDENED_USERCOPY FORTIFY_SOURCE LIST_HARDENED SLAB_FREELIST_HARDENED SECURITY_DMESG_RESTRICT
SMP MIPS_MT_SMP RPS MIPS_CMDLINE_FROM_DTB IKCONFIG'''.split()
LEFTOVER = re.compile(r'(\.(ko|o|a|la|h|c|pc|map|orig|rej|bak|swp|log|py|pcap|part|tmp|pem|key)|~)$|(^|/)\.')
# The name of the person or the computer that built it, or a folder there.
# Each pattern starts with one fixed character, which keeps the search fast.
BUILDER = re.compile(rb'/(?:(?:home|Users)/(?!ftp\b)[\w.-]|build_dir/|staging_dir/|uf-wifi-(?:build|openwrt|[0-9a-f]{16})|'
                     rb'(?<![\w.]/)' + re.escape(str(ROOT)[1:]).encode() + b'/)')
SERIAL = re.compile(rb'UBNT(?!0{8}|F{8})[0-9A-F]{8}\b')
MAC = re.compile(rb':(?<=(?<![\w:])([0-9a-fA-F]{2}):)((?:[0-9a-fA-F]{2}:){4}[0-9a-fA-F]{2})(?![\w:])')
PEM = re.compile(rb'PRIVATE KEY-----\r?\n[A-Za-z0-9+/=]{16}')
IMAGES = {}


def unpack(module):
    """The files of an image that was built, whatever its sources are now."""
    blob = (module.ROOT/module.FILENAME).read_bytes()
    dtb = (module.ROOT/image.TREE.name).read_bytes()
    anything = dict.fromkeys(('check_files', 'check_config', 'verify_tree'), lambda data: None)
    with mock.patch.multiple(router, NAME=module.NAME, LABEL=module.FILENAME, **anything):
        kernel, files = router.check_router(blob, dtb)
    return blob, dtb, kernel, files


def setUpModule():
    IMAGES.clear()
    if image.IMAGE.is_file() and image.TREE.is_file():
        blob, kernel = image.verified_image()
        IMAGES['recorded'] = blob, image.TREE.read_bytes(), kernel, read_cpio(get_initramfs(kernel))
    IMAGES.update({name: unpack(module) for name, module in PROFILES.items() if (module.ROOT/module.FILENAME).exists()})
    print('Images:', ', '.join(IMAGES) or 'none built')


def regular(files):
    return {path: body for path, (mode, body, _) in files.items() if stat.S_ISREG(mode)}


def options(kernel):
    raw = zlib.decompress(kernel[kernel.index(b'IKCFG_ST\x1f\x8b')+8:], 31)
    return raw, dict(re.findall(r'^CONFIG_(\w+)=(.*)$', raw.decode(), re.M))


def follow(files, path):
    """Where a path ends inside the image, or None outside it or without the file."""
    for _ in range(20):
        parts = path.split('/')
        for n in range(1, len(parts)+1):
            entry = files.get('/'.join(parts[:n]))
            if entry and stat.S_ISLNK(entry[0]):
                target = posixpath.join('/', *parts[:n-1], entry[1].rstrip(b'\0').decode())
                path = posixpath.normpath('/'.join((target, *parts[n:]))).lstrip('/')
                break
        else:
            return path if path in files else None
    return None


def bad_options(config, router_family):
    found = {name+' is on' for name in (*FORBIDDEN, *SLOW) if config.get(name) in ('y', 'm')}
    found |= {name+' is off' for name in REQUIRED if config.get(name) != 'y'}
    if config.get('NR_CPUS') != '4':
        found.add('NR_CPUS')
    if router_family and config.get('CC_OPTIMIZE_FOR_PERFORMANCE') != 'y':
        found.add('Kernel compiled for size')
    return sorted(found)


def bad_files(files):
    found = []
    for path, (mode, body, device) in files.items():
        if LEFTOVER.search(path) and path not in ('etc/luci-uploads/.placeholder', 'etc/apk/keys/openwrt-25.12.pem'):
            found.append('Leftover '+path)
        if mode & 0o6000:
            found.append('Set-user-ID '+path)
        if mode & 0o022 and not stat.S_ISLNK(mode) and path != 'dev/null':
            found.append('Writable by others '+path)
        if not (stat.S_ISREG(mode) or stat.S_ISLNK(mode) or stat.S_ISDIR(mode)) and (path, device) not in (
                ('dev/console', [5, 1]), ('dev/null', [1, 3])):
            found.append('Device '+path)
        if path.startswith(('root/', 'tmp/', 'proc/', 'sys/', 'mnt/', 'overlay/', 'rom/')):
            found.append('Hidden or lost at boot '+path)
        if stat.S_ISREG(mode) and body.startswith(b'\x7fELF'):
            start, size, count = *struct.unpack('>I', body[32:36]), *struct.unpack('>HH', body[46:50])
            if any(struct.unpack_from('>I', body, start+i*size+4)[0] == 2 for i in range(count)):
                found.append('Symbols not removed '+path)
    return found


def bad_text(kernel, files, private):
    """Traces of the computer that built it, of one board or of its owner."""
    bodies = regular(files)
    found = []
    for path, body in {'the kernel': kernel, **bodies}.items():
        found += [f'{what} in {path}' for what, pattern in (('Build folder', BUILDER), ('Serial number', SERIAL), ('Key', PEM))
                  if pattern.search(body)]
        # Bit 1 marks an address that belongs to no manufacturer.
        if any(int(first, 16) & 2 == 0 and first + rest != b'00' + 4*b'00:' + b'00' for first, rest in MAC.findall(body)):
            found.append('Hardware address in '+path)
    if any(row.split(b':')[1] not in (b'', b'*', b'!', b'x') for row in bodies['etc/shadow'].splitlines()):
        found.append('Password in etc/shadow')
    key = bodies.get(wan.KEY, b'').strip()
    if bool(key) != private:
        found.append('Passphrase')
    if key and [path for path, body in bodies.items() if key in body] != [wan.KEY]:
        found.append('Passphrase in another file')
    if any(re.search(rb'^\s*option (key|sae_password|password|psk)\b', body, re.M)
           for path, body in bodies.items() if path.startswith(('etc/config/', 'usr/share/uf-wifi/')) and path != wan.LOGIN):
        found.append('Password in the settings')
    found += ['Open to everyone '+path for path in SECRETS if path in files and files[path][0] & 0o777 != 0o600]
    return found


def bad_links(files):
    found = []
    for path, (mode, body, _) in files.items():
        if not stat.S_ISLNK(mode):
            continue
        target = posixpath.normpath(posixpath.join('/', posixpath.dirname(path), body.rstrip(b'\0').decode()))
        # These appear while it runs.
        if not target.startswith(('/tmp/', '/proc/')) and not follow(files, path):
            found.append('Broken '+path)
        if path.startswith('etc/rc.d/'):
            kind, number, name = re.fullmatch(r'etc/rc\.d/([SK])(\d\d)([\w-]+)', path).groups()
            order = 'START' if kind == 'S' else 'STOP'
            script = files.get('etc/init.d/'+name, (0, b''))
            if target != '/etc/init.d/'+name or not script[0] & 0o111 or \
                    re.findall(rf'^{order}=(\d+)$'.encode(), script[1], re.M) != [number.encode()]:
                found.append('Start-up order '+path)
    return found


def bad_references(files):
    """Programs that a script starts with, and files that our own scripts name."""
    found = []
    for path, body in regular(files).items():
        if body.startswith(b'#!'):
            words = body[2:body.index(b'\n')].decode().split()
            if words[0] == '/usr/bin/env':
                words[1] = next((f'/{d}/{words[1]}' for d in ('usr/sbin', 'usr/bin', 'sbin', 'bin') if follow(files, f'{d}/{words[1]}')), words[1])
            if not all(follow(files, word.lstrip('/')) for word in words if not word.startswith('-')):
                found.append('Interpreter of '+path)
        if posixpath.basename(path).startswith('uf-') and not body.startswith(b'\x7fELF'):
            names = re.findall(r'(?<![\w$}"./*>-])/((?:usr|lib|etc|sbin|bin)/[\w./-]*\w)(?![\w*/$%{.-])', body.decode())
            found += [f'{path} names {name}' for name in sorted(set(names)) if not follow(files, name) and 'XXXX' not in name
                      and name not in ('etc/crontabs', 'etc/crontabs/root', 'etc/uf-files', 'etc/uf-six')	# uf-keep, uf-root and uf-six make them
                      and not name.startswith(('etc/uf-drop', 'etc/uf-keep', 'etc/uf-packages'))]	# In flash
    return found


def fast_memcmp(kernel):
    """Run each function that may be the patched comparison. True if one of them is."""
    data = bytes(range(1, 41))
    a, b, limit = 0x90001000, 0x90002000, 130		# The byte loop takes over 300 steps here
    for match in re.finditer(rb'\x00[\x85\xa4][\x00-\xff][\x25]', kernel):
        at, code = match.start(), int.from_bytes(match[0], 'big')
        ored = code >> 11 & 31
        masks = [int.from_bytes(kernel[at+4*i:at+4*i+4], 'big') for i in range(1, 5)]
        if at % 4 or code & 0x7c0 or not any(word >> 16 == 0x3000 | ored << 5 | (word >> 16 & 31) and
                                             word & 0xffff == 3 for word in masks):
            continue
        def compare(left, right, count, shift=0, limit=limit):
            cpu = mips_interp.Interp(kernel[at:at+512])
            for place, text in ((a+shift, left), (b, right)):
                cpu.memory.update({place+i: value for i, value in enumerate(text)})
            result = cpu.call(mips_interp.BASE, a+shift, b, count, limit=limit)
            return (result > 0) - (result < 0)
        try:
            if compare(data, data, 40) == 0 and compare(data, data, 0) == 0 and all(
                    compare(data[:i]+bytes([data[i]+way])+data[i+1:], data, 40) == way
                    for i in (0, 3, 4, 17, 38, 39) for way in (1, -1)) and \
                    compare(data, data[:39]+b'\xff', 40, 1, 1000) == -1:
                return True
        except ValueError:
            pass
    return False


def each(test):
    """Run a test once for each image."""
    @functools.wraps(test)
    def run(self):
        if not IMAGES:
            self.skipTest('Build an image first')
        for name, parts in IMAGES.items():
            with self.subTest(image=name):
                test(self, name, *parts)
    return run


class Contents(unittest.TestCase):
    @each
    def test_size(self, name, blob, dtb, kernel, files):
        rows = (('image', len(blob), BUDGET[name]), ('files', sum(len(entry[1]) for entry in files.values()), UNPACKED),
                ('kernel', len(kernel)+len(dtb), image.LOAD-image.KERNEL-KERNEL_ROOM))
        print(f'{name}:', ', '.join(f'{what} {size} of {int(most)}' for what, size, most in rows))
        for what, size, most in rows:
            self.assertLessEqual(size, most, what)
        if name in BANKS:
            padded = len(bank.padded(blob))
            self.assertLessEqual(padded, bank.SIZE)
            self.assertLessEqual(image.STAGING+padded, bank.EMPTY, 'Overlaps the buffers of the installer')

    def test_bank_layout(self):
        # Bank 1 ends where the owner's settings begin, or before.
        self.assertLessEqual(bank.K1+bank.SIZE, min(bank.SLOTS))

    @each
    def test_kernel_options(self, name, blob, dtb, kernel, files):
        raw, config = options(kernel)
        self.assertEqual(bad_options(config, name != 'recorded'), [])
        # Only the images that keep settings in flash may reach it.
        self.assertEqual(config.get('MTD'), 'y' if name in BANKS else None)
        if name == 'recorded':
            self.assertTrue(raw == (OPENWRT/'kernel.config').read_bytes(), 'Not kernel.config')

    def test_build_options_took_effect(self):
        """Kconfig drops a request in silence when something that it needs is off."""
        blocks = re.findall(r'^if \[\[ \$(family == --router|flash) \]\]; then\n    scripts/config (.*?)\nfi$',
                            (OPENWRT/'build.sh').read_text(), re.M | re.S)
        self.assertEqual([when for when, _ in blocks], ['family == --router', 'flash'])
        orders = {when: re.findall(r'-([ed]) (\w+)', text) for when, text in blocks}
        self.assertGreater(len(orders['flash']), 8)
        for name, (_, _, kernel, _) in IMAGES.items():
            with self.subTest(image=name):
                config = options(kernel)[1]
                wanted = [*(orders['family == --router'] if name != 'recorded' else ()), *(orders['flash'] if name in BANKS else ())]
                self.assertEqual([symbol for way, symbol in wanted if (config.get(symbol) == 'y') != (way == 'e')], [])

    @each
    def test_files(self, name, blob, dtb, kernel, files):
        self.assertEqual(bad_files(files), [])

    @each
    def test_nothing_private(self, name, blob, dtb, kernel, files):
        self.assertEqual(bad_text(kernel, files, name in BANKS), [])
        self.assertEqual(kernel.count(b'Linux version 6.18.68 (openwrt@uf-wifi) '), 1)

    @each
    def test_links_and_references(self, name, blob, dtb, kernel, files):
        self.assertEqual(bad_links(files) + bad_references(files), [])

    @each
    def test_json(self, name, blob, dtb, kernel, files):
        for path, body in regular(files).items():
            if path.endswith('.json'):
                with self.subTest(file=path):
                    json.loads(body)


class Tuning(unittest.TestCase):
    """The choices in "Tuning for this board" of openwrt/README.md, as the image has them."""
    @classmethod
    def setUpClass(cls):
        cls.built = set()
        archive = WORK/'openwrt/out/userspace.tar.gz'
        pinned = (OPENWRT/'stack/userspace.sha256').read_text().split()[0]
        if archive.exists() and image.sha(archive.read_bytes()) == pinned:
            with tarfile.open(archive) as tar:
                cls.built = {hashlib.sha256(tar.extractfile(member).read()).digest() for member in tar if member.isfile()}

    @each
    def test_received_frames_are_not_merged(self, name, blob, dtb, kernel, files):
        board = json.loads(files['etc/board.json'][1])
        if name == 'recorded':
            self.assertNotIn('network_device', board)
            return
        labels = [node['label'].rstrip(b'\0').decode() for path, node in read_tree(dtb).items()
                  if '/ethernet-ports/' in path and 'label' in node]
        lan = sorted(label for label in labels if label.startswith('lan'))
        self.assertEqual(lan, ['lan1', 'lan2', 'lan3', 'lan4'])
        # netifd compares the exact type. Neither 0 nor "0" would do.
        for port in ('eth0', *lan, 'phy0-ap0'):
            self.assertIs(board['network_device'][port]['gro'], False, port)

    @each
    def test_memory_comparison(self, name, blob, dtb, kernel, files):
        self.assertEqual(fast_memcmp(kernel), name != 'recorded')

    @each
    def test_interrupts(self, name, blob, dtb, kernel, files):
        """The lines of the image's own supervisor, on copies of the kernel's files."""
        table = ('           CPU0       CPU1       CPU2       CPU3\n'
                 '  7:      90211      90100      90003      90007      MIPS   7  timer\n'
                 ' 19:         12          0          0          0  rtl9607c-intc  15 Level     switch\n'
                 ' 24:       4711          0          0          0  rtl9607c-intc  26 Level     eth0\n')
        if name == 'recorded':
            self.assertNotIn('usr/libexec/uf-router', files)
            return
        self.assertIn(b'mt7603e\0', kernel)
        script = files['usr/libexec/uf-router'][1].decode()
        block = re.search(r'^    \[ ! -e /sys/devices/system/cpu/cpu3 \].*?/smp_affinity"; \} 2>/dev/null \|\| :$', script, re.M | re.S)
        self.assertTrue(block, 'No interrupt placement')
        for cores, radio in ((4, ' 31:          0          0          0          0  rtl9607c-pcie   0 Edge      mt7603e\n'), (2, '')):
            with tempfile.TemporaryDirectory() as folder:
                lab = Path(folder)
                for path in ('sys/devices/system/cpu', 'net/eth0/queues/rx-0', *(f'proc/irq/{n}' for n in (7, 19, 24, 31))):
                    (lab/path).mkdir(parents=True)
                for cpu in range(cores):
                    (lab/f'sys/devices/system/cpu/cpu{cpu}').mkdir()
                (lab/'proc/interrupts').write_text(table+radio)
                text = re.sub(r'(?<![\w"])/(sys|proc)/|(?<=")/proc/', lambda m: f'{lab}/{m[0].strip("/")}/', block[0])
                done = sp.run(['sh', '-euc', f'net={lab}/net\n{text}\necho done'], capture_output=True, text=True, timeout=20)
                self.assertEqual((done.returncode, done.stdout, done.stderr), (0, 'done\n', ''))
                written = {str(path.relative_to(lab)): path.read_text() for folder in ('net', 'proc/irq')
                           for path in (lab/folder).rglob('*') if path.is_file()}
                # Both on the second core, whose two logical CPUs are 2 and 3.
                self.assertEqual(written, {'net/eth0/queues/rx-0/rps_cpus': 'c\n', 'proc/irq/31/smp_affinity': '4\n'} if radio else {})

    def test_target_optimization(self):
        self.assertRegex((OPENWRT/'stack/seed.config').read_text(), r'(?m)^CONFIG_TARGET_OPTIMIZATION="-O2 .*-mips32r2 -mtune=interaptiv"$')

    @each
    def test_programs(self, name, blob, dtb, kernel, files):
        """No program for another processor, and none in the compact MIPS16 instructions."""
        # Compiled by build.sh, with the compiler from the same sources.
        ours = {'usr/sbin/px5g', 'usr/libexec/uf-priority', 'usr/libexec/uf-upnp', *(f'usr/bin/{name}' for name in ('uf-lease', 'uf-settings', 'uf-image', 'uf-reset-test', 'phy-status'))}
        programs = {path: body for path, body in regular(files).items() if body.startswith(b'\x7fELF')}
        flags = {path: struct.unpack('>I', body[36:40])[0] for path, body in programs.items()}
        self.assertEqual([path for path, value in flags.items() if value >> 28 != 7], [], 'Not MIPS32r2')
        if name != 'recorded':
            self.assertEqual([path for path, value in flags.items() if value & 0x04000000], [], 'MIPS16')
            if self.built:
                self.assertEqual([path for path, body in programs.items() if path not in ours and
                                  hashlib.sha256(body).digest() not in self.built], [], 'Not from the pinned build')

    def test_kernel_flags(self):
        """The build tree keeps the commands of the last image that it built."""
        checked = []
        for tree in sorted((WORK/'uf-wifi-build').glob('uf-wifi-????????????????*')):
            wrapper = tree/'arch/mips/boot/vmlinuz.bin'
            made = wrapper.read_bytes() if wrapper.exists() else None
            name = next((name for name, (blob, dtb, *_) in IMAGES.items() if made == blob[64:-len(dtb)]), None)
            if name:
                checked.append(name)
                for source in ('lib/.string.o', 'net/core/.dev.o', 'drivers/net/dsa/rtl960x/.rtl9607c_onu.o',
                               'drivers/net/ethernet/realtek/.rtl960x_gmac.o'):
                    words = (tree/f'{source}.cmd').read_text().split('\n')[0].split()
                    with self.subTest(image=name, source=source):
                        tuned = [word for word in words if word.startswith('-mtune=')][-1]
                        self.assertEqual(tuned == '-mtune=interaptiv', name != 'recorded')
                        if name != 'recorded' or 'drivers' in source:
                            self.assertEqual([word for word in words if re.fullmatch('-O.', word)][-1], '-O2')
        if not checked:
            self.skipTest('No build tree of these images here')


class Scripts(unittest.TestCase):
    """Every script goes through the image's own shell or ucode, which only read it."""
    passed = {}
    HOSTS = {'usr/lib/ucode/': 'usr/bin/ucode', 'usr/lib/pppd/': 'usr/sbin/pppd', 'usr/lib/rpcd/': 'sbin/rpcd',
             'lib/libvalidate.so': 'sbin/validate_data', 'usr/lib/uhttpd_': 'usr/sbin/uhttpd'}

    @staticmethod
    def language(path, body):
        first = body.split(b'\n')[0]
        if b'ucode' in first or path.endswith(('.uc', '.ut')):
            return 'ucode'
        if first.startswith(b'#!/bin/sh') or path.endswith('.sh') or path.startswith(('lib/preinit/', 'lib/functions/', 'etc/init.d/')) or \
                path in ('etc/profile', 'etc/rc.local', 'usr/libexec/uf-router', 'usr/libexec/uf-ppp'):
            return 'shell'
        return None

    def extract(self, files):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        root = Path(folder.name)
        for path, (mode, body, _) in files.items():
            if path in SECRETS or not (stat.S_ISREG(mode) or stat.S_ISLNK(mode)):
                continue
            (root/path).parent.mkdir(parents=True, exist_ok=True)
            if stat.S_ISLNK(mode):
                (root/path).symlink_to(body.rstrip(b'\0').decode())
            else:
                (root/path).write_bytes(body)
                (root/path).chmod(0o700)
        return root

    @staticmethod
    def problem(root, path, body, language):
        host = next((name for start, name in Scripts.HOSTS.items() if path.startswith(start)), None)
        run = [QEMU, '-L', root, '-E', f'LD_LIBRARY_PATH={root}/lib:{root}/usr/lib']
        given = None
        if language == 'program' and b'/lib/ld-musl-mips' not in body and '.so' not in path:
            return None		# static, so it needs nothing
        if language == 'program':
            # The loader lists the libraries and names a missing symbol. A
            # plug-in takes some from the program that opens it.
            command = [*run, *(('-E', f'LD_PRELOAD={root/host}') if host else ()), root/'lib/libc.so', '--list', root/path]
        elif language == 'shell':
            command = [*run, root/'bin/busybox', 'sh', '-n', root/path]
        else:
            command = [*run, root/'usr/bin/ucode', '-L', f'{root}/usr/lib/ucode/*.so', '-L', f'{root}/usr/share/ucode/*.uc',
                       *(('-T',) if path.endswith('.ut') or body.startswith(b'{%') else ()), '-c', '-o', '/dev/null']
            if re.search(rb'^export ', body, re.M):
                # Only an import accepts a module.
                given = f'import * as module from "{root/path}";\n'
                command.append('-')
            else:
                command.append(root/path)
        done = sp.run(command, input=given, capture_output=True, text=True, timeout=60)
        return f'{path}: {done.stderr[-300:]}' if done.returncode or done.stderr else None

    def problems(self, files, seen=()):
        """seen: files that passed with the same interpreter."""
        root = self.extract(files)
        jobs = [(root, path, body, kind) for path, body in regular(files).items()
                if path not in SECRETS and (path, body) not in seen and (kind := self.language(path, body))]
        jobs += [(root, path, body, 'program') for path, body in regular(files).items() if body.startswith(b'\x7fELF')]
        with ThreadPoolExecutor(4) as pool:
            return [text for text in pool.map(lambda job: self.problem(*job), jobs) if text]

    @unittest.skipUnless(QEMU.exists(), 'Set UF_QEMU_MIPS to check with the programs of the image')
    @each
    def test_syntax_and_libraries(self, name, blob, dtb, kernel, files):
        bodies = regular(files)
        seen = self.passed.setdefault((bodies['bin/busybox'], bodies['usr/bin/ucode']), set())
        self.assertEqual(self.problems(files, seen), [])
        seen |= set(bodies.items())

    @each
    def test_syntax_on_this_computer(self, name, blob, dtb, kernel, files):
        scripts = {path: body for path, body in regular(files).items() if self.language(path, body) == 'shell'}
        self.assertGreater(len(scripts), 60)
        for path, body in scripts.items():
            if body not in self.passed.setdefault('sh', set()):
                done = sp.run(['sh', '-n'], input=body, capture_output=True, timeout=20)
                self.assertEqual(done.returncode, 0, path)
                self.passed['sh'].add(body)


class Faults(unittest.TestCase):
    """Each check above must notice the fault that it is there for."""
    def setUp(self):
        if not IMAGES:
            # The fault injections need only a kernel configuration and a few entries.
            self.name = 'synthetic'
            self.kernel = b'IKCFG_ST' + gzip.compress((OPENWRT/'kernel.config').read_bytes())
            self.files = {
                'bin/sh': (0o100755, b'', None),
                'etc/init.d/boot': (0o100755, b'START=10\n', None),
                'etc/shadow': (0o100600, b'root:!:0:0:99999:7:::\n', None),
                'etc/config/wireless': (0o100600, (OPENWRT/'wifi/wireless').read_bytes(), None),
            }
            return
        self.name = next((name for name in IMAGES if name != 'recorded'), 'recorded')
        _, _, self.kernel, self.files = IMAGES[self.name]

    def changed(self, path, body=b'', mode=stat.S_IFREG | 0o644):
        return {**self.files, path: (mode, body, [0, 0])}

    def test_options(self):
        config = options(self.kernel)[1]
        for change in ({'DEVMEM': 'y'}, {'MODULES': 'y'}, {'PROVE_LOCKING': 'y'}, {'HARDENED_USERCOPY': 'n'}, {'RPS': 'n'}, {'NR_CPUS': '2'}):
            self.assertEqual(len(bad_options({**config, **change}, False)), 1, change)

    def test_files(self):
        link, script = stat.S_IFLNK | 0o777, stat.S_IFREG | 0o755
        # Only a header and one section, the symbol table.
        elf = b'\x7fELF'.ljust(32, b'\0') + struct.pack('>I10xHH2x', 52, 40, 1) + struct.pack('>II32x', 0, 2)
        for path, body, mode in (('lib/x.ko', b'', script), ('etc/.git', b'', script), ('usr/bin/x', b'', stat.S_IFREG | 0o4755),
                                 ('etc/x', b'', stat.S_IFREG | 0o666), ('dev/mem', b'', stat.S_IFCHR | 0o600),
                                 ('root/x', b'', script), ('usr/bin/x', elf, script)):
            self.assertEqual(len(bad_files(self.changed(path, body, mode))), 1, path)
        for path, body in (('www/x', b'missing\0'), ('etc/x', b'/usr/none\0'), ('etc/x', b'x\0'),
                           ('etc/rc.d/S11boot', b'../init.d/boot\0'), ('etc/rc.d/S10log', b'../init.d/boot\0')):
            self.assertEqual(len(bad_links(self.changed(path, body, link))), 1, path)
        self.assertEqual(len(bad_references(self.changed('usr/bin/x', b'#!/bin/bash\n', script))), 1)
        self.assertEqual(len(bad_references(self.changed('usr/bin/uf-x', b'#!/bin/sh\n/usr/libexec/uf-none\n', script))), 1)

    def test_private_text(self):
        private = self.name in BANKS
        # A small part is enough here. The whole image is searched above.
        kernel, self.files = self.kernel[:4096], {path: entry for path, entry in self.files.items() if path.startswith('etc/')}
        self.assertEqual(bad_text(kernel, self.files, private), [])
        for text in (b'x /home/someone/src', str(ROOT).encode()+b'/x', b'/x/staging_dir/y', b' UBNT12AB34CD', b'mac 74:83:c2:01:02:03 ',
                     b'-----BEGIN PRIVATE KEY-----\nMIIEvQIBADANBgkqhkiG'):
            self.assertEqual(len(bad_text(kernel, self.changed('usr/bin/x', text), private)), 1, text)
            self.assertEqual(len(bad_text(kernel+b'\0'+text, self.files, private)), 1, text)
        self.assertEqual(len(bad_text(kernel, self.changed('etc/shadow', b'root:$6$salt$hash:0:0:99999:7:::\n'), private)), 1)
        wireless = self.files['etc/config/wireless'][1] + b"\toption key 'example-only'\n"
        self.assertEqual(len(bad_text(kernel, self.changed('etc/config/wireless', wireless), private)), 1)
        self.assertEqual(len(bad_text(kernel, self.files, not private)), 1)
        two = {**self.changed(wan.KEY, b'example-only\n', stat.S_IFREG | 0o600), 'etc/x': (stat.S_IFREG | 0o644, b'example-only', None)}
        self.assertEqual(bad_text(kernel, two, True), ['Passphrase in another file'])

    @unittest.skipUnless(QEMU.exists(), 'Set UF_QEMU_MIPS')
    def test_scripts(self):
        if not IMAGES:
            self.skipTest('Build an image first')
        known = set(regular(self.files).items())
        check = Scripts()
        self.addCleanup(check.doCleanups)
        broken = {**self.files, **{path: (0o100755, body, None) for path, body in (
            ('etc/init.d/x', b'#!/bin/sh /etc/rc.common\nstart() { if true; then :; }\n'),
            ('usr/share/ucode/x.uc', b"'use strict';\nexport function x() { return 1 +; };\n"),
            ('usr/share/ucode/y.ut', b'{% if (x): %}\n'))}}
        # A program without one of its libraries.
        del broken[next(path for path in broken if path.startswith('lib/libubox.so.'))]
        found = check.problems(broken, known)
        for path in ('etc/init.d/x:', 'usr/share/ucode/x.uc:', 'usr/share/ucode/y.ut:', 'sbin/procd:'):
            self.assertTrue(any(text.startswith(path) for text in found), path)


if __name__ == '__main__':
    unittest.main()
