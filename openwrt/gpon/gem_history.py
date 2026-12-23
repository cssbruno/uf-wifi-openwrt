"""Timed GEM readback. The engine is a third observation, independent of both policies."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import zipfile
import zlib

import queue_profile
from queue_profile import offline
from bench_records import fields

TIMES = ('start', 'first', 'last', 'end')
SESSION = ('epoch', 'revision', 'generation')
IDS = ('onu_id', 'alloc_id', 'gem')
SIDS = ('sid_rx', 'sid_tx')
KEYS = (*TIMES, *SESSION, *IDS, *SIDS, 'encrypted')
LINE = re.compile('gemwindow=v1' + ''.join(' ' + k + r'=(0|[1-9][0-9]{0,19})' for k in KEYS))
CAUSES = ('supply', 'isolation', 'watchdog')


def parse(line):
    match = LINE.fullmatch(line) if type(line) is str else None
    if not match:
        raise ValueError('Leitura do motor GEM incompleta ou inválida')
    data = dict(zip(KEYS, map(int, match.groups()), strict=True))
    if (any(not 0 < data[k] < 1 << 64 for k in (*TIMES, 'epoch')) or
            any(not 0 < data[k] < 1 << 32 for k in ('revision', 'generation')) or
            any(data[k] > offline.RANGES[k][1] for k in IDS) or
            any(data[k] > 127 for k in SIDS) or data['encrypted'] > 1 or
            not data['start'] <= data['first'] <= data['last'] <= data['end']):
        raise ValueError('Tempo, sessão ou rota do motor GEM inválida')
    return data


def compare(data, session, binding, route, limit):
    issues = []
    if data['end'] - data['start'] >= limit:
        issues.append('Prazo da leitura GEM esgotado')
    for group, keys in ((session, SESSION), (binding, IDS), (route, SIDS)):
        for k in keys:
            if data[k] != group[k]:
                issues.append(f'Motor GEM · {k} divergente')
    if bool(data['encrypted']) != binding['criptografado']:
        issues.append('Estado de criptografia do motor GEM divergente')
    return issues


def lines(output):
    return [row for row in output.splitlines() if row.startswith(b'gemwindow=')]


def guest_route(crc, *, table=None, plan=None):
    if table is None:
        table = queue_profile.load(queue_profile.GUEST)
    if plan is None:
        plan = queue_profile.load(Path(__file__).with_name('exemplo-perfil-olt.json'))
    if any(doc.get('origem') != 'simulacao' or doc.get('crc32') != crc for doc in (table, plan)):
        raise ValueError('A rota virtual exige a tabela e o perfil simulados da mesma imagem')
    # Recovered grants allow only tagged VLAN 600, unlike the first traffic round.
    recovered = dict(plan['servico'], sem_tag=False, vlans=[600])
    choice = queue_profile.select(table, crc, recovered, False)
    return table['rotas'][choice['rota'] - 1]


def guest(rows, trials, traffic, route):
    """The unsuspended guest uses one boot for outage, engine and traffic times."""
    paths = offline.traffic_report.decode(traffic)
    changes = [(a, b) for a, b in zip(paths, paths[1:]) if a['fault'] in CAUSES]
    if (len(rows) != 3 or [a['fault'] for a, b in changes] != list(CAUSES) or
            [t['motivo'] for t in trials] != ['signal', *CAUSES]):
        raise ValueError('Faltam as três retomadas com leitura do motor GEM')
    report = []
    for raw, trial, (previous, path) in zip(rows, trials[1:], changes, strict=True):
        after = trial['depois']
        session, binding = offline.parse_binding(after['onu'].encode('ascii'))
        data = parse(raw)
        if (trial['motivo'] != previous['fault'] or trial['antes']['onu'] != previous['binding'] or
                after['onu'] != path['binding'] or trial['durante']['onu'] != 'binding=unavailable' or
                not previous['closed'] < data['start'] <= data['end'] < path['ready'] or
                any(binding[k] != route[k] for k in ('tcont', 'fila_us', 'fila_ds', 'sem_tag', 'vlans')) or
                offline.differences(offline.normalize(after['olt']), binding) or
                compare(data, session, binding, route, 5_000_000_000)):
            raise ValueError('Motor GEM fora da concessão ou do intervalo de recuperação')
        report.append(dict(motivo=trial['motivo'], retirada_ns=previous['closed'],
                           motor=raw, trafego_ns=path['ready']))
    return report


def export(output, crc, trials, traffic, route):
    readings = [raw.decode('ascii') for raw in lines(output)]
    windows = guest(readings, trials, json.loads(traffic, object_pairs_hook=offline.unique), route)
    doc = dict(formato='gem-qemu-v1', origem='simulacao', crc32=crc,
               trafego_sha256=hashlib.sha256(traffic).hexdigest(), retomadas=windows)
    return (json.dumps(doc, indent=2) + '\n').encode('ascii')


def verify(raw, crc, traffic, series, route):
    """Rebuild the same three comparisons without trusting the exported boundaries."""
    doc = json.loads(raw, object_pairs_hook=offline.unique)
    fields(doc, ('formato', 'origem', 'crc32', 'trafego_sha256', 'retomadas'))
    windows = doc['retomadas']
    if (doc['formato'] != 'gem-qemu-v1' or doc['origem'] != 'simulacao' or doc['crc32'] != crc or
            doc['trafego_sha256'] != hashlib.sha256(traffic).hexdigest() or
            type(windows) is not list or len(windows) != 3):
        raise ValueError('Exportação GEM incompatível com o tráfego da mesma execução')
    for w in windows:
        fields(w, ('motivo', 'retirada_ns', 'motor', 'trafego_ns'))
        if any(type(w[k]) is not int for k in ('retirada_ns', 'trafego_ns')):
            raise ValueError('Horário da recuperação inválido')
    trials = []
    try:
        summary, errors = offline.compare_traffic(traffic, crc, series)
        _, issues = offline.qemu_series(series, crc, captures=trials)
    except (OSError, RuntimeError, zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('Série GEM ilegível') from exc
    if errors or issues or not summary['serie_conferida']:
        raise ValueError('Série GEM sem correspondência com as quatro recuperações')
    expected = guest([w['motor'] for w in windows], trials,
                     json.loads(traffic, object_pairs_hook=offline.unique), route)
    if expected != windows:
        raise ValueError('Limites de recuperação diferentes do tráfego')
    return [parse(w['motor']) for w in windows]


def main():
    parser = argparse.ArgumentParser(description='Conferir três leituras do motor GEM do QEMU com o tráfego.')
    parser.add_argument('registro', type=Path)
    parser.add_argument('--trafego', type=Path, required=True)
    parser.add_argument('--serie-qemu', type=Path, required=True)
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32']
        samples = verify(offline.read_local(args.registro), crc, offline.read_local(args.trafego),
                         offline.read_local(args.serie_qemu), guest_route(crc))
    except (OSError, ValueError, KeyError, IndexError, RuntimeError, RecursionError):
        parser.error('Registro do motor, tráfego ou recuperações ausentes ou incompatíveis')
    result = dict(origem='simulacao', crc32=crc, ensaio_fisico=False, retomadas=[
        dict(motivo=cause, geracao=row['generation'], duracao_ns=row['end'] - row['start'],
             criptografado=bool(row['encrypted'])) for cause, row in zip(CAUSES, samples, strict=True)])
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
