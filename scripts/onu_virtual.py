#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Testa uma ONU e uma OLT fictícias sem usar a rede, a serial ou a flash da placa."""
import argparse
from dataclasses import dataclass
import os
from pathlib import Path
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT/'tests'), str(ROOT/'tests/driver')]
from common import pinned_gmac, staged_router
from driver_tools import CROSS, QEMU

STEPS = {
    'o5': 'Canal OMCI ativo, sem serviço',
    'service': 'OLT configurou o serviço',
    'copy': 'Regra preserva a VLAN',
    'rewrite': 'Regra troca a VLAN na ANI',
    'restored': 'Marcação restaurada',
    'unmapped': 'Prioridade sem destino GEM',
    'mapped': 'Destino GEM restaurado',
    'other': 'Retirada de outro Alloc-ID',
    'withdrawn': 'Retirada do Alloc-ID ativo',
    'returned': 'Retorno do Alloc-ID ativo',
}


@dataclass(frozen=True)
class State:
    step: str
    phase: int
    omcc: int
    gem: int
    alloc: int
    assigned: int
    ready: int
    allowed: int
    priority_plus_one: int
    sync: int
    requests: int


def build(folder, host_only):
    if not pinned_gmac():
        raise SystemExit('Faltam as fontes locais do OpenWrt. Consulte docs/develop/VIRTUAL-KERNEL.md.')
    src, _ = staged_router(folder)
    flags = ['-std=gnu11', '-O0', '-Wall', '-Wextra', '-Werror', '-I', folder, '-I', src,
             '-Itests/driver', '-Itests', '-Iopenwrt/wan', 'tests/driver/virtual_onu.c',
             src/'onu_activation.c']
    host = folder/'onu-host'
    subprocess.run(['cc', '-fsanitize=undefined', '-fsanitize-undefined-trap-on-error',
                    *flags, '-o', host], check=True, cwd=ROOT)
    commands = [[host]]
    if not host_only:
        if not (CROSS.is_file() and QEMU.is_file()):
            raise SystemExit('Compilador MIPS ou QEMU ausente. Use --pc para testar somente no computador.')
        mips = folder/'onu-mips'
        subprocess.run([CROSS, '-static', *flags, '-o', mips], check=True, cwd=ROOT,
                       env={**os.environ, 'STAGING_DIR': str(CROSS.parents[1])})
        commands.append([QEMU, mips])
    return commands


def simulate(commands, vlan, olt, priority, reverse=False):
    """Compare both OMCI encodings and every compiled target, including MIB sync."""
    reference = None
    for command in commands:
        for ext in ('0', '1'):
            args = [*command, str(vlan), str(olt), str(priority), ext, str(int(reverse))]
            output = subprocess.check_output(args, text=True, timeout=30)
            if reference is not None and output != reference:
                raise RuntimeError(f'Divergência na execução com {command[0].name}, ext={ext}')
            reference = output
    rows = []
    for line in reference.splitlines():
        step, *fields = line.split()
        rows.append(State(step, *map(int, fields)))
    match = vlan == olt
    if [r.step for r in rows] != (list(STEPS) if match else ['o5', 'service']):
        raise RuntimeError('Sequência de mensagens incompleta')
    index = int((priority >= 4) != reverse)
    for r in rows:
        allowed = match and r.step not in ('o5', 'rewrite', 'unmapped', 'withdrawn')
        gem = (0x400 + 0x80 * index) if allowed or r.step == 'withdrawn' else 0
        if ((r.phase, r.omcc, r.gem, r.ready, r.allowed) != (5, 1, gem, allowed, allowed)
                or r.assigned != allowed or r.priority_plus_one != (priority + 1 if allowed else 0)
                or (allowed and r.alloc != 0x300 + 0x10 * index)):
            raise RuntimeError(f'Estado inesperado para ONU {vlan}, OLT {olt}, PCP {priority} em {r}')
    return rows


def show(rows, vlan, olt, priority):
    print(f'ONU virtual  |  VLAN da ONU {vlan}  |  VLAN da OLT {olt}  |  PCP {priority}')
    print('A simulação começa com a ONU em O5. Os valores são fictícios.')
    print(f'{"Evento":34}  GPON      GEM   Alloc-ID   Dados')
    for r in rows:
        gem = f'0x{r.gem:03X}' if r.gem else '—'
        alloc = str(r.alloc) if r.assigned else '—'
        print(f'{STEPS[r.step]:34}  O{r.phase}   {gem:>7}   {alloc:>8}   ' +
              ('liberados' if r.allowed else 'bloqueados'))
    if vlan != olt:
        print('O5 sem dados. A VLAN solicitada não está na oferta simulada da OLT.')
    print(f'{rows[-1].requests} pedidos OMCI por sessão, cada um repetido para testar a resposta.')
    print('Este teste termina na admissão da VLAN. Use --rede para testar o IP em uma rede virtual separada.')


def main():
    p = argparse.ArgumentParser(description=__doc__)
    p.add_argument('--vlan', type=int, help='VLAN solicitada pela ONU (padrão 600)')
    p.add_argument('--olt', type=int, help='VLAN oferecida pela OLT (padrão 600)')
    p.add_argument('--prioridade', type=int, help='prioridade 802.1p de 0 a 7 (padrão 5)')
    p.add_argument('--pc', action='store_true', help='usar só o computador, sem a comparação MIPS')
    group = p.add_mutually_exclusive_group()
    group.add_argument('--matriz', action='store_true', help='conferir 64 perfis com dois mapas de prioridades')
    group.add_argument('--rede', action='store_true', help='teste IPoE completo em QEMU, perfil fixo, vários minutos')
    a = p.parse_args()
    if (a.rede or a.matriz) and any(x is not None for x in (a.vlan, a.olt, a.prioridade)):
        p.error('--rede e --matriz usam seus próprios perfis de teste')
    if a.rede:
        if a.pc:
            p.error('--rede precisa do QEMU')
        print('Rede isolada em QEMU. O ensaio IPoE usa a VLAN 600 e simula quatro interrupções.', flush=True)
        return subprocess.call([sys.executable, '-B', 'tests/vm/test_vm.py', '--ipoe', '--native-tools'],
                               cwd=ROOT, env={**os.environ, 'UF_QEMU_MIPS': str(QEMU)})
    vlan = a.vlan if a.vlan is not None else 600
    olt = a.olt if a.olt is not None else 600
    priority = a.prioridade if a.prioridade is not None else 5
    if not (1 <= vlan <= 4083 and 1 <= olt <= 4083 and 0 <= priority <= 7):
        p.error('Use VLANs de 1 a 4083 e prioridade de 0 a 7.')
    with tempfile.TemporaryDirectory() as tmp:
        commands = build(Path(tmp), a.pc)
        if a.matriz:
            for vid in (1, 110, 600, 4083):
                for offered in (vid, 1 if vid != 1 else 600):
                    for pcp in range(8):
                        simulate(commands, vid, offered, pcp)
                        simulate(commands, vid, offered, pcp, reverse=True)
            print('64 perfis verificados em dois mapas GEM, 32 com VLAN coincidente e 32 com VLAN divergente.')
            print('PCP 0 implícito verificado com um único destino para PCP 5 e após restaurar o destino de PCP 0.')
        else:
            show(simulate(commands, vlan, olt, priority), vlan, olt, priority)
        print('OMCI básico e estendido verificados ' +
              ('no computador.' if a.pc else 'no computador e no MIPS emulado.'))
        print('ME 171 verificada. Get Next preservou a cópia anterior e um novo Get iniciou a leitura atualizada.')


if __name__ == '__main__':
    sys.exit(main())
