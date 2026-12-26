"""Timed GEM readback. The engine is a third observation, independent of both policies."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import zipfile
import zlib

import queue_profile
from queue_profile import offline
from bench_records import fields

TIMES = ('start', 'first', 'last', 'end')
SESSION = ('epoch', 'revision', 'generation')
IDS = ('onu_id', 'alloc_id', 'gem')
SIDS = ('sid_rx', 'sid_tx')
KEYS = (*TIMES, *SESSION, *IDS, *SIDS, 'encrypted')
LINE = re.compile('gemwindow=v1' + ''.join(' ' + k + r'=(0|[1-9][0-9]{0,19})' for k in KEYS))
CAUSES = ('supply', 'isolation', 'watchdog')


def parse(line):
    match = LINE.fullmatch(line) if type(line) is str else None
    if not match:
        raise ValueError('GEM engine reading incomplete or invalid')
    data = dict(zip(KEYS, map(int, match.groups()), strict=True))
    if (any(not 0 < data[k] < 1 << 64 for k in (*TIMES, 'epoch')) or
            any(not 0 < data[k] < 1 << 32 for k in ('revision', 'generation')) or
            any(data[k] > offline.RANGES[k][1] for k in IDS) or
            any(data[k] > 127 for k in SIDS) or data['encrypted'] > 1 or
            not data['start'] <= data['first'] <= data['last'] <= data['end']):
        raise ValueError('Invalid GEM engine time, session or route')
    return data


def compare(data, session, binding, route, limit):
    issues = []
    if data['end'] - data['start'] >= limit:
        issues.append('GEM reading deadline exceeded')
    for group, keys in ((session, SESSION), (binding, IDS), (route, SIDS)):
        for k in keys:
            if data[k] != group[k]:
                issues.append(f'GEM engine · {k} does not match')
    if bool(data['encrypted']) != binding['encrypted']:
        issues.append('GEM engine encryption state does not match')
    return issues


def lines(output):
    return [row for row in output.splitlines() if row.startswith(b'gemwindow=')]


def guest_route(crc, *, table=None, plan=None):
    if table is None:
        # The virtual board has the same routes with every image.
        table = dict(queue_profile.load(queue_profile.GUEST), crc32=crc)
    if plan is None:
        plan = dict(queue_profile.load(Path(__file__).resolve().parents[1]/'examples/olt-profile.json'), crc32=crc)
    if any(doc.get('source') != 'simulation' or doc.get('crc32') != crc for doc in (table, plan)):
        raise ValueError('The virtual route requires the simulated table and profile of the same image')
    # Recovered grants allow only tagged VLAN 600, unlike the first traffic round.
    recovered = dict(plan['service'], untagged=False, vlans=[600])
    choice = queue_profile.select(table, crc, recovered, False)
    return table['routes'][choice['route'] - 1]


def guest(rows, trials, traffic, route, *, samples=None):
    """The unsuspended guest uses one boot for outage, engine and traffic times."""
    if len(rows) != 3:
        raise ValueError('The three recoveries with a GEM engine reading are missing')
    paths = offline.traffic_report.decode(traffic)
    changes = [(a, b) for a, b in zip(paths, paths[1:]) if a['fault'] in CAUSES]
    if ([a['fault'] for a, b in changes] != list(CAUSES) or
            [t['reason'] for t in trials] != ['signal', *CAUSES]):
        raise ValueError('The three recoveries with a GEM engine reading are missing')
    report = []
    for raw, trial, (previous, path) in zip(rows, trials[1:], changes, strict=True):
        after = trial['after']
        session, binding = offline.parse_binding(after['onu'].encode('ascii'))
        data = parse(raw)
        if (trial['reason'] != previous['fault'] or trial['before']['onu'] != previous['binding'] or
                after['onu'] != path['binding'] or trial['during']['onu'] != 'binding=unavailable' or
                not previous['closed'] < data['start'] <= data['end'] < path['ready'] or
                any(binding[k] != route[k] for k in ('tcont', 'queue_us', 'queue_ds', 'untagged', 'vlans')) or
                offline.differences(offline.normalize(after['olt']), binding) or
                compare(data, session, binding, route, 5_000_000_000)):
            raise ValueError('GEM engine outside the binding or the recovery interval')
        report.append(dict(reason=trial['reason'], withdrawal_ns=previous['closed'],
                           engine=raw, traffic_ns=path['ready']))
        if samples is not None:
            samples.append(data)
    return report


def export(output, crc, trials, traffic, route):
    readings = [raw.decode('ascii') for raw in lines(output)]
    windows = guest(readings, trials, json.loads(traffic, object_pairs_hook=offline.unique), route)
    doc = dict(format='gem-qemu-v1', source='simulation', crc32=crc,
               traffic_sha256=hashlib.sha256(traffic).hexdigest(), recoveries=windows)
    return (json.dumps(doc, indent=2) + '\n').encode('ascii')


def verify(raw, crc, traffic, series, route):
    """Rebuild the same three comparisons without trusting the exported boundaries."""
    doc = json.loads(raw, object_pairs_hook=offline.unique)
    fields(doc, ('format', 'source', 'crc32', 'traffic_sha256', 'recoveries'))
    windows = doc['recoveries']
    if (doc['format'] != 'gem-qemu-v1' or doc['source'] != 'simulation' or doc['crc32'] != crc or
            doc['traffic_sha256'] != hashlib.sha256(traffic).hexdigest() or
            type(windows) is not list or len(windows) != 3):
        raise ValueError('GEM export does not match the traffic of the same run')
    for w in windows:
        fields(w, ('reason', 'withdrawal_ns', 'engine', 'traffic_ns'))
        if any(type(w[k]) is not int for k in ('withdrawal_ns', 'traffic_ns')):
            raise ValueError('Invalid recovery time')
    trials = []
    try:
        summary, errors = offline.compare_traffic(traffic, crc, series)
        _, issues = offline.qemu_series(series, crc, captures=trials)
    except (OSError, RuntimeError, zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('Unreadable GEM series') from exc
    if errors or issues or not summary['series_checked']:
        raise ValueError('GEM series does not match the four recoveries')
    samples = []
    expected = guest([w['engine'] for w in windows], trials,
                     json.loads(traffic, object_pairs_hook=offline.unique), route, samples=samples)
    if expected != windows:
        raise ValueError('Recovery limits differ from the traffic')
    return samples


def main():
    parser = argparse.ArgumentParser(description='Check three QEMU GEM engine readings against the traffic.')
    parser.add_argument('record', type=Path)
    parser.add_argument('--traffic', type=Path, required=True)
    parser.add_argument('--qemu-series', type=Path, required=True)
    args = parser.parse_args()
    try:
        crc = offline.report()['crc32']
        samples = verify(offline.read_local(args.record), crc, offline.read_local(args.traffic),
                         offline.read_local(args.qemu_series), guest_route(crc))
    except (OSError, ValueError, KeyError, IndexError, RuntimeError, RecursionError):
        parser.error('Engine record, traffic or recoveries missing or not matching')
    result = dict(source='simulation', crc32=crc, physical_trial=False, recoveries=[
        dict(reason=cause, generation=row['generation'], duration_ns=row['end'] - row['start'],
             encrypted=bool(row['encrypted'])) for cause, row in zip(CAUSES, samples, strict=True)])
    print(json.dumps(result, indent=2))


if __name__ == '__main__':
    main()
