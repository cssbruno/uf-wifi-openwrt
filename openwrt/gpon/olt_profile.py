"""Cross-check a sanitized lab plan, the OMCI sequence and the GMAC queue offer.

Only local files. No connection to the OLT, credential input, programming
or acceptance of a physical test. No private labels appear in the output.
"""
import argparse
from contextlib import redirect_stdout
from io import BytesIO, StringIO
import json
from pathlib import Path
import re
import sys
import zipfile
import zlib

import queue_profile
import gem_history
from bench_records import fields
from omci_profile import check_sequence, inventory_ids, upstream_tconts
from queue_profile import offline
from queue_routes import LIMITS


def integer(low, high):
    return lambda v: type(v) is int and low <= v <= high


def label(v):
    return type(v) is str and 0 < len(v) <= 96 and v.isprintable() and v == v.strip()


def flag(v):
    return type(v) is bool


def assignment(k, v):
    if v == 'dynamic':
        return True
    if k == 'alloc_id':
        return v == 'onu_id' or integer(256, 4095)(v)
    return integer(*offline.RANGES[k])(v)


RULES = {
    'olt': dict.fromkeys(('manufacturer', 'model', 'version', 'port', 'profile'), label),
    'registration': {
        'method': lambda v: v in ('sn_only', 'sn_with_password', 'other'),
        'scope_confirmed': flag, 'own_registration': flag, 'olt_reading': flag,
    },
    'assignments': {k: (lambda v, name=k: assignment(name, v))
                    for k in ('onu_id', 'omcc_gem', 'alloc_id', 'gem')},
    'service': {
        **{k: integer(0, LIMITS[k]) for k in queue_profile.KEY},
        'gal': lambda v: v == 'missing' or integer(0, 65535)(v),
        'iw': lambda v: v == 'missing' or integer(0, 65535)(v),
        'untagged': flag, 'encrypted': flag,
        'vlans': lambda v: (type(v) is list and len(v) <= 17 and
                            all(integer(1, 4083)(n) for n in v) and v == sorted(set(v))),
        'omci': lambda v: v in ('basic', 'extended'),
        'inventory': lambda v: v in ('missing', 'basic', 'extended'),
    },
    'access': {'method': lambda v: v in ('dhcpv4', 'static', 'pppoe', 'other'),
               'vlan': integer(0, 4083)},
    'goals': {'ip_mtu': integer(1, 65535), 'upstream_min_kbit_s': integer(1, 2**32-1),
              'downstream_min_kbit_s': integer(1, 2**32-1), 'loss_max_ppm': integer(0, 1000000),
              'rtt_p95_max_us': integer(1, 2**32-1)},
}


def inspect_plan(plan, crc):
    fields(plan, ('format', 'source', 'crc32', *RULES))
    if (plan['format'] != 'olt-profile-v1' or plan['source'] not in (None, 'simulation', 'bench') or
            type(crc) is not str or not re.fullmatch('[0-9a-f]{8}', crc)):
        raise ValueError('Invalid source, format or image')
    missing, issues = [], []
    if plan['source'] is None:
        missing.append('source')
    image = plan['crc32']
    if image is None:
        missing.append('crc32')
    elif type(image) is not str or not re.fullmatch('[0-9a-f]{8}', image):
        raise ValueError('Invalid CRC32')
    elif image != crc:
        issues.append('Profile for another image')
    for group, rules in RULES.items():
        fields(plan[group], rules)
        for key, valid in rules.items():
            value = plan[group][key]
            if value is None:
                missing.append(f'{group}.{key}')
            elif not valid(value):
                raise ValueError(f'Invalid field in {group}.{key}')
    registration = plan['registration']
    for key in ('scope_confirmed', 'own_registration', 'olt_reading'):
        if registration[key] is False:
            issues.append(f'Registration · {key} not confirmed')
    if registration['method'] == 'other':
        issues.append('Registration · check support for the additional method')
    if plan['access']['method'] == 'other':
        issues.append('Access · define the test method')
    service = plan['service']
    ids = plan['assignments']
    if type(ids['gem']) is int and ids['gem'] == ids['omcc_gem']:
        issues.append('Same GEM for data and management')
    if service['omci'] == 'extended' and service['inventory'] in ('missing', 'basic'):
        issues.append('Inventory without support for extended OMCI')
    if service['gal'] == 'missing' and type(service['iw']) is int:
        issues.append('Ethernet interworking without a GAL profile')
    if service['untagged'] is False and service['vlans'] == []:
        issues.append('Empty Ethernet service')
    vid = plan['access']['vlan']
    if vid is not None and ((vid == 0 and service['untagged'] is False) or
                            (vid and service['vlans'] is not None and vid not in service['vlans'])):
        issues.append('Access VLAN outside the authorized service')
    return missing, issues


def check_omci(service, omci):
    """Match structural requirements. SET masks never establish attribute values."""
    trace, issues = check_sequence(omci)
    # The profile starts the inventory at omci.tcont. The active service
    # can use any of its T-CONTs, but needs a Set for that exact instance.
    tconts = inventory_ids(omci)[262]
    if service['tcont'] not in tconts:
        issues.append('OMCI · service T-CONT outside the inventory')
    for key in ('inventory', 'ctp', 'gal', 'iw'):
        expected = service[key]
        if key in ('gal', 'iw') and expected == 'missing':
            expected = None
        if omci[key] != expected:
            issues.append(f'OMCI · {key} differs from the profile')
    summary = dict(requests=trace['requests'], mib_readings=trace['mib_readings'],
                   last_change_format=None)
    for key in ('catalog', 'notifications', 'alarm_readings', 'pm_clock'):
        if key in trace:
            summary[key] = trace[key]
    if issues:
        return summary, issues

    # A reset clears dynamic objects and the T-CONT assignment together.
    # A later SET can be a no-op. Its mask alone cannot prove a revision.
    configured = False
    formats = set()
    for row in trace['sequence']:
        op, cls = row['operation'], row['class']
        if op == 'mib_reset':
            configured = False
            formats.clear()
        elif op == 'set':
            if cls == 262 and row['instance'] == service['tcont']:
                configured = True
            if cls != 2:
                formats.add(row['format'])
        elif op in ('create', 'delete'):
            formats = {row['format']}
    if not configured:
        issues.append('OMCI · T-CONT Set missing after the last reset')
    instances = {(row['class'], row['instance']): row for row in trace.get('instances', [])}
    if 'subscriber' in omci:
        sub = omci['subscriber']
        queues = sub['queues']
        up, down = service['queue_us'], service['queue_ds']
        if up is not None and (up not in queues or not up & 0x8000):
            issues.append('OMCI · upstream queue outside the subscriber inventory')
        elif up is not None:
            parent = upstream_tconts(sub, tconts).get(up)
            if parent is None:
                issues.append('OMCI · upstream queue T-CONT not confirmed')
            elif parent != service['tcont']:
                issues.append('OMCI · upstream queue belongs to another T-CONT')
        if down not in (None, 0, 65535) and (down not in queues or down & 0x8000):
            issues.append('OMCI · downstream queue outside the subscriber inventory')
        # Subscriber data needs an Ethernet IW and both bridge endpoints.
        # A passive CTP with a multicast IW cannot provide an upstream.
        if service['iw'] == 'missing':
            if any(cls == 266 and row['ctp'] == service['ctp'] for (cls, _), row in instances.items()):
                issues.append('OMCI · class 266 present for the service CTP but declared missing')
            else:
                issues.append('OMCI · subscriber data requires Ethernet interworking (class 266)')
        # ME 47 instance 0xffff is reserved for multicast (TP type 6).
        data_ports = sum(cls == 47 and instance != 0xffff for cls, instance in instances)
        if not any(cls == 45 for cls, _ in instances) or data_ports < 2:
            issues.append('OMCI · subscriber data requires a bridge and two bridge ports')
    active = trace['sequence'][-1]['dynamic_classes']
    for cls, name in ((268, 'ctp'), (272, 'gal'), (266, 'iw')):
        present = (cls, service[name]) in instances if 'instances' in trace else cls in active
        if service[name] != 'missing' and not present:
            issues.append(f'OMCI · class {cls} missing at the end of the sequence')
    iw = instances.get((266, service['iw']))
    if iw and (iw['ctp'], iw['gal']) != (service['ctp'], service['gal']):
        issues.append('OMCI · Ethernet interworking points to another service')
    if len(formats) == 1:
        summary['last_change_format'] = next(iter(formats))
        if service['omci'] not in formats:
            issues.append('OMCI · format of the last change differs from the profile')
    elif len(formats) > 1:
        issues.append('OMCI · format of the last change depends on the effect of the Set')
    return summary, issues


def compare_assignment(plan, actual):
    issues = []
    for key, value in plan['assignments'].items():
        if value == 'dynamic':
            if key == 'alloc_id' and actual[key] < 256:
                issues.append('OLT · explicit Alloc-ID expected')
        elif actual[key] != (actual['onu_id'] if value == 'onu_id' else value):
            issues.append(f'OLT · {key} outside the profile')
    for key in ('tcont', 'queue_us', 'queue_ds', 'encrypted', 'untagged', 'vlans', 'omci'):
        if actual[key] != plan['service'][key]:
            issues.append(f'OLT · {key} outside the profile')
    return issues


def check_intervals(plan, crc, scheduler, record, changed=None):
    """Compare a single boot. A second plan applies from the first reconfiguration."""
    fields(record, ('format', 'source', 'crc32', 'limit_ns', 'readings'))
    readings, limit = record['readings'], record['limit_ns']
    ns = integer(1, 2**64 - 1)
    if (record['format'] != 'gem-service-v1' or record['crc32'] != crc or
            record['source'] not in ('simulation', 'bench') or not ns(limit) or
            type(readings) is not list or not readings):
        raise ValueError('Invalid service series, image or deadline')
    missing, issues = inspect_plan(plan, crc)
    result = dict(stage='service_series', source=record['source'], crc32=crc, physical_trial=False,
                  missing_items=missing, differences=issues, intervals=[])
    if changed is not None:
        absent, errors = inspect_plan(changed, crc)
        missing.extend('new.' + k for k in absent)
        issues.extend('New profile · ' + k for k in errors)
        if (changed['source'] != plan['source'] or changed['registration'] != plan['registration'] or
                any(changed['olt'][k] != plan['olt'][k] for k in ('manufacturer', 'model', 'version', 'port'))):
            issues.append('Bench or registration change between profiles')
    if missing:
        return result
    if type(scheduler) is not dict or record['source'] != plan['source'] or scheduler.get('source') != plan['source']:
        raise ValueError('The scheduler, the readings and the profile must have the same source')
    previous = None
    previous_id = None
    end = last_olt = 0
    selection = None
    for index, row in enumerate(readings, 1):
        fields(row, ('event', 'withdrawal', 'olt', 'onu', 'engine'))
        event, retired, olt, onu = (row[k] for k in ('event', 'withdrawal', 'olt', 'onu'))
        prefix = f'Reading {index} · '
        if event not in (('initial',) if index == 1 else ('reconfiguration', 'new_registration')):
            raise ValueError('Service event missing or out of order')
        if event == 'reconfiguration' and changed is not None:
            plan, changed = changed, None
            selection = None
        service = plan['service']
        if selection is None:
            selection = queue_profile.select(scheduler, crc, service, plan['assignments']['alloc_id'] == 'onu_id')
        fields(olt, ('start_ns', 'end_ns', 'error_ns', 'service'))
        fields(onu, ('start_ns', 'end_ns', 'before', 'after'))
        if (not integer(0, 2**64 - 1)(olt['error_ns']) or
                any(not ns(t['start_ns']) or not ns(t['end_ns']) or t['start_ns'] >= t['end_ns']
                    for t in (olt, onu))):
            raise ValueError('Invalid observation interval')
        if index == 1:
            if retired is not None:
                raise ValueError('Withdrawal without an earlier binding')
        elif retired is None:
            missing.append(prefix + 'withdrawal')
        else:
            fields(retired, ('ns', 'onu'))
            if not ns(retired['ns']) or type(retired['onu']) is not str:
                raise ValueError('Invalid withdrawal record')
            if (not max(end, last_olt) < retired['ns'] < min(onu['start_ns'], olt['start_ns'] - olt['error_ns'])
                    or retired['onu'] != 'binding=unavailable'):
                issues.append(prefix + 'Withdrawal of the previous binding not confirmed')
        if end >= onu['start_ns']:
            issues.append(prefix + 'ONU intervals overlap or are out of order')
        end = onu['end_ns']
        last_olt = olt['end_ns'] + olt['error_ns']
        # Only the guaranteed stable portion of the OLT interval counts.
        if not (ns(olt['start_ns'] - olt['error_ns']) and ns(last_olt) and
                olt['start_ns'] + olt['error_ns'] <= onu['start_ns'] and
                end <= olt['end_ns'] - olt['error_ns']):
            issues.append(prefix + 'OLT window too short for the given uncertainty')
        if olt['service'] is None:
            missing.append(prefix + 'olt.service')
            expected = None
        else:
            expected = offline.normalize(olt['service'], allow_unknown=True)
            if expected['encrypted'] is None:
                missing.append(prefix + 'olt.encrypted')
            issues.extend(prefix + msg for msg in compare_assignment(plan, expected))
        engine = None
        if row['engine'] is None:
            missing.append(prefix + 'engine')
        else:
            engine = gem_history.parse(row['engine'])
            if not onu['start_ns'] <= engine['start'] <= engine['end'] <= end:
                issues.append(prefix + 'Engine outside the ONU reading interval')
        snapshots = []
        for side in ('before', 'after'):
            line = onu[side]
            if line in (None, 'binding=unavailable'):
                missing.append(prefix + 'onu.' + side)
            elif type(line) is not str or not line.isascii():
                raise ValueError('Invalid ONU reading')
            else:
                snapshots.append(offline.parse_binding(line.encode('ascii')))
        if len(snapshots) != 2:
            previous = None
            continue
        (session, observed), final = snapshots
        if final != snapshots[0]:
            issues.append(prefix + 'Binding changed during the reading')
        if previous is not None:
            if session['generation'] <= previous['generation']:
                issues.append(prefix + 'Generation reused or older')
            if event == 'new_registration':
                if session['epoch'] <= previous['epoch']:
                    issues.append(prefix + 'New registration without a new session')
            elif session['epoch'] != previous['epoch'] or session['revision'] <= previous['revision']:
                issues.append(prefix + 'Reconfiguration without a newer revision in the same session')
            elif observed['onu_id'] != previous_id:
                issues.append(prefix + 'ONU-ID changed without a new registration')
        previous = session
        previous_id = observed['onu_id']
        if expected is not None:
            issues.extend(prefix + msg for msg in offline.differences(expected, observed))
        if engine is not None:
            issues.extend(prefix + msg for msg in gem_history.compare(engine, session, observed, service, limit))
        result['intervals'].append(dict(event=event, session=session, route=selection['route'],
                                         engine_duration_ns=None if engine is None else engine['end'] - engine['start']))
    if changed is not None:
        issues.append('New profile without a reconfiguration event')
    return result


def check_targets(targets, row):
    """Use integer cross-products. Rounded output in Mbit/s cannot decide a threshold."""
    issues = []
    udp, tcp = row['udp'], row['tcp']
    if row['mtu_ipv4'] != targets['ip_mtu'] or row['ipv4_df_rejected'] != targets['ip_mtu'] + 1:
        issues.append('IPv4 MTU differs from the goal')
    if udp['p95_ns'] > targets['rtt_p95_max_us'] * 1000:
        issues.append('RTT p95 above the goal')
    if udp['lost'] * 1000000 > targets['loss_max_ppm'] * udp['sent']:
        issues.append('UDP echo loss above the goal')
    for side in ('upstream', 'downstream'):
        if tcp['bytes_per_direction'] * 8000000 < targets[side + '_min_kbit_s'] * tcp[side + '_ns']:
            issues.append(f'TCP {side} rate below the goal')
    return issues


def check_traffic(plan, crc, session, onu, queues, wan, traffic, series):
    """Compare only the DHCP path covered by this exact queue cycle and binding."""
    if plan['source'] != 'simulation' or plan['access'] != {'method': 'dhcpv4', 'vlan': 600}:
        raise ValueError('The virtual series requires a simulated profile with DHCPv4 on VLAN 600')
    try:
        history, problems = offline.compare_traffic(traffic, crc, series)
    except (OSError, RuntimeError, zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('Unreadable traffic series') from exc
    if problems or not history['series_checked']:
        raise ValueError('Traffic does not match the four recoveries')
    paths = offline.traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
    matches = [(row, path) for row, path in zip(history['rounds'], paths, strict=True)
               if row['session'] == session and row['interface'] == 'pon0.600']
    if len(matches) != 1:
        raise ValueError('Exactly one traffic round with the same session, revision and generation is required')
    row, path = matches[0]
    if (path['binding'].encode() != onu.rstrip(b'\r\n') or path['active'].encode() != wan.rstrip(b'\r\n')):
        raise ValueError('Traffic from another binding or another WAN interface')
    queue_profile.verify_queue_window(queues, path['binding'], paths)
    udp, tcp = row['udp'], row['tcp']
    summary = dict(round=row['round'], dns_queries=row['dns_queries'], ip_mtu=row['mtu_ipv4'],
                   sent=udp['sent'], lost=udp['lost'], rtt_p95_ns=udp['p95_ns'],
                   tcp_bytes_per_direction=tcp['bytes_per_direction'], upstream_ns=tcp['upstream_ns'],
                   downstream_ns=tcp['downstream_ns'])
    return summary, check_targets(plan['goals'], row)


def check(plan, crc, *, omci=None, scheduler=None, olt=None, onu=None, queues=None, wan=None,
          traffic=None, series=None):
    missing, issues = inspect_plan(plan, crc)
    method = plan['registration']['method']
    result = dict(source=plan['source'], crc32=crc, missing_items=missing, differences=issues,
                  additional_authentication={'sn_only': False, 'sn_with_password': True}.get(method),
                  stage='sheet', physical_trial=False)
    planning = omci is not None or scheduler is not None
    snapshot = any(v is not None for v in (olt, onu, queues, wan))
    if (traffic is None) != (series is None) or (traffic is not None and wan is None):
        raise ValueError('To evaluate goals, use --traffic and --qemu-series with the capture and --wan')
    if planning and (omci is None or scheduler is None):
        raise ValueError('Use --omci and --scheduler together')
    if snapshot and (not planning or olt is None or onu is None or queues is None):
        raise ValueError('A capture requires --omci, --scheduler, --olt, --onu and --queues')
    if not planning or missing:
        return result
    service = plan['service']
    result['stage'] = 'planning'
    result['omci'], problems = check_omci(service, omci)
    issues.extend(problems)
    if problems:
        return result
    tconts = inventory_ids(omci)[262]
    try:
        choice = queue_profile.select(scheduler, crc, service, plan['assignments']['alloc_id'] == 'onu_id',
                                      tconts=tconts)
    except ValueError as exc:
        issues.append(f'Scheduler · {exc}')
        return result
    if scheduler['source'] != plan['source']:
        issues.append('Scheduler · source differs from the profile')
    result['selection'] = choice
    if not snapshot:
        return result

    # The OLT and ONU can agree with each other and still disagree with
    # the requested service. The captured offer must select the same row.
    result['stage'] = 'capture'
    expected = offline.normalize(olt)
    session, observed = offline.parse_binding(onu)
    issues.extend(compare_assignment(plan, expected))
    issues.extend(offline.differences(expected, observed))
    cycle = queue_profile.check(scheduler, queues, crc, (session, observed), tconts=tconts)
    result['generation'] = cycle['generation']
    result['observed_route'] = cycle['active_route']
    if choice['route'] != cycle['active_route']:
        issues.append('Queues · the offer chose another scheduler route')
    if wan is not None:
        status = offline.parse_wan(wan)
        if plan['access']['vlan'] != 600 or status['stale'] is None:
            issues.append('WAN · the comparison requires VLAN 600 and a v2 reading')
        issues.extend(offline.wan_issues(status, session, observed))
    result['wan_given'] = wan is not None
    if traffic is not None and not issues:
        result['stage'] = 'virtual_traffic'
        result['traffic'], problems = check_traffic(plan, crc, session, onu, queues, wan, traffic, series)
        issues.extend(problems)
    return result


def from_guest(header, console):
    """Replay in memory. Never mix exports from two boots with similar counters."""
    vm = str(Path(__file__).resolve().parents[2]/'tests/vm')
    if vm not in sys.path:
        sys.path.insert(0, vm)
    import test_vm

    try:
        with redirect_stdout(StringIO()):
            trials, traffic, queues = test_vm.replay_guest(header, console.resolve(strict=True))
        series = BytesIO()
        test_vm.save_recoveries(series, trials)
        paths = offline.traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
        first, = (p for p in paths if p['dhcp'] == 1)
        return dict(onu=first['binding'].encode('ascii'), wan=first['active'].encode('ascii'),
                    queues=json.loads(queues, object_pairs_hook=offline.unique),
                    traffic=traffic, series=series.getvalue())
    except (OSError, RuntimeError, ValueError, KeyError, StopIteration, IndexError,
            zipfile.BadZipFile, zlib.error) as exc:
        raise ValueError('QEMU header or console incomplete or inconsistent') from exc


def main():
    parser = argparse.ArgumentParser(description='Compare the OLT, OMCI and queue plan locally without accessing the board.')
    parser.add_argument('--profile', type=Path, required=True, help='OLT data sheet without identifiers or secrets')
    for key in ('omci', 'scheduler', 'olt', 'onu', 'queues', 'wan'):
        parser.add_argument('--' + key, type=Path)
    parser.add_argument('--traffic', type=Path, help='QEMU traffic from the same WAN binding')
    parser.add_argument('--qemu-series', type=Path, help='ZIP with the four recoveries of the same run')
    parser.add_argument('--service-series', type=Path, help='Simultaneous intervals of the OLT, the ONU and the GEM engine')
    parser.add_argument('--profile-after', type=Path, help='Expected profile from the first reconfiguration on')
    parser.add_argument('--qemu-capture', nargs=2, type=Path, metavar=('HEADER', 'CONSOLE'),
                        help='Rebuild the readings of the first binding from a single console')
    args = parser.parse_args()
    try:
        def read(path, *, raw=False):
            if path is None:
                return None
            data = offline.read_local(path)
            if raw:
                return data
            document = json.loads(data, object_pairs_hook=offline.unique)
            if type(document) is not dict:
                raise ValueError('Invalid JSON document')
            return document

        plan, omci, scheduler, olt = map(read, (args.profile, args.omci, args.scheduler, args.olt))
        if args.service_series:
            if not args.scheduler or any((args.omci, args.olt, args.onu, args.queues, args.wan,
                                          args.traffic, args.qemu_series, args.qemu_capture)):
                parser.error('Use --service-series with --profile, --scheduler and, if needed, --profile-after')
            result = check_intervals(plan, offline.report()['crc32'], scheduler,
                                     read(args.service_series), read(args.profile_after))
        elif args.profile_after:
            parser.error('--profile-after requires --service-series')
        elif args.qemu_capture:
            if any((args.onu, args.queues, args.wan, args.traffic, args.qemu_series)):
                parser.error('Do not combine --qemu-capture with separate exports')
            if not (plan.get('source') == 'simulation' and omci and olt and
                    scheduler == queue_profile.load(queue_profile.GUEST)):
                parser.error('The capture requires a simulated profile, OMCI, OLT and the guest scheduler')
            evidence = from_guest(*args.qemu_capture)
        else:
            evidence = dict(onu=read(args.onu, raw=True), queues=read(args.queues),
                            wan=read(args.wan, raw=True), traffic=read(args.traffic, raw=True),
                            series=read(args.qemu_series, raw=True))
        if not args.service_series:
            result = check(plan, offline.report()['crc32'], omci=omci, scheduler=scheduler,
                           olt=olt, **evidence)
        result['console_checked'] = bool(args.qemu_capture)
    except (OSError, UnicodeError, json.JSONDecodeError, RecursionError):
        parser.error('Unreadable local file or invalid JSON')
    except (ValueError, RuntimeError) as exc:
        parser.error(str(exc))
    print(json.dumps(result, indent=2, ensure_ascii=False))
    return int(bool(result['missing_items'] or result['differences']))


if __name__ == '__main__':
    sys.exit(main())
