"""Read-only cross-check of scheduler selectors, a queue cycle and its binding."""
import argparse
import json
from pathlib import Path
import re
import sys

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))
import offline
from bench_records import fields, header
from queue_routes import LIMITS, number, table_tconts

# Format v1 records the table of image 21d1b9a1, whose driver took the whole
# two-bit field. The chip has downstream queues 0 to 2, which v2 enforces.
SELECTORS = {'local_us': 31, 'selector_ds': 3, 'idle_us': 127, 'idle_ds': 3}
DOWNSTREAM = {'v1': 3, 'v2': 2}
KEY = tuple(k for k in LIMITS if k not in ('slot', 'traffic'))
GUEST = HERE.parents[1]/'tests/vm/queue-profile.json'


def load(path):
    return json.loads(offline.read_local(path), object_pairs_hook=offline.unique)


def route_key(row):
    return (*(row[k] for k in KEY), row['untagged'], tuple(row['vlans']))


def _route_index(profile, crc, tcont, tconts=None):
    """Check every selector and route before a queue cycle is available."""
    keys = ('crc32', 'sid_omcc', 'slot_omcc', 'routes')
    if type(profile) is dict and 'tcont_range' in profile:
        keys += ('tcont_range',)
    header(profile, keys, tuple(DOWNSTREAM))
    last = DOWNSTREAM[profile['format']]
    limits = {**LIMITS, **SELECTORS, 'selector_ds': last, 'idle_ds': last}
    if not isinstance(crc, str) or not re.fullmatch('[0-9a-f]{8}', crc) or profile['crc32'] != crc:
        raise ValueError('The image does not match')
    number(profile['sid_omcc'], 127)
    number(profile['slot_omcc'], 31)
    tconts = table_tconts(profile, tcont, tconts)
    routes = profile['routes']
    if type(routes) is not list or not routes:
        raise ValueError('Selector table empty')
    upstream, downstream, slots = {}, {}, {}
    selected = {}
    for i, p in enumerate(routes, 1):
        fields(p, (*LIMITS, 'untagged', 'vlans', *SELECTORS))
        for key, limit in limits.items():
            number(p[key], limit)
        vids = p['vlans']
        if (type(p['untagged']) is not bool or type(vids) is not list or
                not (p['untagged'] or vids) or len(vids) > 17 or
                any(type(v) is not int or not 1 <= v <= 4083 for v in vids) or
                vids != sorted(set(vids))):
            raise ValueError(f'Invalid Ethernet service in route {i}')
        if (p['tcont'] not in tconts or p['traffic'] not in (2, 3, 18, 19) or
                profile['sid_omcc'] in (p['sid_rx'], p['sid_tx'])):
            raise ValueError(f'T-CONT, traffic or SID does not match in route {i}')
        key = route_key(p)
        if key in selected:
            raise ValueError(f'Ambiguous selection in route {i}')
        queue = 32 * (p['slot'] // 8) + p['local_us']
        if queue == 127:
            raise ValueError(f'Special queue 127 in route {i}')
        if slots.setdefault(queue, p['slot']) != p['slot']:
            raise ValueError(f'Upstream queue assigned to two T-CONTs in route {i}')
        if (upstream.setdefault(p['sid_tx'], p['idle_us']) != p['idle_us'] or
                downstream.setdefault(p['sid_rx'], p['idle_ds']) != p['idle_ds']):
            raise ValueError(f'Idle does not match between routes in pair {i}')
        selected[key] = dict(route=i, physical_queue_us=queue, selector_ds=p['selector_ds'])
    return selected, tconts


def validate_table(profile, crc, tcont, *, tconts=None):
    index, _ = _route_index(profile, crc, tcont, tconts)
    return list(index.values())


def select(profile, crc, request, implicit, *, tconts=None):
    """The offer supplies the key. Slot and traffic type are outputs of selection."""
    index, _ = _route_index(profile, crc, request['tcont'], tconts)
    selected = index.get(route_key(request))
    if selected is None:
        raise ValueError('No route for the requested combination of queues, SIDs and VLANs')
    route = profile['routes'][selected['route'] - 1]
    if (route['slot'] == profile['slot_omcc']) != implicit:
        raise ValueError('OMCC slot does not match the Alloc-ID rule')
    return dict(selected, slot=route['slot'], traffic=route['traffic'])


def check(profile, record, crc, binding, *, tconts=None):
    """Require the same full, ordered route table, including unused entries."""
    index, tconts = _route_index(profile, crc, binding[1]['tcont'], tconts)
    selected = list(index.values())
    if type(record) is not dict or record.get('format') != 'v3':
        raise ValueError('The v3 queue cycle is missing')
    cycle, issues = offline.check_queues(record, crc, *binding, tconts=tconts)
    if issues or not cycle['drain_checked'] or binding[1]['state'] != 5:
        raise ValueError('Cycle or binding in O5 not confirmed')
    if any(profile[k] != record[k] for k in ('source', 'sid_omcc', 'slot_omcc')):
        raise ValueError('Management source or reservation does not match')
    if len(selected) != cycle['routes']:
        raise ValueError('Wrong number of selector pairs')
    for i, (p, route) in enumerate(zip(profile['routes'], record['routes'], strict=True), 1):
        if any(p[key] != val for key, val in route.items()):
            raise ValueError(f'Route {i} differs from the queue table')
    return dict(crc32=crc, source=profile['source'], generation=binding[0]['generation'],
                active_route=cycle['route'], selectors=selected, physical_trial=False)


def verify_queue_window(trace, binding, paths):
    """All three paths of the first grant share the guest monotonic clock."""
    rows = trace['readings']
    if len(rows) != 6 or len(paths) < 4:
        raise ValueError('Queues · incomplete capture')
    opened, stopped = rows[3]['ns'], rows[5]['ns']
    for path in paths[:3]:
        if (path['binding'] != binding or not opened < path['ready'] < stopped or not path['dns']
                or any(not path['ready'] < stamp < stopped for stamp, _ in path['dns'])):
            raise ValueError('Queues · traffic outside the interval of the first binding')
    if paths[3]['binding'] == binding or stopped >= paths[3]['ready']:
        raise ValueError('Queues · stop after the binding changed')


def main():
    parser = argparse.ArgumentParser(description='Check local queue files without accessing the board.')
    for key in ('profile', 'queues', 'onu'):
        parser.add_argument('--' + key, required=True, type=Path)
    parser.add_argument('--crc32', help='Expected CRC. By default, check the local image.')
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32'] if args.crc32 is None else args.crc32
        result = check(load(args.profile), load(args.queues), crc,
                       offline.parse_binding(offline.read_local(args.onu)))
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2, ensure_ascii=False))


if __name__ == '__main__':
    main()
