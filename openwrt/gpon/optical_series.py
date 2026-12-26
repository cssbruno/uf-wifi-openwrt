"""Compare two previously saved, anonymized optical time series, entirely offline.

No I/O beyond local files. A consistent record cannot authorize optical work.
The optional guest clock only correlates simulated events, never power.
"""
import argparse
from datetime import date
from decimal import Decimal
import hashlib
import json
from pathlib import Path
import re

import signal_history
import offline
from measurements import check_measurements, quantity

MARKS = ('loss', 'return', 'o2', 'o3', 'o4', 'o5', 'service')
MAX_TIME = (1 << 63) - 1


def fields(obj, names):
    if type(obj) is not dict or set(obj) != set(names):
        raise ValueError('Invalid fields in the optical series')


def number(value, *, low=0, high=MAX_TIME, optional=False):
    if optional and value is None:
        return None
    if type(value) is not int or not low <= value <= high:
        raise ValueError('Invalid counter or instant')
    return value


def flag(value):
    if value is not None and type(value) is not bool:
        raise ValueError('Invalid confirmation')
    return value


def label(value):
    if type(value) is not str or not re.fullmatch('[a-zA-Z0-9][a-zA-Z0-9._-]{0,47}', value):
        raise ValueError('Invalid local identification')
    return value


def bounds(stamp, error, shift=0):
    if stamp is None or error is None or shift is None:
        return None
    lo, hi = stamp + shift - error, stamp + shift + error
    if lo < 0 or hi > MAX_TIME:
        raise ValueError('Corrected time out of range')
    return lo, hi


def header(record, side, specific):
    fields(record, ('format', 'source', 'round', 'crc32', 'uncertainty_ns', 'readings', *specific))
    if (record['format'] != side + '-v1' or record['source'] not in ('simulation', 'bench') or
            type(record['crc32']) is not str or not re.fullmatch('[a-f0-9]{8}', record['crc32']) or
            type(record['readings']) is not list or not 2 <= len(record['readings']) <= 64):
        raise ValueError('Invalid series format, source or size')
    label(record['round'])
    return number(record['uncertainty_ns'], optional=True)


ONU_LABELS = ('board', 'transceiver', 'calibration')
METER_LABELS = ('instrument', 'olt', 'point', 'bench_return')
DATES = ('valid_from', 'measured_on', 'valid_until')
MODE = ('min_dbm', 'max_dbm', 'uncertainty_min_db', 'window_min_ns')
REFERENCES = ('round', *ONU_LABELS, *METER_LABELS, 'model', 'certificate', 'diagram', 'stop_criteria')


def blank_instrument():
    keys = ('source', 'crc32', *REFERENCES, *DATES, 'burst_meter', 'isolated',
            'attenuation_db', 'uncertainty_min_ns')
    return dict(format='instrument-v1', **dict.fromkeys(keys),
                rx=dict.fromkeys(MODE), tx=dict.fromkeys(MODE))


def valid_dates(spec):
    dates = []
    for key in DATES:
        day = spec[key]
        if day is not None:
            try:
                parsed = date.fromisoformat(day)
            except (ValueError, TypeError):
                raise ValueError('Instrument · invalid date') from None
            if parsed.isoformat() != day:
                raise ValueError('Instrument · use dates in the YYYY-MM-DD format')
            dates.append(parsed)
    return dates == sorted(dates)


def instrument_limits(spec, crc):
    """Review the proposed instrument even before any samples are available."""
    fields(spec, blank_instrument())
    if (spec['format'] != 'instrument-v1' or spec['source'] not in (None, 'bench', 'simulation')
            or (spec['crc32'] is not None and (type(spec['crc32']) is not str
                or not re.fullmatch('[0-9a-f]{8}', spec['crc32'])))):
        raise ValueError('Invalid format, version or source of the instrument sheet')
    issues = [f'Instrument · missing {key}' for key, value in spec.items() if value is None]
    for key in REFERENCES:
        if spec[key] is not None:
            label(spec[key])
    if spec['crc32'] is not None and spec['crc32'] != crc:
        issues.append('Instrument · different image')
    for key in ('isolated', 'burst_meter'):
        if flag(spec[key]) is False:
            issues.append('Instrument · not confirmed: ' + key)
    attenuation = quantity(spec['attenuation_db'], nonnegative=True)

    if not valid_dates(spec):
        issues.append('Instrument · dates do not match the calibration validity')
    minimum = number(spec['uncertainty_min_ns'], optional=True)
    modes = {}
    for key in ('rx', 'tx'):
        mode = spec[key]
        fields(mode, MODE)
        prefix = 'Instrument · ' + key.upper() + ' · '
        issues.extend(prefix + 'missing ' + k for k in MODE if mode[k] is None)
        low, high = (quantity(mode[k]) for k in ('min_dbm', 'max_dbm'))
        floor = quantity(mode['uncertainty_min_db'], nonnegative=True)
        duration = number(mode['window_min_ns'], low=1, optional=True)
        if low is not None and high is not None and low >= high:
            raise ValueError(prefix + 'invalid range')
        modes[key] = low, high, floor, duration
    return modes, attenuation, minimum, issues


def check_instrument(spec, onu, meter):
    """Compare the two validated series with this instrument's documented limits."""
    modes, attenuation, minimum, issues = instrument_limits(spec, onu['crc32'])
    for record, names in ((onu, ('source', 'crc32', 'round', *ONU_LABELS)), (meter, METER_LABELS)):
        for key in names:
            if spec[key] is not None and spec[key] != record[key]:
                raise ValueError('Instrument · identification differs in ' + key)
    for key in ('isolated', 'burst_meter'):
        if spec[key] is True and meter[key] is not True:
            issues.append('Instrument · not confirmed: ' + key + ' in the series')
    if attenuation is not None and attenuation != quantity(meter['attenuation_db'], nonnegative=True):
        issues.append('Instrument · attenuation differs from the declared setup')
    clock = meter['uncertainty_ns']
    if minimum is not None and clock is not None and clock < minimum:
        issues.append('Instrument · time uncertainty below the declared minimum')
    result = {}
    for key, (low, high, floor, duration) in modes.items():
        prefix = 'Instrument · ' + key.upper() + ' · '
        smallest = shortest = None
        complete = True
        for row in meter['readings']:
            point = row[key]
            power = quantity(point['dbm'])
            error = quantity(point['uncertainty_db'], nonnegative=True)
            start, end = point['start_ns'], point['end_ns']
            pair = prefix + f"pair {row['order']} · "
            if floor is not None and error is not None and error < floor:
                issues.append(pair + 'uncertainty in dB below the declared minimum')
            if None not in (power, error, low, high):
                margin = min(power - error - low, high - power - error)
                smallest = margin if smallest is None else min(smallest, margin)
                if margin < 0:
                    issues.append(pair + 'power interval outside the documented range')
            else:
                complete = False
            if None not in (start, end, clock, duration):
                width = end - start - 2 * clock
                shortest = width if shortest is None else min(shortest, width)
                if width < duration:
                    issues.append(pair + 'guaranteed window shorter than the documented minimum')
            else:
                complete = False
        if complete and shortest is not None:
            result[key] = dict(range_margin_db=str(smallest), shortest_window_ns=shortest,
                               window_min_ns=duration, window_margin_ns=shortest - duration)
    return result, issues


def check(onu, meter, crc, *, trace=None, instrument=None):
    u = header(onu, 'onu', ('los', 'board', 'transceiver', 'calibration', 'milestones_ns', 'tolerance_db',
                            'epoch', 'generation', 'los_limits_ns', 'signal_sha256'))
    m = header(meter, 'meter', ('instrument', 'olt', 'point', 'bench_return', 'isolated',
                                 'burst_meter', 'attenuation_db', 'offset_ns',
                                 'loss_ns', 'return_ns'))
    if (any(onu[k] != meter[k] for k in ('round', 'source', 'crc32')) or
            len(onu['readings']) != len(meter['readings'])):
        raise ValueError('The files belong to different rounds or pairs are missing')
    errors = []
    if onu['crc32'] != crc:
        errors.append('Image version differs from the series')
    for record, keys in ((onu, ONU_LABELS), (meter, METER_LABELS)):
        for k in keys:
            if record[k] is None:
                errors.append('No local identification of ' + k)
            else:
                label(record[k])
    if flag(meter['isolated']) is not True:
        errors.append('Bench isolation not confirmed')
    shift = number(meter['offset_ns'], low=-MAX_TIME, optional=True)
    if None in (u, m, shift):
        errors.append('Clocks without a documented offset or uncertainty')
    epoch = number(onu['epoch'], low=1, high=2**64-2)
    generation = number(onu['generation'], low=1, high=2**32-2)
    fields(onu['tolerance_db'], ('rx', 'tx'))
    fields(onu['milestones_ns'], MARKS)
    fields(onu['los_limits_ns'], ('loss', 'return'))
    marks = {k: bounds(number(onu['milestones_ns'][k], low=1, optional=True), u) for k in MARKS}
    for key, nxt in zip(MARKS, MARKS[1:]):
        a, b = marks[key], marks[nxt]
        if a is None or b is None or a[1] >= b[0]:
            errors.append('Uncertain order between ' + key + ' and ' + nxt)
    delays = {}
    reference = {}
    for k in ('loss', 'return'):
        ref = reference[k] = bounds(number(meter[k+'_ns'], low=1, optional=True), m, shift)
        seen = marks[k]
        limit = number(onu['los_limits_ns'][k], optional=True)
        if ref is None or seen is None or limit is None:
            errors.append('No evidence of time or LOS limit in stage ' + k)
            continue
        low, high = seen[0] - ref[1], seen[1] - ref[0]
        delays[k] = dict(minimum_ns=low, maximum_ns=high, limit_ns=limit)
        if low < 0 or high > limit:
            errors.append('LOS delay outside the limit or uncertain order in stage ' + k)
    if marks['loss'] and reference['return'] and marks['loss'][1] >= reference['return'][0]:
        errors.append('The reference return does not follow the loss confirmation')


    if trace is not None or onu['signal_sha256'] is not None:
        if (trace is None or onu['source'] != 'simulation' or
                hashlib.sha256(trace).hexdigest() != onu['signal_sha256']):
            raise ValueError('The QEMU record requires simulation and the matching signal file')
        signal_history.verify(trace, crc)
        history = json.loads(trace)
        events = {row['event']: row['ns'] for row in history['events']}
        if (epoch != history['epoch'] or generation != history['generation'] or
                any(onu['milestones_ns'][k] != events[v] for k, v in
                    zip(MARKS, ('down', None, 'o2', 'o3', 'o4', 'o5', 'service'), strict=True) if v)):
            raise ValueError('Session or events differ from the simulation')
        # The restart request does not measure the optical return.
        lost, back = reference['loss'], reference['return']
        if lost and not lost[0] <= events['los'] <= lost[1]:
            errors.append('Reference loss outside the QEMU injection')
        if back and back[0] <= events['return']:
            errors.append('Return not separated from the QEMU restart request')

    previous = {}
    burst = 0
    counts = {'before': 0, 'after': 0}
    pairs = []
    for index, (reading, window) in enumerate(zip(onu['readings'], meter['readings'], strict=True), 1):
        common = ('order', 'phase', 'burst', 'rx', 'tx')
        fields(reading, (*common, 'epoch', 'generation'))
        fields(window, common)
        phase = reading['phase']
        if (phase not in ('before', 'after') or window['phase'] != phase or
                number(reading['order']) != index or number(window['order']) != index or
                number(reading['burst'], low=burst+1) != number(window['burst'])):
            raise ValueError('Order, phase or burst identifier does not match')
        burst = reading['burst']
        after = int(phase == 'after')
        if (not after and counts['after'] or
                number(reading['epoch'], high=2**64-1) != epoch + after or
                number(reading['generation'], high=2**32-1) != generation + after):
            raise ValueError('Reading from another session or outside the recovery phase')
        counts[phase] += 1
        sample = dict(measurements='v1', crc32=onu['crc32'], source=onu['source'], los=onu['los'],
                      attenuation_db=meter['attenuation_db'], burst_meter=meter['burst_meter'])
        for direction in ('rx', 'tx'):
            point, outside = reading[direction], window[direction]
            fields(point, ('ns', 'dbm'))
            fields(outside, ('start_ns', 'end_ns', 'dbm', 'uncertainty_db'))
            start, end = [bounds(number(outside[k], low=1, optional=True), m, shift)
                          for k in ('start_ns', 'end_ns')]
            instant = bounds(number(point['ns'], low=1, optional=True), u)
            prefix = f'Pair {index} · {direction.upper()} · '
            if start is None or end is None or instant is None:
                errors.append(prefix + 'Window or instant not confirmed')
            else:
                if start[1] >= end[0] or start[1] > instant[0] or end[0] < instant[1]:
                    errors.append(prefix + 'Reading outside the window guaranteed by the instrument')
                if direction in previous and previous[direction] >= start[0]:
                    errors.append(prefix + 'Windows overlap or are out of order')
                previous[direction] = end[1]
                if not after and reference['loss'] and end[1] >= reference['loss'][0]:
                    errors.append(prefix + 'Window reaches the reference loss')
                if after and marks['service'] and start[0] <= marks['service'][1]:
                    errors.append(prefix + 'Window starts before the service is confirmed')
            sample[direction] = dict(reference_dbm=outside['dbm'], uncertainty_db=outside['uncertainty_db'],
                                     onu_dbm=point['dbm'], tolerance_db=onu['tolerance_db'][direction])
        summary, issues = check_measurements(sample, onu['crc32'])
        errors.extend(f'Pair {index} · {issue}' for issue in issues)
        pairs.append(dict(order=index, phase=phase, **summary))
    if not all(counts.values()):
        raise ValueError('Readings before or after the loss are missing')
    result = dict(source=onu['source'], crc32=onu['crc32'], physical_trial=False,
                  signal_checked=trace is not None, readings=counts, los_delays=delays,
                  pairs=pairs, open_items=errors)
    if instrument is not None:
        stats, issues = check_instrument(instrument, onu, meter)
        errors.extend(issues)
        if not errors:
            result['instrument'] = stats
    # Only report a series maximum when the pairing and all observations hold.
    if not errors:
        for direction in ('rx', 'tx'):
            key = direction + '_error_max_db'
            result[key] = str(max(Decimal(p[key]) for p in pairs))
    return result


def main():
    parser = argparse.ArgumentParser(description='Compare local ONU and meter records.')
    parser.add_argument('onu', type=Path, nargs='?')
    parser.add_argument('meter', type=Path, nargs='?')
    parser.add_argument('--signal', type=Path, help='QEMU simulation events, if declared')
    parser.add_argument('--instrument', type=Path, help='Local sheet with the documented range and validity')
    args = parser.parse_args()
    if bool(args.onu) != bool(args.meter) or (not args.onu and (args.signal or not args.instrument)):
        parser.error('Use both series together or only --instrument to check the sheet')
    try:
        spec = None
        if args.instrument:
            spec = json.loads(offline.read_local(args.instrument), object_pairs_hook=offline.unique)
            if type(spec) is not dict:
                raise ValueError('Invalid instrument sheet')
        crc = offline.report()['crc32']
        if args.onu:
            onu, meter = [json.loads(offline.read_local(p), object_pairs_hook=offline.unique)
                          for p in (args.onu, args.meter)]
            trace = offline.read_local(args.signal) if args.signal else None
            result = check(onu, meter, crc, trace=trace, instrument=spec)
        else:
            _, _, _, issues = instrument_limits(spec, crc)
            result = dict(stage='sheet', source=spec['source'], crc32=crc, physical_trial=False,
                          signal_checked=False, open_items=issues)
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        # Do not print supplied labels, paths or malformed data.
        parser.error(str(exc) if type(exc) is ValueError else 'Could not check the local records')
    print(json.dumps(result, indent=2))
    return int(bool(result['open_items']))


if __name__ == '__main__':
    raise SystemExit(main())
