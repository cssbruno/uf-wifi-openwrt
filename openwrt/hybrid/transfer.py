"""Serial transfer to the already logged-in stock UF-WIFI console, tmpfs only."""
import base64
import contextlib
import gzip
import hashlib
import os
from pathlib import Path
import re
import secrets
import subprocess
import sys
import zlib

HERE=Path(__file__).resolve().parent
sys.path.insert(0,str(HERE.parent/'ap'))
from boot import Console, serial_device, require, serial_port

RAM='/var/tmp/ufhy-'
PROMPT=b'# '
WORK=HERE.parents[1]/'work'/'hybrid'

def frame(data,offset):
    crc=f'{zlib.crc32(data,offset):08x}'.encode()
    return b': '+crc+b' '+base64.b64encode(data)+b'\r'

class Stock(Console):
    def cmd(self, cmd, timeout=4):
        require(len(cmd) < 480 and '\n' not in cmd, 'Linha longa ou inválida')
        os.write(self.fd,cmd.encode('ascii')+b'\r')
        buf=self.receive(timeout,PROMPT)
        require(buf.endswith(PROMPT),'Sem prompt ao executar '+cmd.split()[0])
        return buf

    def identify(self):
        require(not self.receive(0.5),'Console ocupado')
        os.write(self.fd,b'\r')
        require(self.receive(2,PROMPT).endswith(b'\r\n# '),'Entre no console administrativo de fábrica antes do teste.')
        info=self.cmd('cat /etc/version; cat /proc/version; cat /proc/mounts; grep Uid /proc/self/status')
        for marker in (b'v4.0.4.1137-c37.190905.1243',b'Linux version 3.18.24',b'/dev/root / squashfs ro,',
                       b'tmpfs /var tmpfs rw,',b'Uid:\t0\t0\t0\t0'):
            require(marker in info,'Sistema, permissões ou montagem diferente da bancada.')
        require(b'europa_drv ' in self.cmd('cat /proc/modules'),'Driver óptico ausente')

    def cd(self, path):
        require(re.fullmatch(RAM+r'[0-9a-f]{8}',path),'Caminho inesperado')
        out=self.cmd('cd '+path+' && pwd')
        require(b'\r\n'+path.encode()+b'\r\n' in out,'Diretório da RAM ausente')

    def same(self, file, data):
        # BusyBox on this device only provides md5sum. This checks for
        # serial transmission errors, never firmware authenticity.
        want=hashlib.md5(data,usedforsecurity=False).hexdigest().encode()
        require(b'\r\n'+want+b' ' in self.cmd('md5sum '+file,8),'Erro de transmissão em '+file)

    def prepare(self):
        path=RAM+secrets.token_hex(4)
        require(b'\r\nNEW\r\n' in self.cmd('umask 077; mkdir '+path+' && echo NEW'),'Não foi possível criar pasta privada')
        self.cd(path)
        print('Área temporária',path,flush=True)
        data=(HERE/'receive-mips').read_bytes()
        require(data.startswith(b'\x7fELF\x01\x02') and len(data)<65536,'Receptor inválido')
        packed=gzip.compress(data,mtime=0)
        for i in range(0,len(packed),72):
            octal=''.join('\\0%03o'%x for x in packed[i:i+72])
            self.cmd("echo -ne '"+octal+"' >> receive.gz")
        self.same('receive.gz',packed)
        self.cmd('gzip -dc receive.gz > receive')
        self.same('receive',data)
        self.cmd('chmod 700 receive')
        return path

    def transfer(self,data):
        require(0<len(data)<2*1024*1024,'Tamanho de arquivo inesperado')
        os.write(self.fd,b'./receive\r')
        marker=b'HY-READY\r\n'
        require(self.receive(3,marker).endswith(marker),'Receptor não iniciou')
        retries=0
        for start in range(0,len(data),576):
            line=frame(data[start:start+576],start)
            for _ in range(7):
                os.write(self.fd,line)
                answer=self.receive(3,b'\r\n')
                if answer.endswith(b'HY-ACK\r\n'):break
                require(answer.endswith(b'HY-NAK\r\n'),'Resposta inesperada na posição '+str(start))
                retries+=1
            else:raise SystemExit('Erros repetidos na transferência')
            if start%(576*256)==0:print('Recebidos', min(len(data),start+576),'/',len(data),flush=True)
        os.write(self.fd,b': .\r')
        reply=self.receive(4,PROMPT)
        require(b'HY-DONE' in reply and reply.endswith(PROMPT),'Transferência incompleta')
        self.same('layer.tgz',data)
        print('Arquivo em RAM conferido',len(data),'bytes. Retransmissões',retries,flush=True)

@contextlib.contextmanager
def connect():
    device=serial_device()
    require(re.fullmatch('/dev/ttyUSB[0-9]+',str(device)),'Adaptador desconhecido')
    require(subprocess.run(['fuser','-s',device]).returncode==1,'Serial ocupada')
    with serial_port(device, transmit=True) as fd, open(os.devnull,'wb') as discard:
        console=Stock(fd,discard)
        console.identify()
        yield console
