"""Check an existing UF-WIFI optical measurement record offline.

The product ranges are from https://dl.ui.com/qsg/UF-WIFI/UF-WIFI_EN.html .
The signal indicator flags RX >= -8 dBm as too strong. No output here can
authorize an optical test, configure a laser, or attest to calibration.
"""
from decimal import Decimal
import re


def quantity(value, *, nonnegative=False):
    """Decimal strings avoid rounding a measurement onto a range boundary."""
    if value is None:
        return None
    if type(value) is not str or not re.fullmatch(r'-?(?:0|[1-9][0-9]{0,2})(?:\.[0-9]{1,3})?', value):
        raise ValueError('Invalid measurement')
    number = Decimal(value)
    if nonnegative and number < 0:
        raise ValueError('Negative magnitude')
    return number


def check_measurements(record, crc):
    keys = {'measurements', 'crc32', 'source', 'attenuation_db', 'burst_meter', 'los', 'rx', 'tx'}
    if (type(record) is not dict or set(record) != keys or record['measurements'] != 'v1'
            or record['source'] not in ('simulation', 'bench')
            or type(record['crc32']) is not str or not re.fullmatch('[0-9a-f]{8}', record['crc32'])
            or (record['burst_meter'] is not None and type(record['burst_meter']) is not bool)
            or type(record['los']) is not list or len(record['los']) != 3
            or any(x is not None and type(x) is not bool for x in record['los'])):
        raise ValueError('Invalid optical record')
    issues = []
    if record['crc32'] != crc:
        issues.append('Measurements from another RAM version')
    if quantity(record['attenuation_db'], nonnegative=True) is None:
        issues.append('Bench attenuation not recorded')
    if record['burst_meter'] is not True:
        issues.append('TX · Ability to measure bursts not confirmed')
    if record['los'] != [False, True, False]:
        issues.append('LOS does not match signal presence, loss and return')
    summary = {'source': record['source']}
    for name in ('rx', 'tx'):
        values = record[name]
        fields = {'reference_dbm', 'uncertainty_db', 'onu_dbm', 'tolerance_db'}
        if type(values) is not dict or set(values) != fields:
            raise ValueError('Invalid measurement fields')
        reference = quantity(values['reference_dbm'])
        reported = quantity(values['onu_dbm'])
        uncertainty = quantity(values['uncertainty_db'], nonnegative=True)
        tolerance = quantity(values['tolerance_db'], nonnegative=True)
        prefix = name.upper() + ' · '
        # Always check the external reading, even if the ONU has no telemetry.
        if reference is None or uncertainty is None:
            issues.append(prefix + 'Independent reference or uncertainty missing')
        else:
            low, high = reference - uncertainty, reference + uncertainty
            if name == 'rx' and (low < -28 or high >= -8):
                issues.append(prefix + 'Interval reaches the strong signal warning or falls below the range')
            if name == 'tx' and (low < Decimal('1.5') or high > 5):
                issues.append(prefix + 'Interval outside the nominal transmit range')
        if reported is None or tolerance is None:
            issues.append(prefix + 'ONU reading or documented tolerance missing')
        elif reference is not None and uncertainty is not None:
            # Conservative comparison for an absolute error limit supplied
            # by the technician. Do not infer a limit from the product range.
            worst = abs(reported - reference) + uncertainty
            summary[name + '_error_max_db'] = str(worst)
            if worst > tolerance:
                issues.append(prefix + 'Deviation with uncertainty exceeds the declared tolerance')
    return summary, issues


# Named checkpoints of independent, inhibited observations only. This is a
# record comparator. No polarity, timing limit or hardware action is inferred.
PROTECTION = {
    'start': (('profile_checked',), None),
    'reset': (('profile_checked', 'reset', 'profile_rechecked'), None),
    'i2c_error': (('i2c_error',), 'profile'),
    'power_loss': (('power_loss',), 'supply'),
}

PROTECTION_DMA = {
    'dma_before_reset': (('profile_checked', 'dma_failure'), 'dma'),
    'dma_after_reset': (('profile_checked', 'reset', 'profile_rechecked', 'dma_failure'), 'dma'),
    'dma_before_o2': (('profile_checked', 'reset', 'profile_rechecked',
                      'isolation_checked', 'dma_failure'), 'dma'),
}


def check_protection(record, crc, parse_guard):
    """Compare previously collected traces and the controller's first-trip history."""
    keys = {'protection', 'source', 'crc32', 'limits_us', 'uncertainty_us', 'trials'}
    timed = type(record) is dict and record.get('protection') == 'v3'
    if timed:
        keys.add('controller')
        if 'gpio' in record:
            keys.add('gpio')
    if (type(record) is not dict or set(record) != keys or record['protection'] not in ('v1', 'v2', 'v3')
            or record['source'] not in ('simulation', 'bench')
            or type(record['crc32']) is not str or not re.fullmatch('[0-9a-f]{8}', record['crc32'])
            or type(record['trials']) is not dict):
        raise ValueError('Invalid protection record')
    scenarios = PROTECTION if record['protection'] == 'v1' else PROTECTION | PROTECTION_DMA
    if set(record['trials']) != set(scenarios):
        raise ValueError('Invalid protection record')
    limits = record['limits_us']
    if type(limits) is not dict or set(limits) != {'settling_min', 'startup_max', 'shutdown_max'}:
        raise ValueError('Invalid time limits')

    def duration(value, floor=0):
        if value is not None and (type(value) is not int or not floor <= value < 1 << 63):
            raise ValueError('Invalid time')
        return value

    issues = []
    if record['crc32'] != crc:
        issues.append('Protection from another RAM version')
    uncertainty = duration(record['uncertainty_us'])
    if uncertainty is None:
        issues.append('Uncertainty of the instants missing')
    for label, value in limits.items():
        if duration(value, 0 if not timed and label == 'settling_min' else 1) is None:
            issues.append('Limit not recorded · ' + label)

    if timed:
        # Keep board limits separate from the actual binding. Never round an
        # electrical maximum up to the next millisecond for the driver.
        settings = record['controller']
        names = {'settling_min': 'settle_us', 'startup_max': 'startup_timeout_ms',
                 'shutdown_max': 'shutdown_timeout_us'}
        if type(settings) is not dict or set(settings) != set(names.values()):
            raise ValueError('Incomplete controller timing')
        configured = {}
        for label, field in names.items():
            value = duration(settings[field], 1)
            if value is None:
                issues.append('Timing not recorded · ' + field)
                continue
            if value > 0xffffffff:
                raise ValueError('Timing outside 32 bits')
            bound = limits[label]
            us = configured[label] = value * (1000 if field == 'startup_timeout_ms' else 1)
            if bound is not None and (us < bound if label.endswith('_min') else us > bound):
                issues.append('Setting outside the documented limit · ' + field)
        if ('settling_min' in configured and 'startup_max' in configured
                and configured['settling_min'] >= configured['startup_max']):
            issues.append('Settling does not fit in the startup deadline')

    gpio = {}
    if 'gpio' in keys:
        raw = record['gpio']
        fields = ('rise_us', 'fall_us', 'poll_us')
        if type(raw) is not dict or set(raw) != set(fields):
            raise ValueError('Incomplete GPIO timing')
        for field in fields:
            value = duration(raw[field], 1)
            if value is None:
                issues.append('GPIO timing not recorded · ' + field)
            elif value > 0xffffffff:
                raise ValueError('GPIO timing outside 32 bits')
            else:
                gpio[field] = value
        for field in ('rise_us', 'fall_us'):
            if field in gpio and gpio.get('poll_us', 0) > gpio[field]:
                issues.append('poll_us interval longer than ' + field)

    results = {}
    for name, (middle, reason) in scenarios.items():
        trial = record['trials'][name]
        prefix = name + ' · '
        confirmations = ('same_boot', 'independent_feedback', 'inhibit_continuous')
        fields = {'guard_before', 'guard_after', 'events', *confirmations}
        stop = ('stop_started', 'turn_off', 'cutoff_observed', 'off') if timed else ('turn_off', 'off')
        order = ('idle', 'power_requested', 'power_present', 'profile_started', *middle, *stop)
        if (type(trial) is not dict or set(trial) != fields or type(trial['events']) is not list
                or len(trial['events']) != len(order)):
            raise ValueError('Incomplete protection trial')
        for key in confirmations:
            if trial[key] is not None and type(trial[key]) is not bool:
                raise ValueError('Invalid confirmation')
            if trial[key] is not True:
                issues.append(prefix + 'Not confirmed: ' + key)
        before = parse_guard(trial['guard_before'])
        after = parse_guard(trial['guard_after'])
        if before[0] != 'idle':
            issues.append(prefix + 'Protection not idle at the start')
        if after[0] == 'blocked':
            issues.append(prefix + 'Shutdown inconclusive. Do not repeat the startup.')
        elif after[0] != 'idle':
            issues.append(prefix + 'Controller still active at the end')
        expected = before[1:] if reason is None else (reason, 0, min(before[3] + 1, 0xffffffff))
        if after[1:] != expected:
            issues.append(prefix + 'First failure, phase or counter does not match')
        if 0xffffffff in (before[3], after[3]):
            issues.append(prefix + 'Counter saturated, number of failures not confirmed')

        times = {}
        absent = None
        for step, event in zip(order, trial['events']):
            if (type(event) is not dict or set(event) != {'event', 'us', 'powered', 'tx_inhibited'}
                    or event['event'] != step or any(event[k] is not None and type(event[k]) is not bool
                                                      for k in ('powered', 'tx_inhibited'))):
                raise ValueError('Invalid protection sequence')
            times[step] = duration(event['us'])
            if step == 'turn_off' and event['powered'] is not None:
                absent = not event['powered']
            if event['tx_inhibited'] is not True:
                issues.append(prefix + step + ' · TX inhibit not confirmed')
            on = step not in ('idle', 'power_requested', 'power_loss', 'cutoff_observed', 'off')
            if name == 'power_loss' and step in stop:
                on = False
            if event['powered'] is not on:
                issues.append(prefix + step + ' · Power feedback different or missing')
        result = results[name] = {'events': len(order), 'final_state': after[0]}
        if None in times.values():
            issues.append(prefix + 'Instant not recorded')
            continue
        if uncertainty is None:
            continue
        # Each endpoint can move by the stated uncertainty in either direction.
        margin = 2 * uncertainty
        if any(times[b] - times[a] <= margin for a, b in zip(order, order[1:])):
            issues.append(prefix + 'Time order reversed or undefined with the uncertainty')
            continue
        intervals = {
            'startup_max': times[middle[-1]] - times['power_requested'] + margin,
            'shutdown_max': times['off'] - times[middle[-1] if reason else stop[0]] + margin,
            'settling_min': times['profile_started'] - times['power_present'] - margin,
        }
        result['intervals_us'] = intervals
        for key, observed in intervals.items():
            bound = limits[key]
            if bound is not None and (observed < bound if key.endswith('_min') else observed > bound):
                issues.append(prefix + 'Outside the limit with uncertainty · ' + key)
        if timed:
            # On failure the external trace also includes detection latency.
            # The controller times its own path from entry into the stop.
            cutoff = times['off'] - times['stop_started'] + margin
            result['controller_stop_max_us'] = cutoff
            # These intervals cover the observable command and its first
            # feedback. They cannot measure polling jitter or prove a falling
            # edge in the trial that lost power before the command.
            rise = times['power_present'] - times['power_requested'] + margin
            fall = times['cutoff_observed'] - times['turn_off'] + margin
            result['power_feedback_us'] = dict(present_max=rise, absent_max=fall,
                                               missing_before_cutoff=absent)
            for field, observed in (('rise_us', rise), ('fall_us', fall)):
                if field in gpio and observed >= gpio[field]:
                    issues.append(prefix + 'Feedback reached the GPIO deadline · ' + field)
            if intervals['settling_min'] < configured.get('settling_min', 0):
                issues.append(prefix + 'Profile started before settle_us')
            if 'startup_max' in configured and intervals['startup_max'] >= configured['startup_max']:
                issues.append(prefix + 'Startup reached startup_timeout_ms')
            if 'shutdown_max' in configured and cutoff > configured['shutdown_max']:
                issues.append(prefix + 'Stop exceeded shutdown_timeout_us')
    summary = {'source': record['source'], 'format': record['protection'], 'trials': results}
    if timed:
        summary['gpio_reported'] = 'gpio' in keys
    return summary, issues
