"""Validate the guest OMCI exchange against the independent sequence planner.

Accept only transaction metadata. Never store frames, attribute values,
serials, addresses or subscriber data in the matrix.
"""
import argparse
import csv
import io
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
if str(HERE.parent) not in sys.path:
    sys.path.insert(0, str(HERE.parent))
import offline
from omci_profile import CLASSES, check_sequence

BEFORE = b'Guest verified data GEM drift stops the service and retires the binding.'
AFTER = b'Guest verified 42 new OMCI transactions and 42 retries through DMA after service retirement.'
WATCHDOG = b'Recovery watchdog depois onu '
OPCODE = {'get': 0x49, 'set': 0x48, 'create': 0x44, 'delete': 0x46,
          'mib_upload': 0x4d, 'mib_upload_next': 0x4e, 'mib_reset': 0x4f}
FIELDS = ('origem', 'crc32', 'epoch', 'pedido', 'formato', 'operacao', 'classe', 'instancia',
          'mascara', 'indice_mib', 'total_mib', 'classe_lida', 'instancia_lida', 'mascara_lida',
          'resultado', 'resposta_bytes', 'atributos_bytes', 'sincronismo_mib', 'revisao', 'rx', 'tx',
          'repeticoes_identicas', 'primeira_us', 'repeticao_us')
INITIAL = 56, 39


def width(entity, mask):
    return sum(n for bit, n in enumerate(CLASSES[entity][2]) if mask & (0x8000 >> bit))


def schedule():
    """Predict lengths, snapshot identities and changes for this fixed lab sequence."""
    profile = json.loads((HERE/'exemplo-sequencia-omci.json').read_bytes(),
                         object_pairs_hook=offline.unique)
    plan, errors = check_sequence(profile)
    if errors or len(plan['sequencia']) != 42 or [r['lidas'] for r in plan['leituras_mib']] != [10, 11]:
        raise ValueError('Sequência OMCI de referência incompleta')
    sync, revision = 0, 2
    rows = []
    for r in plan['sequencia']:
        step = r['pedido']
        ext = r['formato'] == 'estendido'
        op = r['operacao']
        item = r.get('linha')
        arg = item['indice'] if item else int(r['mascara'], 16)
        entity = item['classe'] if item else 0
        instance = item['instancia'] if item else 0
        bits = int(item['mascara'], 16) if item else r.get('linhas', 0)
        if op in ('set', 'create', 'delete', 'mib_reset'):
            revision += 1
            sync = 0 if op == 'mib_reset' else sync + 1
        if not ext:
            length = 48
        elif item:
            length = 22 + width(entity, bits)
        elif op == 'mib_upload':
            length = 16
        elif op == 'get':
            length = 21 + width(r['classe'], arg)
        else:
            length = 15
        counters = INITIAL[0] + 2 * step, INITIAL[1] + 2 * step
        expected = (step, 11 if ext else 10, OPCODE[op], r['classe'], r['instancia'], arg,
                    length, entity, instance, bits, sync, revision, *counters)
        rows.append((expected, r))
    sizes = [attribute_size(r) for _, r in rows]
    if revision != 10 or sync or sum(bool(n) for n in sizes) != 32 or sum(sizes) != 368:
        raise ValueError('A sequência de referência não concluiu o Reset')
    return rows


def attribute_size(row):
    if row['operacao'] not in ('get', 'mib_upload_next'):
        return 0
    data = row.get('linha', row)
    return width(data['classe'], int(data['mascara'], 16))


def durations(first, repeated):
    if not all(re.fullmatch(rb'0|[1-9][0-9]{0,7}', t) for t in (first, repeated)):
        raise ValueError('Tempo de transação inválido')
    if int(first) + int(repeated) >= 60_000_000:
        raise ValueError('Intervalo fora do ensaio do convidado')
    return int(first), int(repeated)


def render(crc, epoch, pairs):
    if not re.fullmatch('[0-9a-f]{8}', crc) or not 0 < epoch < 2**64:
        raise ValueError('Identificação inválida da matriz OMCI')
    out = io.StringIO()
    writer = csv.writer(out, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writerow(FIELDS)
    for (expected, r), (first, repeated) in zip(schedule(), pairs, strict=True):
        item = r.get('linha', {})
        writer.writerow(('QEMU', crc, epoch, r['pedido'], r['formato'], r['operacao'],
                         r['classe'], r['instancia'], r['mascara'], item.get('indice', ''),
                         r.get('linhas', ''), item.get('classe', ''), item.get('instancia', ''),
                         item.get('mascara', ''), 'ok', expected[6], attribute_size(r),
                         *expected[10:], 1, first, repeated))
    return out.getvalue().encode('ascii')


def export(output, crc):
    rows = output.splitlines()
    if rows.count(BEFORE) != 1 or rows.count(AFTER) != 1:
        raise ValueError('Marcos da sessão OMCI ausentes ou duplicados')
    start, end = rows.index(BEFORE) + 1, rows.index(AFTER)
    selected = [i for i, r in enumerate(rows) if r.startswith((b'mib=', b'me '))]
    if end - start != 43 or selected != list(range(start, end)):
        raise ValueError('Matriz OMCI incompleta ou fora de posição')
    header = re.fullmatch(rb'mib=v2 epoch=([1-9][0-9]{0,19}) changes=8 records=32 bytes=368', rows[start])
    prior = [r[len(WATCHDOG):] for r in rows[:start] if r.startswith(WATCHDOG)]
    if not header or len(prior) != 1:
        raise ValueError('Sessão OMCI sem vínculo de referência')
    epoch = int(header[1])
    previous, _ = offline.parse_binding(prior[0])
    if epoch != previous['epoch'] + 1:
        raise ValueError('A sessão OMCI não sucede a retirada do serviço')
    pairs = []
    for row, (expected, _) in zip(rows[start+1:end], schedule(), strict=True):
        prefix = ('me ' + ' '.join(map(str, expected)) + ' ').encode()
        times = row.removeprefix(prefix).split(b' ')
        if not row.startswith(prefix) or len(times) != 2:
            raise ValueError(f'Divergência no pedido OMCI {expected[0]}')
        pairs.append(durations(*times))
    return render(crc, epoch, pairs)


def verify(raw, crc, epoch=None):
    """Independently recheck a compact export without relying on CSV column inference."""
    rows = list(csv.reader(io.StringIO(raw.decode('ascii')), strict=True))
    if (len(rows) != 43 or rows[0] != list(FIELDS) or
            any(len(row) != len(FIELDS) for row in rows[1:])):
        raise ValueError('Estrutura da matriz OMCI inválida')
    if epoch is None:
        epoch = int(rows[1][2])
    pairs = [durations(r[-2].encode(), r[-1].encode()) for r in rows[1:]]
    if raw != render(crc, epoch, pairs):
        raise ValueError('Valores ou ordem da matriz OMCI divergentes')
    return dict(origem='QEMU', ensaio_fisico=False, crc32=crc, epoch=epoch, pedidos=len(pairs),
                repeticoes=len(pairs), linhas_mib=[10, 11], alteracoes=8, sincronismo_final=0,
                leituras_com_atributos=32, bytes_atributos=368,
                max_primeira_us=max(x for x, _ in pairs), max_repeticao_us=max(y for _, y in pairs))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Conferir uma matriz local de OMCI do QEMU.')
    parser.add_argument('matriz', type=Path)
    parser.add_argument('--console', type=Path, help='Comparar também os tempos com o console salvo.')
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32']
        raw = offline.read_local(args.matriz)
        result = verify(raw, crc)
        if args.console and raw != export(offline.read_local(args.console), crc):
            raise ValueError('A matriz difere do registro do convidado')
    except (OSError, ValueError, csv.Error, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(result, console_conferido=bool(args.console)), indent=2))
