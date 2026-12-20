#!/usr/bin/env python3
"""Read this lab image over the local console. No transceiver or switch writes."""
import argparse
from contextlib import contextmanager
from datetime import datetime
import hashlib
import json
import os
import re
import shlex
import subprocess
import sys
import tempfile
import time

from monitor import FILE, HERE, boot, verify
from verify import check

PROMPT = b'root@uf-wifi-ram:~# '
MODEL = b'Ubiquiti UFiber WiFi (UF-WIFI) GPON monitor v2 RAM'
SERVICE = HERE/'ufiber.uc'
REPORTS = HERE.parents[1]/'private/testes'


@contextmanager
def console(model=MODEL):
    path = boot.serial_device()
    check(re.fullmatch('/dev/ttyUSB[0-9]+',str(path)),'Unexpected adapter')
    check(subprocess.run(['fuser','-s',path]).returncode==1, 'Serial busy')
    with boot.serial_port(path, transmit=True) as fd, open(os.devnull,'wb') as log:
        c = boot.Console(fd,log)
        def cmd(s, delay=4):
            payload=s.encode('ascii')+b'\r'
            check(len(payload)<=240 and os.write(fd,payload)==len(payload),'Serial write')
            reply=c.receive(delay,PROMPT)
            check(reply.endswith(PROMPT),'Expected OpenWrt console missing')
            return reply[:-len(PROMPT)].replace(b'\r',b'')
        check(not c.receive(0.6),'Unexpected UART output')
        cmd('',6)
        check(model in cmd('cat /proc/device-tree/model; echo') and
              b'\n6.18.68\n' in cmd('uname -r'),'Expected lab image only')
        digest=hashlib.sha256((HERE/'uf-gpon').read_bytes()).hexdigest().encode()
        check(digest+b'  /usr/bin/uf-gpon' in cmd('sha256sum /usr/bin/uf-gpon'),'Unexpected CLI')
        check(b'NO_MTD_OK' in cmd("test ! -e /proc/mtd && echo NO_MTD_OK").split(b'\n')[1:],
              'Flash subsystem detected or unreadable response')
        print('UF-WIFI Linux 6.18.68, monitor CLI verified, no /proc/mtd',flush=True)
        yield cmd


def decode(ports,gtc):
    def fields(buf,pattern):
        matches=re.findall(b'(?m)^'+pattern+b'$',buf)
        check(len(matches)==1,'Bad response from debugfs')
        return matches[0]
    a,l,f=fields(ports,rb'active=0x([0-9a-f]{2}) link=0x([0-9a-f]{2}) forced=0x([0-9a-f]{2})')
    version,ready,valid=fields(gtc,rb'version=0x([0-9a-f]{8}) ready=([01]) valid=([01])')
    d=dict(board='UF-WIFI',mode='native-gtc-monitor',active_mask=int(a,16),link_mask=int(l,16),
           forced_mask=int(f,16),version=version.decode(),ready=ready==b'1',valid=valid==b'1')
    check(all(d[k]&~0x2f==0 for k in ('active_mask','link_mask','forced_mask')),'Bad MAC mask')
    if version == b'11110320':
        done,soft = fields(gtc, rb'rst_done=([01]) soft_rst=([01])')
        d.update(rst_done=int(done),soft_rst=int(soft))
        check(d['ready']==(done==b'1' and soft==b'0') and d['valid']==d['ready'],
              'Inconsistent reset status')
    else:
        check(not d['ready'] and not d['valid'] and b'rst_done=' not in gtc,'Unknown MAC')
    if d['valid']:
        check(d['ready'] and d['version']=='11110320','Unsupported MAC')
        for pattern,keys in [
            (rb'state_code=([0-9]+) superframe=([0-9]+) filter=([01])',('state_code','superframe','filter')),
            (rb'opt_raw=([01]) opt_en=([01]) opt_pol=([01])',('opt_raw','opt_en','opt_pol')),
            (rb'cdr_raw=([01]) cdr_en=([01]) cdr_pol=([01])',('cdr_raw','cdr_en','cdr_pol')),
        ]:
            d.update(zip(keys,map(int,fields(gtc,pattern))))
        check(d['state_code']<16 and d['superframe']<1<<30,'Out of range')
    return d


def load_service(cmd):
    check(b'\ntmpfs ' in cmd("grep ' /tmp tmpfs ' /proc/mounts"),'Missing RAM disk')
    check(b'\nufiber\n' not in cmd('ubus list ufiber'), 'Existing service, use --check-ubus')
    body = SERVICE.read_bytes()
    check(0<len(body)<4096 and body.isascii(),'Unexpected service size')
    tag = re.search(rb'(?m)^(/tmp/ufgtc\.[a-zA-Z0-9]{6})$',cmd('mktemp -d /tmp/ufgtc.XXXXXX'))
    check(tag,'No private temporary directory')
    path=tag[1].decode()
    cmd('f='+path+'/status.uc')
    for i in range(0,len(body),42):
        part=body[i:i+42].decode('ascii').replace('\\','\\\\').replace('\n','\\n').replace('\t','\\t')
        cmd("printf '%b' "+shlex.quote(part)+' >> "$f"')
    digest=hashlib.sha256(body).hexdigest()
    check((digest+'  '+path+'/status.uc').encode() in cmd('sha256sum "$f"'),'Service copy mismatch')
    cmd('ucode "$f" </dev/null >'+path+'/service.log 2>&1 &')
    time.sleep(1)
    check(b'\nufiber\n' in cmd('ubus list ufiber'), 'Service unavailable. Inspect '+path+'/service.log')
    print('Local service in tmpfs',path,flush=True)


def check_service(cmd,reference):
    reply=cmd('ubus call ufiber status')
    m=re.search(rb'\{[^{}]*\}',reply)
    check(m,'No ubus response')
    d=json.loads(m[0])
    check(set(d)==set(reference),'Unexpected ubus fields')
    for key,val in reference.items():
        check(type(d[key])==type(val) and (key=='superframe' or d[key]==val),'ubus mismatch for '+key)
    if d['valid']:
        check(0<=d['superframe']<1<<30,'Frame range')
    print('ubus ufiber.status matches driver',flush=True)


def diagnosis(samples):
    """Keep mixed or partial captures distinct from a stable MAC response."""
    if not samples or any(d['version']!='11110320' for d in samples):
        return 2, 'Versão do controlador não confirmada.'
    bits = {(d['rst_done'],d['soft_rst']) for d in samples}
    if len(bits) != 1:
        return 2, 'Os bits de reset mudaram durante a captura.'
    done, soft = bits.pop()
    if soft:
        return 2, f'SOFT_RST=1. O bit de reset por software está ativo. RST_DONE={done}.'
    if not done:
        return 2, 'RST_DONE=0 e SOFT_RST=0. Sem confirmação de conclusão e sem pedido de reset ativo.'
    if not all(d['valid'] for d in samples):
        return 2, 'Amostra incompleta.'
    return 0, 'Reset confirmado nas amostras. Registro e internet não verificados.'


def save_report(samples, elapsed, ubus_ok, started, folder=REPORTS, *, file=FILE, version='v2'):
    """Only parsed readings and local provenance. No serial output or device IDs."""
    check(len(elapsed)==len(samples)>0, 'Missing sample times')
    code, summary = diagnosis(samples)
    results = {
        'started': started,
        'image_sha256': hashlib.sha256(file.read_bytes()).hexdigest(),
        'driver': 'UF-WIFI GPON monitor '+version,
        'ubus_checked_against_last_sample': ubus_ok,
        'exit_code': code,
        'summary': summary,
        'samples': [dict(row,elapsed_ms=t) for row,t in zip(samples,elapsed)],
    }
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    check(not folder.is_symlink() and folder.stat().st_uid==os.getuid() and
          not folder.stat().st_mode & 0o077, 'Pasta privada sem proteção adequada')
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=folder,
                                     prefix='gpon-'+version+'-'+started.replace(':','-')+'-',
                                     suffix='.json',delete=False) as f:
        json.dump(results,f,ensure_ascii=False,indent=2)
        f.write('\n')
        return f.name


def main():
    p=argparse.ArgumentParser(description=__doc__)
    option=p.add_mutually_exclusive_group()
    option.add_argument('--load-ubus',action='store_true',help='Start the optional service in tmpfs')
    option.add_argument('--check-ubus',action='store_true',help='Compare an already loaded service')
    p.add_argument('--samples',type=int,choices=range(1,11),default=1)
    p.add_argument('--save',action='store_true',help='Guardar somente as leituras em private/testes')
    args=p.parse_args()
    verify()
    with console() as cmd:
        check(b'UF-WIFI GPON monitor ready' in cmd("dmesg | grep 'GPON monitor ready'"),'Driver not attached')
        started=datetime.now().astimezone().isoformat(timespec='seconds')
        clock=time.monotonic()
        rows, elapsed = [], []
        for i in range(args.samples):
            if i:time.sleep(1)
            sample=decode(cmd('uf-gpon ports'),cmd('uf-gpon status'))
            rows.append(sample)
            elapsed.append(round(1000*(time.monotonic()-clock)))
            print(json.dumps(sample,sort_keys=True),flush=True)
        if args.load_ubus: load_service(cmd)
        if args.load_ubus or args.check_ubus: check_service(cmd,sample)
        code, summary = diagnosis(rows)
        if args.save:
            print('Relatório privado',save_report(rows,elapsed,args.load_ubus or args.check_ubus,started))
        print(summary)
        if code:
            print('Estado óptico indisponível.')
            print('Mantenha a fibra no modem da operadora. Não há ativação GPON nesta imagem.')
        return code


if __name__=='__main__':
    sys.exit(main())
