# SPDX-License-Identifier: GPL-2.0-only
"""Tools shared by the native and MIPS driver tests."""
import os
from pathlib import Path
import shutil

WORK = Path(__file__).resolve().parents[2]/'work'
CROSS = WORK/'openwrt/out/toolchain/bin/mips-openwrt-linux-musl-gcc'
# Resolve before a test changes into a temporary build directory.
_runner = os.environ.get('UF_QEMU_MIPS', str(WORK/'emulation/usr/bin/qemu-mips-static'))
QEMU = Path(shutil.which(_runner) or _runner).absolute()
