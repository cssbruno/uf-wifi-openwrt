"""Compare the PC sequence planner to the compiled handler on fixed data."""
from itertools import permutations, product
import json
from pathlib import Path
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from common import EXAMPLES, GPON
HERE = GPON
from omci_profile import BRIDGE, ROUTER, check_sequence

OPCODE = {'get': 0x49, 'set': 0x48, 'create': 0x44, 'delete': 0x46,
          'get_all_alarms': 0x4b, 'get_all_alarms_next': 0x4c, 'synchronize_time': 0x58,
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
        elif valid and op in ('create', 'delete', 'set'):
            changes += op != 'set' or not assigned
            if op == 'set':
                if expected['class'] != 262:
                    raise AssertionError("Unexpected OMCI class")
                assigned = True
            sync = sync + 1 if sync < 255 else 1
        last_dynamic = expected['dynamic_classes']
        refused += not valid
        if (actual_sync, maps) != (sync, changes):
            raise AssertionError((expected, line))
    if refused != len(issues):
        raise AssertionError('Unexpected number of refused requests')
    return refused, sync, changes


def subscriber_profile(multi, router, fmt, count):
    """The transactions in subscriber_inventory, omitting value-only Sets."""
    queues = [*range(32768, 32768 + (48 if multi else 4)), 1, 2]
    requests = []

    def request(cls, instance, op='create', mask='0000', **pointers):
        requests.append({'class': cls, 'instance': instance, 'operation': op,
                         'mask': mask, 'format': fmt, **pointers})

    if multi:
        for key in [(45, 1), (47, 1), (47, 2), (171, 1), (171, 2)]:
            request(*key)
        request(268, 1, direction='downstream')
        request(272, 1)
        request(281, 1, ctp=1, gal=1)
        request(47, 65535)
        request(47, 0)
        request(47, 0, 'delete')
        request(272, 5)
        for i in (0, 1):
            request(268, 32+i)
            request(130, 64+i)
            request(47, 3+i)
            request(84, 3+i)
            request(266, 48+i, ctp=32+i, gal=5)
        if router:
            for key in [(280, 4), (309, 5), (310, 5), (311, 5)]:
                request(*key)
    else:
        queues.append(3)
        for key in [(268, 7), (272, 9), (266, 8), (45, 1), (47, 1), (47, 2), (171, 1)]:
            request(*key)
    for key in [(273, 7), (274, 7), (312, 32769 if multi else 1),
                (321, 1), (322, 2), (341, 32 if multi else 7)]:
        request(*key)
    request(2, 0, 'mib_upload')
    request(171, 1, 'delete')
    request(321, 1, 'delete')
    for _ in range(count):
        request(2, 0, 'mib_upload_next')
    sub = dict(ethernet=257, veip=1537, tconts=6 if multi else 0, queues=queues, router=router)
    return dict(omci_profile='v1', inventory='extended', subscriber=sub, tcont=32769,
                capabilities=['fec_pm', 'gem_pm', 'downstream_pm', 'upstream_pm',
                              'ani_rx_power', 'ani_tx_power'],
                ctp=32 if multi else 7, gal=5 if multi else 9, iw=48 if multi else 8, requests=requests)


def verify_catalog(command, router):
    """Compare each Get Next payload with the two lists predicted for this owner."""
    meters = ('fec_pm', 'gem_pm', 'downstream_pm', 'upstream_pm')
    features = ('ani_test', 'ani_rx_power', 'ani_tx_power', 'software_download',
                'activate_software', 'commit_software', 'reboot')
    # Bit 7 simulates an owner without the TX completion callback.
    options = [(pm, 0) for pm in range(16)] + [(0, 1 << i) for i in range(7)] + [(15, 127), (15, 255)]
    cases = [(ports, count, extended, ext, pm, flags)
             for ports in range(4) for count in ((0, 2) if ports else (0,))
             for extended, ext in ((0, 0), (1, 0), (1, 1)) for pm, flags in options]
    stream = ''.join(' '.join(map(str, case)) + '\n' for case in cases)
    lines = subprocess.check_output([*command, '--catalog'], input=stream, text=True, timeout=30).splitlines()
    if len(lines) != len(cases):
        raise AssertionError(('Incomplete OMCI catalogs', len(lines), len(cases)))
    for case, line in zip(cases, lines):
        ports, count, extended, ext, pm, flags = case
        caps = [name for i, name in enumerate(meters) if pm & (1 << i)]
        if flags & 128:
            flags &= ~(16 | 64)
        caps.extend(name for i, name in enumerate(features) if flags & (1 << i))
        get = {'format': 'extended' if ext else 'basic', 'class': 287,
               'instance': 0, 'operation': 'get', 'mask': 'c000'}
        sizes = dict(zip(('8000', '4000'), map(int, line.split()[:2])))
        requests = [get]
        for mask, size in sizes.items():
            requests.extend(dict(get, operation='get_next', mask=mask)
                            for _ in range(0, size, 1966 if ext else 29))
        profile = dict(omci_profile='v1', inventory='extended' if extended else 'basic',
                       tcont=32769, ctp=None, iw=None, gal=None, capabilities=caps, requests=requests)
        if ports:
            profile['subscriber'] = dict(ethernet=257 if ports & 1 else 0, veip=1537 if ports & 2 else 0,
                                         tconts=count, queues=list(range(32768, 32772)), router=router)
        plan, issues = check_sequence(profile)
        if issues or sizes != plan['sequence'][0]['table_sizes']:
            raise AssertionError((case, issues, sizes, plan['sequence'][0]))
        tables = {'8000': b''.join(cls.to_bytes(2, 'big') for cls in plan['catalog']['classes']),
                  '4000': bytes(plan['catalog']['messages'])}
        expected = []
        for step in plan['sequence'][1:]:
            part = step['fragment']
            start = part['offset']
            expected.append(tables[step['mask']][start:start + part['size']].hex())
        if line.split()[2:] != expected:
            raise AssertionError((case, line, expected))
    print('OMCI capability catalogs matched:', len(cases))


def verify_alarms(command):
    """Compare frozen ANI-G, FEC and Ethernet alarms, including empty replies."""
    cases = list(product(range(2), range(2), range(2), range(2), range(2),
                         (0, 1, 2, 3, 4, 65535), (0, 59999, 60000, 60001)))
    stream = ''.join(' '.join(map(str, case)) + '\n' for case in cases)
    lines = subprocess.check_output([*command, '--alarms'], input=stream, text=True, timeout=30).splitlines()
    if len(lines) != len(cases):
        raise AssertionError(('Missing alarm replies', len(lines), len(cases)))
    formats = ('basic', 'extended')
    for case, line in zip(cases, lines):
        ext, next_ext, arc, mode, ethernet, index, delay = case
        targets = [] if arc and mode else [(263, 1), (312, 1)]
        monitors = [(312, 1)]
        caps = ['ani_rx_power', 'fec_pm']
        if ethernet:
            monitors.extend([(322, 3), (321, 3)])
            targets.extend(monitors[1:])
            caps.extend(['upstream_pm', 'downstream_pm'])
        count = len(targets)
        wire = tuple(map(int, line.split()))

        def request(cls, instance, op, mask='0000', **extra):
            return {'class': cls, 'instance': instance, 'format': formats[ext], 'operation': op,
                    'mask': mask, **extra}

        rows = [request(45, 1, 'create'), request(47, 3, 'create')] if ethernet else []
        rows.append(request(273, 7, 'create'))
        rows.extend(request(cls, i, 'create') for cls, i in monitors)
        rows.append(request(263, 1, 'set', '01a0'))
        rows.append(request(2, 0, 'get_all_alarms', alarm_mode=mode, alarm_count=wire[0], ani_arc=arc))
        rows.extend(request(cls, i, 'delete') for cls, i in monitors)
        rows.append(request(263, 1, 'set', '0020'))
        rows.append(request(2, 0, 'get_all_alarms_next', format=formats[next_ext], sequence=index, elapsed_ms=delay))
        if wire[2]:
            rows[-1].update(alarm_class=wire[2], alarm_instance=wire[3])
        profile = dict(omci_profile='v1', inventory='extended', capabilities=caps,
                       subscriber=dict(ethernet=257, veip=1537, tconts=0, queues=[32768, 32769, 32770, 32771, 1, 2, 3]),
                       tcont=32769, ctp=None, iw=None, gal=None, requests=rows)
        plan, issues = check_sequence(profile)
        if len(issues) != int(ext != next_ext or delay >= 60000):
            raise AssertionError((case, issues))
        audit, = plan['alarm_readings']
        if audit['max_count'] != count or audit['ani_arc'] != arc:
            raise AssertionError((case, audit))
        present = ext == next_ext and delay < 60000 and index < count
        status = plan['sequence'][-1]['alarm_next']['reply']
        if status != ('record' if present else 'empty'):
            raise AssertionError((case, status))
        if present:
            expected = (count, 32, *targets[index], 128)
            records = [{'index': index, 'class': targets[index][0], 'instance': targets[index][1]}]
        else:
            expected = (count, 0 if next_ext else 32, 0, 0, 0)
            records = []
        if wire != expected or audit.get('records', []) != records:
            raise AssertionError((case, line, expected))
    print('OMCI alarm snapshots matched:', len(cases))


def verify_pm_clock(command):
    """Every phase of a 15-minute interval, before and after a MIB Reset."""
    delays = (0, 1, 899999, 900000, 254 * 900000, 255 * 900000, 256 * 900000 + 1, 0xffffffff)
    cases = [(ext, offset, delays[offset % len(delays)]) for ext, offset in product(range(2), range(900))]
    stream = ''.join(f'{ext} {offset} {delay}\n' for ext, offset, delay in cases)
    lines = subprocess.check_output([*command, '--pm-clock'], input=stream, text=True, timeout=45).splitlines()
    if len(lines) != len(cases):
        raise AssertionError(('Missing PM clock replies', len(lines), len(cases)))
    for case, line in zip(cases, lines):
        ext, offset, delay = case
        fmt = 'extended' if ext else 'basic'
        sync = {'class': 256, 'instance': 0, 'format': fmt, 'operation': 'synchronize_time', 'mask': '0000'}
        create = {'class': 312, 'instance': 1, 'format': fmt, 'operation': 'create', 'mask': '0000'}
        get = dict(create, operation='get', mask='8000')
        rows = [dict(sync, pm_offset_s=offset), dict(create, elapsed_ms=900000 - offset * 1000 - 1), get,
                dict(get, operation='get_current_data', elapsed_ms=1),
                dict(sync, operation='mib_reset', **{'class': 2}), dict(create, elapsed_ms=delay),
                dict(get, mask='a000')]
        profile = dict(omci_profile='v1', inventory='extended', capabilities=['fec_pm'],
                       tcont=32769, ctp=None, iw=None, gal=None, requests=rows)
        plan, issues = check_sequence(profile)
        if issues:
            raise AssertionError((case, issues))
        clocks = [s['pm_clock'] for s in plan['sequence'] if 'pm_clock' in s]
        expected = [clocks[0]['remaining_ms']]
        for clock in clocks[1:]:
            expected.extend((clock['interval'], clock['remaining_ms']))
        if list(map(int, line.split())) != expected or plan['pm_clock'] != clocks[-1]:
            raise AssertionError((case, line, expected))
    print('OMCI PM clock sequences matched:', len(cases))


def verify_subscriber(command):
    lines = subprocess.check_output([*command, '--subscriber'], text=True, timeout=30).splitlines()
    classes, uploads = {}, {}
    for line in lines:
        kind, *fields = line.split()
        a, b, c, *rest = map(int, fields)
        if kind == 'class':
            classes[a] = b, c, rest[0], tuple(rest[1:])
        elif kind == 'upload':
            key = a, b
            uploads[key] = c, []
        elif kind == 'row':
            uploads[key][1].append((a, b, c))
        else:
            raise AssertionError(line)
    router = 280 in classes
    verify_catalog(command, router)
    matrix = {**BRIDGE, **(ROUTER if router else {281: ROUTER[281]})}
    if classes != {cls: (known, create, write, widths + (0,) * (16 - len(widths)))
                   for cls, (known, create, write, widths) in matrix.items()}:
        raise AssertionError('Subscriber attribute matrix differs from the driver')
    if set(uploads) != {(multi, ext) for multi in (0, 1) for ext in (0, 1)}:
        raise AssertionError('Missing subscriber upload')
    for (multi, ext), (count, actual) in uploads.items():
        profile = subscriber_profile(multi, router, 'extended' if ext else 'basic', count)
        plan, issues = check_sequence(profile)
        if issues or plan['mib_readings'][0]['lines'] != count or len(actual) != count:
            raise AssertionError((issues, plan['mib_readings'], count))
        for entry, row in zip(plan['sequence'][-count:], actual):
            expected = entry['line']
            if row != (expected['class'], expected['instance'], int(expected['mask'], 16)):
                raise AssertionError((multi, ext, expected, row))
    print('Subscriber MIB rows matched:', sum(n for n, _ in uploads.values()))


def verify(command):
    verify_subscriber(command)
    verify_alarms(command)
    verify_pm_clock(command)
    short, full = [json.loads((EXAMPLES/f'omci-{name}.json').read_bytes())
                   for name in ('profile', 'sequence')]
    if compare(command, short) != (0, 4, 4):
        raise AssertionError('Unexpected short sequence result')
    if compare(command, full) != (0, 0, 8):
        raise AssertionError('Unexpected full sequence result')
    rows = full['requests']
    setup = rows[17:21]
    commands = [dict(rows[0], format=fmt, operation=op, **{'class': cls})
                for fmt in ('basic', 'extended')
                for op, cls in (('get_all_alarms', 2), ('get_all_alarms_next', 2),
                                ('synchronize_time', 256))]
    if compare(command, dict(full, requests=[setup[0], *commands, setup[0]])) != (0, 2, 1):
        raise AssertionError('Repeated Set must advance sync without reprogramming the path')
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
