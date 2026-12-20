#!/usr/bin/env python3
"""Observe a UF-WIFI restart. No automatic firmware transfer or flash writes."""
import argparse
import os
import re
import subprocess
import sys
import time

from monitor import boot, verify
from verify import check

TICK = b'Hit any key to stop autoboot'
BANNER = b'U-Boot 2011.12.NA'
SOC = b'RTL9607C'
FLASH = b'MXIC/C22019/'
STOP = (b'Starting kernel', b'Kernel panic', b'login:', b'Linux version ', b'SysRq')


def countdown(buf):
    start = buf.rfind(BANNER)
    if start < 0:
        return False
    segment = buf[start:]
    pos = segment.find(TICK)
    return (0 < pos < 1200 and SOC in segment[:pos] and FLASH in segment[:pos]
            and all(m not in segment for m in (*STOP,boot.PROMPT))
            and re.fullmatch(rb': +1 *',segment[pos+len(TICK):]) is not None)


def listen(console, seconds, interrupt):
    print('Captura aberta. Aguardando sinais da serial.',flush=True)
    end = time.monotonic()+seconds
    buf = b''
    total = 0
    markers = [BANNER,SOC,FLASH,TICK,boot.PROMPT,*STOP,b'Please press Enter']
    while time.monotonic() < end:
        chunk = console.receive(0.06)
        if not chunk:
            continue
        total += len(chunk)
        buf = (buf+chunk)[-4096:]
        for marker in markers[:]:
            if marker in buf:
                print(marker.decode().strip(),flush=True)
                markers.remove(marker)
        if interrupt and countdown(buf):
            check(os.write(console.fd, b' ') == 1, 'Serial indisponível')
            check(console.receive(4,boot.PROMPT).endswith(boot.PROMPT), 'Prompt não confirmado')
            print('U-Boot identificado. Nenhum arquivo enviado.',flush=True)
            return 0
        if buf.endswith(boot.PROMPT) or b'login:' in buf or b'Please press Enter' in buf:
            return 0
        if b'Kernel panic' in buf or b'SysRq' in buf:
            return 1
        if total >= 1024*1024:
            break
    print('Fim da captura. Bytes recebidos',total,flush=True)
    return 2


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--seconds',type=int,default=90)
    p.add_argument('--pause-uboot',action='store_true',
                   help='Send one space during this board’s matching U-Boot countdown only')
    opt=p.parse_args()
    check(1<=opt.seconds<=600,'Invalid timeout')
    if opt.pause_uboot:
        verify()
    path=boot.serial_device()
    check(re.fullmatch('/dev/ttyUSB[0-9]+',str(path)), 'Unexpected adapter')
    check(subprocess.run(['fuser','-s',path]).returncode==1,'Port in use')
    with boot.serial_port(path,transmit=opt.pause_uboot) as fd, open(os.devnull,'wb') as null:
        return listen(boot.Console(fd,null),opt.seconds,opt.pause_uboot)


if __name__=='__main__':
    sys.exit(main())
