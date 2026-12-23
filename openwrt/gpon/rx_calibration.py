"""Fit one RX telemetry offset to saved measurements, then test it on later samples.

No bus, laser, profile or persistent settings. All times are already aligned to
one monotonic clock. Uncertainty must include alignment and measurement errors.
"""
import argparse
from decimal import Decimal
import json
from pathlib import Path

from optical_series import DATES, MODE, ONU_LABELS, bounds, fields, flag, label, number, valid_dates
import offline
from measurements import quantity


def value(raw, *, magnitude=False):
    result = quantity(raw, nonnegative=magnitude)
    if result is None:
        raise ValueError('Falta medição ou limite de RX')
    return result


def offset(points):
    # The largest possible absolute residual is the distance to the more
    # distant endpoint. The midpoint minimizes it without rounding.
    left = min(ref - onu - error for onu, ref, error in points)
    right = max(ref - onu + error for onu, ref, error in points)
    return (left + right) / 2


def worst(points, correction=Decimal(0)):
    return max(abs(onu + correction - ref) + error for onu, ref, error in points)


def check(record, crc):
    names = (*ONU_LABELS, 'instrumento', 'certificado', 'ponto')
    fields(record, ('formato', 'origem', 'crc32', *names, *DATES, 'isolada', 'rx',
                    'incerteza_ns', 'tolerancia_db', 'leituras'))
    if (record['formato'] != 'ajuste-rx-v1' or record['origem'] not in ('simulacao', 'bancada')
            or record['crc32'] != crc or flag(record['isolada']) is not True):
        raise ValueError('Confira formato, origem, imagem de RAM e isolamento')
    for name in names:
        label(record[name])
    if any(record[key] is None for key in DATES) or not valid_dates(record):
        raise ValueError('Confira a validade do instrumento')
    mode = record['rx']
    fields(mode, MODE)
    low, high = value(mode['min_dbm']), value(mode['max_dbm'])
    floor = value(mode['incerteza_min_db'], magnitude=True)
    duration = number(mode['janela_min_ns'], low=1)
    clock = number(record['incerteza_ns'])
    tolerance = value(record['tolerancia_db'], magnitude=True)
    rows = record['leituras']
    if type(rows) is not list or not 4 <= len(rows) <= 64 or low >= high:
        raise ValueError('Confira a faixa de RX e a quantidade de pontos')
    series = {'ajuste': [], 'validacao': []}
    previous = -1
    for row in rows:
        fields(row, ('fase', 'inicio_ns', 'ns', 'fim_ns', 'alimentado', 'tx_inibido', 'los',
                     'onu_dbm', 'referencia_dbm', 'incerteza_db'))
        phase = row['fase']
        if phase not in ('ajuste', 'validacao') or (phase == 'ajuste' and series['validacao']):
            raise ValueError('A validação deve suceder o ajuste')
        if (flag(row['tx_inibido']) is not True or flag(row['alimentado']) is not True
                or flag(row['los']) is not False):
            raise ValueError('Faltam inibição de TX, alimentação ou presença de sinal')
        start, instant, end = (bounds(number(row[k]), clock) for k in ('inicio_ns', 'ns', 'fim_ns'))
        if (start[0] <= previous or end[0] - start[1] < duration
                or instant[0] < start[1] or instant[1] > end[0]):
            raise ValueError('Janelas sobrepostas, curtas ou sem pareamento garantido')
        previous = end[1]
        raw, ref = value(row['onu_dbm']), value(row['referencia_dbm'])
        error = value(row['incerteza_db'], magnitude=True)
        # Same external RX interval as measurements.check_measurements.
        if (not -28 <= raw < -8 or error < floor or ref - error < max(low, -28) or ref + error > high
                or ref + error >= -8):
            raise ValueError('Leitura, referência ou incerteza fora dos limites de RX')
        series[phase].append((raw, ref, error))

    fit, validation = series['ajuste'], series['validacao']
    for group in (fit, validation):
        if len(group) < 2:
            raise ValueError('São necessários dois níveis em cada fase')
        first, last = min(group), max(group)
        if first[0] == last[0] or first[1] + first[2] >= last[1] - last[2]:
            raise ValueError('Níveis de RX sem separação suficiente')
    lower, upper = min(fit)[0], max(fit)[0]
    if any(not lower <= raw <= upper for raw, _, _ in validation):
        raise ValueError('Validação fora da faixa observada no ajuste')
    for raw, ref, err in fit + validation:
        if any(x >= raw and y + u < ref - err for x, y, u in fit + validation):
            raise ValueError('Resposta de RX invertida ou ambígua')
    correction = offset(fit)
    report = dict(origem=record['origem'], crc32=crc, ensaio_fisico=False, aplicado=False,
                  pendencias=[])
    if lower + correction < -28 or upper + correction >= -8:
        report['pendencias'].append('Correção fora da faixa de RX')
    for phase, points in series.items():
        before, after = worst(points), worst(points, correction)
        report[phase] = dict(pontos=len(points), erro_bruto_db=str(before), erro_corrigido_db=str(after))
        if after > tolerance:
            report['pendencias'].append(phase + ' · erro com incerteza acima da tolerância')
        if after > before:
            report['pendencias'].append(phase + ' · correção aumentou o erro máximo')
    if not report['pendencias']:
        report.update(somar_rx_db=str(correction), faixa_bruta_dbm=[str(lower), str(upper)])
    return report


def main():
    parser = argparse.ArgumentParser(description='Conferir um ajuste de leitura de RX sem operar a ONU.')
    parser.add_argument('registro', type=Path)
    args = parser.parse_args()
    try:
        data = json.loads(offline.read_local(args.registro), object_pairs_hook=offline.unique)
        report = check(data, offline.report()['crc32'])
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        parser.error(str(exc) if type(exc) is ValueError else 'Falha ao conferir a série de RX')
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return int(bool(report['pendencias']))


if __name__ == '__main__':
    raise SystemExit(main())
