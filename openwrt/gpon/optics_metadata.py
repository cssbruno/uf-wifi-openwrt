"""Inspect optical driver filenames in an offline UF-WIFI rev A NOR backup.

Strictly limited to the two observed big-endian JFFS2 layouts. Skip inode
payloads. Never extract configuration, credentials or calibration values.
"""
import hashlib
import os
import stat
import struct
import zlib

from verify import check as require

BLOCK = 4096
PARTITIONS = ((0x44000,0x3c000), (0x1fe0000,0x10000))
NAMES = (b'rtl8290b.data',b'europa.data')
SCRIPT = '3560332414cb27222bc3d7efde74968e929d5991256589856cdc480ba5f1880a'


def crc(data):
    return zlib.crc32(data,0xffffffff) ^ 0xffffffff


def read_at(f, offset, size):
    f.seek(offset)
    data = f.read(size)
    require(len(data) == size, 'Truncated filesystem metadata')
    return data


def latest(records, key, version, value):
    prior = records.get(key)
    require(version and (prior is None or version != prior[0] or prior[1] == value),
            'Ambiguous filesystem metadata')
    if prior is None or version > prior[0]:
        records[key] = version,value


def _index(f, start, size, *, names_only=False):
    """Check node headers and metadata only. No decompression or data CRC."""
    entries, inodes, fragments = {}, {}, {}
    require(start >= 0 and size > 0 and not (start % BLOCK or size % BLOCK),
            'Misaligned JFFS2 partition')
    for base in range(start,start+size,BLOCK):
        pos, end = base,base+BLOCK
        while end-pos >= 12:
            header = read_at(f,pos,12)
            if header == b'\xff'*12:
                # Refuse layouts with a non-erased gap after free space.
                remaining = end - pos - 12
                if remaining:
                    require(read_at(f, pos+12, remaining) == b'\xff' * remaining,
                            'Discontinuous JFFS2 block')
                break
            magic,kind,total,checksum = struct.unpack('>HHII',header)
            # JFFS2 clears NODE_ACCURATE in obsolete records after CRC generation.
            restored = kind | 0x2000
            require(magic == 0x1985 and restored in (0xe001,0xe002,0x2003,0x2004) and
                    12 <= total <= end-pos and
                    crc(struct.pack('>HHI',magic,restored,total)) == checksum,
                    'Unsupported JFFS2 header or block layout')
            if kind == 0xe001:
                require(total >= 40, 'Invalid directory entry length')
                node = header + read_at(f,pos+12,28)
                parent,version,ino = struct.unpack_from('>III',node,12)
                length,typ = node[28:30]
                node_crc,name_crc = struct.unpack_from('>II',node,32)
                require(total == 40+length and node_crc == crc(node[:32]),
                        'Invalid directory metadata')
                if parent == 1 and length in (len(NAMES[0]),len(NAMES[1])):
                    name = read_at(f,pos+40,length)
                    require(crc(name) == name_crc, 'Invalid directory name checksum')
                    if name in NAMES:
                        latest(entries,name,version,(ino,typ))
            elif kind == 0xe002:
                require(total >= 68, 'Invalid inode length')
                node = header + read_at(f,pos+12,56)
                ino,version,mode = struct.unpack_from('>III',node,12)
                require(68+int.from_bytes(node[48:52],'big') == total and
                        int.from_bytes(node[64:68],'big') == crc(node[:60]),
                        'Invalid inode metadata')
                latest(inodes,ino,version,(stat.S_ISREG(mode),any(node[28:32])))
                if not names_only:
                    fragments.setdefault(ino, []).append((pos, node))
            pos += (total+3) & ~3
    result = {}
    for name,(_, (ino,typ)) in entries.items():
        if ino:  # A later unlink record supersedes earlier links.
            require(typ == 8 and ino in inodes and inodes[ino][1] == (True,True),
                    'Missing, empty or unexpected optical configuration inode')
            result[name] = None if names_only else fragments[ino]
    return result


def filenames(f, start, size):
    """Keep the normal startup check metadata-only."""
    return set(_index(f, start, size, names_only=True))


def inspect_backup(path):
    require(path.is_file() and not path.is_symlink(), 'Use an offline regular backup file')
    with path.open('rb',buffering=0) as f:
        info = os.fstat(f.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_size == 32 << 20, 'Expected 32 MiB backup')
        config,hw = (filenames(f,*part) for part in PARTITIONS)
    require(config and config == hw, 'Missing or differing optical configuration names')
    return config


def selection(script, files):
    """Only describe the exact 4.11.1 script that was inspected offline."""
    require(hashlib.sha256(script).hexdigest() == SCRIPT, 'Unknown optical driver selection script')
    require(files and files.issubset(NAMES), 'Unrecognized optical configuration')
    if NAMES[0] in files:
        return 'europa_drv.ko'
    return 'europa_drv_8290.ko'
