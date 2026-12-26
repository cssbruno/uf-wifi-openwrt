"""Fit one RX telemetry offset to saved measurements, then test it on later samples.

No bus, laser, profile or persistent settings. All times are already aligned to
one monotonic clock. Uncertainty must include alignment and measurement errors.
"""
import argparse
from decimal import Decimal
import json
from pathlib import Path

from optical_series import DATES, MODE, ONU_LABELS, bounds, fields, flag, label, number, valid_dates
import offline
from measurements import quantity


def value(raw, *, magnitude=False):
    result = quantity(raw, nonnegative=magnitude)
    if result is None:
        raise ValueError('RX measurement or limit missing')
    return result


def offset(points):
    # The largest possible absolute residual is the distance to the more
    # distant endpoint. The midpoint minimizes it without rounding.
    left = min(ref - onu - error for onu, ref, error in points)
    right = max(ref - onu + error for onu, ref, error in points)
    return (left + right) / 2


def worst(points, correction=Decimal(0)):
    return max(abs(onu + correction - ref) + error for onu, ref, error in points)


def check(record, crc):
    names = (*ONU_LABELS, 'instrument', 'certificate', 'point')
    fields(record, ('format', 'source', 'crc32', *names, *DATES, 'isolated', 'rx',
                    'uncertainty_ns', 'tolerance_db', 'readings'))
    if (record['format'] != 'rx-adjustment-v1' or record['source'] not in ('simulation', 'bench')
            or record['crc32'] != crc or flag(record['isolated']) is not True):
        raise ValueError('Check the format, source, RAM image and isolation')
    for name in names:
        label(record[name])
    if any(record[key] is None for key in DATES) or not valid_dates(record):
        raise ValueError('Check the instrument validity')
    mode = record['rx']
    fields(mode, MODE)
    low, high = value(mode['min_dbm']), value(mode['max_dbm'])
    floor = value(mode['uncertainty_min_db'], magnitude=True)
    duration = number(mode['window_min_ns'], low=1)
    clock = number(record['uncertainty_ns'])
    tolerance = value(record['tolerance_db'], magnitude=True)
    rows = record['readings']
    if type(rows) is not list or not 4 <= len(rows) <= 64 or low >= high:
        raise ValueError('Check the RX range and the number of points')
    series = {'adjustment': [], 'validation': []}
    previous = -1
    for row in rows:
        fields(row, ('phase', 'start_ns', 'ns', 'end_ns', 'powered', 'tx_inhibited', 'los',
                     'onu_dbm', 'reference_dbm', 'uncertainty_db'))
        phase = row['phase']
        if phase not in ('adjustment', 'validation') or (phase == 'adjustment' and series['validation']):
            raise ValueError('The validation must follow the adjustment')
        if (flag(row['tx_inhibited']) is not True or flag(row['powered']) is not True
                or flag(row['los']) is not False):
            raise ValueError('TX inhibit, power or signal presence missing')
        start, instant, end = (bounds(number(row[k]), clock) for k in ('start_ns', 'ns', 'end_ns'))
        if (start[0] <= previous or end[0] - start[1] < duration
                or instant[0] < start[1] or instant[1] > end[0]):
            raise ValueError('Windows overlap, are too short or have no guaranteed pairing')
        previous = end[1]
        raw, ref = value(row['onu_dbm']), value(row['reference_dbm'])
        error = value(row['uncertainty_db'], magnitude=True)
        # Same external RX interval as measurements.check_measurements.
        if (not -28 <= raw < -8 or error < floor or ref - error < max(low, -28) or ref + error > high
                or ref + error >= -8):
            raise ValueError('Reading, reference or uncertainty outside the RX limits')
        series[phase].append((raw, ref, error))

    fit, validation = series['adjustment'], series['validation']
    for group in (fit, validation):
        if len(group) < 2:
            raise ValueError('Two levels are required in each phase')
        first, last = min(group), max(group)
        if first[0] == last[0] or first[1] + first[2] >= last[1] - last[2]:
            raise ValueError('RX levels too close together')
    lower, upper = min(fit)[0], max(fit)[0]
    if any(not lower <= raw <= upper for raw, _, _ in validation):
        raise ValueError('Validation outside the range observed in the adjustment')
    # In increasing raw order, an interval cannot end below any earlier
    # lower bound. For equal readings check the highest lower bound first.
    intervals = [(raw, ref - err, ref + err) for raw, ref, err in fit + validation]
    highest = None
    for _, left, right in sorted(intervals, key=lambda point: (point[0], -point[1])):
        if highest is not None and right < highest:
            raise ValueError('RX response reversed or ambiguous')
        highest = left if highest is None else max(highest, left)
    correction = offset(fit)
    report = dict(source=record['source'], crc32=crc, physical_trial=False, applied=False,
                  open_items=[])
    if lower + correction < -28 or upper + correction >= -8:
        report['open_items'].append('Correction outside the RX range')
    for phase, points in series.items():
        before, after = worst(points), worst(points, correction)
        report[phase] = dict(points=len(points), raw_error_db=str(before), corrected_error_db=str(after))
        if after > tolerance:
            report['open_items'].append(phase + ' · error with uncertainty above the tolerance')
        if after > before:
            report['open_items'].append(phase + ' · the correction increased the largest error')
    if not report['open_items']:
        report.update(add_rx_db=str(correction), raw_range_dbm=[str(lower), str(upper)])
    return report


def main():
    parser = argparse.ArgumentParser(description='Check an RX reading adjustment without operating the ONU.')
    parser.add_argument('record', type=Path)
    args = parser.parse_args()
    try:
        data = json.loads(offline.read_local(args.record), object_pairs_hook=offline.unique)
        report = check(data, offline.report()['crc32'])
    except (OSError, ValueError, RecursionError, RuntimeError) as exc:
        parser.error(str(exc) if type(exc) is ValueError else 'Could not check the RX series')
    print(json.dumps(report, indent=2, ensure_ascii=False))
    return int(bool(report['open_items']))


if __name__ == '__main__':
    raise SystemExit(main())
