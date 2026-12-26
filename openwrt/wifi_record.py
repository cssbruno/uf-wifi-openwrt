"""Check anonymous GPON-28 records without querying the radio or the network."""
import argparse
import json
from pathlib import Path
import sys

from bench_records import fields, header
import offline


MODES = ('ap', 'wds')
PHASES = ('initial', 'after_link', 'after_ap')
EXCLUSIONS = ('ethernet_only', 'external_radio')
SETUP = ('fiber_disconnected', 'radio_off_before', 'local_dhcp_off',
         'local_https_off', 'management_isolated', 'same_client_without_other_route',
         'radio_off_after')
WDS = ('pair_matched', 'four_addresses', 'client_on_bridge')
TIMES = ('outage_ms', 'return_ms', 'association_ms', 'dhcp_ms', 'traffic_ms')
DIRECTIONS = ('upstream', 'downstream')


def require(ok, message):
    if not ok:
        raise ValueError(message)


def modes_ok(modes):
    return (type(modes) is list and len(modes) <= len(MODES) and
            all(mode in MODES for mode in modes) and len(set(modes)) == len(modes))


def template(crc, modes):
    """No mode, waiver, timing target or successful check by default."""
    require(modes_ok(modes), 'Invalid or repeated mode')
    runs = []
    for mode in modes:
        phases = []
        for name in PHASES:
            phases.append(dict(phase=name, **dict.fromkeys(TIMES), active_lans=None,
                               dhcp_sources=None, external_dhcp=None, dns=None,
                               wds=dict.fromkeys(WDS) if mode == 'wds' else None,
                               **{d: dict(sent=None, received=None) for d in DIRECTIONS}))
        runs.append(dict(mode=mode, **dict.fromkeys(SETUP), resume_limit_ms=None, phases=phases))
    return dict(format='v1', source='bench', crc32=crc, modes=modes or None, waiver=None, trials=runs)


def count(n, where):
    require(type(n) is int and 0 <= n < (1 << 64), f'{where} · count or time missing or invalid')
    return n


def check_run(run, mode):
    fields(run, ('mode', *SETUP, 'resume_limit_ms', 'phases'))
    require(run['mode'] == mode, 'Mode differs from the declared sequence')
    for name in SETUP:
        require(run[name] is True, f'{mode} · {name} not confirmed')
    limit = run['resume_limit_ms']
    if limit is not None:
        require(count(limit, mode) > 0, f'{mode} · invalid recovery limit')
    phases = run['phases']
    require(type(phases) is list and len(phases) == len(PHASES), f'{mode} · the three phases in order are missing')
    previous = None
    results = []
    for name, phase in zip(PHASES, phases, strict=True):
        where = f'{mode} · {name}'
        fields(phase, ('phase', *TIMES, 'active_lans', 'dhcp_sources', 'external_dhcp', 'dns', 'wds', *DIRECTIONS))
        require(phase['phase'] == name, f'{where} · phase out of order')
        require(count(phase['active_lans'], where) == (1 if mode == 'ap' else 0),
                f'{where} · LAN topology does not match')
        if mode == 'wds':
            fields(phase['wds'], WDS)
            for key in WDS:
                require(phase['wds'][key] is True, f'{where} · {key} not confirmed')
        else:
            require(phase['wds'] is None, f'{where} · WDS data in the cabled trial')
        require(count(phase['dhcp_sources'], where) == 1 and phase['external_dhcp'] is True,
                f'{where} · a single external DHCP source is not confirmed')
        require(phase['dns'] is True, f'{where} · DNS query not confirmed')

        # Association and lease are fresh observations, including when
        # only the uplink fell and the client kept the same lease.
        joined, leased, end = (count(phase[k], where) for k in TIMES[2:])
        require(joined <= leased <= end, f'{where} · association, DHCP or traffic out of order')
        result = dict(phase=name)
        if previous is None:
            require(all(phase[k] is None for k in TIMES[:2]), f'{where} · outage in the initial phase')
        else:
            down, up = (count(phase[k], where) for k in TIMES[:2])
            require(previous < down < up <= joined, f'{where} · invalid outage interval')
            result.update(interruption_ms=up-down, resumption_ms=end-up)
            require(limit is None or end-up <= limit, f'{where} · recovery deadline exceeded')
        previous = end
        for d in DIRECTIONS:
            stream = phase[d]
            fields(stream, ('sent', 'received'))
            sent, received = (count(stream[k], where) for k in ('sent', 'received'))
            require(0 < received <= sent, f'{where} · traffic of {d} missing or inconsistent')
            result[d] = dict(received=received, lost=sent-received)
        results.append(result)
    return dict(mode=mode, resume_limit_ms=limit, phases=results)


def check(record, crc):
    header(record, ('crc32', 'modes', 'waiver', 'trials'))
    require(record['crc32'] == crc, 'Image missing or different')
    modes, waiver, runs = (record[k] for k in ('modes', 'waiver', 'trials'))
    require(modes is not None, 'Wi-Fi scope not decided yet')
    require(modes_ok(modes) and type(runs) is list and len(modes) == len(runs),
            'Inconsistent modes or number of trials')
    if modes:
        require(waiver is None, 'Waiver not compatible with trials')
    else:
        require(waiver in EXCLUSIONS, 'The Wi-Fi waiver needs a reason')
    return dict(source=record['source'], crc32=crc, waiver=waiver, physical_trial=False,
                trials=[check_run(run, mode) for mode, run in zip(modes, runs, strict=True)])


def decode(raw):
    try:
        record = json.loads(raw, object_pairs_hook=offline.unique)
    except (ValueError, RecursionError):
        raise ValueError('Invalid JSON or repeated field') from None
    return record


def parse(raw, crc):
    return check(decode(raw), crc)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    options = parser.add_mutually_exclusive_group(required=True)
    options.add_argument('--model', nargs='*', metavar='MODE', help='Create an empty record or choose ap and/or wds')
    options.add_argument('--record', type=Path, help='Check a filled-in local copy')
    args = parser.parse_args()
    try:
        if args.record is not None:
            record = decode(offline.read_local(args.record))
        crc = offline.report()['crc32']
        if args.model is not None:
            result = template(crc, args.model)
        else:
            result = check(record, crc)
    except OSError:
        sys.exit('Could not read the local files')
    except ValueError as exc:
        sys.exit(str(exc))
    print(json.dumps(result, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
