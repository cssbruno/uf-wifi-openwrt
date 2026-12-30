"""Check a single scheduler observation or the lifetime of a reservation.

Only the kernel owns the live route table. These records cannot activate
hardware or supply configuration to an ONU.
"""
from itertools import islice

from bench_records import fields, header, hex_code


LIMITS = {
    'tcont': 65535, 'ctp': 65535, 'queue_us': 65535, 'queue_ds': 65535,
    'descriptor_us': 65535, 'descriptor_ds': 65535, 'sid_rx': 127, 'sid_tx': 127,
    'slot': 31, 'traffic': 31,
}
SESSION = {'epoch': (1 << 64) - 1, 'revision': (1 << 32) - 1, 'generation': (1 << 32) - 1}
ASSIGNMENT = {'onu_id': 253, 'alloc_id': 4095, 'gem': 4095}
REQUEST = ('ctp', 'descriptor_us', 'descriptor_ds', 'sid_rx', 'sid_tx')
PHASES = ('reservation', 'programming', 'check', 'publication', 'supervision', 'stop')
IDLE = ('rx_idle', 'tx_idle')


def number(value, limit, low=0):
    if type(value) is not int or not low <= value <= limit:
        raise ValueError('Invalid numeric field in the queues')


def table_tconts(record, active, inventory=None):
    """Use the attached inventory, or an explicit range for standalone captures."""
    number(active, 65534)
    if 'tcont_range' in record:
        declared = record['tcont_range']
        fields(declared, ('first', 'count'))
        first, count = declared['first'], declared['count']
        number(first, 65534)
        number(count, 8, 1)
        if first + count > 65535:
            raise ValueError('Invalid T-CONT range in the queues')
        supplied = range(first, first + count)
        if inventory is not None and supplied != inventory:
            raise ValueError('Queue T-CONT range differs from the inventory')
        inventory = supplied
    if inventory is None:
        # Legacy records only attest the active instance. Never expand the
        # inventory based on an unused route in the table being checked.
        inventory = range(active, active + 1)
    if active not in inventory:
        raise ValueError('Active T-CONT outside the queue inventory')
    return inventory


def check_sample(seen, session, service, slot, enabled, where, issues):
    for name, limit in SESSION.items():
        if seen[name] is not None:
            number(seen[name], limit, 1)
        if seen[name] != session[name]:
            issues.append(f'{where} · {name} missing or from another session')
    for name, limit in LIMITS.items():
        if seen[name] is not None:
            number(seen[name], limit)
        else:
            issues.append(f'{where} · {name} not confirmed')
    for name in ('rx_active', 'tx_active'):
        if seen[name] is not None and type(seen[name]) is not bool:
            raise ValueError('Invalid queue state')
        if seen[name] is not enabled:
            state = 'open' if enabled else 'closed'
            issues.append(f'{where} · {name} without confirmation of direction {state}')
    for name in ('tcont', 'queue_us', 'queue_ds'):
        if seen[name] != service[name]:
            issues.append(f'{where} · {name} differs from the OMCI binding')
    if (seen['slot'] is not None and
            (seen['slot'] == slot) != (service['alloc_id'] == service['onu_id'])):
        issues.append(f'{where} · Management slot does not match the Alloc-ID')


def check_cycle(record, session, service, result, issues):
    # Select using the request and binding alone. An observation of a
    # different, otherwise legal SID pair must not choose its own route.
    offer = record['offer']
    fields(offer, (*SESSION, *ASSIGNMENT, *REQUEST))
    for name, limit in {**SESSION, **ASSIGNMENT, **{k: LIMITS[k] for k in REQUEST}}.items():
        if offer[name] is None:
            issues.append(f'Offer · {name} not confirmed')
            continue
        number(offer[name], limit, int(name in SESSION))
        if name not in REQUEST and offer[name] != (session if name in SESSION else service)[name]:
            issues.append(f'Offer · {name} differs from the binding')
    keys = ('tcont', 'queue_us', 'queue_ds', 'untagged', 'vlans')
    candidates = (i for i, row in enumerate(record['routes'], 1)
               if all(row[k] == offer[k] for k in REQUEST) and all(row[k] == service[k] for k in keys))
    matches = list(islice(candidates, 2))
    route = None
    if len(matches) == 1:
        route = record['routes'][matches[0] - 1]
    else:
        issues.append('Offer · No single route for both directions and the VLANs')

    samples = record['readings']
    if type(samples) is not list:
        raise ValueError('List of readings missing')
    previous = None
    audits = 0
    ordered = len(samples) >= len(PHASES)
    idle = IDLE if record['format'] == 'v3' else ()
    for i, seen in enumerate(samples, 1):
        fields(seen, ('phase', 'ns', *SESSION, *LIMITS, 'rx_active', 'tx_active', *idle))
        phase = seen['phase']
        if phase not in PHASES:
            raise ValueError('Invalid queue phase')
        # The four start-up phases and final stop surround one or more audits.
        expected = PHASES[i-1] if i <= 4 else ('stop' if i == len(samples) else 'supervision')
        if phase != expected:
            ordered = False
        if phase == 'supervision':
            audits += 1
        where = f'Queues · {i} · {phase}'
        stamp = seen['ns']
        if stamp is None:
            issues.append(f'{where} · Instant missing')
        else:
            number(stamp, (1 << 64) - 1)
            if previous is not None and stamp <= previous:
                issues.append(f'{where} · Instant repeated or out of order')
            previous = stamp
        live = phase in ('publication', 'supervision')
        check_sample(seen, session, service, record['slot_omcc'], live, where, issues)
        for name in idle:
            if seen[name] is None:
                issues.append(f'{where} · {name} not confirmed')
            elif type(seen[name]) is not bool:
                raise ValueError('Invalid queue activity flag')
            elif not live and not seen[name]:
                issues.append(f'{where} · {name} shows pending work with admission closed')
        if route is not None:
            for name in (*REQUEST, 'slot', 'traffic'):
                if seen[name] != route[name]:
                    issues.append(f'{where} · {name} differs from the requested route')
    if not ordered:
        issues.append('Queues · Incomplete cycle or phases out of order')
    result.update(readings=len(samples), supervisions=audits, cycle_checked=not issues,
                  drain_checked=bool(idle) and not issues)
    if not issues:
        result['route'] = matches[0]


def check_queues(record, crc, session, service, *, tconts=None):
    common = ('crc32', 'sid_omcc', 'slot_omcc', 'routes')
    if type(record) is dict and 'tcont_range' in record:
        common += ('tcont_range',)
    cycle = type(record) is dict and record.get('format') in ('v2', 'v3')
    if cycle:
        fields(record, ('source', 'format', *common, 'offer', 'readings'))
        if record['source'] not in ('simulation', 'bench'):
            raise ValueError('Invalid source')
    else:
        header(record, (*common, 'reading'))
    tconts = table_tconts(record, service['tcont'], tconts)
    hex_code(record['crc32'], 8)
    number(record['sid_omcc'], 127)
    number(record['slot_omcc'], 31)
    routes = record['routes']
    if type(routes) is not list or not routes:
        raise ValueError('List of routes missing')
    result = {'source': record['source'], 'routes': len(routes), 'route': None}
    issues = []
    if record['crc32'] != crc:
        issues.append('Queues · image different or missing')
    keys = set()
    for index, route in enumerate(routes, 1):
        fields(route, (*LIMITS, 'untagged', 'vlans'))
        for name, limit in LIMITS.items():
            number(route[name], limit)
        vids = route['vlans']
        if (type(route['untagged']) is not bool or type(vids) is not list or
                any(type(v) is not int or not 1 <= v <= 4094 for v in vids)):
            raise ValueError('Invalid VLAN in the queues')
        if (not (route['untagged'] or vids) or len(vids) > 17 or
                vids != sorted(set(vids)) or any(v >= 4084 for v in vids)):
            issues.append(f'Route {index} · VLAN list not supported by the driver')
        if route['tcont'] not in tconts:
            issues.append(f'Route {index} · T-CONT outside the inventory')
        if route['traffic'] not in (2, 3, 18, 19):
            issues.append(f'Route {index} · Traffic type outside the data path')
        if record['sid_omcc'] in (route['sid_rx'], route['sid_tx']):
            issues.append(f'Route {index} · Flow reserved for management')
        # The decoder and slot are outputs. They cannot disambiguate two
        # otherwise identical inputs to the kernel's uf_queue_select().
        if len(vids) > 17:
            continue
        key = tuple(route[k] for k in LIMITS if k not in ('slot', 'traffic'))
        key += (route['untagged'], tuple(vids))
        if key in keys:
            issues.append(f'Route {index} · Ambiguous selection')
        keys.add(key)

    if cycle:
        check_cycle(record, session, service, result, issues)
        return result, issues
    seen = record['reading']
    if seen is None:
        return result, issues + ['Queues · Independent reading missing']
    fields(seen, (*SESSION, *LIMITS, 'rx_active', 'tx_active'))
    check_sample(seen, session, service, record['slot_omcc'], True, 'Queues', issues)
    matches = [i for i, row in enumerate(routes, 1)
               if all(row[k] == seen[k] for k in LIMITS)
               and all(row[k] == service[k] for k in ('vlans', 'untagged'))]
    if len(matches) != 1:
        issues.append('Queues · No single route for both directions and the VLANs')
    if not issues:
        result['route'] = matches[0]
    return result, issues
