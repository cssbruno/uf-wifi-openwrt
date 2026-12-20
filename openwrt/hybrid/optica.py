#!/usr/bin/env python3
"""Consulta local do UF-WIFI. O software não protege contra potência óptica excessiva."""
import argparse
from decimal import Decimal, InvalidOperation
import re
import sys
import time

from transfer import connect

QUERIES = ('/bin/diag pon get transceiver rx-power',
           '/bin/diag gpon get onu-state',
           '/bin/diag port get status port 0-3',
           'cat /sys/class/net/pon0/operstate')
MAX_RX = Decimal('-8')
MIN_RX = Decimal('-28')


def parse_dbm(value):
    token = value.strip().replace(',', '.')
    if not re.fullmatch(r'[+-]?[0-9]{1,3}(?:\.[0-9]{1,8})?', token):
        raise ValueError('Use somente a leitura RX em dBm, com o sinal. Exemplo de formato: -19,45')
    return Decimal(token)


def classify(value):
    if value is None or not value.is_finite():
        return 'sem_medida'
    if value >= MAX_RX:
        return 'forte'
    if value < MIN_RX:
        return 'fraco'
    return 'faixa_nominal'


def power_message(value):
    return {
        'forte': 'ALERTA. RX de -8 dBm ou mais. Não faça a troca. Se já conectado, interrompa o teste e chame a operadora.',
        'fraco': 'Abaixo de -28 dBm. Peça à operadora que confira a perda óptica.',
        'sem_medida': 'Sem medida válida. A potência da linha não foi verificada.',
        'faixa_nominal': 'Dentro da faixa nominal de recepção. A leitura sozinha não garante segurança nem compatibilidade.',
    }[classify(value)]


def parse_observation(buf):
    text=buf.decode('ascii','replace').replace('\r','')
    matches=re.findall(r'(?im)^\s*Rx Power:[ \t]*([^\s]+)[ \t]*dBm[ \t]*$',text)
    value=None
    if len(matches)==1:
        try:
            value=parse_dbm(matches[0])
        except (ValueError,InvalidOperation):
            pass
    states=re.findall(r'(?m)^ONU state:[^\n]*\((O[1-7])\)[ \t]*$',text)
    ports=re.findall(r'(?m)^([0-3])[ \t]+(Up|Down)[ \t]+([0-9]+[MG])[ \t]+',text)
    links=re.findall(r'(?m)^(up|down|dormant|lowerlayerdown|unknown)$',text)
    return {'rx':value,'state':states[0] if len(states)==1 else None,
            'pon0':links[0] if len(links)==1 else None,
            'ports':{p:(carrier,speed) for p,carrier,speed in ports} if len(ports)==4 and len({x[0] for x in ports})==4 else {}}


def describe(d):
    value=d['rx']
    print('RX', f'{value} dBm' if value is not None else 'indisponível', '—',power_message(value))
    state=d['state']
    msg={'O1':'Inicial. Sem registro óptico.',
         'O2':'Espera. Registro incompleto.',
         'O3':'Identificação. Registro incompleto.',
         'O4':'Ajuste de distância. Registro incompleto.',
         'O5':'Estado operacional óptico. Teste de internet ainda necessário.',
         'O6':'Recuperação do enlace. Solicite verificação se persistir.',
         'O7':'ONU interrompida pela rede. Consulte a operadora.'}
    print('ONU',state or '?','—',msg.get(state,'Leitura inconclusiva.'),'pon0',d['pon0'] or '?')
    active=[f'{k} ({s})' for k,(status,s) in sorted(d['ports'].items()) if status=='Up']
    if not d['ports']:
        print('Estado do switch indisponível.')
    else:
        print('Portas físicas com sinal',', '.join(active) or '— nenhuma das quatro')
    if classify(value)=='forte':return 3
    if state=='O5' and classify(value)=='faixa_nominal' and active and d['pon0']=='up':
        return 0
    return 2


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    source=parser.add_mutually_exclusive_group(required=True)
    source.add_argument('--serial',action='store_true',help='console de fábrica já autenticado')
    source.add_argument('--lan',action='store_true',help='SSH fixado na Ethernet direta do PC')
    source.add_argument('--rx',help='avaliar uma leitura RX em dBm sem consultar a ONU')
    parser.add_argument('--amostras',type=int,default=1,help='1 a 12 leituras, só pela serial')
    args=parser.parse_args()
    if not 1<=args.amostras<=12 or args.amostras!=1 and not args.serial:
        parser.error('Amostragem de 1 a 12 pela serial.')
    if args.rx is not None:
        try:value=parse_dbm(args.rx)
        except ValueError as e:parser.error(str(e))
        print('RX informado',value,'dBm —',power_message(value))
        print('O limite é do receptor do UF-WIFI. Nenhum comando foi enviado.')
        return 3 if classify(value)=='forte' else 2
    if args.lan:
        from lan import read_optical
        return describe(parse_observation(read_optical()))
    with connect() as c:
        for idx in range(args.amostras):
            if idx:time.sleep(5)
            snapshot=parse_observation(b'\n'.join(c.cmd(q) for q in QUERIES))
            result=describe(snapshot)
            if result==3:break
        return result


if __name__=='__main__':sys.exit(main())
