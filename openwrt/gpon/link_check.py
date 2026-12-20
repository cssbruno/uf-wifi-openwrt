#!/usr/bin/env python3
"""Test Ethernet against this RAM image's own link-local address. No IP setup."""
import os
import ipaddress
import json
from pathlib import Path
import re
import subprocess
import sys

from monitor import verify
from serial_test import console
from verify import check

NIC = os.environ.get('UF_NIC', '')
SYS = Path('/sys/class/net', NIC)


def endpoint(rows):
    targets = []
    for line in rows.splitlines():
        fields = line.split()
        if len(fields) != 6 or fields[-1] != b'br-lan':
            continue
        check(re.fullmatch(rb'[0-9A-Fa-f]{32}', fields[0]), 'Malformed kernel address')
        ip = ipaddress.IPv6Address(int(fields[0], 16))
        if ip.is_link_local and not int(fields[4], 16) & 0x48:
            targets.append(str(ip))
    check(len(targets) == 1, 'A bridge precisa de um único endereço IPv6 local válido.')
    return targets[0]


def learned(table, port, address):
    return any(len(row) == 32 and re.fullmatch(rb'[0-9a-f]{32}', row) and
               (data := bytes.fromhex(row.decode()))[:6] == address and data[7] == 0 and
               data[6] + (data[12] << 8) == port for row in table.splitlines())


def ip_json(*args):
    p = subprocess.run(['ip','-j','-6',*args],capture_output=True,timeout=5,check=True)
    return json.loads(p.stdout)


def field(cmd, path, pattern):
    reply = cmd('cat /sys/class/net/'+path)
    values = [line.decode() for line in reply.splitlines() if re.fullmatch(pattern,line)]
    check(len(values) == 1, 'Resposta inesperada da placa.')
    return values[0]


def test_link(cmd):
    check(re.fullmatch(r'[A-Za-z0-9][A-Za-z0-9_.-]{0,14}', NIC) and NIC != 'lo',
          'Defina UF_NIC com o nome da Ethernet dedicada ao teste.')
    check((SYS/'carrier').read_text().strip() == '1', 'Sem enlace no PC.')
    ports = ['lan'+str(n) for n in range(1,5)
             if field(cmd, f'lan{n}/carrier', b'[01]') == '1']
    check(len(ports) == 1, 'Use apenas uma porta Ethernet da bancada.')
    lan = ports[0]
    speed = field(cmd, lan+'/speed', rb'[0-9]+')
    duplex = field(cmd, lan+'/duplex', rb'full|half')
    print(f'{lan} e {NIC}. Placa negocia {speed} Mb/s, duplex {duplex}.')
    check((SYS/'speed').read_text().strip()==speed and (SYS/'duplex').read_text().strip()==duplex,
          'Velocidade ou duplex diverge entre o PC e a placa.')
    addr = bytes.fromhex((SYS/'address').read_text().strip().replace(':',''))
    check(len(addr)==6 and any(addr) and not addr[0]&1, 'Endereço do PC inválido.')
    port = int(field(cmd, lan+'/brport/port_no', rb'0x[0-9a-f]+'),16)
    entries = cmd("""hexdump -v -n 1024 -e '16/1 "%02x" "\\n"' /sys/class/net/br-lan/brforward""")
    check(learned(entries,port,addr), 'O switch ainda não identificou o PC nessa porta. Nenhum ping enviado.')
    target = endpoint(cmd('cat /proc/net/if_inet6'))
    mac = field(cmd, 'br-lan/address', rb'(?:[0-9a-f]{2}:){5}[0-9a-f]{2}')
    source = [a['local'] for d in ip_json('address','show','dev',NIC,'scope','link')
              for a in d['addr_info'] if a.get('scope')=='link' and not a.get('tentative')]
    check(source, 'PC sem IPv6 local utilizável nesse cabo. Nenhum ping enviado.')
    check(target not in source, 'Conflito IPv6 entre o PC e a bridge. Nenhum ping enviado.')
    p = subprocess.run(['ping','-6','-n','-c','3','-W','1','-I',NIC,target+'%'+NIC],
                       capture_output=True,timeout=8)
    received = len(set(re.findall(rb'icmp_seq=([0-9]+)',p.stdout)))
    peer = ip_json('neigh','show','to',target,'dev',NIC)
    check(len(peer)==1 and peer[0].get('lladdr')==mac, 'Não foi possível confirmar a identidade na Ethernet.')
    print(f'Respostas do UF-WIFI pela Ethernet local: {received}/3. Internet não testada.')
    check(p.returncode==0 and received==3, 'Teste parcial de conectividade local.')


if __name__ == '__main__':
    try:
        verify()
        with console() as run:
            test_link(run)
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        sys.exit(str(error) if isinstance(error,ValueError) else 'Erro ao consultar a Ethernet ou a serial.')
