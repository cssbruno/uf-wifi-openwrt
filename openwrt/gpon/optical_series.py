"""Compare two previously saved, anonymized optical time series, entirely offline.

No I/O beyond local files. A consistent record cannot authorize optical work.
The optional guest clock only correlates simulated events, never power.
"""
import argparse
from datetime import date
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import re

import signal_history
import offline
from measurements import check_measurements, quantity

MARKS = ('perda', 'retorno', 'o2', 'o3', 'o4', 'o5', 'servico')
MAX_TIME = (1 << 63) - 1


def fields(obj, names):
    if type(obj) is not dict or set(obj) != set(names):
        raise ValueError('Campos inválidos na série óptica')


def number(value, *, low=0, high=MAX_TIME, optional=False):
    if optional and value is None:
        return None
    if type(value) is not int or not low <= value <= high:
        raise ValueError('Contador ou instante inválido')
    return value


def flag(value):
    if value is not None and type(value) is not bool:
        raise ValueError('Confirmação inválida')
    return value


def label(value):
    if type(value) is not str or not re.fullmatch('[a-zA-Z0-9][a-zA-Z0-9._-]{0,47}', value):
        raise ValueError('Identificação local inválida')
    return value


def bounds(stamp, error, shift=0):
    if stamp is None or error is None or shift is None:
        return None
    lo, hi = stamp + shift - error, stamp + shift + error
    if lo < 0 or hi > MAX_TIME:
        raise ValueError('Horário corrigido fora da escala')
    return lo, hi


def header(record, side, specific):
    fields(record, ('formato', 'origem', 'rodada', 'crc32', 'incerteza_ns', 'leituras', *specific))
    if (record['formato'] != side + '-v1' or record['origem'] not in ('simulacao', 'bancada') or
            type(record['crc32']) is not str or not re.fullmatch('[a-f0-9]{8}', record['crc32']) or
            type(record['leituras']) is not list or not 2 <= len(record['leituras']) <= 64):
        raise ValueError('Formato, origem ou tamanho da série inválido')
    label(record['rodada'])
    return number(record['incerteza_ns'], optional=True)


ONU_LABELS = ('placa', 'transceptor', 'calibracao')
METER_LABELS = ('instrumento', 'olt', 'ponto', 'retorno_bancada')
DATES = ('inicio_validade', 'data_medicao', 'fim_validade')
MODE = ('min_dbm', 'max_dbm', 'incerteza_min_db', 'janela_min_ns')
REFERENCES = ('rodada', *ONU_LABELS, *METER_LABELS, 'modelo', 'certificado', 'diagrama', 'interrupcao')


def blank_instrument():
    keys = ('origem', 'crc32', *REFERENCES, *DATES, 'medidor_rajadas', 'isolada',
            'atenuacao_db', 'incerteza_min_ns')
    return dict(formato='instrumento-v1', **dict.fromkeys(keys),
                rx=dict.fromkeys(MODE), tx=dict.fromkeys(MODE))


def valid_dates(spec):
    dates = []
    for key in DATES:
        day = spec[key]
        if day is not None:
            try:
                parsed = date.fromisoformat(day)
            except (ValueError, TypeError):
                raise ValueError('Instrumento · data inválida') from None
            if parsed.isoformat() != day:
                raise ValueError('Instrumento · use datas no formato AAAA-MM-DD')
            dates.append(parsed)
    return dates == sorted(dates)


def instrument_limits(spec, crc):
    """Review the proposed instrument even before any samples are available."""
    fields(spec, blank_instrument())
    if (spec['formato'] != 'instrumento-v1' or spec['origem'] not in (None, 'bancada', 'simulacao')
            or (spec['crc32'] is not None and (type(spec['crc32']) is not str
                or not re.fullmatch('[0-9a-f]{8}', spec['crc32'])))):
        raise ValueError('Formato, versão ou origem da ficha do instrumento inválidos')
    issues = [f'Instrumento · falta {key}' for key, value in spec.items() if value is None]
    for key in REFERENCES:
        if spec[key] is not None:
            label(spec[key])
    if spec['crc32'] is not None and spec['crc32'] != crc:
        issues.append('Instrumento · imagem de RAM diferente')
    for key in ('isolada', 'medidor_rajadas'):
        if flag(spec[key]) is False:
            issues.append('Instrumento · sem confirmação de ' + key)
    attenuation = quantity(spec['atenuacao_db'], nonnegative=True)

    if not valid_dates(spec):
        issues.append('Instrumento · datas incompatíveis com a validade da calibração')
    minimum = number(spec['incerteza_min_ns'], optional=True)
    modes = {}
    for key in ('rx', 'tx'):
        mode = spec[key]
        fields(mode, MODE)
        prefix = 'Instrumento · ' + key.upper() + ' · '
        issues.extend(prefix + 'falta ' + k for k in MODE if mode[k] is None)
        low, high = (quantity(mode[k]) for k in ('min_dbm', 'max_dbm'))
        floor = quantity(mode['incerteza_min_db'], nonnegative=True)
        duration = number(mode['janela_min_ns'], low=1, optional=True)
        if low is not None and high is not None and low >= high:
            raise ValueError(prefix + 'faixa inválida')
        modes[key] = low, high, floor, duration
    return modes, attenuation, minimum, issues


def check_instrument(spec, onu, meter):
    """Compare the two validated series with this instrument's documented limits."""
    modes, attenuation, minimum, issues = instrument_limits(spec, onu['crc32'])
    for record, names in ((onu, ('origem', 'crc32', 'rodada', *ONU_LABELS)), (meter, METER_LABELS)):
        for key in names:
            if spec[key] is not None and spec[key] != record[key]:
                raise ValueError('Instrumento · identificação divergente em ' + key)
    for key in ('isolada', 'medidor_rajadas'):
        if spec[key] is True and meter[key] is not True:
            issues.append('Instrumento · sem confirmação de ' + key + ' na série')
    if attenuation is not None and attenuation != quantity(meter['atenuacao_db'], nonnegative=True):
        issues.append('Instrumento · atenuação diferente da montagem declarada')
    clock = meter['incerteza_ns']
    if minimum is not None and clock is not None and clock < minimum:
        issues.append('Instrumento · incerteza de tempo inferior ao mínimo declarado')
    result = {}
    for key, (low, high, floor, duration) in modes.items():
        prefix = 'Instrumento · ' + key.upper() + ' · '
        margins, windows = [], []
        for row in meter['leituras']:
            point = row[key]
            power = quantity(point['dbm'])
            error = quantity(point['incerteza_db'], nonnegative=True)
            start, end = point['inicio_ns'], point['fim_ns']
            pair = prefix + f"par {row['ordem']} · "
            if floor is not None and error is not None and error < floor:
                issues.append(pair + 'incerteza em dB inferior ao mínimo declarado')
            if None not in (power, error, low, high):
                margin = min(power - error - low, high - power - error)
                margins.append(margin)
                if margin < 0:
                    issues.append(pair + 'intervalo de potência fora da faixa documentada')
            if None not in (start, end, clock, duration):
                width = end - start - 2 * clock
                windows.append(width)
                if width < duration:
                    issues.append(pair + 'janela garantida menor que o mínimo documentado')
        if len(margins) == len(windows) == len(meter['leituras']):
            result[key] = dict(margem_faixa_db=str(min(margins)), menor_janela_ns=min(windows),
                               janela_min_ns=duration, margem_janela_ns=min(windows) - duration)
    return result, issues


def check(onu, meter, crc, *, trace=None, instrument=None):
    u = header(onu, 'onu', ('los', 'placa', 'transceptor', 'calibracao', 'marcos_ns', 'tolerancia_db',
                            'epoch', 'geracao', 'limites_los_ns', 'sinal_sha256'))
    m = header(meter, 'medidor', ('instrumento', 'olt', 'ponto', 'retorno_bancada', 'isolada',
                                 'medidor_rajadas', 'atenuacao_db', 'deslocamento_ns',
                                 'perda_ns', 'retorno_ns'))
    if (any(onu[k] != meter[k] for k in ('rodada', 'origem', 'crc32')) or
            len(onu['leituras']) != len(meter['leituras'])):
        raise ValueError('Os arquivos pertencem a rodadas diferentes ou faltam pares')
    errors = []
    if onu['crc32'] != crc:
        errors.append('Versão de RAM diferente da série')
    for record, keys in ((onu, ONU_LABELS), (meter, METER_LABELS)):
        for k in keys:
            if record[k] is None:
                errors.append('Sem identificação local de ' + k)
            else:
                label(record[k])
    if flag(meter['isolada']) is not True:
        errors.append('Isolamento da bancada sem confirmação')
    shift = number(meter['deslocamento_ns'], low=-MAX_TIME, optional=True)
    if None in (u, m, shift):
        errors.append('Relógios sem deslocamento ou incerteza documentados')
    epoch = number(onu['epoch'], low=1, high=2**64-2)
    generation = number(onu['geracao'], low=1, high=2**32-2)
    fields(onu['tolerancia_db'], ('rx', 'tx'))
    fields(onu['marcos_ns'], MARKS)
    fields(onu['limites_los_ns'], ('perda', 'retorno'))
    marks = {k: bounds(number(onu['marcos_ns'][k], low=1, optional=True), u) for k in MARKS}
    for key, nxt in zip(MARKS, MARKS[1:]):
        a, b = marks[key], marks[nxt]
        if a is None or b is None or a[1] >= b[0]:
            errors.append('Ordem incerta entre ' + key + ' e ' + nxt)
    delays = {}
    reference = {}
    for k in ('perda', 'retorno'):
        ref = reference[k] = bounds(number(meter[k+'_ns'], low=1, optional=True), m, shift)
        seen = marks[k]
        limit = number(onu['limites_los_ns'][k], optional=True)
        if ref is None or seen is None or limit is None:
            errors.append('Sem evidência de tempo ou limite de LOS na etapa ' + k)
            continue
        low, high = seen[0] - ref[1], seen[1] - ref[0]
        delays[k] = dict(minimo_ns=low, maximo_ns=high, limite_ns=limit)
        if low < 0 or high > limit:
            errors.append('Atraso de LOS fora do limite ou ordem incerta na etapa ' + k)
    if marks['perda'] and reference['retorno'] and marks['perda'][1] >= reference['retorno'][0]:
        errors.append('O retorno de referência não sucede a confirmação da perda')


    if trace is not None or onu['sinal_sha256'] is not None:
        if (trace is None or onu['origem'] != 'simulacao' or
                hashlib.sha256(trace).hexdigest() != onu['sinal_sha256']):
            raise ValueError('O registro do QEMU exige simulação e o arquivo de sinal correspondente')
        signal_history.verify(trace, crc)
        history = json.loads(trace)
        events = {row['evento']: row['ns'] for row in history['eventos']}
        if (epoch != history['epoch'] or generation != history['geracao'] or
                any(onu['marcos_ns'][k] != events[v] for k, v in
                    zip(MARKS, ('down', None, 'o2', 'o3', 'o4', 'o5', 'service'), strict=True) if v)):
            raise ValueError('Sessão ou eventos diferentes da simulação')
        # The restart request does not measure the optical return.
        lost, back = reference['perda'], reference['retorno']
        if lost and not lost[0] <= events['los'] <= lost[1]:
            errors.append('Perda de referência fora da injeção no QEMU')
        if back and back[0] <= events['return']:
            errors.append('Retorno sem separação do pedido de reinício no QEMU')

    previous = {}
    burst = 0
    counts = {'antes': 0, 'depois': 0}
    pairs = []
    for index, (reading, window) in enumerate(zip(onu['leituras'], meter['leituras'], strict=True), 1):
        common = ('ordem', 'fase', 'rajada', 'rx', 'tx')
        fields(reading, (*common, 'epoch', 'geracao'))
        fields(window, common)
        phase = reading['fase']
        if (phase not in ('antes', 'depois') or window['fase'] != phase or
                number(reading['ordem']) != index or number(window['ordem']) != index or
                number(reading['rajada'], low=burst+1) != number(window['rajada'])):
            raise ValueError('Ordem, fase ou identificador de rajada incompatível')
        burst = reading['rajada']
        after = int(phase == 'depois')
        if (not after and counts['depois'] or
                number(reading['epoch'], high=2**64-1) != epoch + after or
                number(reading['geracao'], high=2**32-1) != generation + after):
            raise ValueError('Leitura de outra sessão ou fora da fase de recuperação')
        counts[phase] += 1
        sample = dict(medicoes='v1', crc32=onu['crc32'], origem=onu['origem'], los=onu['los'],
                      atenuacao_db=meter['atenuacao_db'], medidor_rajadas=meter['medidor_rajadas'])
        for direction in ('rx', 'tx'):
            point, outside = reading[direction], window[direction]
            fields(point, ('ns', 'dbm'))
            fields(outside, ('inicio_ns', 'fim_ns', 'dbm', 'incerteza_db'))
            start, end = [bounds(number(outside[k], low=1, optional=True), m, shift)
                          for k in ('inicio_ns', 'fim_ns')]
            instant = bounds(number(point['ns'], low=1, optional=True), u)
            prefix = f'Par {index} · {direction.upper()} · '
            if start is None or end is None or instant is None:
                errors.append(prefix + 'Janela ou instante sem confirmação')
            else:
                if start[1] >= end[0] or start[1] > instant[0] or end[0] < instant[1]:
                    errors.append(prefix + 'Leitura fora da janela garantida pelo instrumento')
                if direction in previous and previous[direction] >= start[0]:
                    errors.append(prefix + 'Janelas sobrepostas ou fora de ordem')
                previous[direction] = end[1]
                if not after and reference['perda'] and end[1] >= reference['perda'][0]:
                    errors.append(prefix + 'Janela alcança a perda de referência')
                if after and marks['servico'] and start[0] <= marks['servico'][1]:
                    errors.append(prefix + 'Janela começa antes de confirmar o serviço')
            sample[direction] = dict(referencia_dbm=outside['dbm'], incerteza_db=outside['incerteza_db'],
                                     onu_dbm=point['dbm'], tolerancia_db=onu['tolerancia_db'][direction])
        summary, issues = check_measurements(sample, onu['crc32'])
        errors.extend(f'Par {index} · {issue}' for issue in issues)
        pairs.append(dict(ordem=index, fase=phase, **summary))
    if not all(counts.values()):
        raise ValueError('Faltam leituras antes ou depois da perda')
    result = dict(origem=onu['origem'], crc32=onu['crc32'], ensaio_fisico=False,
                  sinal_conferido=trace is not None, leituras=counts, atrasos_los=delays,
                  pares=pairs, pendencias=errors)
    if instrument is not None:
        stats, issues = check_instrument(instrument, onu, meter)
        errors.extend(issues)
        if not errors:
            result['instrumento'] = stats
    # Only report a series maximum when the pairing and all observations hold.
    if not errors:
        for direction in ('rx', 'tx'):
            key = direction + '_erro_max_db'
            result[key] = str(max(Decimal(p[key]) for p in pairs))
    return result


def main():
    parser = argparse.ArgumentParser(description='Comparar registros locais da ONU e do medidor.')
    parser.add_argument('onu', type=Path, nargs='?')
    parser.add_argument('medidor', type=Path, nargs='?')
    parser.add_argument('--sinal', type=Path, help='Eventos da simulação QEMU, se declarados')
    parser.add_argument('--instrumento', type=Path, help='Ficha local com a faixa e a validade documentadas')
    args = parser.parse_args()
    if bool(args.onu) != bool(args.medidor) or (not args.onu and (args.sinal or not args.instrumento)):
        parser.error('Use as duas séries juntas ou apenas --instrumento para conferir a ficha')
    try:
        spec = None
        if args.instrumento:
            spec = json.loads(offline.read_local(args.instrumento), object_pairs_hook=offline.unique)
            if type(spec) is not dict:
                raise ValueError('Ficha de instrumento inválida')
        crc = offline.report()['crc32']
        if args.onu:
            onu, meter = [json.loads(offline.read_local(p), object_pairs_hook=offline.unique)
                          for p in (args.onu, args.medidor)]
            trace = offline.read_local(args.sinal) if args.sinal else None
            result = check(onu, meter, crc, trace=trace, instrument=spec)
        else:
            _, _, _, issues = instrument_limits(spec, crc)
            result = dict(etapa='ficha', origem=spec['origem'], crc32=crc, ensaio_fisico=False,
                          sinal_conferido=False, pendencias=issues)
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        # Do not print supplied labels, paths or malformed data.
        parser.error(str(exc) if type(exc) is ValueError else 'Falha ao conferir os registros locais')
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return int(bool(result['pendencias']))


if __name__ == '__main__':
    raise SystemExit(main())
