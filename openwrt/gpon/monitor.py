#!/usr/bin/env python3
"""UF-WIFI rev A passive monitor. Building and verifying never open a serial port."""
from pathlib import Path
import os
import re
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import boot
import image
from image import IMAGE as FILE, TREE, verify
from verify import MODEL, check

WORK = HERE.parents[1] / 'work/gpon'


def load(data):
    port = boot.serial_device()
    check(re.fullmatch('/dev/ttyUSB[0-9]+', str(port)), 'Unexpected serial device')
    check(subprocess.run(['fuser','-s',port]).returncode == 1, 'Port in use')
    os.umask(0o077)
    with boot.serial_port(port, transmit=True) as fd, boot.new_log(boot.LOG_DIR) as log:
        print('Private boot log',log.name,flush=True)
        console = boot.Console(fd,log)
        console.identify()
        check(FILE.read_bytes() == data, 'Image changed')
        console.send(FILE)
        console.verify(data)
        console.boot()
