"""Diagnóstico offline de uma única ONU UF-WIFI pelo cabo direto já identificado."""
import argparse
from contextlib import contextmanager,redirect_stdout
from datetime import datetime
import io
import ipaddress
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import lan
from optica import parse_observation,describe
from run import verify_host
from transfer import require

LINK=Path('/sys/class/net',lan.NIC,'carrier')
CLOCK=lambda: datetime.now().astimezone().isoformat(timespec='seconds')
TEMP_ADDRESS=[lan.PC,'peer',lan.ONU+'/32','dev',lan.NIC]


def equipment():
    for tool in ('sshpass','ssh','ssh-keygen','ip'):
        require(shutil.which(tool),'Falta no Fedora o programa '+tool+'. Prepare o PC antes de qualquer interrupção.')
    require((lan.PRIVATE/'UFiber-AP.txt').is_file(),'Arquivo de acesso local ausente. Use a pasta original do PC.')
    require(lan.HOSTS.is_file() and subprocess.run(['ssh-keygen','-F',lan.ONU,'-f',lan.HOSTS],
            capture_output=True,timeout=4).returncode==0,'Chave local conhecida não encontrada.')
    verify_host()


def read_ip(*argv):
    r=subprocess.run(['ip','-j','-4',*argv],capture_output=True,timeout=5)
    return json.loads(r.stdout) if r.returncode==0 else []


def address_conflict(interfaces, route):
    # A diagnostic route must never hide another local interface or its gateway.
    if any(r.get('gateway')==lan.ONU or r.get('dev') not in (lan.NIC,None)
           and 'gateway' not in r for r in route):
        return True
    for iface in interfaces:
        for addr in iface['addr_info']:
            if addr.get('family')!='inet':continue
            ip=ipaddress.ip_interface(f"{addr['local']}/{addr['prefixlen']}")
            if iface.get('ifname')==lan.NIC and not ip.ip.is_link_local:
                return True
            if any(ipaddress.ip_address(v) in ip.network for v in (lan.PC,lan.ONU)):
                return True
    return False


def yes(prompt):
    return sys.stdin.isatty() and input(prompt+' [s/N] ').strip().lower() in ('s','sim')


@contextmanager
def isolated_link(note):
    lan.check_nic()
    require(LINK.exists() and LINK.read_text().strip()=='1',
            'Sem enlace Ethernet na interface de teste. Com o aparelho fechado, confira o cabo comum da LAN 2 ao PC. A fibra fica no modem da operadora.')
    note(f'PC com enlace físico em {lan.NIC}.')
    require(yes('Confirma cabo direto entre a LAN 2 do UF-WIFI fechado e este PC, sem PoE e sem outro equipamento no cabo?'),
            'Consulta cancelada. Nenhuma alteração de rede.')
    route=read_ip('route','get',lan.ONU)
    if lan.direct_route(route):
        yield
        return
    interfaces=read_ip('address','show')
    require(interfaces and not address_conflict(interfaces,route),
            'Endereços em conflito ou outra rede presente. Pare aqui e mantenha o modem da operadora.')
    note('Falta o endereço da bancada. É possível adicionar somente uma rota para o UF-WIFI por 5 minutos.')
    require(yes('Adicionar 192.168.1.10 temporariamente à Ethernet? O sudo poderá pedir a senha do Fedora neste terminal.'),
            'Endereço temporário recusado. Nenhuma alteração de rede.')
    cmd=['sudo','ip','address']
    subprocess.run(cmd+['add',*TEMP_ADDRESS,'valid_lft','300','preferred_lft','300'],check=True)
    try:
        note('Endereço temporário adicionado à Ethernet. Wi-Fi e rota padrão preservados.')
        yield
    finally:
        result=subprocess.run(cmd[:1]+['-n']+cmd[1:]+['del',*TEMP_ADDRESS],capture_output=True)
        note('Endereço temporário retirado.' if not result.returncode else
             'Exclusão manual não confirmada. O endereço tem validade de cinco minutos.')


def example():
    return (b'Rx Power: -inf  dBm\nONU state: Initial State(O1)\n'+
            b''.join(f'{i}  {"Up" if i==1 else "Down"}   100M  Full  En En\n'.encode() for i in range(4))+
            b'down\n')


def run(simulate,note):
    if simulate:
        note('SIMULAÇÃO. Valores fictícios, sem acesso ao aparelho ou à rede.')
        data=example()
    else:
        equipment()
        note('Arquivos, ferramentas e chave local presentes.')
        with isolated_link(note):
            data=lan.read_optical()
    sample=parse_observation(data)
    screen=io.StringIO()
    with redirect_stdout(screen):
        code=describe(sample)
    note(screen.getvalue().strip())
    if code==3:
        note('Não repita o teste óptico. Solicite à operadora uma medição adequada antes de prosseguir.')
    elif sample['state']=='O1':
        note('Sem fibra, O1 é esperado. Se o técnico já fez a conexão, peça que ele verifique o sinal.')
    elif sample['state']=='O5':
        if code==2:
            note('Diagnóstico parcial. Confira a potência RX, a interface pon0 e o enlace Ethernet.')
        note('O5 só confirma a etapa óptica. O técnico ainda precisa conferir o serviço e o IP no roteador.')
    else:
        note('Cadastro ou medida inconclusiva. Não tente mudar identificadores. Peça ajuda ao suporte.')
    note('Nenhum teste de internet realizado. Se necessário, peça ao técnico para restabelecer o modem original.')
    return code


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    mode=parser.add_mutually_exclusive_group()
    mode.add_argument('--simular',action='store_true',help='Executa um exemplo sem abrir a rede.')
    mode.add_argument('--verificar',action='store_true',help='Confere os arquivos e programas do PC sem consultar a ONU.')
    opt=parser.parse_args()
    os.umask(0o077)
    folder=lan.PRIVATE/'testes'
    folder.mkdir(mode=0o700,parents=True,exist_ok=True)
    tag='simulado' if opt.simular else ('preparo' if opt.verificar else 'teste')
    with tempfile.NamedTemporaryFile(mode='w',encoding='utf-8',dir=folder,prefix=f'{tag}-{CLOCK().replace(":","-")}-',
                                     suffix='.txt',delete=False) as report:
        def note(line):
            print(line,flush=True)
            print(line,file=report,flush=True)
        print('Relatório local em',report.name)
        note('UF-WIFI · '+CLOCK())
        note('Não mova a fibra por causa deste programa. A consulta não protege a entrada óptica.')
        try:
            if opt.verificar:
                equipment()
                note('Programas, pacote e referência de chave disponíveis neste PC. A ligação física ainda precisa de teste.')
                return 0
            return run(opt.simular,note)
        except SystemExit as e:
            note(str(e))
        except (OSError,subprocess.SubprocessError,ValueError,EOFError):
            note('Consulta não concluída. Verifique o cabo, os arquivos privados e a configuração original. Não altere a fibra.')
        except KeyboardInterrupt:
            note('Interrompido pelo usuário.')
        return 1


if __name__=='__main__':sys.exit(main())
