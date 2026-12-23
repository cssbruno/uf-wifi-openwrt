"""Conferir registros anônimos do GPON-28 sem consultar o rádio ou a rede."""
import argparse
import json
from pathlib import Path
import sys

from bench_records import fields, header
import offline


MODES = ('ap', 'wds')
PHASES = ('inicial', 'apos_enlace', 'apos_ap')
EXCLUSIONS = ('somente_ethernet', 'radio_externo')
SETUP = ('fibra_desconectada', 'radio_desligado_antes', 'dhcp_local_desligado',
         'https_local_desligado', 'administracao_isolada', 'mesmo_cliente_sem_rota_alternativa',
         'radio_desligado_depois')
WDS = ('par_associado', 'quatro_enderecos', 'cliente_na_ponte')
TIMES = ('queda_ms', 'retorno_ms', 'associacao_ms', 'dhcp_ms', 'trafego_ms')
DIRECTIONS = ('subida', 'descida')


def require(ok, message):
    if not ok:
        raise ValueError(message)


def modes_ok(modes):
    return (type(modes) is list and len(modes) <= len(MODES) and
            all(mode in MODES for mode in modes) and len(set(modes)) == len(modes))


def template(crc, modes):
    """No mode, waiver, timing target or successful check by default."""
    require(modes_ok(modes), 'Modo inválido ou repetido')
    runs = []
    for mode in modes:
        phases = []
        for name in PHASES:
            phases.append(dict(fase=name, **dict.fromkeys(TIMES), lans_ativas=None,
                               fontes_dhcp=None, dhcp_externo=None, dns=None,
                               wds=dict.fromkeys(WDS) if mode == 'wds' else None,
                               **{d: dict(enviados=None, recebidos=None) for d in DIRECTIONS}))
        runs.append(dict(modo=mode, **dict.fromkeys(SETUP), limite_retomada_ms=None, fases=phases))
    return dict(formato='v1', origem='bancada', crc32=crc, modos=modes or None, dispensa=None, ensaios=runs)


def count(n, where):
    require(type(n) is int and 0 <= n < (1 << 64), f'{where} · contagem ou tempo ausente ou inválido')
    return n


def check_run(run, mode):
    fields(run, ('modo', *SETUP, 'limite_retomada_ms', 'fases'))
    require(run['modo'] == mode, 'Modo diferente da sequência declarada')
    for name in SETUP:
        require(run[name] is True, f'{mode} · {name} sem confirmação')
    limit = run['limite_retomada_ms']
    if limit is not None:
        require(count(limit, mode) > 0, f'{mode} · limite de retomada inválido')
    phases = run['fases']
    require(type(phases) is list and len(phases) == len(PHASES), f'{mode} · faltam as três fases em ordem')
    previous = None
    results = []
    for name, phase in zip(PHASES, phases, strict=True):
        where = f'{mode} · {name}'
        fields(phase, ('fase', *TIMES, 'lans_ativas', 'fontes_dhcp', 'dhcp_externo', 'dns', 'wds', *DIRECTIONS))
        require(phase['fase'] == name, f'{where} · fase fora de ordem')
        require(count(phase['lans_ativas'], where) == (1 if mode == 'ap' else 0),
                f'{where} · topologia de LAN incompatível')
        if mode == 'wds':
            fields(phase['wds'], WDS)
            for key in WDS:
                require(phase['wds'][key] is True, f'{where} · {key} sem confirmação')
        else:
            require(phase['wds'] is None, f'{where} · dados de WDS no ensaio com cabo')
        require(count(phase['fontes_dhcp'], where) == 1 and phase['dhcp_externo'] is True,
                f'{where} · falta confirmar uma única fonte externa de DHCP')
        require(phase['dns'] is True, f'{where} · consulta DNS sem confirmação')

        # Association and lease are fresh observations, including when
        # only the uplink fell and the client kept the same lease.
        joined, leased, end = (count(phase[k], where) for k in TIMES[2:])
        require(joined <= leased <= end, f'{where} · associação, DHCP ou tráfego fora de ordem')
        result = dict(fase=name)
        if previous is None:
            require(all(phase[k] is None for k in TIMES[:2]), f'{where} · queda na fase inicial')
        else:
            down, up = (count(phase[k], where) for k in TIMES[:2])
            require(previous < down < up <= joined, f'{where} · intervalo de interrupção inválido')
            result.update(interrupcao_ms=up-down, retomada_ms=end-up)
            require(limit is None or end-up <= limit, f'{where} · prazo de retomada excedido')
        previous = end
        for d in DIRECTIONS:
            stream = phase[d]
            fields(stream, ('enviados', 'recebidos'))
            sent, received = (count(stream[k], where) for k in ('enviados', 'recebidos'))
            require(0 < received <= sent, f'{where} · tráfego de {d} ausente ou incoerente')
            result[d] = dict(recebidos=received, perdidos=sent-received)
        results.append(result)
    return dict(modo=mode, limite_retomada_ms=limit, fases=results)


def check(record, crc):
    header(record, ('crc32', 'modos', 'dispensa', 'ensaios'))
    require(record['crc32'] == crc, 'Imagem de RAM ausente ou divergente')
    modes, waiver, runs = (record[k] for k in ('modos', 'dispensa', 'ensaios'))
    require(modes is not None, 'Escopo do Wi-Fi ainda sem decisão')
    require(modes_ok(modes) and type(runs) is list and len(modes) == len(runs),
            'Modos ou quantidade de ensaios inconsistentes')
    if modes:
        require(waiver is None, 'Dispensa incompatível com ensaios')
    else:
        require(waiver in EXCLUSIONS, 'Falta justificar a dispensa do Wi-Fi')
    return dict(origem=record['origem'], crc32=crc, dispensa=waiver, ensaio_fisico=False,
                ensaios=[check_run(run, mode) for mode, run in zip(modes, runs, strict=True)])


def parse(raw, crc):
    try:
        record = json.loads(raw, object_pairs_hook=offline.unique)
    except (ValueError, RecursionError):
        raise ValueError('JSON inválido ou com campo repetido') from None
    return check(record, crc)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    options = parser.add_mutually_exclusive_group(required=True)
    options.add_argument('--modelo', nargs='*', metavar='MODO', help='Gerar modelo vazio ou escolher ap e/ou wds')
    options.add_argument('--registro', type=Path, help='Conferir uma cópia local preenchida')
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32']
        if args.modelo is not None:
            result = template(crc, args.modelo)
        else:
            result = parse(offline.read_local(args.registro), crc)
    except OSError:
        sys.exit('Não foi possível ler os arquivos locais')
    except ValueError as exc:
        sys.exit(str(exc))
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
