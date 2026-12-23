"""Compare the PC sequence planner to the compiled handler on fixed data."""
from itertools import permutations
import json
from pathlib import Path
import subprocess
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
from omci_profile import check_sequence

OPCODE = {'get': 0x49, 'set': 0x48, 'create': 0x44, 'delete': 0x46,
          'mib_upload': 0x4d, 'mib_upload_next': 0x4e, 'mib_reset': 0x4f}


def compare(command, profile):
    records = profile['solicitacoes']
    plan, issues = check_sequence(profile)
    assert len(plan['sequencia']) == len(records)
    stream = ''.join(f"{int(r['formato']=='estendido')} {OPCODE[r['operacao']]} "
                     f"{r['classe']} {r['instancia']} {int(r['mascara'], 16)}\n" for r in records)
    lines = subprocess.check_output([*command, '--sequence'], text=True, input=stream, timeout=20).splitlines()
    assert len(lines) == len(records)
    changes = sync = refused = 0
    assigned = False
    last_dynamic = []
    for expected, line in zip(plan['sequencia'], lines):
        op = expected['operacao']
        code, actual_sync, maps, count, entity, instance, mask, iw, ctp, gal = map(int, line.split())
        valid = (mask != 0) if op == 'mib_upload_next' else code == 0
        assert valid == expected['coerente'], (expected, line)
        assert expected['classes_dinamicas'] == [key for key, v in ((266, iw), (268, ctp), (272, gal)) if v]
        if valid and op == 'mib_upload':
            assert count == expected['linhas']
        elif valid and op == 'mib_upload_next':
            row = expected['linha']
            assert (entity, instance, mask) == (row['classe'], row['instancia'], int(row['mascara'], 16))
        elif valid and op == 'mib_reset':
            # Reset commits only if something was configured.
            if assigned or last_dynamic:
                changes += 1
            assigned = False
            sync = 0
        elif valid and (op in ('create', 'delete') or (op == 'set' and not assigned)):
            if op == 'set':
                assert expected['classe'] == 262
                assigned = True
            changes += 1
            sync = sync + 1 if sync < 255 else 1
        last_dynamic = expected['classes_dinamicas']
        refused += not valid
        assert (actual_sync, maps) == (sync, changes), (expected, line)
    assert refused == len(issues)
    return refused, sync, changes


def verify(command):
    short, full = [json.loads((HERE/f'exemplo-{name}-omci.json').read_bytes())
                   for name in ('perfil', 'sequencia')]
    assert compare(command, short) == (0, 4, 4)
    assert compare(command, full) == (0, 0, 8)
    rows = full['solicitacoes']
    setup = rows[17:21]
    create = setup[1:]
    delete = rows[37:40]
    reset = rows[40]
    assert [r['classe'] for r in create] == [268, 272, 266]
    assert [r['classe'] for r in delete] == [266, 272, 268]
    # Every create order and every delete order separately. Always
    # start the deletion scenario with a complete, valid service.
    cases = []
    for order in permutations(create):
        cases += [*order, reset]
    for order in permutations(delete):
        cases += [*setup, *order, reset]
    refused, sync, _ = compare(command, dict(full, solicitacoes=cases))
    assert refused == 10 and sync == 0, refused

    upload, next_row = rows[:2]
    ext_upload, ext_next = rows[25:27]
    # Snapshots must not follow changing live objects. Check missing
    # Upload, wrong format, one past end, duplicate, Reset and stale Get.
    trial = [next_row, upload, ext_next, *setup, *([next_row] * 11), ext_upload, *delete,
             *([ext_next] * 12), rows[21], *create, *create, reset, ext_next, rows[21]]
    refused, sync, _ = compare(command, dict(full, solicitacoes=trial))
    assert refused == 10 and sync == 0, refused
    print('OMCI sequence: 13 + 42 requests, 12 orderings, frozen snapshots, 20 refusals, all retries checked.')
