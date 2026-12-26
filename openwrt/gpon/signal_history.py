"""Correlate the guest LOS interrupt with its own recovery ZIP and IP clock."""
import argparse
import hashlib
import json
from pathlib import Path
import re
import sys
from zipfile import BadZipFile

HERE = Path(__file__).resolve().parent
if str(HERE.parent) not in sys.path:
    sys.path.insert(0, str(HERE.parent))
import offline
import traffic_report

BEFORE = b'Guest verified O5 recovery after LOS, fresh OMCI provisioning and stale DMA rejection.'
AFTER = b'Guest verified selective LOS acknowledgement, optical cutoff and O2 through O5.'
STEPS = ('los', 'ack', 'up', 'down', 'hold', 'off', 'stopped', 'return',
         'o2', 'o3', 'o4', 'o5', 'service')
FRAMES = ('up', 'o2', 'o3', 'o4', 'o5')
NS = rb'([1-9][0-9]{0,18})'
WORD = rb'(0|[1-9][0-9]{0,18})'


def present(output):
    return any(row.startswith((b'opttrace=', b'ot ', AFTER)) for row in output.splitlines())


def capture(output):
    lines = output.splitlines()
    if lines.count(BEFORE) != 1 or lines.count(AFTER) != 1:
        raise ValueError('Incomplete LOS recovery milestones')
    start, end = lines.index(BEFORE) + 1, lines.index(AFTER)
    if end - start != 14 or any(row.startswith((b'opttrace=', b'ot ')) != (start <= i < end)
                                for i, row in enumerate(lines)):
        raise ValueError('Signal loss sequence duplicated or shifted')
    header = re.fullmatch(rb'opttrace=v1 epoch=([1-9][0-9]{0,19}) generation=([1-9][0-9]{0,9})', lines[start])
    if not header:
        raise ValueError('Invalid optical session identification')
    events = []
    for name, line in zip(STEPS, lines[start+1:end], strict=True):
        match = re.fullmatch(b'ot ' + name.encode() + b' ' + NS + (b' ' + WORD) * 3, line)
        if not match:
            raise ValueError('Optical event invalid or out of order')
        ns, value, sampled, frame = map(int, match.groups())
        events.append(dict(event=name, ns=ns, value=value, sample_ns=sampled, superframe=frame))
    return int(header[1]), int(header[2]), events


def references(traffic, series, crc):
    report, errors = offline.compare_traffic(traffic, crc, series)
    if errors or not report['series_checked']:
        raise ValueError('Traffic and recoveries do not match')
    samples = traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
    before, after = samples[5:7]
    old, new = [offline.parse_binding(s['binding'].encode('ascii'))[0] for s in (before, after)]
    if before['fault'] != 'signal' or new != dict(old, epoch=old['epoch']+1, generation=old['generation']+1):
        raise ValueError('Recovery without a new management and data session')
    return dict(crc32=crc, traffic_sha256=hashlib.sha256(traffic).hexdigest(),
                series_sha256=hashlib.sha256(series).hexdigest(),
                epoch=old['epoch'], generation=old['generation'], start_ns=before['start'],
                withdrawal_ns=before['closed'], network_ns=after['ready'])


def compact(data):
    return (json.dumps(data, indent=2) + '\n').encode('ascii')


def verify(raw, crc, *, traffic=None, series=None, console=None):
    """Validate event order, the sampled clock and optional independent inputs."""
    d = json.loads(raw, object_pairs_hook=offline.unique)
    keys = ('format', 'source', 'crc32', 'traffic_sha256', 'series_sha256', 'epoch',
            'generation', 'start_ns', 'withdrawal_ns', 'network_ns', 'events')
    if (type(d) is not dict or set(d) != set(keys) or d['format'] != 'v1' or d['source'] != 'qemu' or
            d['crc32'] != crc or not re.fullmatch('[0-9a-f]{8}', crc) or
            any(type(d[k]) is not str or not re.fullmatch('[0-9a-f]{64}', d[k]) for k in keys[3:5]) or
            any(type(d[k]) is not int or not 0 < d[k] < 2**64-1 for k in keys[5:10]) or
            d['generation'] >= 2**32-1 or type(d['events']) is not list or len(d['events']) != len(STEPS)):
        raise ValueError('Invalid QEMU optical record')
    values = (1025, 1, 0, 1, 1, 0, 2, 1, 2, 3, 4, 5, d['generation'] + 1)
    times = {}
    previous = d['start_ns']
    for key, expected, row in zip(STEPS, values, d['events'], strict=True):
        if (type(row) is not dict or set(row) != {'event', 'ns', 'value', 'sample_ns', 'superframe'}
                or row['event'] != key or any(type(row[k]) is not int for k in row if k != 'event')
                or row['value'] != expected or not previous < row['ns'] < d['network_ns']):
            raise ValueError('Event order, value or instant does not match')
        stamp, frame = row['sample_ns'], row['superframe']
        if key in FRAMES:
            if not previous < stamp <= row['ns'] or frame != (stamp // 125000) % (1 << 30):
                raise ValueError('Superframe sample outside its phase')
        elif stamp or frame:
            raise ValueError('Sample without a matching reading')
        previous = times[key] = row['ns']
    if not times['stopped'] < d['withdrawal_ns'] < times['return']:
        raise ValueError('Route withdrawal outside the service outage')
    if (traffic is None) != (series is None):
        raise ValueError('Give the traffic and the series together')
    if traffic is not None and any(d[k] != v for k, v in references(traffic, series, crc).items()):
        raise ValueError('The signal record differs from the traffic round')
    if console is not None and capture(console) != (d['epoch'], d['generation'], d['events']):
        raise ValueError('The signal events differ from the console')
    return dict(source='qemu', physical_trial=False, crc32=crc, epoch=d['epoch'], generation=d['generation'],
                events=len(times), superframes=len(FRAMES), series_checked=series is not None,
                console_checked=console is not None, ack_ns=times['ack']-times['los'],
                inhibit_ns=times['hold']-times['los'], cutoff_ns=times['off']-times['los'],
                stop_ns=times['stopped']-times['los'], activation_ns=times['o5']-times['o2'],
                service_ns=times['service']-times['o5'], network_ns=d['network_ns']-d['start_ns'])


def export(output, crc, traffic, series):
    epoch, generation, events = capture(output)
    ref = references(traffic, series, crc)
    if (epoch, generation) != (ref['epoch'], ref['generation']):
        raise ValueError('Optical session differs from the recovery')
    raw = compact(dict(format='v1', source='qemu', **ref, events=events))
    verify(raw, crc)
    return raw


if __name__ == '__main__':
    parser = argparse.ArgumentParser(description='Check the QEMU signal and recovery record.')
    parser.add_argument('record', type=Path)
    parser.add_argument('--traffic', type=Path)
    parser.add_argument('--qemu-series', type=Path)
    parser.add_argument('--console', type=Path)
    args = parser.parse_args()
    if (args.traffic is None) != (args.qemu_series is None):
        parser.error('Give the traffic and the series together')
    try:
        paths = (args.traffic, args.qemu_series, args.console)
        traffic, series, console = [offline.read_local(p, limit=offline.CONSOLE_LIMIT) if p else None for p in paths]
        result = verify(offline.read_local(args.record), offline.report()['crc32'],
                        traffic=traffic, series=series, console=console)
    except (OSError, ValueError, KeyError, IndexError, RuntimeError, BadZipFile, RecursionError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2))
