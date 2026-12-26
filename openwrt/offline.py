"""Validate the RAM kit and optionally compare two sanitized service records.

No device discovery, serial dependencies, network commands or device writes.
"""
import argparse
import contextlib
import io
import json
import lzma
from pathlib import Path
import re
import stat
import struct
import sys
import zipfile
import zlib

import image
import traffic_report
from bench_records import BITS, idle_readings, check_return, check_lan
from verify import LAN_SPEEDS, compare_fdt
from omci_profile import check_profile, check_sequence
from measurements import check_measurements, check_protection
from queue_routes import check_queues
from omci_descriptors import check_descriptors


RANGES = {
    'state': (1, 7), 'onu_id': (0, 253), 'omcc_gem': (0, 4095),
    'alloc_id': (0, 4095), 'tcont': (0, 65535), 'gem': (0, 4095),
    'queue_us': (0, 65535), 'queue_ds': (0, 65535),
}
FIELDS = set(RANGES) | {'omci', 'encrypted', 'untagged', 'vlans'}


def unique(pairs):
    obj = dict(pairs)
    if len(obj) != len(pairs):
        raise ValueError('Repeated field')
    return obj


def normalize(record, *, allow_unknown=False):
    if type(record) is not dict or set(record) != FIELDS:
        raise ValueError('Missing or extra fields')
    for key, (low, high) in RANGES.items():
        value = record[key]
        if type(value) is not int or not low <= value <= high:
            raise ValueError('Invalid value')
    vids = record['vlans']
    if (record['omci'] not in ('basic', 'extended') or
            (type(record['encrypted']) is not bool and
             not (allow_unknown and record['encrypted'] is None)) or
            type(record['untagged']) is not bool or
            type(vids) is not list or len(vids) > 4094 or
            any(type(vid) is not int or not 1 <= vid <= 4094 for vid in vids) or
            len(set(vids)) != len(vids)):
        raise ValueError('Invalid format')
    return dict(record, vlans=sorted(vids))


def compare(raw):
    pair = json.loads(raw, object_pairs_hook=unique)
    if type(pair) is not dict or set(pair) != {'olt', 'onu'}:
        raise ValueError('Two readings expected')
    return differences(normalize(pair['olt']), normalize(pair['onu']))


def parse_binding(raw):
    """Decode one complete kernel snapshot. Never merge separate sysfs reads."""
    line = raw.decode('ascii').removesuffix('\n').removesuffix('\r')
    tokens = line.split(' ')
    version = ['binding', 'epoch', 'revision', 'generation', *RANGES,
               'omci', 'encrypted', 'untagged', 'vlans']
    fields = [token.partition('=') for token in tokens]
    if ([key for key, _, _ in fields] != version or
            any(not sep or not value for _, sep, value in fields)):
        raise ValueError('Incomplete service reading')
    values = {key: value for key, _, value in fields}
    if (values['binding'] != 'v1' or values['state'] != '5' or
            values['encrypted'] not in ('0', '1', '?') or values['untagged'] not in ('0', '1')):
        raise ValueError('Invalid service reading')

    def decimal(token):
        if not re.fullmatch('0|[1-9][0-9]{0,19}', token):
            raise ValueError('Invalid number')
        return int(token)

    session = {key: decimal(values[key]) for key in ('epoch', 'revision', 'generation')}
    if any(not 0 < n < 1 << (64 if key == 'epoch' else 32) for key, n in session.items()):
        raise ValueError('Invalid session')
    vids = [] if values['vlans'] == '-' else [decimal(v) for v in values['vlans'].split(',')]
    if vids != sorted(vids):
        raise ValueError('Invalid VLAN order')
    record = {key: decimal(values[key]) for key in RANGES}
    record.update(omci=values['omci'], encrypted={'?': None, '0': False, '1': True}[values['encrypted']],
                  untagged=values['untagged'] == '1', vlans=vids)
    return session, normalize(record, allow_unknown=True)


def parse_wan(raw):
    line = raw.decode('ascii').removesuffix('\n').removesuffix('\r')
    m = re.fullmatch(r'wan=v([12]) vid=600 ifindex=([0-9]+) generation=([0-9]+) '
                     r'allowed=([01]) up=([01]) carrier=([01]) ipv4=([0-9]+)(?: stale=([01]))?', _line(line))
    if not m or (m[1] == '2') != (m[8] is not None):
        raise ValueError('Incomplete WAN reading')
    index, generation, allowed, up, carrier, ipv4 = map(_counter, m.groups()[1:7])
    stale = int(m[8]) if m[8] is not None else None
    if (index >= 1 << 31 or (not index and (up or carrier or ipv4)) or
            (not generation and allowed) or (carrier and not up) or (stale and (up or not ipv4))):
        raise ValueError('Invalid WAN state')
    return dict(ifindex=index, generation=generation, allowed=allowed, up=up, carrier=carrier, ipv4=ipv4,
                stale=stale)


def wan_issues(wan, session, service):
    """Additional checks only when the caller expects IPv4 on VID 600."""
    errors = []
    if wan['generation'] != session['generation']:
        errors.append('WAN generation differs from the ONU binding')
    if bool(wan['allowed']) != (600 in service['vlans']):
        errors.append('VLAN 600 authorization does not match')
    if not wan['ifindex']:
        errors.append('VLAN 600 interface missing')
    elif wan['stale']:
        errors.append('Reopening blocked · IPv4 from the previous session')
    elif not wan['allowed'] or not wan['carrier']:
        errors.append('IPv4 kept while the VLAN is inactive' if wan['ipv4'] else 'VLAN 600 inactive')
    elif not wan['ipv4']:
        errors.append('VLAN 600 without an IPv4 address')
    return errors


def compare_capture(olt, onu, wan=None):
    expected = normalize(json.loads(olt, object_pairs_hook=unique))
    session, observed = parse_binding(onu)
    errors = differences(expected, observed)
    if wan is not None:
        errors.extend(wan_issues(parse_wan(wan), session, observed))
    return session, errors


def differences(a, b):
    errors = []
    for field in sorted(FIELDS):
        if field == 'encrypted' and b[field] is None:
            errors.append('ONU encryption not confirmed')
        elif a[field] != b[field]:
            errors.append(f'Mismatch in {field}')
    for side, record in (('OLT', a), ('ONU', b)):
        if record['state'] != 5:
            errors.append(f'{side} outside O5')
        if record['alloc_id'] < 256 and record['alloc_id'] != record['onu_id']:
            errors.append(f'{side} with an incompatible Alloc-ID')
        if record['omcc_gem'] == record['gem']:
            errors.append(f'{side} shares one GEM between data and management')
        if not record['untagged'] and not record['vlans']:
            errors.append(f'{side} without an authorized Ethernet service')
        if len(record['vlans']) > 17 or any(v >= 4084 for v in record['vlans']):
            errors.append(f'{side} outside the VLAN limits of this driver')
    return errors


PHASES = ('before', 'during', 'after')
CAUSES = {'signal': 'signal', 'supply': 'power', 'isolation': 'isolation',
          'watchdog': 'supervision deadline'}
GUARD_REASONS = {'none', 'timeout', 'supply', 'inhibit', 'profile', 'lane', 'qualify',
                 'signal', 'frame', 'isolation', 'dma', 'omcc', 'data', 'shutdown',
                 'activation', 'irq', 'watchdog', 'burst', 'deactivated', 'disabled'}
COUNTERS = {'dma': ('rx', 'tx', 'stalled', 'stale', 'recovered', 'expired'),
            'data': ('posted', 'completed', 'discarded', 'pending', 'busy', 'faults'),
            'ingress': ('accepted', 'stale', 'inactive', 'rejected'),
            'gtc': ('o5', 'to1', 'polled', 'irq_faults')}
RECOVERY_GROUPS = {'v1': ('dma', 'gtc'), 'v2': ('dma', 'gtc', 'data'),
                   'v3': ('dma', 'gtc', 'data', 'ingress'),
                   'v4': ('dma', 'gtc', 'data', 'ingress')}


def _line(value):
    if type(value) is not str or not re.fullmatch(r'[ -~]{1,1024}', value):
        raise ValueError('Invalid line')
    return value


def _counter(value):
    if not re.fullmatch(r'0|[1-9][0-9]{0,9}', value) or int(value) >= 1 << 32:
        raise ValueError('Invalid counter')
    return int(value)


def _guard(value):
    m = re.fullmatch(r'guard=(idle|prepared|running|blocked) last=([a-z]+) phase=([0-7]) trips=([0-9]+)',
                     _line(value))
    if not m or m[2] not in GUARD_REASONS:
        raise ValueError('Invalid protection reading')
    trips = _counter(m[4])
    if (m[2] == 'none') != (trips == 0) or (trips == 0 and m[3] != '0'):
        raise ValueError('Inconsistent history')
    return m[1], m[2], int(m[3]), trips


def _counters(group, value):
    names = COUNTERS[group]
    fields = _line(value).split(' ')
    if fields[0] != group + '=v1' or len(fields) != len(names) + 1:
        raise ValueError('Incomplete counters')
    result = {}
    for name, token in zip(names, fields[1:]):
        key, _, number = token.partition('=')
        if key != name:
            raise ValueError('Invalid counter order')
        result[key] = _counter(number)
    return result


def _recovery_wan(trial, sessions, services, errors):
    """Follow the same VLAN device through withdrawal, cleanup and reopening."""
    def capture(phase, field='wan'):
        wan = parse_wan(_line(trial[phase][field]).encode('ascii'))
        if wan['stale'] is None:
            raise ValueError('Recovery requires WAN v2')
        return wan

    before, lost, quiet = (capture(phase) for phase in PHASES)
    active = capture('after', 'wan_active')
    if any(w['ifindex'] != before['ifindex'] for w in (lost, quiet, active)):
        errors.append('VLAN 600 interface changed during recovery')
    for phase, wan, session, service in zip(('Before', 'Recovery'), (before, active), sessions, services):
        errors.extend(f'{phase} · {issue}' for issue in wan_issues(wan, session, service))
    if any(lost[k] for k in ('generation', 'allowed', 'up', 'carrier')):
        errors.append('WAN still active during the failure')
    if lost['ipv4'] > before['ipv4'] or lost['stale'] != bool(lost['ipv4']):
        errors.append('Leftover IPv4 without a matching block during the failure')
    if (quiet['generation'] != sessions[1]['generation'] or not quiet['allowed'] or
            any(quiet[k] for k in ('up', 'carrier', 'ipv4', 'stale'))):
        errors.append('VLAN 600 without a clean pause in the new generation')
    return lost['ipv4']


def compare_recovery(raw, crc):
    """Three observations from one controller lifetime and one monitored outage."""
    return _recovery(json.loads(raw, object_pairs_hook=unique), crc)


def _recovery(trial, crc):
    if (type(trial) is not dict or set(trial) != {'recovery', 'crc32', 'reason', *PHASES}
            or type(trial['recovery']) is not str or trial['recovery'] not in RECOVERY_GROUPS
            or type(trial['reason']) is not str
            or trial['reason'] not in CAUSES or type(trial['crc32']) is not str
            or not re.fullmatch('[0-9a-f]{8}', trial['crc32'])):
        raise ValueError('Invalid trial')
    errors, sessions, services, guards, history = [], [], [], [], []
    check_wan = trial['recovery'] == 'v4'
    groups = RECOVERY_GROUPS[trial['recovery']]
    if trial['crc32'] != crc:
        errors.append('Trial CRC32 differs from the local image')
    for phase in PHASES:
        row = trial[phase]
        expected = {'guard', 'onu', *groups}
        if check_wan:
            expected.add('wan')
            if phase == 'after':
                expected.add('wan_active')
        if phase != 'during':
            expected.add('olt')
        if type(row) is not dict or set(row) != expected:
            raise ValueError('Invalid stage')
        guards.append(_guard(row['guard']))
        # The two 'stale' counters refer to independent rings.
        history.append({('ingress.' + k if group == 'ingress' else k): v
                        for group in groups for k, v in _counters(group, row[group]).items()})
        binding = _line(row['onu'])
        if phase == 'during':
            if binding != 'binding=unavailable':
                parse_binding(binding.encode('ascii'))
                errors.append('Service still active during the failure')
            continue
        session, observed = parse_binding(binding.encode('ascii'))
        sessions.append(session)
        services.append(observed)
        errors.extend(f'{phase.capitalize()} · {s}' for s in differences(normalize(row['olt']), observed))

    before, lost, after = guards
    cause = trial['reason']
    if (before[0] != 'running' or lost != ('idle', cause, 5, before[3]+1)
            or after != ('running', cause, 5, lost[3])):
        errors.append('Protection does not confirm a single failure in O5 and the recovery')
    for name in ('epoch', 'generation'):
        if sessions[1][name] <= sessions[0][name]:
            errors.append(f'Session did not advance in {name}')
    # Revision is scoped to the epoch. A fresh O5 may use revision 4 again.
    a, b, c = history
    for name in a:
        if name != 'pending' and not a[name] <= b[name] <= c[name]:
            errors.append(f'Counter went backwards in {name}')
    # Saturating counters cannot prove that an event happened exactly
    # once, or that no new events occurred after reaching the limit.
    if any(row[3] == 0xffffffff for row in guards):
        errors.append('Protection counter saturated')
    for group in ('dma', 'gtc'):
        for field in COUNTERS[group]:
            if any(row[field] == 0xffffffff for row in history):
                errors.append(f'Counter saturated in {group}.{field}')
    if not a['o5'] or a['o5'] != b['o5'] or c['o5'] != b['o5'] + 1:
        errors.append('O5 history does not match one reactivation')
    if c['rx'] <= b['rx'] or c['tx'] <= b['tx']:
        errors.append('Management RX and TX did not advance after the failure')
    result = {'reason': CAUSES[cause], 'before': sessions[0], 'after': sessions[1]}
    # These are counter deltas, not estimates of in-flight packets. An
    # accepted request need not produce a completed reply before teardown.
    result['management'] = {
        'until_failure': {k: b[k] - a[k] for k in ('rx', 'tx')},
        'resumption': {k: c[k] - b[k] for k in ('rx', 'tx')},
        'events': {k: c[k] - a[k] for k in ('stalled', 'stale', 'recovered', 'expired',
                                             'to1', 'irq_faults')},
    }
    if 'data' in groups:
        # A stopped service may still have mappings. The next generation
        # must wait for all of them. Collect the last sample before traffic
        # resumes, so no new submissions can mask a late completion.
        for phase, row in zip(PHASES, history):
            if row['pending'] >= 2048:
                raise ValueError('Invalid DMA occupancy')
            total = row['completed'] + row['discarded'] + row['pending']
            if row['posted'] != min(total, 2**32 - 1):
                errors.append(f'{phase.capitalize()} · Inconsistent PON descriptor balance')
        if any(c[field] == 2**32 - 1 for field in COUNTERS['data']):
            errors.append('Data DMA counter saturated')
        if c['pending'] or c['discarded'] - b['discarded'] != b['pending']:
            errors.append('Pending descriptors without a confirmed discard on reactivation')
        if b['posted'] != c['posted'] or b['completed'] != c['completed']:
            errors.append('PON TX activity during the pause')
        if a['faults'] != c['faults']:
            errors.append('Data DMA failure during the trial')
        result['pending_at_failure'] = b['pending']
    if 'ingress' in groups:
        if any(c['ingress.' + k] == 2**32 - 1 for k in COUNTERS['ingress']):
            errors.append('Data receive counter saturated')
        if c['ingress.accepted'] != b['ingress.accepted']:
            errors.append('PON RX activity during the pause')
        if b['ingress.inactive'] >= a['ingress.inactive']:
            result['discards_without_service'] = b['ingress.inactive'] - a['ingress.inactive']
    if check_wan:
        result['ipv4_during_failure'] = _recovery_wan(trial, sessions, services, errors)
    return result, errors


def qemu_series(raw, crc, *, captures=None):
    """Check the four v4 exports of one guest run, without extracting files."""
    results, errors = [], []
    previous = profile = returned = None
    with zipfile.ZipFile(io.BytesIO(raw)) as archive:
        members = archive.infolist()
        if len(members) != len(CAUSES):
            raise ValueError('Incomplete series')
        for cause, member in zip(CAUSES, members):
            if (member.compress_type != zipfile.ZIP_STORED or member.flag_bits or
                    member.file_size != member.compress_size or not 0 < member.file_size <= 16384):
                raise ValueError('Format differs from the QEMU export')
            trial = json.loads(archive.read(member), object_pairs_hook=unique)
            summary, issues = _recovery(trial, crc)
            if (trial['recovery'] != 'v4' or trial['reason'] != cause or
                    member.orig_filename != f"qemu-{trial['crc32']}-{cause}.json"):
                raise ValueError('Unexpected series order or version')
            before, after = trial['before'], trial['after']
            start, end = summary['before'], summary['after']
            if end != dict(start, epoch=start['epoch'] + 1, generation=start['generation'] + 1):
                issues.append('Reactivation out of the QEMU sequence')
            # Every outage starts with one data frame in the GMAC. Without
            # service it stays there, unless the driver drains the queue
            # itself. The last two outages of newer guests do that, and the
            # frame is then a discard before the outage sample.
            sent, held = (_counters('data', trial[phase]['data']) for phase in PHASES[:2])
            drained = held['discarded'] - sent['discarded']
            if (any(summary.get(k) != 1 for k in ('discards_without_service', 'ipv4_during_failure')) or
                    drained not in ((0, 1) if cause in ('isolation', 'watchdog') else (0,)) or
                    summary.get('pending_at_failure') != 1 - drained or
                    (cause == 'watchdog' and drained != returned)):
                issues.append('No evidence of pending DMA, RX discard or leftover IPv4')
            returned = drained
            # Only the guest schedules a deferred request on three of
            # the four outages. Its reactivation exchanges a T-CONT Set
            # and a GEM Create, with exactly one completion for each.
            mgmt = summary['management']
            if mgmt['until_failure'] != {'rx': int(cause != 'isolation'), 'tx': 0}:
                issues.append('OMCC counters do not match the channel withdrawal')
            if mgmt['resumption'] != {'rx': 2, 'tx': 2}:
                issues.append('Recovery without the two expected OMCI message pairs')
            for field, delta in mgmt['events'].items():
                if delta:
                    issues.append(f'Extra event in the virtual recovery in {field}')
            for phase in PHASES:
                dm = _counters('dma', trial[phase]['dma'])
                if dm['tx'] > dm['rx']:
                    issues.append(f'{phase.capitalize()} · More OMCC responses than accepted requests')
            if profile is None:
                profile = normalize(before['olt'])
                if profile['vlans'] != [600] or profile['untagged'] or profile['encrypted']:
                    issues.append('Service differs from the simulated profile on VLAN 600')
            if any(normalize(row['olt']) != profile for row in (before, after)):
                issues.append('Virtual OLT profile changed during the series')
            if previous is not None:
                last = results[-1]['after']
                # The GEM readback tests replace grants within the same O5.
                if (start['epoch'] != last['epoch'] or start['revision'] != last['revision']
                        or start['generation'] < last['generation']
                        or _guard(before['guard']) != _guard(previous['guard'])
                        or _counters('gtc', before['gtc'])['o5'] != _counters('gtc', previous['gtc'])['o5']
                        or parse_wan(before['wan'].encode())['ifindex'] !=
                           parse_wan(previous['wan_active'].encode())['ifindex']):
                    issues.append('Session, protection or interface not continuous between failures')
                for group in COUNTERS:
                    a = _counters(group, previous[group])
                    b = _counters(group, before[group])
                    if any(b[k] < a[k] for k in a if k != 'pending'):
                        issues.append(f'Counters of {group} went backwards between failures')
            errors.extend(f'{CAUSES[cause]} · {issue}' for issue in issues)
            results.append(summary)
            if captures is not None:
                captures.append(trial)
            previous = after
    return results, errors


def _path_counts(row):
    return {**_counters('data', row['data']), **_counters('ingress', row['ingress'])}


def _path_wan(sample, session, issues):
    expected = dict(ifindex=sample['index'], generation=session['generation'], allowed=1,
                    up=1, carrier=1, ipv4=1, stale=0)
    states = [parse_wan(line.encode('ascii')) for line in (
        sample['initial'], sample['active'], sample['last'], *sample.get('leases', []))]
    first, active, end, *leases = states
    retired = dict(expected, generation=0, allowed=0, up=0, carrier=0, stale=1)
    if (first != dict(expected, up=0, carrier=0, ipv4=0) or active != expected or
            end != (retired if sample['fault'] else expected) or
            any(wan != expected for wan in leases) or sample['generation'] != expected['generation']):
        issues.append('WAN, DHCP and generation do not match')


def _path_history(sample, previous, ports, profile):
    issues = []
    dev, index = sample['dev'], sample['index']
    session, service = parse_binding(sample['binding'].encode('ascii'))
    sample['session'] = session
    if not 0 < index < (1 << 31) or index != ports.setdefault(dev, index) or len(set(ports.values())) != len(ports):
        issues.append('Interface index changed or was reused')
    expected = profile if sample['grant'] <= 2 else dict(profile, untagged=False, vlans=[600])
    if differences(expected, service):
        issues.append('Service differs from the QEMU profile')
    if sample['dhcp']:
        _path_wan(sample, session, issues)
    for phase in ('before', 'after'):
        if sample[phase]['onu'] != sample['binding']:
            issues.append('Lease changed during the measurement')
    before, after = (_path_counts(sample[k]) for k in ('before', 'after'))
    sample['tx'] = after['completed'] - before['completed']
    sample['rx'] = after['accepted'] - before['accepted']
    # A lower bound: 32 echoes, 32 simultaneous UDP datagrams, MTU,
    # DNS and at least ceil(163840 / 1460) segments in each direction.
    if min(sample['tx'], sample['rx']) < 179:
        issues.append('Counters too low for the transferred payload')
    if (any(c['pending'] or c['posted'] != c['completed'] + c['discarded'] or
            max(c.values()) == 2**32 - 1 for c in (before, after)) or
            any(before[k] != after[k] for k in before if k not in ('posted', 'completed', 'accepted'))):
        issues.append('Error, discard or wrong descriptor balance')
    p50, p95, up, down = sample['times']
    dns = [stamp for stamp, _ in sample['dns']]
    # Nearest ranks 16 and 31 of 32 samples imply a minimum elapsed
    # time. The four transfers and the echoes run one after another.
    minimum_ns = up + down + sample['tcp'] + sample['udp'] + 15*p50 + 2*p95
    if p50 > p95 or dns[0] - sample['ready'] < minimum_ns:
        issues.append('Traffic times do not match the measured interval')
    if (any(device != index for _, device in sample['dns']) or
            any(b <= a for a, b in zip(dns, dns[1:]))):
        issues.append('DNS reply on the wrong interface or repeated query')
    if sample['fault'] and not dns[-1] < sample['start'] < sample['closed']:
        issues.append('Failure outside the traffic window')
    if previous:
        if sample['ready'] <= previous.get('closed', previous['dns'][-1][0]):
            issues.append('Clock did not advance between rounds')
        old = previous['session']
        if sample['grant'] != previous['grant']:
            if session['generation'] <= old['generation'] or session['epoch'] < old['epoch']:
                issues.append('Earlier session or generation reused')
            if previous['fault'] and session != dict(old, epoch=old['epoch']+1, generation=old['generation']+1):
                issues.append('Session not renewed after a failure')
        last = _path_counts(previous['after'])
        if any(before[k] < last[k] for k in before):
            issues.append('Counters went backwards between rounds')
    return issues


def _match_outage(current, following, trial):
    before, lost, restored = (trial[p] for p in PHASES)
    if (before['onu'] != current['binding'] or restored['onu'] != following['binding'] or
            before['wan'] != current['active'] or lost['wan'] != current['last'] or
            restored['wan'] != following['initial'] or restored['wan_active'] != following['active']):
        return False
    # Recovery counters bracket the first transfer, the withdrawal,
    # and the next grant just before the next DHCP exchange.
    history = [_path_counts(row) for row in (before, current['before'], current['after'],
                                             lost, restored, following['before'])]
    return all(a[k] <= b[k] for a, b in zip(history, history[1:]) for k in a if k != 'pending')


def compare_traffic(raw, crc, series=None):
    """Review one guest run. Optionally match its exact four recovery records."""
    doc = json.loads(raw, object_pairs_hook=unique)
    samples = traffic_report.decode(doc)
    errors, ports, trials = [], {}, []
    if doc['crc32'] != crc:
        errors.append('Traffic CRC32 differs from the local image')
    if series is not None:
        if doc['series_sha256'] != image.sha(series):
            errors.append('Recovery ZIP differs from the one recorded in the run')
        _, issues = qemu_series(series, crc, captures=trials)
        errors.extend(issues)
    profile = normalize(json.loads(read_local(image.HERE/'examples/olt.json'), object_pairs_hook=unique))
    previous = None
    for i, sample in enumerate(samples):
        issues = _path_history(sample, previous, ports, profile)
        if sample['fault'] and trials:
            trial = trials[list(CAUSES).index(sample['fault'])]
            if not _match_outage(sample, samples[i+1], trial):
                issues.append('Traffic outside the recovery readings in the ZIP')
        errors.extend(f'Round {i+1} · {issue}' for issue in issues)
        previous = sample
    return dict(traffic_report.summarize(samples, CAUSES), series_checked=bool(trials) and not errors), errors


def compare_ports(records, sha256):
    """Review saved guarded status samples without reading host interfaces."""
    if not 1 <= len(records) <= 4:
        raise ValueError('Use one to four reports')
    ports, issues = {}, []
    counters = {'rx_packets', 'tx_packets', 'rx_errors', 'tx_errors', 'rx_dropped', 'tx_dropped'}
    for i, raw in enumerate(records, 1):
        doc = json.loads(raw, object_pairs_hook=unique)
        if (type(doc) is not dict or doc.get('driver') != 'UF-WIFI GPON monitor v3'
                or type(doc.get('samples')) is not list or len(doc['samples']) != 3
                or any(type(s) is not dict or type(s.get(k)) is not int or s[k] & ~0x2f
                       for s in doc['samples'] for k in ('link_mask', 'active_mask', 'forced_mask'))):
            raise ValueError('Invalid monitor report')
        if doc.get('image_sha256') != sha256:
            issues.append(f'Report {i} · Different RAM image')
        link = doc.get('ethernet')
        if link is None or (type(link) is dict and link.get('verified') is False):
            issues.append(f'Report {i} · Ethernet test missing or incomplete')
            continue
        required = {'verified', 'port', 'speed_mbps', 'duplex', 'requested', 'received', 'board', 'pc'}
        if (type(link) is not dict or set(link) - {'gmac_before', 'gmac_after'} != required
                or link['verified'] is not True or type(link['port']) is not str
                or not re.fullmatch(r'lan[1-4]', link['port']) or link['duplex'] not in ('full', 'half')
                or type(link['speed_mbps']) is not int or not 0 < link['speed_mbps'] < 0xffffffff
                or type(link['requested']) is not int or link['requested'] != 3
                or type(link['received']) is not int or not 0 <= link['received'] <= 3):
            raise ValueError('Invalid port reading')
        port = link['port']
        if port in ports:
            issues.append(f'{port} · Repeated port')
        if link.get('gmac_before') != 'matched' or link.get('gmac_after') != 'matched':
            issues.append(f'{port} · Shared GMAC rings not confirmed before and after')
        bit = 1 << (int(port[-1]) - 1)
        if any((s['link_mask'] & 0xf) != bit for s in doc['samples']):
            issues.append(f'{port} · Link missing, swapped or with another active LAN')
        if any(not s['active_mask'] & bit or s['forced_mask'] & bit for s in doc['samples']):
            issues.append(f'{port} · Port inactive or link forced in the sample')
        if link['speed_mbps'] not in LAN_SPEEDS:
            issues.append(f'{port} · Speed outside the UF-WIFI LAN options')
        if link['received'] != 3:
            issues.append(f'{port} · Incomplete replies')
        for side, label in (('board', 'ONU'), ('pc', 'PC')):
            values = link[side]
            if (type(values) is not dict or set(values) != counters or
                    any(type(v) is not int or not 0 <= v < 1 << 64 for v in values.values())):
                raise ValueError('Invalid Ethernet counters')
            if min(values['rx_packets'], values['tx_packets']) < 3:
                issues.append(f'{port} · {label} · Not enough traffic')
            if any(v for k, v in values.items() if not k.endswith('_packets')):
                issues.append(f'{port} · {label} · Error or discard')
        ports[port] = {k: link[k] for k in ('speed_mbps', 'duplex', 'received', 'board', 'pc')}
    for i in range(1, 5):
        if f'lan{i}' not in ports:
            issues.append(f'lan{i} · No complete measurement')
    return ports, issues


# A complete guest log is larger than any record made from it.
CONSOLE_LIMIT = 262144


def read_local(path, *, limit=65536):
    try:
        info = path.stat()
    except OSError:
        raise ValueError('Invalid file') from None
    if not stat.S_ISREG(info.st_mode) or info.st_size > limit:
        raise ValueError('Invalid file')
    with path.open('rb') as file:
        data = file.read(limit+1)
    if len(data) > limit:
        raise ValueError('File too large')
    return data


def report():
    with contextlib.redirect_stdout(io.StringIO()):
        blob, kernel = image.verified_image()
    # image.verified_image checks the embedded DT, kernel config, rootfs,
    # boot ranges, checksums and local copies, independent of the host OS.
    return {
        'crc32': f'{zlib.crc32(blob):08x}', 'bytes': len(blob),
        'sha256': image.sha(blob), 'kernel_bytes': len(kernel),
        'kernel_notes_sha256': image.sha(image.kernel_notes(kernel)),
        'checks': [
            'MIPS image, CRC, SHA-256 and RAM addresses checked',
            '/soc bus with address translation and register ranges checked',
            'GMAC0 wired to CPU port 9 in the DTB, with interrupt, clock and reset checked',
            'Optical GPIOs reserved, two I²C controllers disabled and without clients',
            'Four LAN ports and CPU 9 in the tree, port 5 outside the bridge',
            'Kernel without MTD and no flash writing tools in the RAM system',
            'Radio disabled and pon0.600 not started automatically',
        ],
        'physical_trial': False,
    }


def print_management(counts):
    cut, restored = counts['until_failure'], counts['resumption']
    print(f"  OMCC · change up to the failure · RX {cut['rx']} · TX {cut['tx']} · "
          f"change on recovery · RX {restored['rx']} · TX {restored['tx']}")
    for field, delta in counts['events'].items():
        if delta:
            print(f'  Extra change · {field} · {delta}')


def main():
    parser = argparse.ArgumentParser(description='Check the RAM image without querying the board.')
    parser.add_argument('--compare', type=Path, help='Local JSON with OLT and ONU readings, without credentials')
    parser.add_argument('--olt', type=Path, help='Local JSON with one OLT reading, without credentials')
    parser.add_argument('--onu', type=Path, help='File with one uf-gpon binding line')
    parser.add_argument('--wan', type=Path, help='With --olt and --onu, check IPv4 on VLAN 600 using uf-gpon wan')
    parser.add_argument('--queues', type=Path, help='With --olt and --onu, check one reading or the queue reservation cycle')
    parser.add_argument('--omci-descriptors', type=Path, help='Check GMAC controls without addresses or packets, optionally with --olt and --onu')
    parser.add_argument('--recovery', type=Path, help='Local JSON with readings before, during and after a failure')
    parser.add_argument('--qemu-series', type=Path, help='Check the four recoveries in the ZIP from one QEMU run')
    parser.add_argument('--traffic', type=Path, help='Check QEMU measurements, optionally with --qemu-series')
    parser.add_argument('--omci-profile', type=Path, help='Check classes, instances and masks of the test profile')
    parser.add_argument('--omci-sequence', type=Path, help='Check the order of an OMCI sequence from the initial MIB')
    parser.add_argument('--measurements', type=Path, help='Compare optical readings already collected and their uncertainties')
    parser.add_argument('--protection', type=Path, help='Check protection, deadlines and failure history in four or seven trials')
    parser.add_argument('--ports', type=Path, nargs='+', help='Check the LAN1 to LAN4 reports already collected')
    parser.add_argument('--lan-matrix', type=Path, help='Compare throughput, loss and recovery of the four connectors, optionally with --ports')
    parser.add_argument('--samples', type=Path, help='Check three controller readings and the LuCI transcript')
    parser.add_argument('--bench-return', type=Path, help='Compare records before, in RAM and after the return')
    parser.add_argument('--tree', type=Path, help='Compare a local binary copy of up to 16 KiB with the DTB of the RAM image')
    parser.add_argument('--json', action='store_true', help='Show the result as JSON')
    args = parser.parse_args()
    if bool(args.olt) != bool(args.onu) or sum(map(bool, (
            args.compare, args.olt or args.omci_descriptors, args.recovery,
            args.omci_profile, args.omci_sequence, args.measurements,
            args.qemu_series or args.traffic, args.ports or args.lan_matrix,
            args.samples, args.bench_return, args.protection, args.tree))) > 1:
        parser.error('Use one comparison at a time. Always use --olt and --onu together.')
    if args.ports and len(args.ports) > 4:
        parser.error('Use up to four port reports')
    if args.wan and not args.onu:
        parser.error('--wan requires --olt and --onu')
    if args.queues and not args.onu:
        parser.error('--queues requires --olt and --onu')
    try:
        result = report()
        binding = queues_doc = None
        if args.tree:
            result['tree'], result['differences'] = compare_fdt(
                image.TREE.read_bytes(), read_local(args.tree, limit=16384))
        elif args.samples:
            result['readings'], result['differences'] = idle_readings(
                json.loads(read_local(args.samples), object_pairs_hook=unique),
                result['crc32'], result['kernel_notes_sha256'])
        elif args.bench_return:
            result['return'], result['differences'] = check_return(
                json.loads(read_local(args.bench_return), object_pairs_hook=unique), result['crc32'])
        elif args.ports or args.lan_matrix:
            result['differences'] = []
            if args.ports:
                result['ports'], result['differences'] = compare_ports(
                    [read_local(p) for p in args.ports], result['sha256'])
            if args.lan_matrix:
                matrix, issues = check_lan(json.loads(read_local(args.lan_matrix), object_pairs_hook=unique),
                                           result['crc32'], result.get('ports'))
                result['differences'].extend(issues)
                matrix['ports_checked'] = bool(args.ports and not result['differences'])
                result['lan_matrix'] = matrix
        elif args.traffic:
            result['traffic'], result['differences'] = compare_traffic(
                read_local(args.traffic), result['crc32'],
                read_local(args.qemu_series) if args.qemu_series else None)
        elif args.qemu_series:
            result['qemu_series'], result['differences'] = qemu_series(
                read_local(args.qemu_series), result['crc32'])
        elif args.protection:
            result['protection'], result['differences'] = check_protection(
                json.loads(read_local(args.protection), object_pairs_hook=unique), result['crc32'], _guard)
        elif args.measurements:
            result['measurements'], result['differences'] = check_measurements(
                json.loads(read_local(args.measurements), object_pairs_hook=unique), result['crc32'])
        elif args.omci_profile or args.omci_sequence:
            analyze = check_sequence if args.omci_sequence else check_profile
            result['omci_profile'], result['differences'] = analyze(
                json.loads(read_local(args.omci_profile or args.omci_sequence), object_pairs_hook=unique))
        elif args.compare:
            result['differences'] = compare(read_local(args.compare))
        elif args.olt:
            wan = read_local(args.wan) if args.wan else None
            onu = read_local(args.onu)
            result['session'], result['differences'] = compare_capture(
                read_local(args.olt), onu, wan)
            binding = parse_binding(onu)
            if args.queues:
                queues_doc = json.loads(read_local(args.queues), object_pairs_hook=unique)
                result['queues'], issues = check_queues(
                    queues_doc, result['crc32'], result['session'], binding[1])
                result['differences'].extend(issues)
            if wan is not None:
                result['wan_included'] = True
        elif args.recovery:
            result['recovery'], result['differences'] = compare_recovery(
                read_local(args.recovery), result['crc32'])
        if args.omci_descriptors:
            result['omci_descriptors'], issues = check_descriptors(
                json.loads(read_local(args.omci_descriptors), object_pairs_hook=unique),
                result['crc32'], binding, queues_doc)
            result.setdefault('differences', []).extend(issues)
    except (ValueError, OSError, KeyError, IndexError, RecursionError, zlib.error, lzma.LZMAError,
            struct.error, zipfile.BadZipFile, NotImplementedError, EOFError):
        print('Could not verify the image or the comparison. Check the kit and the input files.',
              file=sys.stderr)
        return 2
    if args.json:
        print(json.dumps(result, ensure_ascii=False, indent=2))
    else:
        print(f"UF-WIFI in RAM · CRC32 {result['crc32']} · {result['bytes']} bytes")
        for item in result['checks']:
            print('[x]', item)
        if 'tree' in result:
            dt = result['tree']
            print(f"Local tree · {dt['nodes']} nodes · {dt['properties']} properties · "
                  f"{dt['initrd_properties']} extra initrd properties accepted")
            print('Copy identical to the DTB of the kit' if dt['identical_bytes'] else 'Copy with binary differences')
            print('The file confirms neither where the capture came from nor the electrical state of the board.')
        if 'readings' in result:
            records = result['readings']
            print('Idle readings · declared source ·', records['source'])
            keys = ('profile', 'mode', 'rst_done', 'soft_rst', *BITS)
            print('Nº', *keys, sep=' | ')
            for i, row in enumerate(records['samples'], 1):
                print(i, *(row[k] if row[k] is not None else '?' for k in keys), sep=' | ')
        if 'return' in result:
            print('Return · declared source ·', result['return']['source'])
            for phase, version in result['return']['versions'].items():
                print(phase, '·', version or '?')
        if 'session' in result:
            s = result['session']
            print(f"Session {s['epoch']} · revision {s['revision']} · generation {s['generation']}")
        if result.get('wan_included'):
            print('Extra IPv4 comparison on VLAN 600')
        if 'omci_descriptors' in result:
            descriptors = result['omci_descriptors']
            print('OMCI descriptors · declared source ·', descriptors['source'],
                  '· RX readings', descriptors['rx_readings'], '· without physical validation')
            for direction, counts in descriptors['per_direction'].items():
                print(direction.upper(), '· basic', counts['basic'], '· extended', counts['extended'])
        if 'queues' in result:
            queues = result['queues']
            print('Queues · declared source ·', queues['source'],
                  '· route', queues['route'] or '?', 'of', queues['routes'])
            if 'cycle_checked' in queues:
                print('From reservation to stop ·', queues['readings'], 'readings ·',
                      queues['supervisions'], 'supervision ·',
                      'cycle checked' if queues['cycle_checked'] else 'cycle does not match')
                print('RX and TX drain in the closed phases ·',
                      'checked' if queues['drain_checked'] else 'not confirmed')
        if 'protection' in result:
            protection = result['protection']
            print('Transceiver protection · declared source ·', protection['source'])
            if protection['format'] != 'v3':
                print('Older format without a check of the controller deadlines and the second cutoff reading.')
            elif not protection['gpio_reported']:
                print('GPIO deadlines missing. The feedback intervals are for information only.')
            else:
                print('GPIO feedback deadlines given. The check includes the uncertainty of both instants.')
            for name, trial in protection['trials'].items():
                print(name, '·', trial['events'], 'events · final state ·', trial['final_state'])
                spans = trial.get('intervals_us')
                if spans:
                    print(f"  Settling ≥ {spans['settling_min']} µs · "
                          f"startup ≤ {spans['startup_max']} µs · shutdown ≤ {spans['shutdown_max']} µs")
                    if 'controller_stop_max_us' in trial:
                        print(f"  From the start of the stop to the second cutoff confirmation ≤ {trial['controller_stop_max_us']} µs")
                        feedback = trial['power_feedback_us']
                        print(f"  From the request to the first confirmation · present ≤ {feedback['present_max']} µs · "
                              f"absent ≤ {feedback['absent_max']} µs")
                        if feedback['missing_before_cutoff']:
                            print('  The record already showed power missing before the cutoff command.')
            print('Keep the fiber disconnected. This comparison does not authorize transmission.')
        if 'measurements' in result:
            readings = result['measurements']
            print('Optical measurements · declared source ·', readings['source'])
            for key in ('rx', 'tx'):
                delta = readings.get(key + '_error_max_db')
                if delta is not None:
                    print(f'{key.upper()} · largest deviation with uncertainty · {delta} dB')
            print('Keep the fiber disconnected. This comparison does not authorize transmission.')
        if 'omci_profile' in result:
            profile = result['omci_profile']
            print(f"OMCI profile · inventory {profile['inventory']} · {profile['requests']} requests")
            if args.omci_sequence:
                if not profile['sequence']:
                    print('Structure does not match. The order of the requests was not analyzed.')
                for upload in profile['mib_readings']:
                    print(f"MIB · request {upload['request']} · {upload['format']} · "
                          f"{upload['read_count']}/{upload['lines']} lines requested")
                for step in profile['sequence']:
                    if step['operation'] in ('create', 'delete', 'mib_reset'):
                        print(f"Request {step['request']} · {step['operation']} · class {step['class']} · "
                              f"dynamic classes after the request · {step['dynamic_classes']}")
                print('The analysis starts from the initial MIB. Values and times need a separate trial.')
            else:
                print('The analysis covers the structure of the requests. Values and sequence need a separate trial.')
        if 'traffic' in result:
            traffic = result['traffic']
            print('QEMU · 11 virtual rounds ·', traffic['udp_echoes'], 'UDP echoes ·',
                  traffic['dns_queries'], 'DNS queries')
            print('No. | Interface | Generation | RTT p50/p95 (ms) | TCP ↑/↓ (Mbit/s) | Simultaneous TCP per direction')
            for row in traffic['rounds']:
                udp, tcp = row['udp'], row['tcp']
                print(row['round'], row['interface'], row['session']['generation'],
                      f"{udp['p50_ns']/1e6:.3f}/{udp['p95_ns']/1e6:.3f}",
                      f"{tcp['upstream_mbps']:.3f}/{tcp['downstream_mbps']:.3f}",
                      row['tcp_duplex']['mbps_per_direction'], sep=' | ')
            for fault in traffic['failures']:
                print(f"{fault['reason']} · interface closed in {fault['closing_ns']/1e6:.3f} ms · "
                      f"new UDP exchange in {fault['resumption_ns']/1e9:.3f} s")
            if traffic['series_checked']:
                print('[x] Traffic and four recoveries from the same ZIP checked')
            elif not args.qemu_series:
                print('Recovery ZIP missing. Use --qemu-series to cross-check the records.')
        for r in result.get('qemu_series', ()):
            print(f"QEMU · {r['reason']} · session {r['before']['epoch']} → {r['after']['epoch']} · "
                  f"generation {r['before']['generation']} → {r['after']['generation']}")
            print_management(r['management'])
        for port, link in sorted(result.get('ports', {}).items()):
            print(f"{port} · {link['speed_mbps']} Mbit/s · {link['duplex']} duplex · {link['received']}/3 replies")
        if 'lan_matrix' in result:
            matrix = result['lan_matrix']
            print('LAN matrix · declared source ·', matrix['source'])
            for row in matrix['ports']:
                print(f"Connector {row['connector']} · {row['port']} · PHY {row['phy']} · returned in {row['return_ms']} ms")
                for when in ('before', 'after'):
                    sample = row[when]
                    print(f"  {when} · {sample['speed_mbps']} Mbit/s · {sample['duplex']} duplex")
                    for key, name in (('pc_to_onu', 'PC → ONU'), ('onu_to_pc', 'ONU → PC')):
                        path = sample[key]
                        print(f"    {name} · {path['mbps']} Mbit/s · loss {path['loss_ppm']} ppm")
            if not args.ports:
                print('The negotiation has not been cross-checked with the four --ports reports yet.')
        if 'recovery' in result:
            r = result['recovery']
            print(f"Failure · {r['reason']} · session {r['before']['epoch']} → {r['after']['epoch']}")
            print_management(r['management'])
            if 'pending_at_failure' in r:
                print(f"Pending data descriptors at the failure · {r['pending_at_failure']}")
            if 'discards_without_service' in r:
                print(f"Frames discarded while the service was inactive · {r['discards_without_service']}")
            if 'ipv4_during_failure' in r:
                print(f"IPv4 addresses on VLAN 600 during the failure · {r['ipv4_during_failure']}")
        if 'differences' in result:
            for item in result['differences']:
                print('[ ]', item)
            if not result['differences'] and 'omci_profile' in result:
                print('[x] Structure matches the declared inventory')
            elif not result['differences']:
                print('[x] Readings consistent in the compared fields')
        print('Local check. It does not prove registration, encryption or physical traffic.')
    return 1 if result.get('differences') else 0


if __name__ == '__main__':
    sys.exit(main())
