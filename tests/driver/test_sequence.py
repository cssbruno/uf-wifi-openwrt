"""Compare the PC sequence planner to the compiled handler on fixed data."""
from itertools import permutations
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON
HERE = GPON
from omci_profile import check_sequence

OPCODE = {'get': 0x49, 'set': 0x48, 'create': 0x44, 'delete': 0x46,
          'mib_upload': 0x4d, 'mib_upload_next': 0x4e, 'mib_reset': 0x4f}


def compare(command, profile):
    records = profile['requests']
    plan, issues = check_sequence(profile)
    if len(plan['sequence']) != len(records):
        raise AssertionError("Unexpected number of planned requests")
    stream = ''.join(f"{int(r['format']=='extended')} {OPCODE[r['operation']]} "
                     f"{r['class']} {r['instance']} {int(r['mask'], 16)}\n" for r in records)
    lines = subprocess.check_output([*command, '--sequence'], text=True, input=stream, timeout=20).splitlines()
    if len(lines) != len(records):
        raise AssertionError('Unexpected number of replies')
    changes = sync = refused = 0
    assigned = False
    last_dynamic = []
    for expected, line in zip(plan['sequence'], lines):
        op = expected['operation']
        code, actual_sync, maps, count, entity, instance, mask, iw, ctp, gal = map(int, line.split())
        valid = (mask != 0) if op == 'mib_upload_next' else code == 0
        if valid != expected['consistent']:
            raise AssertionError((expected, line))
        if expected['dynamic_classes'] != [key for key, v in ((266, iw), (268, ctp), (272, gal)) if v]:
            raise AssertionError("Unexpected dynamic classes")
        if valid and op == 'mib_upload':
            if count != expected['lines']:
                raise AssertionError('Unexpected upload count')
        elif valid and op == 'mib_upload_next':
            row = expected['line']
            if (entity, instance, mask) != (row['class'], row['instance'], int(row['mask'], 16)):
                raise AssertionError('Unexpected upload row')
        elif valid and op == 'mib_reset':
            # Reset commits only if something was configured.
            if assigned or last_dynamic:
                changes += 1
            assigned = False
            sync = 0
        elif valid and (op in ('create', 'delete') or (op == 'set' and not assigned)):
            if op == 'set':
                if expected['class'] != 262:
                    raise AssertionError("Unexpected OMCI class")
                assigned = True
            changes += 1
            sync = sync + 1 if sync < 255 else 1
        last_dynamic = expected['dynamic_classes']
        refused += not valid
        if (actual_sync, maps) != (sync, changes):
            raise AssertionError((expected, line))
    if refused != len(issues):
        raise AssertionError('Unexpected number of refused requests')
    return refused, sync, changes


def verify(command):
    short, full = [json.loads((EXAMPLES/f'omci-{name}.json').read_bytes())
                   for name in ('profile', 'sequence')]
    if compare(command, short) != (0, 4, 4):
        raise AssertionError('Unexpected short sequence result')
    if compare(command, full) != (0, 0, 8):
        raise AssertionError('Unexpected full sequence result')
    rows = full['requests']
    setup = rows[17:21]
    create = setup[1:]
    delete = rows[37:40]
    reset = rows[40]
    if [r['class'] for r in create] != [268, 272, 266]:
        raise AssertionError("Unexpected creation order")
    if [r['class'] for r in delete] != [266, 272, 268]:
        raise AssertionError("Unexpected deletion order")
    # Every create order and every delete order separately. Always
    # start the deletion scenario with a complete, valid service.
    cases = []
    for order in permutations(create):
        cases += [*order, reset]
    for order in permutations(delete):
        cases += [*setup, *order, reset]
    refused, sync, _ = compare(command, dict(full, requests=cases))
    if refused != 10 or sync != 0:
        raise AssertionError(refused)

    upload, next_row = rows[:2]
    ext_upload, ext_next = rows[25:27]
    # Snapshots must not follow changing live objects. Check missing
    # Upload, wrong format, one past end, duplicate, Reset and stale Get.
    trial = [next_row, upload, ext_next, *setup, *([next_row] * 11), ext_upload, *delete,
             *([ext_next] * 12), rows[21], *create, *create, reset, ext_next, rows[21]]
    refused, sync, _ = compare(command, dict(full, requests=trial))
    if refused != 10 or sync != 0:
        raise AssertionError(refused)
    print('OMCI sequence: 13 + 42 requests, 12 orderings, frozen snapshots, 20 refusals, all retries checked.')
