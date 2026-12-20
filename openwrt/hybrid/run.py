#!/usr/bin/env python3
"""Run the temporary OpenWrt services over the stock console on this UF-WIFI."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import tarfile
import tempfile
from transfer import HERE, RAM, connect, require

ARCHIVE=HERE/'UF-WIFI-hybrid-RAM.tar.gz'
POINTER=HERE.parents[1]/'private'/'hybrid-ram.json'

def sha(data):
    return hashlib.sha256(data).hexdigest()

def verify_host():
    payload=ARCHIVE.read_bytes()
    receiver=(HERE/'receive-mips').read_bytes()
    expected=f'{sha(payload)}  {ARCHIVE.name}\n{sha(receiver)}  receive-mips\n'
    require(expected==(HERE/'SHA256SUMS').read_text(),'Verifique SHA256SUMS.')
    require(0<len(payload)<2097152,'Tamanho incorreto')
    with tarfile.open(fileobj=io.BytesIO(payload),mode='r:gz') as tar:
        paths=set()
        size=0
        for m in tar:
            name=m.name
            require(name not in paths and (name in ('uf','isolate','root') or name.startswith('root/'))
                    and not any(i in ('','.','..') for i in name.split('/')), 'Caminho inválido')
            paths.add(name)
            require(not m.mode&0o6022 or m.issym(), 'Permissão insegura')
            require(m.isfile() or m.isdir() or (m.issym() and '/' not in m.linkname and m.linkname not in ('','.','..')),
                    'Tipo de arquivo inesperado')
            size+=m.size
        require(size < 4*1024*1024 and {'uf','isolate','root/uf-init','root/uf-service.uc',
            'root/sbin/ubusd','root/sbin/uci','root/bin/ubus','root/usr/bin/ucode'} <= paths, 'Camada incompleta')
        for path,local in [('uf','uf'),('root/uf-init','uf-init'),('root/uf-service.uc','uf-service.uc')]:
            require(tar.extractfile(path).read()==(HERE/local).read_bytes(),'Recompile com build.py')
    return payload

def remember(path, data):
    require(re.fullmatch(RAM+'[0-9a-f]{8}',path),'Diretório de RAM inesperado')
    POINTER.parent.mkdir(mode=0o700, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=POINTER.parent,mode='w',delete=False) as f:
        json.dump(dict(path=path,sha256=sha(data)),f)
    os.replace(f.name,POINTER)

def read_status(out):
    msg=re.search(rb'\{[^{}]*\}',out)
    require(msg,'O serviço não forneceu estado. Confira service.log na pasta de RAM.')
    d=json.loads(msg[0])
    require(d.get('board')=='UF-WIFI' and d.get('mode')=='stock-gpon-openwrt-ram','Outra plataforma')
    require(re.fullmatch('O[1-7]|unknown',str(d.get('onu_state'))) and
            d.get('pon0') in ('up','down','dormant','lowerlayerdown','unknown') and
            type(d.get('uptime_s')) is int and all(type(d.get(k)) is bool for k in
            ('omci_driver','optical_driver','omci_app')), 'Resposta óptica inesperada')
    return {k:d[k] for k in ('board','mode','uptime_s','onu_state','pon0','optical_driver','omci_driver','omci_app')}

def run(c, action, data):
    if action=='load':
        path=c.prepare()
        c.transfer(data)
        cmd='umask 022; gzip -dc layer.tgz | tar xf - && echo LAYER_OK; umask 077'
        require(b'\r\nLAYER_OK\r\n' in c.cmd(cmd,15),'Falha ao extrair arquivos na RAM')
        remember(path,data)
        action='start'
    else:
        meta=json.loads(POINTER.read_text())
        require(meta['sha256']==sha(data),'O pacote mudou desde o teste.')
        c.cd(meta['path'])
        c.same('layer.tgz',data)
    with tarfile.open(fileobj=io.BytesIO(data), mode='r:gz') as tar:
        for name in ('uf','isolate','root/uf-init','root/uf-service.uc','root/sbin/ubusd'):
            c.same(name,tar.extractfile(name).read())
    out=c.cmd('./uf '+action,12)
    if action=='stop':
        require(b'\r\nSTOPPED\r\n' in out,'Verifique o término dos serviços.')
        print('Serviços OpenWrt encerrados. Firmware original em execução.')
        return
    if action=='test':
        require(all(x in out for x in [b'OpenWrt 25.12.6 | 3.18.24',b'uid=65534',b'UCI_RAM_OK',b'UBUS_RAM_OK']),
                'Falha no autoteste de UCI, ubus ou separação de privilégios.')
        print('OpenWrt 25.12.6 sobre Linux 3.18.24. UID 65534, UCI e ubus verificados na RAM.')
    print(json.dumps(read_status(out),indent=2))

def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('action',choices=['verify','load','start','status','test','stop'])
    opt=p.parse_args()
    payload=verify_host()
    if opt.action=='verify':
        print('Verificação local OK',len(payload),'bytes')
        return
    with connect() as console:
        run(console,opt.action,payload)
if __name__=='__main__':
    main()
