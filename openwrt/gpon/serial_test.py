#!/usr/bin/env python3
"""Read this lab image over the local console. No transceiver or switch writes."""
from contextlib import contextmanager
import hashlib
import json
import os
import re
import tempfile
import time

from monitor import FILE, HERE, boot, MODEL
from verify import check

PROMPT = b'root@uf-wifi-ram:~# '
SERVICE = HERE/'ufiber.uc'
REPORTS = HERE.parents[1]/'private/reports'


@contextmanager
def console(*, transport=False):
    path = boot.serial_device()
    check(re.fullmatch('/dev/ttyUSB[0-9]+',str(path)),'Unexpected adapter')
    boot.require_idle(path)
    with boot.serial_port(path, transmit=True) as fd, open(os.devnull,'wb') as log:
        c = boot.Console(fd,log)
        def cmd(s, delay=4, *, until=PROMPT):
            payload=s.encode('ascii')+b'\r'
            check(len(payload)<=240 and os.write(fd,payload)==len(payload),'Serial write')
            reply=c.receive(delay,until)
            check(reply.endswith(until),'Expected OpenWrt console prompt missing')
            return reply[:-len(until)].replace(b'\r',b'')
        check(not c.receive(0.6),'Unexpected UART output')
        cmd('',6)
        check(MODEL in cmd('cat /proc/device-tree/model; echo') and
              b'\n6.18.68\n' in cmd('uname -r'),'Expected lab image only')
        digest=hashlib.sha256((HERE/'uf-gpon').read_bytes()).hexdigest().encode()
        check(cmd('sha256sum /usr/bin/uf-gpon').splitlines().count(digest+b'  /usr/bin/uf-gpon') == 1,
              'The running monitor differs from this build. Boot the matching OpenWrt RAM image first.')
        check(b'NO_MTD_OK' in cmd("test ! -e /proc/mtd && echo NO_MTD_OK").split(b'\n')[1:],
              'Flash subsystem detected or unreadable response')
        print('UF-WIFI Linux 6.18.68, monitor CLI verified, no /proc/mtd',flush=True)
        yield (cmd, c) if transport else cmd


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
    if not d['valid']:
        check(not re.search(rb'(?m)^(state_code|opt_raw|cdr_raw|superframe)=',gtc),
              'Unexpected downstream fields before reset completion')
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


def startup(cmd, ref):
    check(ref['version'] == '11110320', 'Unrecognized GPON MAC revision')
    data = cmd('uf-gpon init-check; echo UF_INIT_RC=$?')
    rows = [line for line in data.splitlines() if line.startswith(b'sds0_mode=')]
    rc = [line for line in data.splitlines() if line.startswith(b'UF_INIT_RC=')]
    check(len(rows) == 1 and len(rc) == 1, 'Missing or duplicate startup response')
    row = re.fullmatch(rb'sds0_mode=0x([01][0-9a-f]) rst_done=([01]) soft_rst=([01])',rows[0])
    check(row, 'Invalid startup data')
    mode = int(row[1], 16)
    check((int(row[2]),int(row[3])) == (ref['rst_done'],ref['soft_rst']),
          'Reset changed during the startup check')
    ready = mode == 8 and ref['ready']
    check(rc[0] == (b'UF_INIT_RC=0' if ready else b'UF_INIT_RC=2'), 'Inconsistent startup status')
    return mode


def verify_service(cmd):
    path = '/usr/share/uf-wifi/ufiber.uc'
    digest = hashlib.sha256(SERVICE.read_bytes()).hexdigest()
    check((digest+'  '+path).encode() in cmd('sha256sum '+path).splitlines(),
          'Unexpected built-in GPON service')


def load_service(cmd):
    check(b'\ntmpfs ' in cmd("grep ' /tmp tmpfs ' /proc/mounts"),'Missing RAM disk')
    verify_service(cmd)
    check(b'ufiber' not in cmd('ubus list ufiber').splitlines(), 'Existing service, use --ubus check')
    cmd('uf-gpon serve </dev/null >/dev/null 2>&1 &')
    for _ in range(10):
        time.sleep(0.1)
        if b'ufiber' in cmd('ubus list ufiber').splitlines():
            print('Built-in ufiber service started in RAM.',flush=True)
            return
    raise ValueError('Service unavailable. Check uf-gpon diagnose on the board.')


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
    code, summary = mac_diagnosis(samples)
    modes = {s.get('sds0_mode') for s in samples}
    if not modes or modes == {None}:
        return code, summary
    if len(modes) != 1:
        return 2, 'SerDes mode changed or was missing. '+summary
    mode = modes.pop()
    if mode == 8:
        return code, 'SerDes lane 0 selected GPON (0x08). '+summary
    if mode == 31:
        return 2, 'SerDes lane 0 is off (0x1f). '+summary
    return 2, f'SerDes lane 0 mode 0x{mode:02x} differs from GPON (0x08). '+summary


def mac_diagnosis(samples):
    if not samples or any(d['version']!='11110320' for d in samples):
        return 2, 'Controller version unconfirmed.'
    bits = {(d['rst_done'],d['soft_rst']) for d in samples}
    if len(bits) != 1:
        return 2, 'Reset bits changed during capture.'
    done, soft = bits.pop()
    if soft:
        return 2, f'SOFT_RST=1. Software reset is active. RST_DONE={done}.'
    if not done:
        return 2, 'RST_DONE=0 and SOFT_RST=0. Reset completion is unconfirmed and no reset request is active.'
    if not all(d['valid'] for d in samples):
        return 2, 'Incomplete sample.'
    for key in ('state_code','opt_raw','cdr_raw','opt_en','cdr_en','opt_pol','cdr_pol','filter'):
        if len({sample[key] for sample in samples}) != 1:
            return 2, f'Downstream field {key} changed during capture.'
    frames = [d['superframe'] for d in samples]
    # For adjacent short bench samples, reject ambiguous backward jumps.
    steps = [(b-a) % (1 << 30) for a,b in zip(frames, frames[1:])]
    if any(step >= 1 << 29 for step in steps):
        return 2, 'Superframe counter discontinuity. Forward progress unconfirmed.'
    if steps and any(steps) and not all(steps):
        return 2, 'Superframe counter advanced intermittently.'
    if not steps:
        trend = 'Only one counter reading.'
    elif not any(steps):
        trend = 'No superframe movement observed.'
    else:
        trend = f'Superframe counter advanced by {sum(steps)} across the samples.'
    return 0, 'Reset complete. '+trend+' Registration and internet access remain unverified.'


def save_report(samples, elapsed, ubus_ok, started, folder=REPORTS, *, file=FILE, version='v3', ethernet=None):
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
    if ethernet is not None:
        results['ethernet'] = ethernet
    return save_private(results, 'gpon-'+version+'-'+started.replace(':','-')+'-', folder)


def save_private(results, prefix, folder=REPORTS):
    """Create a new owner-only report under the existing private workspace."""
    folder.mkdir(mode=0o700, parents=True, exist_ok=True)
    check(not folder.is_symlink() and folder.stat().st_uid==os.getuid() and
          not folder.stat().st_mode & 0o077, 'Private directory permissions are too broad')
    with tempfile.NamedTemporaryFile(mode='w', encoding='utf-8', dir=folder,
                                     prefix=prefix,
                                     suffix='.json',delete=False) as f:
        json.dump(results,f,ensure_ascii=False,indent=2)
        f.write('\n')
        return f.name
