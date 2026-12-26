"""Paths, addresses and the uImage header that every image uses."""
from pathlib import Path
import hashlib
import struct

HERE = Path(__file__).resolve().parent
# The tree of the bare board, which build.sh compiles beside the images.
BOARD = HERE.parent/'work/uf-wifi-build/board.dtb'
TREE = 'UF-WIFI.dtb'		# Its name in the folder of each image
WIFI = HERE/'wifi'
HEADER = struct.Struct('>7I4B32s')
LOAD = 0x81000000
KERNEL = 0x80100000
STAGING = 0x82000000


def sha(data):
    return hashlib.sha256(data).hexdigest()


def zboot_entry(elf):
    """Read e_entry from the big-endian ELF32 wrapper."""
    with elf.open('rb') as stream:
        stream.seek(24)
        return int.from_bytes(stream.read(4), 'big')
