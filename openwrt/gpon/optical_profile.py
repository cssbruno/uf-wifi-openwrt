#!/usr/bin/env python3
"""Check only the two offline Europa profiles. No export, device access or parameter changes."""
import argparse
import os
from pathlib import Path
import stat
import struct
import sys
import zlib

from verify import check as require
from optics_metadata import BLOCK, NAMES, PARTITIONS, _index, crc, read_at

SIZE = 1600


def read_profile(f, part):
    # Restrict the optional reader to the single-fragment RTL8290 layout
    # present in the UF-WIFI rev A backup. No generic file extraction.
    files = _index(f, *part)
    name = NAMES[1]
    require(set(files) == {name} and len(files[name]) == 1,
            'Expected one live Europa fragment and no alternative optical profile')
    (pos, node), = files[name]
    length = struct.unpack_from('>I', node, 28)[0]
    offset, packed, plain, codec, user, flags, checksum = struct.unpack_from('>IIIBBHI', node, 44)
    require(length == plain == SIZE and not offset and 0 < packed <= BLOCK-68 and
            codec == 6 and not user and flags in (0, 0xffff), 'Unknown optical file layout')
    data = read_at(f, pos+68, packed)
    require(crc(data) == checksum, 'Optical data CRC mismatch')
    dec = zlib.decompressobj()
    try:
        profile = dec.decompress(data, SIZE+1)
    except zlib.error:
        raise ValueError('Optical data decompression failed') from None
    require(dec.eof and not dec.unconsumed_tail and not dec.unused_data and len(profile) == SIZE,
            'Invalid optical data length or trailing bytes')
    # This offset and the 125-byte local A4 buffer are pinned separately
    # in check_europa.py. The profile is not an SFP EEPROM dump.
    require(profile[512] == 125, 'Unknown optical patch layout')
    return profile


def verify_profile(path):
    require(path.is_file() and not path.is_symlink(), 'Expected an offline regular NOR backup')
    with path.open('rb', buffering=0) as f:
        info = os.fstat(f.fileno())
        require(stat.S_ISREG(info.st_mode) and info.st_size == 32 << 20, 'Expected 32 MiB backup')
        config, hardware = (read_profile(f, part) for part in PARTITIONS)
        require(config == hardware, 'Configuration and hardware optical profiles differ')
        require(os.fstat(f.fileno()).st_mtime_ns == info.st_mtime_ns, 'Backup changed during inspection')
    return 'Europa profile copies match. Two valid JFFS2 data CRCs, 1600 bytes each. Optical calibration unverified.'


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('backup', type=Path, help='Original 32 MiB UF-WIFI rev A NOR backup')
    try:
        print(verify_profile(parser.parse_args().backup))
    except ValueError as e:
        sys.exit(str(e))
    except OSError:
        sys.exit('Cannot read the offline NOR backup.')
