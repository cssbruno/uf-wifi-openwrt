"""Compare both Linux endpoints in the isolated guest with its independent DMA history."""
from hashlib import sha256
import json
import re

import offline
import tcp_history
import traffic_report


COUNT = rb'(0|[1-9][0-9]{0,19})'
FIELDS = (b'rx', b'tx', b'rx_errors', b'tx_errors', b'rx_dropped', b'tx_dropped')
COUNTERS = re.compile(rb'index=([1-9][0-9]{0,9}) ' +
                      b' '.join(name + b'=' + COUNT for name in FIELDS) +
                      rb' ns=([1-9][0-9]{0,18})')


def _header(crc, traffic, version):
    if not re.fullmatch('[0-9a-f]{8}', crc):
        raise ValueError('Invalid endpoint CRC')
    return f'endpoints={version} source=qemu crc32={crc} traffic_sha256={sha256(traffic).hexdigest()}'.encode('ascii')


def _routes(samples):
    """Route observations must be from these exact DNS and withdrawal windows."""
    def fallback(phase):
        return f'fallback=v1 phase={phase} peer=refused dns=refused restored=2'.encode()

    yield fallback('initial')
    for sample in samples:
        for stamp, index in sample['dns']:
            yield (f"fib=v1 active {sample['dev']} stamp_ns={stamp} index={index} "
                   'peer=direct dns=gateway mgmt=separate lookups=8').encode()
        if sample['fault']:
            name = 'los' if sample['fault'] == 'signal' else sample['fault']
            yield (f"fib=v1 withdrawn {name} closed_ns={sample['closed']} "
                   'peer=absent dns=absent lookups=8').encode()
            yield fallback(sample['fault'])


def _route_windows(output):
    lines = output.splitlines()
    selected = [i for i, line in enumerate(lines) if line.startswith((b'fib=', b'fallback='))]
    anchors = [b'Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.']
    anchors.extend(b'Recovery ' + fault + b' during onu binding=unavailable'
                   for fault in (b'signal', b'supply', b'isolation', b'watchdog'))
    expected = []
    for i, line in enumerate(lines):
        if line in anchors:
            expected.append(i+1)
        elif line.startswith((b'Path DNS ', b'Path outage ')):
            expected.append(i-1)
    if selected != expected or [lines[i-1] for i in selected if lines[i].startswith(b'fallback=')] != anchors:
        raise ValueError('Route observations outside DNS, outage or recovery windows')
    return [lines[i] for i in selected]


def _extract(output):
    # Even a genuine pair of readings must bracket the right IP exchange.
    lines = [line for line in output.splitlines() if not line.startswith(b'Transferring ')]
    selected = [i for i, line in enumerate(lines) if line.startswith(b'endpoint=')]
    expected = []
    for i, line in enumerate(lines):
        if line.startswith(b'Path before ingress='):
            if i + 3 >= len(lines) or not lines[i+3].startswith(b'Path ready '):
                raise ValueError('Missing endpoint baseline before traffic')
            expected.extend((i+1, i+2))
        if line.startswith(b'Path after binding='):
            if i < 3 or not lines[i-3].startswith(b'Path DNS '):
                raise ValueError('Missing endpoint readings after DNS')
            expected.extend((i-2, i-1))
    if selected != expected:
        raise ValueError('Endpoint readings outside the measured exchange')
    return [lines[i] for i in selected]


def _lan_windows(output):
    """Identify the peer exchanges by position, independently of their timestamps."""
    lines = output.splitlines()
    selected = [i for i, line in enumerate(lines) if line.startswith(b'lanudp=')]
    if len(selected) != 12 or not selected[0]:
        raise ValueError('Incomplete LAN application history')
    rows = []
    for n, cause in enumerate((b'signal', b'supply', b'isolation', b'watchdog'), 1):
        anchors = (b'Recovery ' + cause + b' before onu binding=v1 ',
                   b'fallback=v1 phase=' + cause + b' ',
                   f'rxfailover=v1 old={n} copper={2*n}'.encode())
        for i, phase, anchor in zip(selected[3*n-3:3*n], (b'before', b'during', b'after'),
                                    anchors, strict=True):
            if not lines[i-1].startswith(anchor) or not lines[i].startswith(b'lanudp=v1 '):
                raise ValueError('LAN probe outside its recovery phase')
            rows.append(b' '.join((b'lanudp=v1', cause, phase, lines[i][len(b'lanudp=v1 '):])))
    return rows


LAN_GUARD = b'languard=v1 allowed=24 denied=96 rx_native=4 rx_vid=8'


def _management_windows(output):
    lines = output.splitlines()
    guard = [i for i, row in enumerate(lines) if row.startswith(b'languard=')]
    reads = [i for i, row in enumerate(lines) if row.startswith(b'lanhttps=')]
    if not guard and not reads:
        return []
    anchor = b'Guest kept PON VLANs outside the bridge and rejected reserved and stacked links.'
    if (lines.count(anchor) != 1 or guard != [lines.index(anchor)-1] or lines[guard[0]] != LAN_GUARD or
            len(reads) != 12 or guard[0] >= reads[0] or
            reads != [i+1 for i, row in enumerate(lines) if row.startswith(b'lanudp=')]):
        raise ValueError('Management checks outside the wired LAN exchanges')
    return [LAN_GUARD, *(lines[i] for i in reads)]


def _check_lan(rows, samples, intervals, management=None):
    # No LAN stamp may overlap the PON application measurements. Consecutive
    # outages can share the same gap, so also require strict global order.
    expected = []
    for i, sample in enumerate(samples):
        if sample['fault']:
            if not i or i + 1 == len(samples):
                raise ValueError('Unbounded LAN observation')
            previous = samples[i-1]
            last = max(intervals[i-1][1], previous.get('closed', previous['dns'][-1][0]))
            expected.append((sample['fault'], 'before', last, intervals[i][0]))
            for phase in ('during', 'after'):
                expected.append((sample['fault'], phase, sample['closed'], intervals[i+1][0]))
    if len(expected) != 12 or len(rows) != 12:
        raise ValueError('Expected three LAN probes for each outage')
    if management is not None and (len(management) != 13 or management[0] != LAN_GUARD):
        raise ValueError('Missing wired LAN admission checks')
    last = 0
    exchanges = []
    for i, (row, (cause, phase, start, end)) in enumerate(zip(rows, expected, strict=True), 1):
        prefix = f'lanudp=v1 {cause} {phase} ns='.encode()
        match = re.fullmatch(rb'([1-9][0-9]{0,18}) packets=8\+8 bytes=6144\+6144 duplicates=0',
                             row[len(prefix):]) if row.startswith(prefix) else None
        if not match or not max(last, start) < int(match[1]) < end:
            raise ValueError('Invalid LAN packet count, order or timestamp')
        last = int(match[1])
        if management is not None:
            web = re.fullmatch(rb'lanhttps=v1 ns=([1-9][0-9]{0,18}) tls=verified name=uf-wifi-ram status=200 index=matched',
                               management[i])
            if not web or not last < int(web[1]) < end:
                raise ValueError('Invalid HTTPS response or time on the management LAN')
            exchanges.append((cause, phase, int(web[1]) - last))
            last = int(web[1])
    return exchanges


def _check(rows, traffic, summary, routes=None, lan=None, management=None, exchanges=None):
    samples = traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
    if routes is not None and routes != list(_routes(samples)):
        raise ValueError('Route or fallback evidence does not match this traffic history')
    if len(rows) != len(samples) * 4:
        raise ValueError('Expected two endpoint pairs for each run')
    previous = {}
    stamp = 0
    totals = []
    intervals = []
    for n, (sample, run) in enumerate(zip(samples, summary['rounds'], strict=True)):
        dev = sample['dev']
        counters = []
        for j, row in enumerate(rows[4*n:4*n+4]):
            phase = 'before' if j < 2 else 'after'
            interface = 'pon0' if j % 2 == 0 else 'ufwan0'
            prefix = f'endpoint=v1 {phase} {dev} {interface} '.encode('ascii')
            match = COUNTERS.fullmatch(row[len(prefix):]) if row.startswith(prefix) else None
            if not match:
                raise ValueError('Malformed or misplaced endpoint counters')
            index, *values, now = map(int, match.groups())
            if index >= 1 << 31 or max(values) >= (1 << 64) - 1 or now <= stamp:
                raise ValueError('Invalid endpoint index, time or counter')
            if (j < 2 and now >= sample['ready']) or (j >= 2 and now <= sample['dns'][0][0]):
                raise ValueError('Endpoint timestamps do not bracket traffic')
            if j == 0 and n and now <= samples[n-1].get('closed', samples[n-1]['dns'][-1][0]):
                raise ValueError('Endpoint baseline overlaps previous run')
            if j == 3 and sample['fault'] and now >= sample['start']:
                raise ValueError('Counters include the service outage')
            if interface == 'pon0' and index != samples[0]['index']:
                raise ValueError('Unexpected ONU base device')
            if interface in previous:
                old_index, old = previous[interface]
                # Moving ufwan0 across namespaces may change its ifindex.
                if ((j >= 2 and old_index != index) or
                        any(new < prior for new, prior in zip(values, old))):
                    raise ValueError('Endpoint changed during traffic or counts regressed')
            stamp = now
            if j == 0:
                first = now
            previous[interface] = index, values
            counters.append(values)
        up, down = run['tx_descriptors'], run['rx_frames']
        for side, interface in enumerate(('pon0', 'ufwan0')):
            before, after = counters[side], counters[side+2]
            if before[2:] != after[2:]:
                raise ValueError(f'Endpoint error or drop in run {n+1} on {interface}')
            observed = (after[0] - before[0], after[1] - before[1])
            expected = (down, up) if side == 0 else (up, down)
            if observed != expected:
                raise ValueError(f'Endpoint packet counts disagree with DMA in run {n+1} on {interface}. '
                                 f'RX/TX observed {observed}, expected {expected}')
        intervals.append((first, stamp))
        totals.append((up, down))
    if lan is not None:
        checked = _check_lan(lan, samples, intervals, management)
        if exchanges is not None:
            exchanges.extend(checked)
    return totals


def _failovers(rows, series, crc):
    if series is None:
        raise ValueError('Recovery series required for shared RX observations')
    if len(rows) != 4:
        raise ValueError('Incomplete shared RX recovery history')
    captures = []
    _, issues = offline.qemu_series(series, crc, captures=captures)
    if issues:
        raise ValueError('Incomplete shared RX recovery history')
    for i, (line, trial) in enumerate(zip(rows, captures, strict=True), 1):
        if line != f'rxfailover=v1 old={i} copper={2*i}'.encode():
            raise ValueError('Late RX or copper counter changed')
        before, idle, restored = (offline._counters('ingress', trial[part]['ingress'])
                                  for part in ('before', 'during', 'after'))
        if (before['stale'] != idle['stale'] or idle['inactive'] != before['inactive'] + 1 or
                restored != dict(idle, stale=idle['stale'] + 1)):
            raise ValueError('Shared RX counters disagree with the recovery archive')


def export(output, crc, traffic, summary, *, series=None):
    """The caller has already validated the traffic and its recovery ZIP."""
    rows = _extract(output)
    routes = _route_windows(output)
    lan = _lan_windows(output) if series is not None or b'lanudp=' in output else []
    management = _management_windows(output)
    totals = _check(rows, traffic, summary, routes, lan or None, management or None)
    extra = [line for line in output.splitlines() if line.startswith(b'rxfailover=')]
    if lan or extra:
        _failovers(extra, series, crc)
    tcp = tcp_history.extract(output)
    if tcp:
        if not lan:
            raise ValueError('TCP measurements require the complete endpoint history')
        tcp_history.check(tcp, traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique)), totals, summary)
    if management and not tcp:
        raise ValueError('Management history requires the TCP measurements')
    version = 'v6' if management else 'v5' if tcp else 'v4' if lan else 'v2'
    return b'\n'.join([_header(crc, traffic, version), *rows, *routes, *extra, *lan, *tcp, *management, b''])


def read_export(raw, crc, traffic, series=None, *, tcp=None, management=None):
    lines = raw.split(b'\n')
    version = next((v for v in ('v1', 'v2', 'v3', 'v4', 'v5', 'v6') if lines[0] == _header(crc, traffic, v)), None)
    if not version or lines[-1] or b'\r' in raw:
        raise ValueError('Endpoint export does not match this traffic file')
    report, issues = offline.compare_traffic(traffic, crc, series)
    if issues:
        raise ValueError('Inconsistent guest traffic records')
    split = 1 + len(report['rounds']) * 4
    if version == 'v1':
        return _check(lines[1:-1], traffic, report)
    if version in ('v3', 'v4', 'v5', 'v6'):
        first_web = -14 if version == 'v6' else -1
        first_tcp = first_web - (len(report['rounds']) if version in ('v5', 'v6') else 0)
        stop = first_tcp - (12 if version != 'v3' else 0)
        _failovers(lines[stop-4:stop], series, crc)
        exchanges = []
        totals = _check(lines[1:split], traffic, report, lines[split:stop-4],
                        lines[stop:first_tcp] if version != 'v3' else None,
                        lines[first_web:-1] if version == 'v6' else None, exchanges)
        if version in ('v5', 'v6'):
            paths = traffic_report.decode(json.loads(traffic, object_pairs_hook=offline.unique))
            results = tcp_history.check(lines[first_tcp:first_web], paths, totals, report)
            if tcp is not None:
                tcp.extend(results)
            if management is not None:
                management.extend(exchanges)
        return totals
    return _check(lines[1:split], traffic, report, lines[split:-1])
