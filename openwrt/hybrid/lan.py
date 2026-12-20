#!/usr/bin/env python3
"""Operação do híbrido por cabo direto no PC da bancada. Sem mudar rotas ou a placa de rede."""
import argparse
import hashlib
import io
import json
import os
from pathlib import Path
import re
import secrets
import stat
import subprocess
import tarfile

from run import POINTER, read_status, remember, sha, verify_host
from transfer import HERE, RAM, require

PC='192.168.1.10'
ONU='192.168.1.1'
NIC=os.environ.get('UF_NIC','')
PRIVATE=HERE.parents[1]/'private'
HOSTS=PRIVATE/'known_hosts'
CHECK = """set -e
test "$(cat /etc/version)" = 'v4.0.4.1137-c37.190905.1243'
grep -q '^Linux version 3.18.24' /proc/version
grep -q '^/dev/root / squashfs ro,' /proc/mounts
grep -q '^tmpfs /var tmpfs rw,' /proc/mounts
grep -q '^europa_drv ' /proc/modules
"""


def direct_route(rows):
    return (len(rows)==1 and rows[0].get('dst')==ONU and rows[0].get('dev')==NIC
            and rows[0].get('prefsrc')==PC and 'gateway' not in rows[0]
            and rows[0].get('type','unicast')=='unicast')


def check_nic():
    require(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,14}',NIC) and NIC!='lo',
            'Defina UF_NIC com o nome da Ethernet dedicada ao teste.')


def preflight():
    check_nic()
    try:
        carrier=Path('/sys/class/net',NIC,'carrier').read_text().strip()
    except OSError:
        carrier=''
    require(carrier=='1','Sem enlace direto na Ethernet de teste. Nenhuma conexão SSH iniciada.')
    r=subprocess.run(['ip','-j','-4','route','get',ONU],capture_output=True,timeout=4)
    require(r.returncode==0 and direct_route(json.loads(r.stdout)),
            'É necessária uma rota direta 192.168.1.10 → 192.168.1.1 na Ethernet de teste. Nenhuma tentativa via Wi-Fi.')
    require(HOSTS.is_file() and not HOSTS.is_symlink() and
            subprocess.run(['ssh-keygen','-F',ONU,'-f',HOSTS],capture_output=True,timeout=4).returncode==0,
            'Chave de fábrica previamente conferida ausente. Não aceite outra chave automaticamente.')


def ssh(command,data=b''):
    preflight()
    path=PRIVATE/'UFiber-AP.txt'
    with os.fdopen(os.open(path, os.O_RDONLY|os.O_NOFOLLOW|os.O_NONBLOCK),'rb') as f:
        st=os.fstat(f.fileno())
        require(stat.S_ISREG(st.st_mode) and st.st_uid==os.getuid() and st.st_mode&0o077==0 and st.st_size<4096,
                'Confira o arquivo privado local e suas permissões.')
        admin=re.findall(rb'^Admin password  ([A-Za-z0-9_-]{12,63})$',f.read(4096),re.M)
    require(len(admin)==1,'O arquivo administrativo local não está no formato esperado.')
    r,w=os.pipe()
    try:
        with os.fdopen(w,'wb') as out:
            out.write(admin[0]+b'\n')
        del admin
        args=['sshpass','-d',str(r),'ssh','-T','-F','/dev/null','-4','-b',PC,
              '-o','BindInterface='+NIC, '-o','ConnectionAttempts=1','-o','ConnectTimeout=5',
              '-o','PreferredAuthentications=password','-o','NumberOfPasswordPrompts=1',
              '-o','GlobalKnownHostsFile=/dev/null','-o','UserKnownHostsFile='+str(HOSTS),
              '-o','StrictHostKeyChecking=yes','-o','UpdateHostKeys=no','-o','ClearAllForwardings=yes',
              'ubnt@'+ONU,CHECK+command]
        proc=subprocess.run(args,input=data,capture_output=True,pass_fds=(r,),timeout=45)
    finally:
        os.close(r)
    require(proc.returncode==0,'Falha na sessão direta ou na verificação de fábrica. Confira a ligação e a versão. Nenhuma nova tentativa automática.')
    return proc.stdout


def read_optical():
    from optica import QUERIES
    return ssh('\n'.join(QUERIES))


def check_remote(name,data):
    # Detect copying errors on a device with only md5sum. SSH authenticates the transport.
    digest=hashlib.md5(data,usedforsecurity=False).hexdigest()
    return f'test "$(md5sum {name} | cut -d " " -f 1)" = {digest}\n'


def command_for(action,payload,path):
    require(action in ('load','start','stop','status','test'),'Operação inválida')
    require(re.fullmatch(RAM+r'[a-f0-9]{8}',path),'Pasta de RAM inesperada.')
    cmd='umask 077\n'
    if action=='load':
        cmd+=f'mkdir {path}\ncd {path}\ncat > layer.tgz\n'
    else:
        cmd+=f'cd {path}\n'
    cmd+=check_remote('layer.tgz',payload)
    if action=='load':
        cmd+='umask 022\ngzip -dc layer.tgz | tar xf -\numask 077\n'
    with tarfile.open(fileobj=io.BytesIO(payload),mode='r:gz') as archive:
        for name in ('uf','isolate','root/uf-init','root/uf-service.uc','root/sbin/ubusd'):
            cmd+=check_remote(name,archive.extractfile(name).read())
    cmd+='./uf '+('start' if action=='load' else action)+'\n'
    return cmd


def main():
    p=argparse.ArgumentParser(description=__doc__)
    p.add_argument('action',choices=['check','load','start','stop','test','status'])
    opt=p.parse_args()
    if opt.action=='check':
        preflight()
        print('Ethernet, rota direta e arquivo de chave presente. A identidade será verificada na sessão SSH.')
        return
    payload=verify_host()
    if opt.action=='load':
        path=RAM+secrets.token_hex(4)
    else:
        require(POINTER.is_file(),'Sem referência de sessão em RAM.')
        previous=json.loads(POINTER.read_text())
        require(previous['sha256']==sha(payload),'O pacote não é o mesmo da sessão anterior.')
        path=previous['path']
    reply=ssh(command_for(opt.action,payload,path),payload if opt.action=='load' else b'')
    if opt.action=='stop':
        require(b'STOPPED' in reply,'Não foi possível confirmar o encerramento.')
        print('Serviços temporários encerrados.')
        return
    if opt.action=='test':
        require(all(t in reply for t in (b'OpenWrt 25.12.6 | 3.18.24',b'uid=65534',b'UCI_RAM_OK',b'UBUS_RAM_OK')),
                'Autoteste incompleto.')
    status=read_status(reply)
    if opt.action=='load':
        remember(path,payload)
    print(json.dumps(status,indent=2))


if __name__=='__main__':
    main()
