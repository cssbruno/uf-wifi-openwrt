"""Audit a saved UF-WIFI wiring survey against the passive RAM image.

The board and transceiver records are not a pin configuration. No backend
is selected, and no connection, polarity or measurement is inferred.
"""
import argparse
import hashlib
import json
from pathlib import Path
import re
import struct
import sys

HERE = Path(__file__).resolve().parent
if str(HERE.parent) not in sys.path:
    sys.path.insert(0, str(HERE.parent))
import offline
import verify

SOURCES = ('documentado', 'medido')
BUS = ('scl', 'sda')
FEEDBACK = ('tx_inibido', 'alimentado')
# Software references only, also checked by check_init.py on the archive.
SCRIPT = {'txdis': 2, 'txpwr': 4, 'interrupcao': 8}
SIGNALS = (*BUS, *SCRIPT, *FEEDBACK)
IDENTITY = ('revisao_placa', 'marcacao', 'revisao_peca')
CHANNEL = ('porta', 'endereco', 'referencia_hz', 'barramento_hz', 'leituras_sem_efeito')
PINCTRL = 'e62243d614075904b8b012b2542a00c3b0700173a6c0fd88152e5e7ab5f7c8f1'
GROUPS = {'i2c0': (0, 1), 'i2c1': (8, 9), 'dis_tx': (2,), 'tx_sd': (3,),
          'pled2': (8,), 'pled3': (9,)}
UINT_MAX = 2**32 - 1


def signal_keys(role):
    return ('pino', 'origem', 'destino', 'nivel_reset', 'exclusivo',
            *(('ativo',) if role not in BUS else ()),
            *(('independente',) if role in FEEDBACK else ()))


def empty(crc):
    def blank(keys):
        return dict.fromkeys(keys)
    return dict(formato='mapa-v1', crc32=crc, **{
        name: dict(referencia=None, **blank(IDENTITY), i2c=blank(CHANNEL),
                   sinais={k: blank(signal_keys(k)) for k in SIGNALS}) for name in SOURCES
    })


def software(tree, pinctrl=None):
    verify.verify_tree(tree)
    dt = verify.read_tree(tree)
    ranges = dt[verify.GPIO]['gpio-reserved-ranges']
    pins = sorted(pin for start, count in struct.iter_unpack('>II', ranges)
                  for pin in range(start, start+count))
    if pinctrl is not None:
        # A group name, including dis_tx, is not proof of a usable mux.
        if hashlib.sha256(pinctrl).hexdigest() != PINCTRL:
            raise ValueError('Versão de pinctrl diferente da referência')
        for group, expected in GROUPS.items():
            matches = re.findall(rb'\b'+group.encode()+rb'_pins\[\] = \{ ([0-9, ]+) \};', pinctrl)
            if (len(matches) != 1 or tuple(map(int, matches[0].split(b','))) != expected or
                    pinctrl.count(b'GROUP_AND_FUNCTION(' + group.encode() + b',') != 1):
                raise ValueError('Grupo diferente no pinctrl')
    return dict(reservas_dtb=pins, grupos={k: list(v) for k, v in GROUPS.items()},
                parametros_script=SCRIPT.copy(), pinctrl_conferido=pinctrl is not None,
                mestres_i2c_ativos=0, modo='passivo')


def fields(obj, keys):
    if type(obj) is not dict or set(obj) != set(keys):
        raise ValueError('Campos incompatíveis com o modelo de mapa')


def validate(key, value):
    if value is None:
        return
    limits = {'pino': (0, 95), 'porta': (0, 1), 'endereco': (0, 127),
              'referencia_hz': (1, UINT_MAX), 'barramento_hz': (1, UINT_MAX)}
    if key in limits:
        lower, upper = limits[key]
        valid = type(value) is int and lower <= value <= upper
    elif key in ('exclusivo', 'independente', 'leituras_sem_efeito'):
        valid = type(value) is bool
    elif key in ('nivel_reset', 'ativo'):
        valid = value in ('alto', 'baixo') or key == 'nivel_reset' and value == 'alta_impedancia'
    else:
        valid = type(value) is str and re.fullmatch('[a-zA-Z0-9][a-zA-Z0-9._-]{0,47}', value)
    if not valid:
        raise ValueError('Valor inválido no campo ' + key)


def inspect_layer(layer, name, reserved):
    fields(layer, ('referencia', *IDENTITY, 'i2c', 'sinais'))
    fields(layer['sinais'], SIGNALS)
    fields(layer['i2c'], CHANNEL)
    missing, conflicts = {}, []

    def inspect(group, row, keys):
        for k in keys:
            validate(k, row[k])
            if row[k] is None:
                missing.setdefault(group, []).append(k)
            elif row[k] is False:
                conflicts.append(f'{group} · falta confirmar {k}')

    inspect(name, layer, ('referencia', *IDENTITY))
    channel = layer['i2c']
    inspect('i2c', channel, CHANNEL)
    if channel['porta'] not in (None, 0) or channel['endereco'] not in (None, 0x55):
        conflicts.append('i2c · rota ou endereço incompatível com o leitor opcional')
    reference, bus = channel['referencia_hz'], channel['barramento_hz']
    if reference and bus and (reference % bus or not 1 <= reference // bus <= 1024):
        conflicts.append('i2c · divisor inexato ou fora do campo de dez bits')

    owners = {}
    for role, row in layer['sinais'].items():
        keys = signal_keys(role)
        fields(row, keys)
        inspect(role, row, keys)
        if row['origem'] is not None and row['origem'] == row['destino']:
            conflicts.append(role + ' · origem e destino iguais')
        pin = row['pino']
        if pin is None:
            continue
        if pin in owners:
            conflicts.append(f'{role} · pino já usado por {owners[pin]}')
        owners[pin] = role
        if pin == 40:
            conflicts.append(role + ' · conflita com o reset do rádio')
        if pin not in reserved:
            conflicts.append(role + ' · fora das reservas ópticas do DTB atual')
        if role in SCRIPT and pin != SCRIPT[role]:
            conflicts.append(role + ' · diverge do parâmetro do script arquivado')
        if (role in BUS) != (pin in GROUPS['i2c0']):
            conflicts.append(role + ' · incompatível com o grupo i2c0')
    # Two claimed independent observations cannot share a signal source.
    a, b = (layer['sinais'][key]['origem'] for key in FEEDBACK)
    if a is not None and a == b:
        conflicts.append('Retornos com a mesma origem elétrica')
    for role in FEEDBACK:
        source = layer['sinais'][role]['origem']
        for command in ('txdis', 'txpwr'):
            output = layer['sinais'][command]
            if source is not None and source in (output['origem'], output['destino']):
                conflicts.append(role + ' · retorno no mesmo ponto do comando ' + command)
    return dict(ausencias=missing, conflitos=conflicts)


def check(data, crc, tree, *, pinctrl=None):
    fields(data, ('formato', 'crc32', *SOURCES))
    if data['formato'] != 'mapa-v1' or data['crc32'] != crc:
        raise ValueError('Mapa de outra versão')
    sw = software(tree, pinctrl)
    reports = {k: inspect_layer(data[k], k, sw['reservas_dtb']) for k in SOURCES}
    mismatch = []

    def compare(a, b, prefix=''):
        for key, x in a.items():
            y = b[key]
            if type(x) is dict:
                compare(x, y, prefix+key+'.')
            elif key != 'referencia' and x is not None and y is not None and x != y:
                mismatch.append(prefix+key)

    document, reading = (data[k] for k in SOURCES)
    compare(document, reading)
    if document['referencia'] is not None and document['referencia'] == reading['referencia']:
        mismatch.append('referencia')
    outstanding = bool(mismatch) or any(r['conflitos'] or r['ausencias'] for r in reports.values())
    return dict(crc32=crc, software=sw, ensaio_fisico=False, **reports,
                divergencias=mismatch, pendente=outstanding)


def main():
    parser = argparse.ArgumentParser(description='Comparar registros locais de ligações do transceptor.')
    parser.add_argument('mapa', type=Path)
    parser.add_argument('--pinctrl', type=Path, help='Fonte local do driver da compilação')
    args = parser.parse_args()
    try:
        survey = json.loads(offline.read_local(args.mapa), object_pairs_hook=offline.unique)
        raw = offline.read_local(args.pinctrl) if args.pinctrl else None
        result = check(survey, offline.report()['crc32'], offline.read_local(HERE.parent/'UF-WIFI.dtb'),
                       pinctrl=raw)
    except (OSError, ValueError, KeyError, RuntimeError, RecursionError) as exc:
        parser.error(str(exc) if type(exc) is ValueError else 'Não foi possível comparar os arquivos locais')
    print(json.dumps(result, ensure_ascii=False, indent=2))
    return int(result['pendente'])


if __name__ == '__main__':
    raise SystemExit(main())
