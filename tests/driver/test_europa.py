"""Exercise the kernel's Europa reader without a serial port or a flash writer."""
import errno
import os
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import GPON, INCLUDES, TESTS
from optical_profile import PARTITIONS, SIZE, read_profile, verify_profile
from optics_metadata import crc

HERE = GPON


def compile_reader(target):
    subprocess.run(['cc', *INCLUDES, '-std=c11', '-O2', '-Wall', '-Wextra', '-Werror', '-pedantic',
                    TESTS/'driver/test_europa.c', '-lz', '-o', target], check=True)


def read_pair(target, cfg, hw, expected=b'', fail=0, change=0):
    assert (len(cfg), len(hw)) == tuple(size for _, size in PARTITIONS)
    result = subprocess.run([target, str(fail), str(change)], input=cfg+hw+expected,
                            check=True, stdout=subprocess.PIPE, timeout=5)
    return int(result.stdout)


def verify_backup(target, path):
    before = path.stat()
    verify_profile(path)
    with path.open('rb', buffering=0) as f:
        initial = os.fstat(f.fileno())
        if not os.path.samestat(before, initial) or before.st_ctime_ns != initial.st_ctime_ns:
            raise ValueError('Backup changed during verification')
        reference = read_profile(f, PARTITIONS[0])
        pieces = []
        for off, length in PARTITIONS:
            f.seek(off)
            pieces.append(f.read(length))
        if initial.st_mtime_ns != os.fstat(f.fileno()).st_mtime_ns:
            raise ValueError('Backup changed during test')
    rc = read_pair(target, *pieces, reference)
    if rc:
        raise ValueError(f'Driver refused the two archived partitions ({rc})')
    print('Driver and offline reader agree on all 1600 bytes and A0/A2/A4/APC offsets.')


def node(kind, size):
    head = struct.pack('>HHI', 0x1985, kind, size)
    return head + struct.pack('>I', crc(head))


def link(name=b'europa.data', ino=3, version=2):
    data = node(0xe001, 40+len(name)) + struct.pack('>IIIIBBH', 1, version, ino, 0, len(name), 8, 0)
    return data + struct.pack('>II', crc(data), crc(name)) + name


def inode(payload, *, trailer=b'', offset=0, codec=6, ino=3):
    zipped = zlib.compress(payload)+trailer
    data = (node(0xe002, 68+len(zipped)) +
            struct.pack('>IIIHHIIIIIIIBBH', ino, 3, 0o100600, 0, 0, SIZE, 0, 0, 0,
                        offset, len(zipped), SIZE, codec, 0, 0))
    return data + struct.pack('>II', crc(zipped), crc(data)) + zipped


def blocks(*nodes, part=0):
    return b''.join(n.ljust(4096, b'\xff') for n in nodes).ljust(PARTITIONS[part][1], b'\xff')


def mutate(raw, pos):
    return raw[:pos] + bytes([raw[pos] ^ 1]) + raw[pos+1:]


class Europa(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        tmp = tempfile.TemporaryDirectory()
        cls.addClassCleanup(tmp.cleanup)
        cls.reader = Path(tmp.name)/'test'
        compile_reader(cls.reader)
        raw = bytearray((i * 17 + 1) % 256 for i in range(SIZE))
        raw[512] = 125
        cls.data = bytes(raw)
        cls.ino = inode(cls.data)
        cls.cfg = blocks(cls.ino, link())
        cls.hw = blocks(link(), cls.ino, part=1)

    def run_case(self, cfg, err, hw=None, fail=0):
        result = read_pair(self.reader, cfg, self.hw if hw is None else hw, self.data, fail)
        self.assertEqual(result, -err)

    def test_resolve_live_fragments(self):
        self.run_case(self.cfg, 0)
        old = bytearray(self.ino)
        old[2] &= ~0x20
        self.run_case(blocks(link(), link(ino=0, version=1), old, self.ino), 0)
        self.run_case(blocks(link(), self.ino, link(ino=0, version=3)), errno.ENOENT)
        self.run_case(blocks(link(), self.ino, link(ino=4)), errno.EBADMSG)
        self.run_case(blocks(link(), self.ino, self.ino), errno.EBADMSG)
        self.run_case(blocks(link(), self.ino, link(b'rtl8290b.data')), errno.EOPNOTSUPP)

    def test_header_name_body_and_gap(self):
        for i in [0, 5, 11, 20, 48, 60, 64, 69, 4096+32, 4096+40, 4096+99]:
            with self.subTest(location=i):
                self.run_case(mutate(self.cfg, i), errno.EBADMSG)
        self.run_case(blocks(node(0xe002, 5000), link()), errno.EBADMSG)
        self.run_case(blocks(node(0xe001, 12), self.ino), errno.EBADMSG)

    def test_strict_zlib_stream_and_version(self):
        for rec in (inode(self.data[:-1]), inode(self.data+b'x'), inode(self.data, offset=1),
                    inode(self.data, trailer=b'x'), inode(self.data, codec=0)):
            self.run_case(blocks(link(), rec), errno.EBADMSG)
        wrong = inode(mutate(self.data, 512))
        self.run_case(blocks(link(), wrong), errno.EOPNOTSUPP, blocks(wrong, link(), part=1))

    def test_changed_between_passes(self):
        start = 1
        for _, length in PARTITIONS:
            count = length // 4096
            for read in range(start + count, start + 2 * count):
                with self.subTest(read=read):
                    rc = read_pair(self.reader, self.cfg, self.hw, self.data, change=read)
                    self.assertEqual(rc, -errno.EAGAIN)
            start += 2 * count

    def test_reject_each_mismatch_and_read_failure(self):
        for i in [0, 256, 513, 1346, 1347, 1348, 1599]:
            self.run_case(blocks(link(), inode(mutate(self.data, i))), errno.EUCLEAN)
        for fail in range(1, 153):
            self.run_case(self.cfg, errno.EIO, fail=fail)


if __name__ == '__main__':
    if len(sys.argv) == 3 and sys.argv[1] == '--backup':
        with tempfile.TemporaryDirectory() as tmp:
            binary = Path(tmp)/'reader'
            compile_reader(binary)
            verify_backup(binary, Path(sys.argv[2]))
    else:
        unittest.main()
