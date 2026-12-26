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
WATCHDOG = b'Recovery watchdog after onu '
OPCODE = {'get': 0x49, 'set': 0x48, 'create': 0x44, 'delete': 0x46,
          'mib_upload': 0x4d, 'mib_upload_next': 0x4e, 'mib_reset': 0x4f}
FIELDS = ('source', 'crc32', 'epoch', 'request', 'format', 'operation', 'class', 'instance',
          'mask', 'mib_index', 'mib_total', 'class_read', 'instance_read', 'mask_read',
          'result', 'response_bytes', 'attributes_bytes', 'mib_sync', 'revision', 'rx', 'tx',
          'identical_repeats', 'first_us', 'repeat_us')
INITIAL = 56, 39


def width(entity, mask):
    return sum(n for bit, n in enumerate(CLASSES[entity][2]) if mask & (0x8000 >> bit))


def schedule():
    """Predict lengths, snapshot identities and changes for this fixed lab sequence."""
    profile = json.loads((HERE.parent/'examples/omci-sequence.json').read_bytes(),
                         object_pairs_hook=offline.unique)
    plan, errors = check_sequence(profile)
    if errors or len(plan['sequence']) != 42 or [r['read_count'] for r in plan['mib_readings']] != [10, 11]:
        raise ValueError('Incomplete OMCI reference sequence')
    sync, revision = 0, 2
    rows = []
    for r in plan['sequence']:
        step = r['request']
        ext = r['format'] == 'extended'
        op = r['operation']
        item = r.get('line')
        arg = item['index'] if item else int(r['mask'], 16)
        entity = item['class'] if item else 0
        instance = item['instance'] if item else 0
        bits = int(item['mask'], 16) if item else r.get('lines', 0)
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
            length = 21 + width(r['class'], arg)
        else:
            length = 15
        counters = INITIAL[0] + 2 * step, INITIAL[1] + 2 * step
        expected = (step, 11 if ext else 10, OPCODE[op], r['class'], r['instance'], arg,
                    length, entity, instance, bits, sync, revision, *counters)
        rows.append((expected, r))
    sizes = [attribute_size(r) for _, r in rows]
    if revision != 10 or sync or sum(bool(n) for n in sizes) != 32 or sum(sizes) != 368:
        raise ValueError('The reference sequence did not finish the Reset')
    return rows


def attribute_size(row):
    if row['operation'] not in ('get', 'mib_upload_next'):
        return 0
    data = row.get('line', row)
    return width(data['class'], int(data['mask'], 16))


def durations(first, repeated):
    if not all(re.fullmatch(rb'0|[1-9][0-9]{0,7}', t) for t in (first, repeated)):
        raise ValueError('Invalid transaction time')
    if int(first) + int(repeated) >= 60_000_000:
        raise ValueError('Interval outside the guest trial')
    return int(first), int(repeated)


def render(crc, epoch, pairs):
    return _render(crc, epoch, pairs, schedule())


def _render(crc, epoch, pairs, plan):
    if not re.fullmatch('[0-9a-f]{8}', crc) or not 0 < epoch < 2**64:
        raise ValueError('Invalid OMCI matrix identification')
    out = io.StringIO()
    writer = csv.writer(out, quoting=csv.QUOTE_ALL, lineterminator='\n')
    writer.writerow(FIELDS)
    for (expected, r), (first, repeated) in zip(plan, pairs, strict=True):
        item = r.get('line', {})
        writer.writerow(('QEMU', crc, epoch, r['request'], r['format'], r['operation'],
                         r['class'], r['instance'], r['mask'], item.get('index', ''),
                         r.get('lines', ''), item.get('class', ''), item.get('instance', ''),
                         item.get('mask', ''), 'ok', expected[6], attribute_size(r),
                         *expected[10:], 1, first, repeated))
    return out.getvalue().encode('ascii')


def export(output, crc):
    rows = output.splitlines()
    if rows.count(BEFORE) != 1 or rows.count(AFTER) != 1:
        raise ValueError('OMCI session milestones missing or duplicated')
    start, end = rows.index(BEFORE) + 1, rows.index(AFTER)
    selected = [i for i, r in enumerate(rows) if r.startswith((b'mib=', b'me '))]
    if end - start != 43 or selected != list(range(start, end)):
        raise ValueError('OMCI matrix incomplete or out of position')
    header = re.fullmatch(rb'mib=v2 epoch=([1-9][0-9]{0,19}) changes=8 records=32 bytes=368', rows[start])
    prior = [r[len(WATCHDOG):] for r in rows[:start] if r.startswith(WATCHDOG)]
    if not header or len(prior) != 1:
        raise ValueError('OMCI session without a reference binding')
    epoch = int(header[1])
    previous, _ = offline.parse_binding(prior[0])
    if epoch != previous['epoch'] + 1:
        raise ValueError('The OMCI session does not follow the service withdrawal')
    pairs = []
    plan = schedule()
    for row, (expected, _) in zip(rows[start+1:end], plan, strict=True):
        prefix = ('me ' + ' '.join(map(str, expected)) + ' ').encode()
        times = row.removeprefix(prefix).split(b' ')
        if not row.startswith(prefix) or len(times) != 2:
            raise ValueError(f'Mismatch in OMCI request {expected[0]}')
        pairs.append(durations(*times))
    return _render(crc, epoch, pairs, plan)


def verify(raw, crc, epoch=None):
    """Independently recheck a compact export without relying on CSV column inference."""
    rows = list(csv.reader(io.StringIO(raw.decode('ascii')), strict=True))
    if (len(rows) != 43 or rows[0] != list(FIELDS) or
            any(len(row) != len(FIELDS) for row in rows[1:])):
        raise ValueError('Invalid OMCI matrix structure')
    if epoch is None:
        epoch = int(rows[1][2])
    pairs = [durations(r[-2].encode(), r[-1].encode()) for r in rows[1:]]
    if raw != render(crc, epoch, pairs):
        raise ValueError('OMCI matrix values or order do not match')
    return dict(source='QEMU', physical_trial=False, crc32=crc, epoch=epoch, requests=len(pairs),
                repeats=len(pairs), mib_lines=[10, 11], changes=8, final_sync=0,
                readings_with_attributes=32, attribute_bytes=368,
                max_first_us=max(x for x, _ in pairs), max_repeat_us=max(y for _, y in pairs))


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Check a local OMCI matrix from QEMU.')
    parser.add_argument('matrix', type=Path)
    parser.add_argument('--console', type=Path, help='Also compare the times with the saved console.')
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32']
        raw = offline.read_local(args.matrix)
        result = verify(raw, crc)
        if args.console and raw != export(offline.read_local(args.console, limit=offline.CONSOLE_LIMIT), crc):
            raise ValueError('The matrix differs from the guest record')
    except (OSError, ValueError, csv.Error, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(dict(result, console_checked=bool(args.console)), indent=2))
