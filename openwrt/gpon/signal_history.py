"""Correlate the guest LOS interrupt with its own recovery ZIP and IP clock."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
from zipfile import BadZipFile

HERE = Path(__file__).resolve().parent
if str(HERE.parent) not in sys.path:
    sys.path.insert(0, str(HERE.parent))
import offline
import traffic_report

BEFORE = b'Guest verified O5 recovery after LOS, fresh OMCI provisioning and stale DMA rejection.'
AFTER = b'Guest verified selective LOS acknowledgement, optical cutoff and O2 through O5.'
STEPS = ('los', 'ack', 'up', 'down', 'hold', 'off', 'stopped', 'return',
         'o2', 'o3', 'o4', 'o5', 'service')
FRAMES = ('up', 'o2', 'o3', 'o4', 'o5')
NS = rb'([1-9][0-9]{0,18})'
WORD = rb'(0|[1-9][0-9]{0,18})'


def present(output):
    return any(row.startswith((b'opttrace=', b'ot ', AFTER)) for row in output.splitlines())


def capture(output):
    lines = output.splitlines()
    if lines.count(BEFORE) != 1 or lines.count(AFTER) != 1:
        raise ValueError('Marcos de recuperação por LOS incompletos')
    start, end = lines.index(BEFORE) + 1, lines.index(AFTER)
    if end - start != 14 or [i for i, row in enumerate(lines) if row.startswith((b'opttrace=', b'ot '))] != list(range(start, end)):
        raise ValueError('Sequência de perda de sinal duplicada ou deslocada')
    header = re.fullmatch(rb'opttrace=v1 epoch=([1-9][0-9]{0,19}) generation=([1-9][0-9]{0,9})', lines[start])
    if not header:
        raise ValueError('Identificação inválida da sessão óptica')
    events = []
    for name, line in zip(STEPS, lines[start+1:end], strict=True):
        match = re.fullmatch(b'ot ' + name.encode() + b' ' + NS + (b' ' + WORD) * 3, line)
        if not match:
            raise ValueError('Evento óptico inválido ou fora de ordem')
        ns, value, sampled, frame = map(int, match.groups())
        events.append(dict(evento=name, ns=ns, valor=value, amostra_ns=sampled, superquadro=frame))
    return int(header[1]), int(header[2]), events


def references(traffic, series, crc):
    report, errors = offline.compare_traffic(traffic, crc, series)
    if errors or not report['serie_conferida']:
        raise ValueError('Tráfego e recuperações incompatíveis')
    samples = traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
    before, after = samples[5:7]
    old, new = [offline.parse_binding(s['binding'].encode('ascii'))[0] for s in (before, after)]
    if before['fault'] != 'signal' or new != dict(old, epoch=old['epoch']+1, generation=old['generation']+1):
        raise ValueError('Retomada sem nova sessão de gerenciamento e dados')
    return dict(crc32=crc, trafego_sha256=hashlib.sha256(traffic).hexdigest(),
                serie_sha256=hashlib.sha256(series).hexdigest(),
                epoch=old['epoch'], geracao=old['generation'], inicio_ns=before['start'],
                retirada_ns=before['closed'], rede_ns=after['ready'])


def compact(data):
    return (json.dumps(data, indent=2) + '\n').encode('ascii')


def verify(raw, crc, *, traffic=None, series=None, console=None):
    """Validate event order, the sampled clock and optional independent inputs."""
    d = json.loads(raw, object_pairs_hook=offline.unique)
    keys = ('formato', 'origem', 'crc32', 'trafego_sha256', 'serie_sha256', 'epoch',
            'geracao', 'inicio_ns', 'retirada_ns', 'rede_ns', 'eventos')
    if (type(d) is not dict or set(d) != set(keys) or d['formato'] != 'v1' or d['origem'] != 'qemu' or
            d['crc32'] != crc or not re.fullmatch('[0-9a-f]{8}', crc) or
            any(type(d[k]) is not str or not re.fullmatch('[0-9a-f]{64}', d[k]) for k in keys[3:5]) or
            any(type(d[k]) is not int or not 0 < d[k] < 2**64-1 for k in keys[5:10]) or
            d['geracao'] >= 2**32-1 or type(d['eventos']) is not list or len(d['eventos']) != len(STEPS)):
        raise ValueError('Registro óptico do QEMU inválido')
    values = (1025, 1, 0, 1, 1, 0, 2, 1, 2, 3, 4, 5, d['geracao'] + 1)
    times = {}
    previous = d['inicio_ns']
    for key, expected, row in zip(STEPS, values, d['eventos'], strict=True):
        if (type(row) is not dict or set(row) != {'evento', 'ns', 'valor', 'amostra_ns', 'superquadro'}
                or row['evento'] != key or any(type(row[k]) is not int for k in row if k != 'evento')
                or row['valor'] != expected or not previous < row['ns'] < d['rede_ns']):
            raise ValueError('Ordem, valor ou instante de evento divergente')
        stamp, frame = row['amostra_ns'], row['superquadro']
        if key in FRAMES:
            if not previous < stamp <= row['ns'] or frame != (stamp // 125000) % (1 << 30):
                raise ValueError('Amostra de superquadro fora da fase')
        elif stamp or frame:
            raise ValueError('Amostra sem leitura correspondente')
        previous = times[key] = row['ns']
    if not times['stopped'] < d['retirada_ns'] < times['return']:
        raise ValueError('Retirada de rota fora da interrupção de serviço')
    if (traffic is None) != (series is None):
        raise ValueError('É necessário informar o tráfego e a série juntos')
    if traffic is not None and any(d[k] != v for k, v in references(traffic, series, crc).items()):
        raise ValueError('O registro de sinal diverge da rodada de tráfego')
    if console is not None and capture(console) != (d['epoch'], d['geracao'], d['eventos']):
        raise ValueError('Os eventos de sinal divergem do console')
    return dict(origem='qemu', ensaio_fisico=False, crc32=crc, epoch=d['epoch'], geracao=d['geracao'],
                eventos=len(times), superquadros=len(FRAMES), serie_conferida=series is not None,
                console_conferido=console is not None, reconhecimento_ns=times['ack']-times['los'],
                inibicao_ns=times['hold']-times['los'], corte_ns=times['off']-times['los'],
                parada_ns=times['stopped']-times['los'], ativacao_ns=times['o5']-times['o2'],
                servico_ns=times['service']-times['o5'], rede_ns=d['rede_ns']-d['inicio_ns'])


def export(output, crc, traffic, series):
    epoch, generation, events = capture(output)
    ref = references(traffic, series, crc)
    if (epoch, generation) != (ref['epoch'], ref['geracao']):
        raise ValueError('Sessão óptica divergente da recuperação')
    raw = compact(dict(formato='v1', origem='qemu', **ref, eventos=events))
    verify(raw, crc)
    return raw


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Conferir o registro de sinal e recuperação do QEMU.')
    parser.add_argument('registro', type=Path)
    parser.add_argument('--trafego', type=Path)
    parser.add_argument('--serie-qemu', type=Path)
    parser.add_argument('--console', type=Path)
    args = parser.parse_args()
    try:
        paths = (args.trafego, args.serie_qemu, args.console)
        traffic, series, console = [offline.read_local(p) if p else None for p in paths]
        result = verify(offline.read_local(args.registro), offline.report()['crc32'],
                        traffic=traffic, series=series, console=console)
    except (OSError, ValueError, KeyError, IndexError, RuntimeError, BadZipFile, RecursionError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2))
